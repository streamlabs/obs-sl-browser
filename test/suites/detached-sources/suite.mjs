/*
 * Does obs_source_create_detached make a source that is in no scene, keep it until something
 * takes it over, and let go of it on every path that must - without obs ever seeing it leak?
 *
 * Every step is judged by state: whether the source is listed by obs_query_all_sources, and which
 * scenes hold it. A source freed on libobs' destruction thread is polled for, never slept on.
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

	async run({ cdp, obs }) {
		const r = results();

		const listed = async (name) => (await cdp.call("obs_query_all_sources")).find((s) => s.name === name);
		const gone = (name) => until(async () => !(await listed(name)), { timeoutMs: 10000, everyMs: 100 });
		const sourcesIn = async (scene, canvas) => (await cdp.call("obs_scene_get_sources", scene, canvas)).source_names ?? [];
		const detach = (id, name, appKey) => cdp.call("obs_source_create_detached", id, name, COLOR, appKey);
		const release = (appKey) => cdp.call("obs_source_release_detached", appKey);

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

			for (let i = 0; i < n; i++)
				if (!(await gone(`DtProbe${i}`))) return `DtProbe${i} is still listed`;
		});

		await r.step("a detached create makes a listed source that is in no scene", async () => {
			const reply = await detach("color_source_v3", "DtOne", "appA");

			for (const key of ["uuid", "settings", "audio_mixers", "deinterlace_mode", "deinterlace_field_order"])
				if (typeof reply[key] !== "string") return `reply ${JSON.stringify(reply)}`;

			const entry = await listed("DtOne");

			if (!entry) return "DtOne is not listed";
			if (entry.id !== "color_source_v3") return `listed as ${JSON.stringify(entry)}`;

			for (const scene of ["Scene", "DtScene2"])
				if ((await sourcesIn(scene)).length) return `${scene} has items`;

			await sleep(SETTLE_MS);

			if (!(await listed("DtOne"))) return "DtOne did not outlive the settle time with nothing but the hold";
		});

		await r.step("a taken name, a non-input id, and an empty appKey are errors that create nothing", async () => {
			const replies = [
				["taken name", await detach("color_source_v3", "DtOne", "appA")],
				["scene name", await detach("color_source_v3", "Scene", "appA")],
				["empty appKey", await detach("color_source_v3", "DtNoKey", "")],
			];

			for (const id of ["scene", "group", "fade_transition", "crop_filter", "no_such_source"])
				replies.push([id, await detach(id, "DtBadId", "appA")]);

			const bad = replies.filter(([, reply]) => typeof reply?.error !== "string").map(([what, reply]) => `${what}: ${JSON.stringify(reply)}`);

			if (bad.length) return `no error for ${bad.join("; ")}`;

			await sleep(SETTLE_MS);

			if ((await listed("DtBadId")) || (await listed("DtNoKey"))) return "a refused source was created";
		});

		await r.step("obs_scene_add releases the hold, and removing the scene that holds it destroys the source", async () => {
			const created = await cdp.call("obs_create_scene", "DtScene3");
			if (created.error) return created.error;

			const added = await cdp.call("obs_scene_add", "DtScene3", "DtOne");
			if (added.error) return added.error;

			// The hold is gone, so nothing is left for a release to find
			const none = await release("appA");
			if (none.released !== 0) return `release after add ${JSON.stringify(none)}`;

			if (!(await sourcesIn("DtScene3")).includes("DtOne")) return "DtOne is not in DtScene3";

			await sleep(SETTLE_MS);

			if (!(await listed("DtOne"))) return "DtOne died after the hold was released, though a scene holds it";

			const removed = await cdp.call("obs_source_destroy", "DtScene3");
			if (removed.error) return removed.error;

			if (!(await gone("DtOne"))) return "DtOne is still listed after its last scene was removed";
		});

		await r.step("obs_source_release_detached releases one app's sources and then all of them", async () => {
			await detach("color_source_v3", "DtA1", "appA");
			await detach("color_source_v3", "DtB1", "appB");

			const byApp = await release("appA");

			if (byApp.released !== 1) return `appA reply ${JSON.stringify(byApp)}`;
			if (!(await gone("DtA1"))) return "DtA1 is still listed";
			if (!(await listed("DtB1"))) return "DtB1 was released with appA";

			const all = await release("");

			if (all.released !== 1) return `all reply ${JSON.stringify(all)}`;
			if (!(await gone("DtB1"))) return "DtB1 is still listed";

			const none = await release("");
			if (none.released !== 0) return `release with nothing held ${JSON.stringify(none)}`;
		});

		await r.step("obs_source_destroy of a held source frees the name at once", async () => {
			await detach("color_source_v3", "DtD", "appA");

			const destroyed = await cdp.call("obs_source_destroy", "DtD");
			if (destroyed.error) return destroyed.error;

			const again = await detach("color_source_v3", "DtD", "appA");

			if (typeof again.uuid !== "string") return `create again ${JSON.stringify(again)}`;

			// The destroyed source's hold went with it, so only the new one is left
			const all = await release("");

			if (all.released !== 1) return `release ${JSON.stringify(all)}`;
			if (!(await gone("DtD"))) return "DtD is still listed";
		});

		await r.step("obs_scene_add to the vertical canvas releases the hold, and the source stays on that canvas only", async () => {
			const ready = await until(async () => (await cdp.call("dualoutput_getState"))?.available === true, { timeoutMs: 30000, everyMs: 250 });
			if (!ready) return "the vertical canvas is not available after 30 s";

			const created = await cdp.call("obs_create_scene", "DtVert", "vertical");
			if (created.error) return created.error;

			let why;

			try
			{
				const reply = await detach("color_source_v3", "DtV", "appV");
				if (typeof reply.uuid !== "string") return `create ${JSON.stringify(reply)}`;

				const added = await cdp.call("obs_scene_add", "DtVert", "DtV", "vertical");
				if (added.error) return added.error;

				const none = await release("appV");
				if (none.released !== 0) return `release after add ${JSON.stringify(none)}`;

				await sleep(SETTLE_MS);

				if (!(await listed("DtV"))) why = "DtV died after the hold was released, though a vertical scene holds it";
				else if (!(await sourcesIn("DtVert", "vertical")).includes("DtV")) why = "DtV is not in the vertical scene";
				else
					for (const scene of ["Scene", "DtScene2"])
						if ((await sourcesIn(scene)).includes("DtV")) why = `DtV is also in the main scene ${scene}`;
			}
			finally
			{
				await cdp.call("dualoutput_removeScene", "DtVert");
			}

			if (why) return why;
			if (!(await gone("DtV"))) return "DtV is still listed after its vertical scene was removed";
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
