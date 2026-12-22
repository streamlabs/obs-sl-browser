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
import { createServer } from "node:net";
import { execFileSync } from "node:child_process";
import { join } from "node:path";
import { results, until } from "../../harness/suite.mjs";
import { sleep } from "../../harness/obs.mjs";
import { latestLog } from "../../harness/profile.mjs";
import { closeWindow, windowTitles } from "../../harness/windows.mjs";

const SETTLE_MS = 800;

export default {
	name: "dual-output-api",
	description: "the vertical canvas api, and the isolation it rests on",
	collection: "DualOutput.json",
	timeoutMs: 600000,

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
		// so the flag matrix edits basic.ini (and service.json) while OBS is closed and restarts it. The
		// throwaway profile is restored by the last restart.
		if (!ctx.restart) {
			r.skip("eb_will_attempt and eb_needs_rebuild follow the profile flag, the service and the config override", "needs a launched OBS");
			return [...summary.results, ...r.list];
		}

		const iniPath = join(ctx.configDir, "basic", "profiles", "SLTest", "basic.ini");
		const stateOf = async () => ctx.cdp.call("dualoutput_getState");
		const useService = (req) => ctx.cdp.call("obs_set_stream_settings", ...req);
		const TWITCH = ["rtmp_common", "", "auto", false, "", "", "slt-key", "Twitch"];
		const CUSTOM = ["rtmp_custom", "RTMP", "rtmp://127.0.0.1/slt-eb", false, "", "", "slt-key"];
		const servicePath = join(ctx.configDir, "basic", "profiles", "SLTest", "service.json");
		const serviceFile = existsSync(servicePath) ? readFileSync(servicePath, "utf8") : null;
		// An rtmp_common service services.json does not know, so it has no multitrack configuration url
		const CUSTOM_SERVICE = JSON.stringify({ type: "rtmp_custom", settings: { server: "rtmp://127.0.0.1/slt-eb", key: "slt-key" } });
		const TWITCH_SERVICE = JSON.stringify({ type: "rtmp_common", settings: { service: "Twitch", server: "auto", key: "slt-key" } });
		const URLLESS_SERVICE =JSON.stringify({ type: "rtmp_common", settings: { service: "__slt_no_such_service", server: "rtmp://127.0.0.1/slt", key: "slt-key" } });
		// Two x264 encoders, one per canvas (canvas_index 0 is the main canvas, 1 the vertical one)
		const OVERRIDE = JSON.stringify({
			meta: { service: "slt", schema_version: "2024-06-04", config_id: "slt" },
			ingest_endpoints: [{ protocol: "RTMP", url_template: "rtmp://127.0.0.1:1/{stream_key}" }],
			encoder_configurations: [0, 1].map((canvas_index) => ({
				type: "obs_x264",
				width: canvas_index ? 360 : 640,
				height: canvas_index ? 640 : 360,
				framerate: { numerator: 30, denominator: 1 },
				settings: { rate_control: "CBR", bitrate: 500, preset: "ultrafast" },
				canvas_index,
			})),
			audio_configurations: { live: [{ codec: "AAC", track_id: 1, channels: 2, settings: { bitrate: 128 } }] },
		});
		// OBS stores the override text inside a json object
		const OVERRIDE_SETTING = JSON.stringify({ text: OVERRIDE });
		let originalIni = null;

		const obsLog = () => {
			const path = latestLog(join(ctx.configDir, "logs"));
			return path ? readFileSync(path, "utf8") : "";
		};

		// OBS version from the log header; the multitrack rules changed in 32.0.0 and 32.0.1 (see slDualEbDecision)
		const found = /\bOBS (\d+)\.(\d+)\.(\d+)/.exec(obsLog());
		const [major, minor, patch] = found ? found.slice(1).map(Number) : [0, 0, 0];
		const atLeast = (maj, min, pat) => major > maj || (major === maj && (minor > min || (minor === min && patch >= pat)));
		// Whether OBS builds its multitrack handler with the profile flag on; `hasUrl` is the service's multitrack configuration url
		const handlerBuilt = ({ hasUrl, isCustom }) => !atLeast(32, 0, 0) || (atLeast(32, 0, 1) ? hasUrl || isCustom : hasUrl);
		// An rtmp_custom override is served only from 32.0.1; other services need a configuration url
		const SERVICES = { twitch: { hasUrl: true, isCustom: false }, custom: { hasUrl: false, isCustom: true }, urlless: { hasUrl: false, isCustom: false } };
		const customServed = atLeast(32, 0, 1);

		// A listener that accepts and never answers keeps an rtmp connect pending until hangUp()
		const holdOpen = () =>
			new Promise((resolve) => {
				const sockets = new Set();
				let hungUp = false;
				const server = createServer((socket) => {
					// OBS connects asynchronously, so a connect can arrive after hangUp()
					if (hungUp) return socket.destroy();
					sockets.add(socket);
					socket.on("error", () => {});
					socket.on("close", () => sockets.delete(socket));
				});
				const hangUp = () => {
					hungUp = true;
					sockets.forEach((s) => s.destroy());
				};
				server.listen(0, "127.0.0.1", () => resolve({ port: server.address().port, hangUp, close: () => { hangUp(); server.close(); } }));
			});

		// Enter on a QMessageBox presses its default button, which for OBS's fallback question is Yes
		const pressEnter = (title) => {
			const source = [
				"using System; using System.Text; using System.Runtime.InteropServices;",
				"public static class SltEnter {",
				"  delegate bool EnumProc(IntPtr hwnd, IntPtr lParam);",
				'  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc proc, IntPtr lParam);',
				'  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr hwnd, StringBuilder text, int max);',
				'  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);',
				'  [DllImport("user32.dll")] static extern bool PostMessage(IntPtr hwnd, uint msg, IntPtr wParam, IntPtr lParam);',
				"  public static bool Press(string title, uint pid) {",
				"    bool found = false;",
				"    EnumWindows((h, l) => {",
				"      uint owner; GetWindowThreadProcessId(h, out owner);",
				"      var text = new StringBuilder(256); GetWindowText(h, text, 256);",
				"      if (owner != pid || text.ToString() != title) return true;",
				"      PostMessage(h, 0x100, (IntPtr)0x0D, IntPtr.Zero);",
				"      PostMessage(h, 0x101, (IntPtr)0x0D, IntPtr.Zero);",
				"      found = true;",
				"      return false;",
				"    }, IntPtr.Zero);",
				"    return found;",
				"  }",
				"}",
			].join("\n");
			const command = `Add-Type -TypeDefinition @'\n${source}\n'@\n[SltEnter]::Press('${title}', ${ctx.obs.pid})`;
			const out = execFileSync("powershell.exe", ["-NoProfile", "-NonInteractive", "-EncodedCommand", Buffer.from(command, "utf16le").toString("base64")], { encoding: "utf8", timeout: 30000, windowsHide: true, stdio: ["ignore", "pipe", "ignore"] });
			return out.trim() === "True";
		};

		// OBS answers a failed stream with a modal that would stop the next restart
		const dismiss = async (title) => {
			await until(() => windowTitles(ctx.workDir, ctx.obs.pid).includes(title), { timeoutMs: 5000, everyMs: 250 });
			closeWindow(ctx.workDir, title, ctx.obs.pid);
		};

		// With the override off OBS has no config for a custom service, and asks whether to go on without multitrack. The question
		// is a modal raised while the stream is still being prepared, so it is the stable window for that state. Once per OBS
		// session: a second fallback leaves OBS without its stop signal, so the stream never ends for the frontend.
		const fallbackStart = async (modeName) => {
			const hold = await holdOpen();
			const video = "__slt_main_video";
			const question = "Failed to start streaming";
			const dualBefore = await ctx.cdp.call("dualoutput_getStreamSettings");
			let idle = false;
			let started = false;

			try {
				// dualoutput_startStream needs a server before it gets as far as the main stream check
				await ctx.cdp.call("dualoutput_setStreamSettings", JSON.stringify({ server: "rtmp://127.0.0.1:1/none", key: "k" }));

				const made = await ctx.cdp.call("obs_source_create", "color_source_v3", video, "", "");
				if (made.error) return `obs_source_create: ${made.error}`;

				const set = await useService(["rtmp_custom", "RTMP", `rtmp://127.0.0.1:${hold.port}/slt`, false, "", "", "slt-key"]);
				if (set.error) return `obs_set_stream_settings: ${set.error}`;

				const mode = await ctx.cdp.call("dualoutput_setOutputMode", modeName);
				if (mode.error) return `setOutputMode: ${mode.error}`;

				const click = await ctx.cdp.call("qt_click_stream_button");
				if (click.status !== "success") return `qt_click_stream_button: ${JSON.stringify(click)}`;
				started = true;

				if (!(await until(() => windowTitles(ctx.workDir, ctx.obs.pid).includes(question), { timeoutMs: 10000, everyMs: 250 }))) {
					return `OBS showed no fallback question; windows: ${windowTitles(ctx.workDir, ctx.obs.pid).join(" | ")}`;
				}

				const preparing = await stateOf();
				if (preparing.main_stream !== "preparing") return `main_stream was '${preparing.main_stream}' while OBS was asking`;

				const refusals = {
					setOutputMode: await ctx.cdp.call("dualoutput_setOutputMode", modeName === "rtmp" ? "enhanced_broadcasting" : "rtmp"),
					obs_set_stream_settings: await useService(CUSTOM),
					...(modeName === "rtmp"
						? { startStream: await ctx.cdp.call("dualoutput_startStream") }
						: { setEnabled: await ctx.cdp.call("dualoutput_setEnabled", false) }),
				};

				for (const [name, answer] of Object.entries(refusals)) {
					if (!answer?.error) return `${name} was accepted while the main stream was preparing: ${JSON.stringify(answer)}`;
				}

				if (modeName === "rtmp" && !/preparing/.test(refusals.startStream.error)) return `startStream was refused for another reason: ${refusals.startStream.error}`;
				if ((await stateOf()).stream_state !== "idle") return "our own output started while the main stream was preparing";

				if (!pressEnter(question)) return "could not answer the fallback question";

				if (!(await until(async () => (await stateOf()).main_stream === "single", { timeoutMs: 15000, everyMs: 100 }))) {
					return `main_stream was '${(await stateOf()).main_stream}' after answering Yes`;
				}

				if ((await stateOf()).vertical_in_main_stream !== false) return "vertical_in_main_stream was set on a single track";

				if (modeName === "enhanced_broadcasting" && !/fell back to a single track/.test(obsLog())) return "the OBS log has no fallback warning";
			} finally {
				if (started) {
					// An early return leaves the question open, and declining it raises an error dialog with the same title
					for (let i = 0; i < 3 && closeWindow(ctx.workDir, question, ctx.obs.pid); i++) {
						await until(() => windowTitles(ctx.workDir, ctx.obs.pid).includes(question), { timeoutMs: 1500, everyMs: 250 });
					}
				}
				hold.hangUp();
				if (started) {
					idle = await until(async () => (await stateOf()).main_stream === "idle", { timeoutMs: 20000, everyMs: 200 });
					await dismiss("Failed to connect");
				}
				hold.close();
				await ctx.cdp.call("obs_source_destroy", video);
				await ctx.cdp.call("dualoutput_setOutputMode", "rtmp");
				await ctx.cdp.call("dualoutput_setStreamSettings", JSON.stringify({ server: dualBefore.server ?? "", key: dualBefore.key ?? "" }));
			}

			if (started && !idle) return "main_stream never went back to idle after the connection failed";
		};

		const restartWithKeys = async (keys, service = null) => {
			await ctx.restart({
				afterClose: () => {
					originalIni ??= readFileSync(iniPath, "utf8");
					const body = originalIni.replace(/^\[Stream1\][^[]*/m, "").trimEnd();
					const lines = keys ? ["[Stream1]", ...Object.entries(keys).map(([k, v]) => `${k}=${v}`), ""] : [];
					writeFileSync(iniPath, `${body}\n\n${lines.join("\n")}`, "utf8");
					if (service) writeFileSync(servicePath, service, "utf8");
				},
			});
			if (!(await until(async () => (await stateOf())?.available === true, { timeoutMs: 30000, everyMs: 250 }))) return "the vertical canvas did not attach within 30 s of the restart";
		};

		// `req` null reads the state as the restart left it
		const expectEb = async (req, want) => {
			let set = null;
			if (req) {
				set = await useService(req);
				if (set.error) return `obs_set_stream_settings: ${set.error}`;
			}
			const s = await stateOf();
			for (const [key, value] of Object.entries({ eb_available: want.available, eb_profile_enabled: want.enabled, eb_will_attempt: want.willAttempt, eb_needs_rebuild: want.needsRebuild })) {
				if (s[key] !== value) return `${key} was ${s[key]}, expected ${value}`;
			}
			if (set && (set.eb_will_attempt !== want.willAttempt || set.eb_needs_rebuild !== want.needsRebuild)) {
				return `obs_set_stream_settings reported will_attempt ${set.eb_will_attempt}, needs_rebuild ${set.eb_needs_rebuild}`;
			}
		};

		await r.step("with the profile flag off, a Twitch service is not eb_available and needs no rebuild", () =>
			expectEb(TWITCH, { available: false, enabled: false, willAttempt: false, needsRebuild: false }));

		let restarted = await r.step("OBS restarts with Enhanced Broadcasting on, the Twitch service and the config override off", () =>
			restartWithKeys({ EnableMultitrackVideo: "true", MultitrackVideoConfigOverrideEnabled: "false", MultitrackVideoConfigOverride: '{"text":""}' }));

		if (restarted.status === "pass") {
			await r.step("a handler built with the flag on and Twitch will attempt Enhanced Broadcasting", () =>
				expectEb(null, { available: true, enabled: true, willAttempt: true, needsRebuild: false }));
			await r.step("rtmp_custom without an enabled override is not eb_available, and needs a rebuild where OBS would not build it", () =>
				expectEb(CUSTOM, { available: false, enabled: true, willAttempt: true, needsRebuild: !handlerBuilt(SERVICES.custom) }));

			await r.step("the fallback question holds the main stream in preparing and refuses mode and settings changes", () => fallbackStart("rtmp"));

			restarted = await r.step("OBS restarts for a second fallback", () =>
				restartWithKeys({ EnableMultitrackVideo: "true", MultitrackVideoConfigOverrideEnabled: "false", MultitrackVideoConfigOverride: '{"text":""}' }, TWITCH_SERVICE));

			if (restarted.status === "pass") {
				await r.step("answering Yes to the fallback question reports a single track, and warns in enhanced_broadcasting mode", () => fallbackStart("enhanced_broadcasting"));
			}

			restarted = await r.step("OBS restarts with the flag on and a service that has no configuration url", () =>
				restartWithKeys({ EnableMultitrackVideo: "true", MultitrackVideoConfigOverrideEnabled: "false", MultitrackVideoConfigOverride: '{"text":""}' }, URLLESS_SERVICE));

			if (restarted.status === "pass") {
				await r.step("a handler built for a service without a configuration url keeps that decision, and switching to Twitch follows the OBS rules", async () => {
					const built = handlerBuilt(SERVICES.urlless);
					const before = await expectEb(null, { available: false, enabled: true, willAttempt: built, needsRebuild: false });
					if (before) return before;
					return expectEb(TWITCH, { available: built, enabled: true, willAttempt: built, needsRebuild: !built });
				});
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

		// Last session: a failed multitrack connect crashes libobs at exit, so nothing restarts after it and the next launch reseeds the profile
		restarted = await r.step("OBS restarts with the config override on and an rtmp_custom main service", () =>
			restartWithKeys({ EnableMultitrackVideo: "true", MultitrackVideoConfigOverrideEnabled: "true", MultitrackVideoConfigOverride: OVERRIDE_SETTING }, CUSTOM_SERVICE));

		if (restarted.status === "pass") {
			const built = handlerBuilt(SERVICES.custom);
			await r.step(`rtmp_custom with an enabled override is ${customServed ? "" : "not "}eb_available on this OBS version`, () =>
				expectEb(null, { available: built && customServed, enabled: true, willAttempt: built, needsRebuild: false }));
			await r.step("a Twitch service is eb_available when the handler was built, with the override on", () =>
				expectEb(TWITCH, { available: built, enabled: true, willAttempt: built, needsRebuild: !built }));

			if (!built || !customServed) {
				r.skip("a multitrack main start reports its route, carries the vertical canvas and locks what it read", "needs an rtmp_custom override that this OBS version serves");
				return [...summary.results, ...r.list];
			}

			await r.step("a multitrack main start reports its route, carries the vertical canvas and locks what it read", async () => {
				const hold = await holdOpen();
				const video = "__slt_main_video";
				let mode = null;
				let idle = false;

				try {
					// OBS asks to confirm a start with no video source, and that modal would hold the click
					const made = await ctx.cdp.call("obs_source_create", "color_source_v3", video, "", "");
					if (made.error) return `obs_source_create: ${made.error}`;

					const set = await useService(["rtmp_custom", "RTMP", `rtmp://127.0.0.1:${hold.port}/slt`, false, "", "", "slt-key"]);
					if (set.error) return `obs_set_stream_settings: ${set.error}`;

					mode = (await stateOf()).output_mode;
					const claim = await ctx.cdp.call("dualoutput_setOutputMode", "enhanced_broadcasting");
					if (claim.error) return `setOutputMode: ${claim.error}`;

					const click = await ctx.cdp.call("qt_click_stream_button");
					if (click.status !== "success") return `qt_click_stream_button: ${JSON.stringify(click)}; windows: ${windowTitles(ctx.workDir, ctx.obs.pid).join(" | ")}`;

					if (!(await until(async () => (await stateOf()).main_stream === "multitrack", { timeoutMs: 15000, everyMs: 100 }))) {
						return `main_stream stayed '${(await stateOf()).main_stream}' after the start`;
					}

					const live = await stateOf();
					if (live.vertical_in_main_stream !== true) return "the multitrack output is not encoding the vertical canvas";
					if (live.eb_canvas_claimed !== true) return "the canvas was not claimed during the start";
					if (!/canvases:\s+Main, Streamlabs Vertical/.test(obsLog())) return "the OBS log has no 'canvases: Main, Streamlabs Vertical' line";

					const refusals = {
						"setOutputMode": await ctx.cdp.call("dualoutput_setOutputMode", "rtmp"),
						"setEnabled": await ctx.cdp.call("dualoutput_setEnabled", false),
						"obs_set_stream_settings": await useService(CUSTOM),
						"startStream": await ctx.cdp.call("dualoutput_startStream"),
					};

					for (const [name, answer] of Object.entries(refusals)) {
						if (!answer?.error) return `${name} was accepted during the main start: ${JSON.stringify(answer)}`;
					}

					const after = await stateOf();
					if (after.output_mode !== "enhanced_broadcasting" || after.enabled !== true || after.eb_canvas_claimed !== true) {
						return `a refused call changed the state: ${JSON.stringify(after)}`;
					}
				} finally {
					// A connect that fails is what ends the attempt; OBS answers it with a modal
					hold.hangUp();
					idle = await until(async () => (await stateOf()).main_stream === "idle", { timeoutMs: 20000, everyMs: 200 });
					await dismiss("Failed to connect");
					hold.close();
					await ctx.cdp.call("obs_source_destroy", video);
					if (mode) await ctx.cdp.call("dualoutput_setOutputMode", mode);
				}

				if (!idle) return "main_stream never went back to idle after the connection failed";

				const done = await stateOf();
				if (done.vertical_in_main_stream !== false) return "vertical_in_main_stream outlived the attempt";
			});
		}

		return [...summary.results, ...r.list];
	},
};
