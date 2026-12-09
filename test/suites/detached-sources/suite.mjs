/*
 * Does obs_source_create_detached make a source that is in no scene, keep it until something
 * takes it over, and let go of it on every path that must - without obs ever seeing it leak?
 *
 * Like obs-events, every step is a count of the events it produced. A held source must not leave a
 * scene item behind, and one that dies for lack of a user must still be reported as removed.
 */

import { readFileSync } from "node:fs";
import { join } from "node:path";

import { alive, rundirOf } from "../../harness/obs.mjs";
import { latestLog } from "../../harness/profile.mjs";
import { results, until } from "../../harness/suite.mjs";

const SETTLE_MS = 800;

const COLOR = JSON.stringify({ color: 4278190335, width: 100, height: 100 });

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

export default {
	name: "detached-sources",
	description: "obs_source_create_detached holds an input outside every scene until it is added, destroyed, released or the collection ends",
	collection: "collection.json",
	timeoutMs: 180000,

	async run({ cdp, obs, say }) {
		const r = results();

		const clear = () => cdp.evaluate("window.__sltInbox.length = 0");
		const events = async () => (await cdp.inbox()).map((args) => JSON.parse(args[0]));
		const tally = (evs) => evs.reduce((t, e) => ({ ...t, [e.event]: (t[e.event] || 0) + 1 }), {});

		const exactly = (evs, expected) => {
			const got = tally(evs);
			const names = new Set([...Object.keys(got), ...Object.keys(expected)]);
			const diff = [...names].filter((n) => (got[n] || 0) !== (expected[n] || 0)).map((n) => `${n}: ${got[n] || 0}, wanted ${expected[n] || 0}`);
			return diff.length ? `${diff.join("; ")} (got ${JSON.stringify(evs).slice(0, 600)})` : undefined;
		};

		const happens = async (action, expected) => {
			await clear();
			await action();
			await sleep(SETTLE_MS);
			return exactly(await events(), expected);
		};

		const items = async (scene) => (await cdp.call("obs_scene_get_items", scene)).items;
		const listed = async (name) => (await cdp.call("obs_query_all_sources")).find((s) => s.name === name);
		const detach = (id, name, appKey) => cdp.call("obs_source_create_detached", id, name, COLOR, appKey);
		const release = (appKey) => cdp.call("obs_source_release_detached", appKey);

		const registered = await cdp.listen("slabsGlobal", "events_registerReceiver");

		if (registered.__missing)
		{
			r.fail("register the receiver", "events_registerReceiver is not exposed");
			return r.list;
		}

		await r.step("obs has finished loading, and a detached create works", async () => {
			let n = 0;

			const ok = await until(
				async () => {
					const reply = await detach("color_source_v3", `DtProbe${n++}`, "probe");
					return typeof reply.uuid === "string";
				},
				{ timeoutMs: 90000, everyMs: 500 },
			);

			if (!ok) return "no detached create succeeded in 90 s";

			await release("");
			await sleep(SETTLE_MS);
		});

		let held;

		await r.step("a detached create is one sourceCreated, no scene item, and the source exists", async () => {
			let reply;
			const why = await happens(async () => { reply = await detach("color_source_v3", "DtOne", "appA"); }, { sourceCreated: 1 });
			if (why) return why;

			for (const key of ["uuid", "settings", "audio_mixers", "deinterlace_mode", "deinterlace_field_order"])
				if (typeof reply[key] !== "string") return `reply ${JSON.stringify(reply)}`;

			held = reply;

			const entry = await listed("DtOne");

			if (!entry) return "DtOne is not listed";
			if (entry.uuid !== reply.uuid) return `listed uuid ${entry.uuid}, reply uuid ${reply.uuid}`;

			for (const scene of ["Scene", "DtScene2"])
				if ((await items(scene)).length) return `${scene} has items`;
		});

		await r.step("a taken name, a non-input id, and an empty appKey are errors with no event", async () => {
			const wantError = (reply) => typeof reply?.error === "string";

			const replies = [];
			const why = await happens(
				async () => {
					replies.push(["taken name", await detach("color_source_v3", "DtOne", "appA")]);
					replies.push(["scene name", await detach("color_source_v3", "Scene", "appA")]);
					replies.push(["empty appKey", await detach("color_source_v3", "DtNoKey", "")]);

					for (const id of ["scene", "group", "fade_transition", "crop_filter", "no_such_source"])
						replies.push([id, await detach(id, "DtBadId", "appA")]);
				},
				{},
			);

			const bad = replies.filter(([, reply]) => !wantError(reply)).map(([what, reply]) => `${what}: ${JSON.stringify(reply)}`);

			if (bad.length) return `no error for ${bad.join("; ")}`;
			if (why) return why;
			if (await listed("DtBadId") || await listed("DtNoKey")) return "a refused source was created";
		});

		await r.step("obs_scene_add releases the hold, and removing the item destroys the source with one sourceRemoved", async () => {
			const added = await happens(() => cdp.call("obs_scene_add", "DtScene2", "DtOne"), { sceneItemAdded: 1 });
			if (added) return added;

			// The hold is gone, so nothing is left for a release to find
			const none = await release("appA");
			if (none.released !== 0) return `release after add ${JSON.stringify(none)}`;

			const item = (await items("DtScene2")).find((i) => i.sourceName === "DtOne");

			if (!item) return "DtOne is not in DtScene2";

			await clear();
			const reply = await cdp.call("obs_sceneitem_remove", "DtScene2", item.id);

			if (reply.error) return reply.error;

			// The source is freed on libobs' destruction thread
			if (!(await until(async () => (await events()).some((e) => e.event === "sourceRemoved"), { timeoutMs: 10000, everyMs: 100 }))) return `got ${JSON.stringify(await events())}`;

			await sleep(SETTLE_MS);

			const evs = await events();
			const why = exactly(evs, { sceneItemRemoved: 1, sourceRemoved: 1 });
			if (why) return why;

			const e = evs.find((x) => x.event === "sourceRemoved");

			if (e.name !== "DtOne" || e.uuid !== held.uuid || e.id !== "color_source_v3" || e.isGroup !== false) return `payload ${JSON.stringify(e)}`;
			if (await listed("DtOne")) return "DtOne is still listed";
		});

		await r.step("obs_source_release_detached releases one app's sources and then all of them, one sourceRemoved each", async () => {
			await detach("color_source_v3", "DtA1", "appA");
			await detach("color_source_v3", "DtB1", "appB");
			await sleep(SETTLE_MS);

			let byApp;
			const first = await happens(async () => { byApp = await release("appA"); }, { sourceRemoved: 1 });
			if (first) return `appA: ${first}`;
			if (byApp.released !== 1) return `appA reply ${JSON.stringify(byApp)}`;
			if ((await events())[0].name !== "DtA1") return `payload ${JSON.stringify((await events())[0])}`;
			if (await listed("DtA1")) return "DtA1 is still listed";
			if (!(await listed("DtB1"))) return "DtB1 was released with appA";

			let all;
			const second = await happens(async () => { all = await release(""); }, { sourceRemoved: 1 });
			if (second) return `all: ${second}`;
			if (all.released !== 1) return `all reply ${JSON.stringify(all)}`;
			if (await listed("DtB1")) return "DtB1 is still listed";
		});

		await r.step("obs_source_destroy of a held source is one sourceRemoved, and the name is free at once", async () => {
			await detach("color_source_v3", "DtD", "appA");
			await sleep(SETTLE_MS);

			const why = await happens(() => cdp.call("obs_source_destroy", "DtD"), { sourceRemoved: 1 });
			if (why) return why;

			const again = await detach("color_source_v3", "DtD", "appA");

			if (typeof again.uuid !== "string") return `create again ${JSON.stringify(again)}`;

			const gone = await happens(() => release(""), { sourceRemoved: 1 });
			if (gone) return `release: ${gone}`;
		});

		// OBS closes itself with a SourceLeak message when a source outlives the clear
		const leaked = () => {
			const log = latestLog(join(rundirOf(obs.exe), "config", "obs-studio", "logs"));
			return log && /Not all sources were cleared/.test(readFileSync(log, "utf8"));
		};

		await r.step("a collection switch with a held source drops it and obs stays up", async () => {
			const original = (await cdp.call("obs_get_current_scene_collection")).name;

			if (!original) return "no current scene collection";

			const reply = await detach("color_source_v3", "DtSwitch", "appA");

			if (typeof reply.uuid !== "string") return `create ${JSON.stringify(reply)}`;

			await cdp.call("obs_add_scene_collection", "DtOther");
			await cdp.call("obs_set_current_scene_collection", original);

			if (!alive(obs.pid)) return "obs exited";
			if (!(await until(async () => (await cdp.call("obs_get_current_scene_collection")).name === original, { timeoutMs: 30000, everyMs: 250 }))) return "obs does not answer after the switch";
			if (await listed("DtSwitch")) return "DtSwitch survived the switch";

			const none = await release("");

			if (none.released !== 0) return `a hold survived: ${JSON.stringify(none)}`;
			if (leaked()) return "obs logged that sources were not cleared";
		});

		return r.list;
	},
};
