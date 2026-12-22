/*
 * The vertical-canvas JS API.
 *
 * An integration suite, not a unit one: the api only exists inside the Streamlabs browser
 * process, and the behaviour worth checking - canvas namespacing, scene ownership, output
 * arbitration - is only true with libobs up.
 *
 * The assertions live in tests.js, which runs in the page. Two things drive that same file:
 * this driver injects it over CDP, and page.html loads it with a script tag so the suite can
 * also be run by hand in the browser. Keeping the assertions in one classic script is what
 * makes both work.
 *
 * The isolation invariants are the point - they are what the trailing `canvas` argument rests
 * on, and what silently breaks if scene resolution regresses:
 *
 *   - obs_enum_scenes with no canvas argument returns what it did before a vertical scene existed
 *   - a vertical scene never appears in the main scene list
 *   - the same scene name can exist on both canvases
 *   - an unrecognised canvas name errors and creates nothing on either canvas
 *
 * Plus scene-item position round-trip, canvas dimensions, stream-settings round-trip and
 * partial update, enhanced_broadcasting refusing startStream, and size alignment.
 *
 * Safety: scenes are created with a __slt_ prefix and removed afterwards; canvas size, output
 * mode and stream settings are snapshotted and restored, empty originals included.
 *
 * Two startStream calls, neither of which reaches a real endpoint. One is asserted to be refused
 * in enhanced_broadcasting mode. The other genuinely starts an output, against
 * rtmp://127.0.0.1:1/none where nothing is listening, to check a resize is refused while it runs -
 * so a manual run does briefly bring an output up and stop it again. The settings tests write
 * rtmp://127.0.0.1 and never start it.
 *
 * dualOutputAvailabilityChanged is checked from here, after the in-page tests, because it needs a receiver
 * and a scene collection switch. The switch is the last thing done, and returns to the original collection.
 */

import { existsSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { results, until } from "../../harness/suite.mjs";
import { sleep } from "../../harness/obs.mjs";
import { latestLog } from "../../harness/profile.mjs";

const SETTLE_MS = 800;

export default {
	name: "dual-output-api",
	description: "the vertical canvas api, and the isolation it rests on",
	collection: "DualOutput.json",
	timeoutMs: 420000,

	async run(ctx) {
		const { cdp, dir, say } = ctx;
		const r = results();

		// The page can connect before the collection, and with it the vertical canvas, has loaded
		const ready = async () => (await cdp.call("dualoutput_getState"))?.available === true && (await cdp.call("obs_enum_scenes"))?.length > 0;
		if (!(await until(ready, { timeoutMs: 30000, everyMs: 250 }))) {
			r.fail("the scene collection and vertical canvas loaded", `not ready after 30 s: ${JSON.stringify(await cdp.call("dualoutput_getState")).slice(0, 200)}`);
			return r.list;
		}

		await cdp.inject(join(dir, "tests.js"));
		if ((await cdp.evaluate("typeof globalThis.__slDualTests")) !== "object") {
			r.fail("the suite installed itself in the page", "__slDualTests is not defined after injection");
			return r.list;
		}

		say(`running ${await cdp.evaluate("__slDualTests.count")} in-page tests`);

		// tests.js reports {pass, fail, total, results:[{status, name, why}]} - the same shape
		// this harness uses, so the results pass straight through. Its cleanup runs even when
		// tests fail, and reports what it removed as an info row.
		const summary = await cdp.evaluate("__slDualTests.run()", { awaitPromise: true });
		if (!summary || !Array.isArray(summary.results)) {
			r.fail("the in-page suite returned results", `got ${JSON.stringify(summary).slice(0, 200)}`);
			return r.list;
		}

		const events = async () => (await cdp.inbox()).map((args) => JSON.parse(args[0])).filter((e) => e.event === "dualOutputAvailabilityChanged");
		const clear = () => cdp.evaluate("window.__sltInbox.length = 0");
		const availability = (evs) => JSON.stringify(evs.map((e) => e.available));

		const registered = await cdp.listen("slabsGlobal", "events_registerReceiver");

		if (registered.__missing)
		{
			r.fail("register the receiver", "events_registerReceiver is not exposed");
			return [...summary.results, ...r.list];
		}

		await r.step("no availability event from setEnabled, setCanvasSize or scene calls", async () => {
			const before = await cdp.call("dualoutput_getState");

			await clear();
			await cdp.call("dualoutput_setEnabled", !before.enabled);
			await cdp.call("dualoutput_setEnabled", before.enabled);
			await cdp.call("dualoutput_setCanvasSize", 720, 1280);
			await cdp.call("dualoutput_setCanvasSize", before.canvas.width, before.canvas.height);
			await cdp.call("obs_create_scene", "__slt_avail", "vertical");
			await cdp.call("obs_source_destroy", "__slt_avail");
			await sleep(SETTLE_MS);

			const got = await events();

			if (got.length) return `got ${JSON.stringify(got)}`;
		});

		await r.step("a scene collection switch sends available false, then true, and getState agrees", async () => {
			const original = (await cdp.call("obs_get_current_scene_collection")).name;

			if (!original) return "no current scene collection";

			await clear();
			await cdp.call("obs_add_scene_collection", "__slt_dual_switch");
			await sleep(SETTLE_MS);

			const got = await events();

			if (availability(got) !== "[false,true]") return `got ${JSON.stringify(got)}`;
			if (got.some((e) => "error" in e)) return `unexpected error in ${JSON.stringify(got)}`;
			if (!(await cdp.call("dualoutput_getState")).available) return "getState.available is false after the switch";

			await cdp.call("obs_set_current_scene_collection", original);
			await sleep(SETTLE_MS);

			if ((await cdp.call("obs_get_current_scene_collection")).name !== original) return "the original collection was not restored";
		});

		await r.step("scene links are saved per collection, and the program scene's link wins when the canvas attaches", async () => {
			const original = (await cdp.call("obs_get_current_scene_collection")).name;
			const program = (await cdp.call("obs_get_current_scene")).name;

			if (!original || !program) return "no current scene collection or program scene";

			const attached = () => until(async () => (await cdp.call("dualoutput_getState"))?.available === true, { timeoutMs: 15000, everyMs: 100 });
			const linksOf = async () => (await cdp.call("dualoutput_getSceneLinks")).links;

			// restored in finally, so a --no-launch run keeps the collection's own link
			const originalLink = (await linksOf())?.find((l) => l.main_scene === program)?.vertical_scene ?? "";

			await cdp.call("obs_create_scene", "__slt_pl1", "vertical");
			await cdp.call("obs_create_scene", "__slt_pl2", "vertical");

			try
			{
				const set = await cdp.call("dualoutput_setSceneLink", program, "__slt_pl1");

				if (set.error) return `setSceneLink: ${set.error}`;

				// off the link, so the load below has something to override
				await cdp.call("obs_set_current_scene", "__slt_pl2", "vertical");

				await cdp.call("obs_add_scene_collection", "__slt_dual_links_other");
				await sleep(SETTLE_MS);

				if (!(await attached())) return "the canvas did not attach in the other collection";
				if ((await linksOf())?.length !== 0) return `the other collection has links: ${JSON.stringify(await linksOf())}`;

				await cdp.call("obs_set_current_scene_collection", original);
				await sleep(SETTLE_MS);

				if (!(await attached())) return "the canvas did not attach after returning";

				const back = (await linksOf())?.find((l) => l.main_scene === program);

				if (back?.vertical_scene !== "__slt_pl1") return `the link did not survive the round trip: ${JSON.stringify(await linksOf())}`;

				const active = (await cdp.call("dualoutput_getState")).active_scene;

				if (active !== "__slt_pl1") return `the saved scene won over the link: active is '${active}'`;
			}
			finally
			{
				if ((await cdp.call("obs_get_current_scene_collection")).name !== original)
				{
					await cdp.call("obs_set_current_scene_collection", original);
					await sleep(SETTLE_MS);
					await attached();
				}

				await cdp.call("dualoutput_removeScene", "__slt_pl1");
				await cdp.call("dualoutput_removeScene", "__slt_pl2");
				await cdp.call("dualoutput_setSceneLink", program, originalLink);
			}
		});

		// OBS reads these profile keys when it builds its outputs, and nothing in the api writes them,
		// so the flag matrix edits basic.ini while OBS is closed and restarts it. The throwaway profile
		// is restored by the last restart.
		if (!ctx.restart) {
			r.skip("eb_available follows the profile flag, the service and the config override", "needs a launched OBS");
			return [...summary.results, ...r.list];
		}

		const iniPath = join(ctx.configDir, "basic", "profiles", "SLTest", "basic.ini");
		const stateOf = async () => ctx.cdp.call("dualoutput_getState");
		const useService = (req) => ctx.cdp.call("obs_set_stream_settings", ...req);
		const TWITCH = ["rtmp_common", "", "auto", false, "", "", "slt-key", "Twitch"];
		const CUSTOM = ["rtmp_custom", "RTMP", "rtmp://127.0.0.1/slt-eb", false, "", "", "slt-key"];
		const servicePath = join(ctx.configDir, "basic", "profiles", "SLTest", "service.json");
		const serviceFile = existsSync(servicePath) ? readFileSync(servicePath, "utf8") : null;
		let originalIni = null;

		// Before OBS 32.0.1 an rtmp_custom override is not served without multitrack developer mode
		const log = latestLog(join(ctx.configDir, "logs"));
		const found = log && /\bOBS (\d+)\.(\d+)\.(\d+)/.exec(readFileSync(log, "utf8"));
		const [major, minor, patch] = found ? found.slice(1).map(Number) : [0, 0, 0];
		const customServed = major > 32 || (major === 32 && (minor > 0 || patch >= 1));

		const restartWithKeys = async (keys) => {
			await ctx.restart({
				afterClose: () => {
					originalIni ??= readFileSync(iniPath, "utf8");
					const body = originalIni.replace(/^\[Stream1\][^[]*/m, "").trimEnd();
					const lines = keys ? ["[Stream1]", ...Object.entries(keys).map(([k, v]) => `${k}=${v}`), ""] : [];
					writeFileSync(iniPath, `${body}\n\n${lines.join("\n")}`, "utf8");
				},
			});
			if (!(await until(async () => (await stateOf())?.available === true, { timeoutMs: 30000, everyMs: 250 }))) return "the vertical canvas did not attach within 30 s of the restart";
		};

		const expectEb = async (req, available, enabled) => {
			const set = await useService(req);
			if (set.error) return `obs_set_stream_settings: ${set.error}`;
			const s = await stateOf();
			if (s.eb_available !== available) return `eb_available was ${s.eb_available}, expected ${available}`;
			if (s.eb_profile_enabled !== enabled) return `eb_profile_enabled was ${s.eb_profile_enabled}, expected ${enabled}`;
		};

		await r.step("with the profile flag off, a Twitch service is not eb_available", () => expectEb(TWITCH, false, false));

		let restarted = await r.step("OBS restarts with Enhanced Broadcasting on and the config override off", () =>
			restartWithKeys({ EnableMultitrackVideo: "true", MultitrackVideoConfigOverrideEnabled: "false", MultitrackVideoConfigOverride: '{"text":""}' }));

		if (restarted.status === "pass") {
			await r.step("with the flag on, a Twitch service is eb_available", () => expectEb(TWITCH, true, true));
			await r.step("with the flag on, rtmp_custom without an enabled override is not eb_available", () => expectEb(CUSTOM, false, true));

			restarted = await r.step("OBS restarts with the config override on", () =>
				restartWithKeys({ EnableMultitrackVideo: "true", MultitrackVideoConfigOverrideEnabled: "true", MultitrackVideoConfigOverride: '{"text":"slt-override"}' }));

			if (restarted.status === "pass") {
				await r.step(`rtmp_custom with an enabled override is ${customServed ? "" : "not "}eb_available on this OBS version`, () => expectEb(CUSTOM, customServed, true));
				await r.step("a Twitch service stays eb_available with the override on", () => expectEb(TWITCH, true, true));
			}
		}

		// The main service was changed by the matrix above, so its file goes back along with the keys
		await r.step("the profile and the main service are put back", async () => {
			await ctx.restart({
				afterClose: () => {
					if (originalIni !== null) writeFileSync(iniPath, originalIni, "utf8");
					if (serviceFile === null) rmSync(servicePath, { force: true });
					else writeFileSync(servicePath, serviceFile, "utf8");
				},
			});
			if (!(await until(async () => (await stateOf())?.available === true, { timeoutMs: 30000, everyMs: 250 }))) return "the vertical canvas did not attach within 30 s of the restart";

			if ((await stateOf()).eb_profile_enabled !== false) return "the profile flag is still on";
		});

		return [...summary.results, ...r.list];
	},
};
