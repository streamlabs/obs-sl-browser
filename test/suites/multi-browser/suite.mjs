/*
 * The tabs_* api: extra native Streamlabs windows that the main page opens and drives.
 *
 *   suite.mjs --cdp--> main page (slabsGlobal) --tabs_*--> sl-browser proxy --> tab window
 *   suite.mjs --cdp--> tab page  (slabsTab)    --tab_*---> sl-browser proxy --> main page
 *   tab.html  --http /report--> the harness observer
 *
 * What is actually being protected:
 *
 *   privilege   a tab window gets slabsTab and nothing else. If it ever sees slabsGlobal it can
 *               drive OBS and the filesystem, so this is asserted from the tab's own report and
 *               again through a CDP client attached to the tab.
 *   routing     a string goes to the browser it was addressed to, byte for byte, exactly once.
 *   per window  resizing a tab resizes that tab, not the main window, and to the size asked for.
 *   lifecycle   destroying a window, or the user closing it, removes it everywhere, unless it asked
 *               to be hidden on close instead.
 *   readiness   tabs_createWindow replies once the tab exists, and a call that beats it says so.
 *   init script an initScript is in place before the page runs, on every document load.
 *   allow-list  a tab only loads, and only navigates to, approved origins; icons only come from
 *               under %APPDATA%\StreamlabsOBS.
 *   iframes     a main-window embed frame gets only the pluginVersion marker; tab frames get neither global.
 *   cookies     a tab shares cookies with no one but tabs created with the same key.
 *
 * Tab pages are served from the harness, which launchObs makes an approved origin through
 * SL_PLUGIN_TEST_TAB_ORIGIN. That is why this suite cannot run with --no-launch. The browser
 * process's own refusal of calls from a browser of the wrong role is not reachable from a page,
 * so it is not covered here; only that no legitimate call is refused.
 *
 * The harness places tab windows offscreen during the run.
 */

import { readFileSync, writeFileSync, mkdirSync, rmSync, existsSync, readdirSync } from "node:fs";
import { execFileSync } from "node:child_process";
import { join } from "node:path";

import { results, until } from "../../harness/suite.mjs";
import { attachTo, listPages, upgradeStatus } from "../../harness/cdp.mjs";
import { windowTitles, closeWindow, clientSize, windowState } from "../../harness/windows.mjs";

const TABS_NAMES = [
	"tabs_createWindow", "tabs_destroyWindow", "tabs_resizeWindow", "tabs_loadUrl", "tabs_executeJs",
	"tabs_hideWindow", "tabs_showWindow", "tabs_getIsWindowHidden", "tabs_getWindowCefId",
	"tabs_queryAll", "tabs_setIcon", "tabs_setTitle", "tabs_sendStringToTab", "tabs_registerMsgReceiver",
];

const TAB_KEYS = ["pluginVersion", "tab_registerMsgReceiver", "tab_sendStringToMain"];

// What the main receiver is given when the user closes a tab window, see kTabClosedMessage.
const TAB_CLOSED = '{"event":"tabClosed"}';

// What tabs_createWindow answers when the tab was destroyed before its browser was made.
const CLOSED_BEFORE_CREATED = "the window was closed before it was created";

// Quotes, a backslash, a newline and non-ASCII: anything that re-encodes the string fails.
const TRICKY = "quote \" apostrophe ' backslash \\ newline \n tab \t unicode ✓";

// How long a misrouted or duplicated message is given to show up. Pages report and receive over
// separate paths, so the skew being covered is scheduling.
const SETTLE_MS = 2000;

// A 1x1 png, for tabs_setIcon.
const PNG = Buffer.from("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==", "base64");

const settle = (ms) => new Promise((r) => setTimeout(r, ms));

const isError = (res) => res && typeof res.error === "string" && res.error.length > 0;

export default {
	name: "multi-browser",
	description: "tabs_* windows: privilege boundary, messaging, per-window resize, lifecycle",
	timeoutMs: 420000,
	// Called through slabsTab on purpose, to prove a tab cannot reach it.
	expectMissing: ["tabs_destroyWindow"],

	async run({ cdp, obs, observer, port, workDir }) {
		const r = results();

		const created = new Set();
		const tabCdp = new Map();
		const tabUrl = (uid, extra = "") => `${observer.origin}/tab.html?uid=${uid}${extra}`;
		const tabEvents = (uid, event) => observer.events.filter((e) => e.who === `tab${uid}` && e.event === event);
		const loads = (uid) => tabEvents(uid, "LOADED");
		const lastState = (uid) => tabEvents(uid, "RESIZED").concat(tabEvents(uid, "LOADED"))
			.sort((a, b) => a.t.localeCompare(b.t)).at(-1)?.data;

		const queryAll = () => cdp.call("tabs_queryAll");
		const mainSize = () => cdp.evaluate("({w: window.innerWidth, h: window.innerHeight})");

		// A create is only done when the tab's page has loaded and reported in.
		async function createTab(uid, title, extra = "", moreArgs = []) {
			const res = await cdp.call("tabs_createWindow", uid, tabUrl(uid, extra), title, ...moreArgs);
			if (res.__missing || res.__timeout || isError(res)) return res;
			created.add(uid);
			const loaded = await observer.waitFor((evs) => evs.some((e) => e.who === `tab${uid}` && e.event === "LOADED" && e.data?.href === tabUrl(uid, extra)), { timeoutMs: 60000 });
			return loaded ? res : { error: `tab${uid} never reported LOADED` };
		}

		async function attach(uid) {
			const c = await attachTo(port, `tab.html?uid=${uid}`);
			tabCdp.set(uid, c);
			return c;
		}

		const pageUrls = async () => (await listPages(port)).map((p) => p.url);

		// The saved window state decides whether the main window starts hidden, and a hidden
		// window does not apply a resize. Show it for the run, without saving that state, and
		// put it back afterwards.
		const mainWasHidden = (await cdp.call("tabs_getIsWindowHidden", 0)).result === true;
		if (mainWasHidden) await cdp.call("tabs_showWindow", 0);

		// Icons are only taken from under %APPDATA%\StreamlabsOBS\, which is where the app store downloads them.
		const appData = process.env.APPDATA;
		const iconRoot = join(appData, "StreamlabsOBS");
		const savedWindowStatePath = join(iconRoot, "window_state.txt");
		const originalWindowState = existsSync(savedWindowStatePath) ? readFileSync(savedWindowStatePath) : null;
		const iconDirPath = join(iconRoot, `slt-icons-${Date.now()}`);
		const outsidePath = join(appData, `slt-icon-outside-${Date.now()}.png`);
		mkdirSync(iconDirPath, { recursive: true });
		const iconFile = (name) => {
			const f = join(iconDirPath, name);
			writeFileSync(f, PNG);
			return f;
		};
		const iconDir = { png: iconFile("icon.png") };

		// The cookie profiles this suite makes are named slt-*; earlier runs' are removed before this OBS has opened any.
		const appsRoot = join(appData, "StreamlabsOBS_CEF_Cache");
		const removeTestProfiles = () => {
			for (const d of existsSync(appsRoot) ? readdirSync(appsRoot) : []) {
				if (d.startsWith("app-slt-") || d.startsWith("app-_2e_2e_")) rmSync(join(appsRoot, d), { recursive: true, force: true });
			}
		};
		try { removeTestProfiles(); } catch { /* left by a run that is still open */ }

		try {
			/* ------------------------------------------------------------ surface --- */

			await r.step("main has every tabs_* function and no slabsTab", async () => {
				const names = await cdp.evaluate("__slt.names()");
				const missing = TABS_NAMES.filter((n) => !names.includes(n));
				if (missing.length) return `missing on slabsGlobal: ${missing.join(", ")}`;
				if ((await cdp.evaluate("typeof window.slabsTab")) !== "undefined") return "slabsTab is defined on the main window";
			});

			await r.step("main starts with a correctly sized viewport", async () => {
				const near = (value, expected) => Math.abs(value - expected) <= 24;
				const initial = await cdp.evaluate("window.__initialViewport");
				const native = clientSize(workDir, "Streamlabs", obs?.pid);
				const dpr = await cdp.evaluate("window.devicePixelRatio");
				const expected = { w: native.width / dpr, h: native.height / dpr };
				if (!initial || !near(initial.w, expected.w) || !near(initial.h, expected.h))
					return `main first document started at ${initial?.w}x${initial?.h}, native client is ${native.width}x${native.height} at DPR ${dpr}`;
				const ok = await until(async () => {
					const size = await mainSize();
					return near(size.w, expected.w) && near(size.h, expected.h);
				}, { timeoutMs: 10000, everyMs: 250 });
				if (!ok) {
					const size = await mainSize();
					return `main settled at ${size.w}x${size.h}, native client is ${native.width}x${native.height} at DPR ${dpr}`;
				}
			});

			/* ------------------------------------------------------------- create --- */

			await r.step("tabs_createWindow(101) opens a window that loads its page", async () => {
				const res = await createTab(101, "T101");
				if (res.__missing) return "tabs_createWindow is not exposed";
				if (res.__timeout) return "the callback never fired";
				if (isError(res)) return res.error;
				const urls = await until(async () => {
					const u = await pageUrls();
					return u.some((x) => x.includes("tab.html?uid=101")) ? u : null;
				}, { timeoutMs: 15000 });
				if (!urls) return `no CDP target for the tab, saw ${(await pageUrls()).join(", ")}`;
				const size = loads(101).at(-1)?.data;
				const initial = size?.initialViewport;
				const native = clientSize(workDir, "T101", obs?.pid);
				const near = (value, expected) => Math.abs(value - expected) <= 24;
				if (!initial || !near(initial.w, native.width / initial.dpr) || !near(initial.h, native.height / initial.dpr))
					return `tab first document started at ${initial?.w}x${initial?.h}, native client is ${native.width}x${native.height} at DPR ${initial?.dpr}`;
			});

			await r.step("Chrome DevTools frontends can attach to the tab target", async () => {
				const target = (await listPages(port)).find((p) => p.url.includes("tab.html?uid=101"));
				if (!target) return "tab target is missing";
				if (!target.devtoolsFrontendUrl) return "tab target has no DevTools frontend URL";
				const frontendOrigin = new URL(target.devtoolsFrontendUrl, `http://127.0.0.1:${port}`).origin;
				for (const origin of [`http://127.0.0.1:${port}`, frontendOrigin]) {
					const status = await upgradeStatus(target.webSocketDebuggerUrl, origin);
					if (status !== 101) return `${origin} got HTTP ${status}, expected 101`;
				}
			});

			let t101 = null;
			await r.step("a CDP client attaches to the tab", async () => {
				t101 = await attach(101);
			});

			/* ---------------------------------------------------------- privilege --- */

			await r.step("the tab has slabsTab with exactly the tab api, and no slabsGlobal (its own report)", async () => {
				const s = lastState(101);
				if (!s) return "the tab reported nothing";
				if (s.hasSlabsGlobal) return "the tab reported slabsGlobal";
				if (JSON.stringify(s.slabsTabKeys) !== JSON.stringify(TAB_KEYS)) return `slabsTab keys were ${JSON.stringify(s.slabsTabKeys)}`;
			});

			await r.step("the tab has slabsTab with exactly the tab api, and no slabsGlobal (through CDP)", async () => {
				if (!t101) return "no CDP client on the tab";
				if ((await t101.evaluate("typeof window.slabsGlobal")) !== "undefined") return "slabsGlobal is defined in the tab";
				const keys = await t101.evaluate("Object.keys(window.slabsTab).sort()");
				if (JSON.stringify(keys) !== JSON.stringify(TAB_KEYS)) return `slabsTab keys were ${JSON.stringify(keys)}`;
			});

			await r.step("a tab cannot reach a main function through slabsTab", async () => {
				if (!t101) return "no CDP client on the tab";
				const res = await t101.callOn("slabsTab", "tabs_destroyWindow", 101);
				if (!res.__missing) return `expected the function to be absent, got ${JSON.stringify(res)}`;
			});

			/* -------------------------------------------------------- create rejects --- */

			await r.step("a duplicate uid is an error", async () => {
				const res = await cdp.call("tabs_createWindow", 101, tabUrl(101, "&dup=1"), "dup");
				if (!isError(res)) return `expected an error, got ${JSON.stringify(res)}`;
			});

			await r.step("uid 0, the main window, is an error", async () => {
				const res = await cdp.call("tabs_createWindow", 0, tabUrl(0), "zero");
				if (!isError(res)) return `expected an error, got ${JSON.stringify(res)}`;
			});

			await r.step("missing arguments are an error", async () => {
				const none = await cdp.call("tabs_createWindow");
				if (!isError(none)) return `no arguments: expected an error, got ${JSON.stringify(none)}`;
				const one = await cdp.call("tabs_createWindow", 109);
				if (!isError(one)) return `uid only: expected an error, got ${JSON.stringify(one)}`;
			});

			/* ----------------------------------------------------------- query --- */

			await r.step("tabs_queryAll lists the tab, and not the main window", async () => {
				const res = await queryAll();
				if (!Array.isArray(res)) return `expected an array, got ${JSON.stringify(res)}`;
				const mine = res.find((t) => t.uid === 101);
				if (!mine) return `uid 101 is not listed: ${JSON.stringify(res)}`;
				if (mine.url !== tabUrl(101)) return `url was ${mine.url}`;
				if (res.some((t) => t.uid === 0)) return "the main window (uid 0) is listed";
			});

			await r.step("tabs_getWindowCefId answers for a tab, and errors for main and unknown uids", async () => {
				const res = await cdp.call("tabs_getWindowCefId", 101);
				if (!Number.isInteger(res.result) || res.result <= 1) return `expected an id above 1, got ${JSON.stringify(res)}`;
				if (!isError(await cdp.call("tabs_getWindowCefId", 0))) return "uid 0 did not error";
				if (!isError(await cdp.call("tabs_getWindowCefId", 999))) return "uid 999 did not error";
			});

			/* ------------------------------------------------------ load and execute --- */

			await r.step("tabs_loadUrl navigates the tab", async () => {
				const res = await cdp.call("tabs_loadUrl", 101, tabUrl(101, "&nav=2"));
				if (isError(res) || res.__timeout) return JSON.stringify(res);
				const ok = await observer.waitFor((evs) => evs.some((e) => e.who === "tab101" && e.event === "LOADED" && e.data?.nav === "2"), { timeoutMs: 30000 });
				if (!ok) return "the tab never reported LOADED with nav=2";
				if (!isError(await cdp.call("tabs_loadUrl", 998, tabUrl(998)))) return "an unknown uid did not error";
			});

			await r.step("tabs_executeJs runs code in the tab, and refuses uid 0", async () => {
				const code = "fetch('/report', {method: 'POST', headers: {'content-type': 'application/json'}, body: JSON.stringify({who: 'tab101', event: 'EXEC', data: {n: 1 + 1}})})";
				const res = await cdp.call("tabs_executeJs", 101, code);
				if (isError(res) || res.__timeout) return JSON.stringify(res);
				const ok = await observer.waitFor((evs) => evs.some((e) => e.who === "tab101" && e.event === "EXEC" && e.data?.n === 2), { timeoutMs: 15000 });
				if (!ok) return "the injected code never reported";
				if (!isError(await cdp.call("tabs_executeJs", 0, "1"))) return "uid 0 did not error";
			});

			/* ------------------------------------------------------------ hide / show --- */

			await r.step("tabs_hideWindow and tabs_showWindow are reflected in tabs_getIsWindowHidden", async () => {
				if (isError(await cdp.call("tabs_hideWindow", 101))) return "hide errored";
				const hidden = await cdp.call("tabs_getIsWindowHidden", 101);
				if (hidden.result !== true) return `after hide: ${JSON.stringify(hidden)}`;
				if (isError(await cdp.call("tabs_showWindow", 101))) return "show errored";
				const shown = await cdp.call("tabs_getIsWindowHidden", 101);
				if (shown.result !== false) return `after show: ${JSON.stringify(shown)}`;
				if (!isError(await cdp.call("tabs_hideWindow", 999))) return "an unknown uid did not error";
			});

			await r.step("tabs_getIsWindowHidden follows the latest of back-to-back hide and show calls", async () => {
				// Read right after the second call returns, while the first one may still be queued on the ui thread
				for (let i = 0; i < 20; i++) {
					const hideLast = i % 2 === 0;
					await cdp.call(hideLast ? "tabs_showWindow" : "tabs_hideWindow", 101);
					await cdp.call(hideLast ? "tabs_hideWindow" : "tabs_showWindow", 101);
					const state = await cdp.call("tabs_getIsWindowHidden", 101);
					if (state.result !== hideLast) return `round ${i}: last call was ${hideLast ? "hide" : "show"}, got ${JSON.stringify(state)}`;
				}
			});

			/* ---------------------------------------------------------------- readiness --- */

			await r.step("tabs_createWindow replies once the tab exists: an immediate hide, show, resize and cef id all work", async () => {
				const res = await cdp.call("tabs_createWindow", 110, tabUrl(110), "T110");
				created.add(110);
				if (isError(res) || res.__timeout) return `create: ${JSON.stringify(res)}`;

				// Straight after the reply, with no waiting for the page to load.
				const hide = await cdp.call("tabs_hideWindow", 110);
				if (isError(hide)) return `hide: ${hide.error}`;
				const hidden = await cdp.call("tabs_getIsWindowHidden", 110);
				if (hidden.result !== true) return `after hide: ${JSON.stringify(hidden)}`;
				const show = await cdp.call("tabs_showWindow", 110);
				if (isError(show)) return `show: ${show.error}`;
				if ((await cdp.call("tabs_getIsWindowHidden", 110)).result !== false) return "after show the tab is still hidden";
				const resize = await cdp.call("tabs_resizeWindow", 110, 640, 480);
				if (isError(resize)) return `resize: ${resize.error}`;
				const id = await cdp.call("tabs_getWindowCefId", 110);
				if (!Number.isInteger(id.result) || id.result <= 1) return `cef id: ${JSON.stringify(id)}`;
				const exec = await cdp.call("tabs_executeJs", 110, "1");
				if (isError(exec)) return `executeJs: ${exec.error}`;
				const nav = await cdp.call("tabs_loadUrl", 110, tabUrl(110, "&nav=3"));
				if (isError(nav)) return `loadUrl: ${nav.error}`;
				const loaded = await observer.waitFor((evs) => evs.some((e) => e.who === "tab110" && e.event === "LOADED" && e.data?.nav === "3"), { timeoutMs: 30000 });
				if (!loaded) return "the tab never loaded after the immediate calls";
			});

			await r.step("a tab call issued before the tab is ready answers not ready, or has its effect", async () => {
				// All issued in one turn of the page's script, so they reach the proxy back to back,
				// before the Qt thread has built the window.
				const calls = [
					["tabs_createWindow", 111, tabUrl(111), "T111"],
					["tabs_hideWindow", 111],
					["tabs_getIsWindowHidden", 111],
					["tabs_resizeWindow", 111, 700, 500],
					["tabs_executeJs", 111, "1"],
					["tabs_loadUrl", 111, tabUrl(111, "&nav=4")],
					["tabs_getWindowCefId", 111],
					["tabs_showWindow", 111],
				];
				const replies = await cdp.evaluate(`Promise.all(${JSON.stringify(calls)}.map((c) => __slt.call(...c)))`, { awaitPromise: true });
				created.add(111);
				const [create, hide, hidden, resize, exec, nav, cefId, show] = replies;
				if (isError(create) || create.__timeout) return `create: ${JSON.stringify(create)}`;

				r.info("calls answered not ready before the tab existed", [["hide", hide], ["isHidden", hidden], ["resize", resize], ["executeJs", exec], ["loadUrl", nav], ["cefId", cefId], ["show", show]].filter(([, x]) => x.error === "not ready").map(([n]) => n).join(", ") || "none");

				// A call may only succeed if it really did something; "not ready" is the one honest failure.
				for (const [name, reply] of [["hide", hide], ["isHidden", hidden], ["resize", resize], ["executeJs", exec], ["loadUrl", nav], ["cefId", cefId], ["show", show]]) {
					if (isError(reply) && reply.error !== "not ready") return `${name}: ${JSON.stringify(reply)}`;
				}

				// The same calls once the tab is ready.
				if (isError(await cdp.call("tabs_hideWindow", 111))) return "hide errored once the tab was ready";
				if ((await cdp.call("tabs_getIsWindowHidden", 111)).result !== true) return "the tab was not hidden by a hide once ready";
				if (isError(await cdp.call("tabs_showWindow", 111))) return "show errored once the tab was ready";

				for (const uid of [110, 111]) {
					await cdp.call("tabs_destroyWindow", uid);
					created.delete(uid);
				}
			});

			await r.step("a hide or show that claimed success before the tab was ready took effect", async () => {
				const calls = [
					["tabs_createWindow", 113, tabUrl(113), "T113"],
					["tabs_hideWindow", 113],
				];
				const [create, hide] = await cdp.evaluate(`Promise.all(${JSON.stringify(calls)}.map((c) => __slt.call(...c)))`, { awaitPromise: true });
				created.add(113);
				if (isError(create) || create.__timeout) return `create: ${JSON.stringify(create)}`;
				if (isError(hide)) {
					if (hide.error !== "not ready") return `hide: ${JSON.stringify(hide)}`;
				} else if ((await cdp.call("tabs_getIsWindowHidden", 113)).result !== true) {
					return "the early hide answered success but the tab is not hidden";
				}
				await cdp.call("tabs_destroyWindow", 113);
				created.delete(113);
			});

			await r.step("a burst of tabs_resizeWindow calls ends at the last size, and main is untouched", async () => {
				const before = await mainSize();
				const res = await createTab(112, "T112");
				if (isError(res)) return res.error;
				const sizes = [[600, 400], [800, 600], [640, 480], [900, 500], [700, 450]];
				for (let i = 0; i < 40; i++) {
					const [w, h] = sizes[i % sizes.length];
					if (isError(await cdp.call("tabs_resizeWindow", 112, w, h))) return `resize ${i} errored`;
				}
				const near = (v, want) => Math.abs(v - want) <= 24;
				const ok = await observer.waitFor(() => {
					const s = lastState(112);
					return s && near(s.innerWidth, 700) && near(s.innerHeight, 450);
				}, { timeoutMs: 15000 });
				if (!ok) return `the tab ended at ${lastState(112)?.innerWidth}x${lastState(112)?.innerHeight}, not 700x450`;
				const after = await mainSize();
				if (after.w !== before.w || after.h !== before.h) return `main changed from ${before.w}x${before.h} to ${after.w}x${after.h}`;
				await cdp.call("tabs_destroyWindow", 112);
				created.delete(112);
			});

			/* ----------------------------------------------------------- init script --- */

			const INIT = "window.__slInit = (window.__slInit || 0) + 1; window.__slInitTab = typeof window.slabsTab;";

			await r.step("an initScript runs in the tab before the page's own scripts, once slabsTab exists", async () => {
				const res = await createTab(120, "T120", "", ["", INIT]);
				if (isError(res)) return res.error;
				const s = loads(120).at(-1).data;
				if (s.initAtStart !== 1) return `the page saw init count ${s.initAtStart} when its own script started, expected 1`;
				if (s.initSawSlabsTab !== "object") return `slabsTab was ${s.initSawSlabsTab} when the script ran`;
				if (s.hasSlabsGlobal) return "the tab reported slabsGlobal";
			});

			await r.step("hiding and showing a tab does not rerun its initScript", async () => {
				const t = await attach(120);
				const before = await t.evaluate("({ count: window.__slInit, timeOrigin: performance.timeOrigin })");
				const loadCount = loads(120).length;
				if (isError(await cdp.call("tabs_hideWindow", 120))) return "hide errored";
				if (isError(await cdp.call("tabs_showWindow", 120))) return "show errored";
				await settle(500);
				const after = await t.evaluate("({ count: window.__slInit, timeOrigin: performance.timeOrigin })");
				if (before.count !== 1 || after.count !== 1) return `initScript count changed from ${before.count} to ${after.count}`;
				if (after.timeOrigin !== before.timeOrigin || loads(120).length !== loadCount) return "hide/show reloaded the tab document";
			});

			// DevTools and other CDP clients add isolated worlds to a loaded page. Each one reports the frame to
			// OnContextCreated, and a rerun there used to take over the tab's message receiver.
			await r.step("an isolated world gets neither the api nor the initScript, on a tab or on main", async () => {
				const isolatedWorld = async (client) => {
					await client.command("Page.enable");
					const { frameTree } = await client.command("Page.getFrameTree");
					const { executionContextId } = await client.command("Page.createIsolatedWorld", { frameId: frameTree.frame.id, worldName: "slt-isolated" });
					return executionContextId;
				};

				const t = tabCdp.get(120) || (await attach(120));
				const inTab = await t.evaluate("({ tab: typeof window.slabsTab, init: typeof window.__slInit })", { contextId: await isolatedWorld(t) });
				if (inTab.tab !== "undefined") return `an isolated world on the tab got slabsTab (${inTab.tab})`;
				if (inTab.init !== "undefined") return "the initScript ran in an isolated world";

				const page = await t.evaluate("({ tab: typeof window.slabsTab, count: window.__slInit })");
				if (page.tab !== "object" || page.count !== 1) return `the tab page's own world changed: ${JSON.stringify(page)}`;

				const onMain = await cdp.evaluate("typeof window.slabsGlobal", { contextId: await isolatedWorld(cdp) });
				if (onMain !== "undefined") return `an isolated world on main got slabsGlobal (${onMain})`;
			});

			await r.step("an HTTP redirect runs initScript once in the final document", async () => {
				const uid = 124;
				const script = "(() => { const k = '__slRedirectInit'; const n = Number(sessionStorage.getItem(k) || 0) + 1; sessionStorage.setItem(k, String(n)); window.__slInit = n; })()";
				const res = await cdp.call("tabs_createWindow", uid, `${observer.origin}/redirect-tab?uid=${uid}`, "T124", "", script);
				if (res.__missing || isError(res) || res.__timeout) return `create redirect tab: ${JSON.stringify(res)}`;
				created.add(uid);
				const loaded = await observer.waitFor((evs) => evs.some((e) => e.who === `tab${uid}` && e.event === "LOADED"), { timeoutMs: 30000 });
				if (!loaded) return "redirected tab never loaded";
				const state = loads(uid).at(-1)?.data;
				if (state?.href !== tabUrl(uid) || state.initAtStart !== 1)
					return `redirect ended at ${state?.href} with init count ${state?.initAtStart}, expected one run on ${tabUrl(uid)}`;
				await cdp.call("tabs_destroyWindow", uid);
				created.delete(uid);
			});

			await r.step("the initScript runs again after a reload, after tabs_loadUrl, and after the page navigates itself", async () => {
				const loadsBefore = () => loads(120).length;
				const next = (n) => observer.waitFor(() => loads(120).length >= n, { timeoutMs: 30000 });

				let n = loadsBefore();
				if (isError(await cdp.call("tabs_executeJs", 120, "location.reload()"))) return "reload errored";
				if (!(await next(n + 1))) return "no load after location.reload()";
				let s = loads(120).at(-1).data;
				if (s.initAtStart !== 1) return `after reload the page saw init count ${s.initAtStart}, expected 1`;

				n = loadsBefore();
				if (isError(await cdp.call("tabs_loadUrl", 120, tabUrl(120, "&nav=5")))) return "loadUrl errored";
				if (!(await next(n + 1))) return "no load after tabs_loadUrl";
				s = loads(120).at(-1).data;
				if (s.nav !== "5" || s.initAtStart !== 1) return `after loadUrl: nav ${s.nav}, init count ${s.initAtStart}`;

				n = loadsBefore();
				if (isError(await cdp.call("tabs_executeJs", 120, `location.href = ${JSON.stringify(tabUrl(120, "&nav=6"))}`))) return "navigate errored";
				if (!(await next(n + 1))) return "no load after the page navigated itself";
				s = loads(120).at(-1).data;
				if (s.nav !== "6" || s.initAtStart !== 1) return `after self navigation: nav ${s.nav}, init count ${s.initAtStart}`;

				await cdp.call("tabs_destroyWindow", 120);
				created.delete(120);
			});

			await r.step("a throwing initScript does not stop the page, and a large one runs", async () => {
				const bad = await createTab(121, "T121", "", ["", "throw new Error('init failed')"]);
				if (isError(bad)) return `throwing script: ${bad.error}`;
				const keys = loads(121).at(-1).data.slabsTabKeys;
				if (JSON.stringify(keys) !== JSON.stringify(TAB_KEYS)) return `slabsTab keys were ${JSON.stringify(keys)}`;
				await cdp.call("tabs_destroyWindow", 121);
				created.delete(121);

				const big = `/*${"x".repeat(200000)}*/ ${INIT}`;
				const res = await createTab(122, "T122", "", ["", big]);
				if (isError(res)) return `large script: ${res.error}`;
				if (loads(122).at(-1).data.initAtStart !== 1) return "the 200 KB script did not run";
				await cdp.call("tabs_destroyWindow", 122);
				created.delete(122);
			});

			await r.step("without an initScript nothing is run, and a tab does not inherit another's", async () => {
				const res = await createTab(123, "T123");
				if (isError(res)) return res.error;
				const s = loads(123).at(-1).data;
				if (s.initAtStart !== null || s.init !== null) return `unexpected init state ${JSON.stringify(s)}`;
				await cdp.call("tabs_destroyWindow", 123);
				created.delete(123);
			});

			await r.step("a flood of resize, hide and show calls made at once leaves the tab and the proxy working", async () => {
				const res = await createTab(114, "T114");
				if (isError(res)) return res.error;
				const calls = [];
				for (let i = 0; i < 300; i++) {
					calls.push(["tabs_resizeWindow", 114, 400 + ((i * 37) % 500), 300 + ((i * 53) % 400)]);
					if (i % 5 === 0) calls.push(["tabs_hideWindow", 114]);
					if (i % 7 === 0) calls.push(["tabs_showWindow", 114]);
					if (i % 3 === 0) calls.push(["tabs_getIsWindowHidden", 114]);
				}
				const replies = await cdp.evaluate(`Promise.all(${JSON.stringify(calls)}.map((c) => __slt.call(...c)))`, { awaitPromise: true });
				const bad = replies.findIndex((x) => isError(x) || x.__timeout);
				if (bad !== -1) return `call ${bad} (${calls[bad][0]}) answered ${JSON.stringify(replies[bad])}`;

				if (isError(await cdp.call("tabs_showWindow", 114))) return "show errored afterwards";
				if (isError(await cdp.call("tabs_resizeWindow", 114, 700, 450))) return "resize errored afterwards";
				const near = (v, want) => Math.abs(v - want) <= 24;
				const ok = await observer.waitFor(() => {
					const s = lastState(114);
					return s && near(s.innerWidth, 700) && near(s.innerHeight, 450);
				}, { timeoutMs: 15000 });
				if (!ok) return `the tab ended at ${lastState(114)?.innerWidth}x${lastState(114)?.innerHeight}, not 700x450`;
				const v = await cdp.call("sl_getVersionInfo");
				if (v.__timeout || v.__missing) return "the proxy stopped answering";
				await cdp.call("tabs_destroyWindow", 114);
				created.delete(114);
			});

			/* ------------------------------------------------------------------ resize --- */

			await r.step("tabs_resizeWindow resizes that tab to width x height, and leaves main alone", async () => {
				const before = await mainSize();
				const res = await cdp.call("tabs_resizeWindow", 101, 900, 500);
				if (isError(res) || res.__timeout) return JSON.stringify(res);

				// The widget is 900x500 logical pixels; the page sees CSS pixels, so allow for
				// scaling and rounding but not for the width being used as the height.
				const near = (v, want) => Math.abs(v - want) <= 24;
				const ok = await observer.waitFor(() => {
					const s = lastState(101);
					return s && near(s.innerWidth, 900) && near(s.innerHeight, 500);
				}, { timeoutMs: 15000 });
				const s = lastState(101);
				if (!ok) return `the tab did not reach 900x500, last report ${s?.innerWidth}x${s?.innerHeight} at dpr ${s?.dpr}`;

				await settle(500);
				const after = await mainSize();
				if (after.w !== before.w || after.h !== before.h) return `main changed from ${before.w}x${before.h} to ${after.w}x${after.h}`;
			});

			await r.step("tabs_resizeWindow rejects sizes outside 200..8096, and an unknown uid", async () => {
				if (!isError(await cdp.call("tabs_resizeWindow", 101, 100, 100))) return "100x100 did not error";
				if (!isError(await cdp.call("tabs_resizeWindow", 101, 9000, 500))) return "9000x500 did not error";
				if (!isError(await cdp.call("tabs_resizeWindow", 999, 900, 500))) return "an unknown uid did not error";
			});

			/* ------------------------------------------------------------- title / icon --- */

			await r.step("tabs_setTitle changes the window title", async () => {
				const title = "Renamed ✓";
				const res = await cdp.call("tabs_setTitle", 101, title);
				if (isError(res) || res.__timeout) return JSON.stringify(res);
				const seen = await until(async () => windowTitles(workDir, obs?.pid).includes(title), { timeoutMs: 10000, everyMs: 500 });
				if (!seen) return `no window titled "${title}"`;
				if (!isError(await cdp.call("tabs_setTitle", 999, "x"))) return "an unknown uid did not error";
			});

			await r.step("tabs_setIcon is accepted for a tab, and errors for an unknown uid", async () => {
				const res = await cdp.call("tabs_setIcon", 101, iconDir.png);
				if (isError(res) || res.__timeout) return JSON.stringify(res);
				if (!isError(await cdp.call("tabs_setIcon", 999, iconDir.png))) return "an unknown uid did not error";
			});

			/* ------------------------------------------------------------- iframe gating --- */

			const otherOrigin = observer.origin.replace("127.0.0.1", "localhost");
			const FRAME_ORIGINS = [["same-origin", observer.origin], ["cross-origin", otherOrigin]];
			const frameReport = (who, event) => observer.events.find((e) => e.who === who && e.event === event)?.data;
			const addFrame = (page, who, origin) => page.evaluate(`(() => { const f = document.createElement("iframe"); f.id = ${JSON.stringify(who)}; f.style.cssText = "width:100vw;height:100vh;border:0"; f.src = ${JSON.stringify(`${origin}/frame.html?who=${who}`)}; document.body.appendChild(f); return true; })()`);

			await r.step("an iframe in the main page has only the embed marker when allowed", async () => {
				for (const [label, origin] of FRAME_ORIGINS) {
					const who = `main-${label}-frame`;
					await addFrame(cdp, who, origin);
					if (!(await observer.waitFor((evs) => evs.some((e) => e.who === who && e.event === "FRAME"), { timeoutMs: 30000 }))) return `${label}: the iframe never reported`;
					const f = frameReport(who, "FRAME");
					if (f.isTop) return `${label}: the report came from the top frame`;
					const expectedKeys = label === "cross-origin" ? ["pluginVersion"] : null;
					if (JSON.stringify(f.slabsGlobalKeys) !== JSON.stringify(expectedKeys)) return `${label}: slabsGlobal keys were ${JSON.stringify(f.slabsGlobalKeys)}`;
					if (f.slabsTabKeys) return `${label}: the iframe has slabsTab`;
					if (label === "cross-origin") {
						const main = await mainSize();
						const near = (value, expected) => Math.abs(value - expected) <= 24;
						if (!near(f.initialViewport?.w, main.w) || !near(f.initialViewport?.h, main.h))
							return `embed first document started at ${f.initialViewport?.w}x${f.initialViewport?.h}, main is ${main.w}x${main.h}`;
					}
					await cdp.evaluate(`document.getElementById(${JSON.stringify(who)}).remove()`);
				}
				// The top frame is unaffected.
				const names = await cdp.evaluate("__slt.names()");
				const missing = TABS_NAMES.filter((n) => !names.includes(n));
				if (missing.length) return `the main frame lost: ${missing.join(", ")}`;
			});

			await r.step("an iframe in a tab has neither slabsTab nor slabsGlobal, and a cross-origin one still loads", async () => {
				const res = await createTab(160, "T160");
				if (isError(res)) return res.error;
				const t = await attach(160);

				for (const [label, origin] of FRAME_ORIGINS) {
					const who = `tab-${label}-frame`;
					await addFrame(t, who, origin);
					if (!(await observer.waitFor((evs) => evs.some((e) => e.who === who && e.event === "FRAME"), { timeoutMs: 30000 }))) return `${label}: the iframe never loaded`;
					const f = frameReport(who, "FRAME");
					if (f.isTop) return `${label}: the report came from the top frame`;
					if (f.slabsGlobalKeys) return `${label}: the iframe has slabsGlobal`;
					if (f.slabsTabKeys) return `${label}: the iframe has slabsTab: ${JSON.stringify(f.slabsTabKeys)}`;
				}

				// The tab's own top frame keeps its api.
				const keys = await t.evaluate("Object.keys(window.slabsTab).sort()");
				if (JSON.stringify(keys) !== JSON.stringify(TAB_KEYS)) return `the top frame's slabsTab keys were ${JSON.stringify(keys)}`;
				t.close();
				tabCdp.delete(160);
				await cdp.call("tabs_destroyWindow", 160);
				created.delete(160);
			});

			/* ----------------------------------------------------------- icon path rules --- */

			await r.step("an icon outside %APPDATA%\\StreamlabsOBS, with the wrong extension, or on a UNC or device path is an error", async () => {
				writeFileSync(outsidePath, PNG);
				const inside = (name) => iconFile(name);
				const junction = join(iconDirPath, "link");
				mkdirSync(workDir, { recursive: true });
				writeFileSync(join(workDir, "outside.png"), PNG);
				execFileSync("cmd.exe", ["/c", "mklink", "/J", junction, workDir], { stdio: "ignore", timeout: 15000 });

				const bad = {
					"a png in the work dir": join(workDir, "icon.png"),
					"a png beside StreamlabsOBS": outsidePath,
					"dot-dot out of StreamlabsOBS": join(iconRoot, "..", outsidePath.split("\\").pop()),
					"through a junction": join(junction, "outside.png"),
					"a UNC path": "\\\\127.0.0.1\\share\\a.png",
					"a UNC path with forward slashes": "//127.0.0.1/share/a.png",
					"a UNC path starting backslash-slash": "\\/127.0.0.1/share/a.png",
					"a UNC path starting slash-backslash": "/\\127.0.0.1\\share\\a.png",
					"a device path with mixed separators": `\\/?/${iconDir.png}`,
					"a device path to a real icon": `\\\\?\\${iconDir.png}`,
					"a dot device path to a real icon": `\\\\.\\${iconDir.png}`,
					"a relative path": "icon.png",
					"a missing file": join(iconDirPath, "missing.png"),
					"an alternate data stream": `${iconDir.png}:stream`,
					"an exe": inside("icon.exe"),
					"a png.exe": inside("icon.png.exe"),
					"an svg": inside("icon.svg"),
					"a bmp": inside("icon.bmp"),
					"a directory": iconDirPath,
					"an empty path": "",
				};
				for (const [what, path] of Object.entries(bad)) {
					const res = await cdp.call("tabs_setIcon", 101, path);
					if (!isError(res)) return `tabs_setIcon accepted ${what}: ${JSON.stringify(res)}`;
				}
				for (const [what, path] of Object.entries(bad)) {
					if (what === "an empty path") continue;
					const res = await cdp.call("tabs_createWindow", 150, tabUrl(150), "icon", path);
					if (!isError(res)) {
						await cdp.call("tabs_destroyWindow", 150);
						return `tabs_createWindow accepted ${what}: ${JSON.stringify(res)}`;
					}
				}
				if ((await queryAll()).some((t) => t.uid === 150)) return "a refused create left uid 150 listed";
			});

			await r.step("icons .png, .ico, .jpg, .jpeg are accepted from inside the folder, in any letter case", async () => {
				for (const name of ["ok.png", "ok.ico", "ok.jpg", "ok.jpeg", "OK.PNG"]) {
					const f = iconFile(name);
					const res = await cdp.call("tabs_setIcon", 101, f);
					if (isError(res) || res.__timeout) return `${name}: ${JSON.stringify(res)}`;
				}
				const upper = iconDir.png.toUpperCase();
				const res = await cdp.call("tabs_setIcon", 101, upper);
				if (isError(res)) return `an upper-cased path was refused: ${JSON.stringify(res)}`;

				const made = await createTab(151, "T151", "", [iconDir.png]);
				if (isError(made)) return `tabs_createWindow with an icon: ${made.error}`;
				await cdp.call("tabs_destroyWindow", 151);
				created.delete(151);
			});

			/* --------------------------------------------------------------- messaging --- */

			await r.step("a tab's message to main with no receiver registered is an error", async () => {
				const res = await t101.callOn("slabsTab", "tab_sendStringToMain", "early");
				if (!isError(res)) return `expected an error, got ${JSON.stringify(res)}`;
			});

			await r.step("registering receivers does not invoke them", async () => {
				const m = await cdp.listen("slabsGlobal", "tabs_registerMsgReceiver");
				if (m.__missing) return "tabs_registerMsgReceiver is not exposed";
				const t = await t101.listen("slabsTab", "tab_registerMsgReceiver");
				if (t.__missing) return "tab_registerMsgReceiver is not exposed";
				await settle(1000);
				const mainInbox = await cdp.inbox();
				const tabInbox = await t101.inbox();
				if (mainInbox.length || tabInbox.length) return `main inbox ${JSON.stringify(mainInbox)}, tab inbox ${JSON.stringify(tabInbox)}`;
			});

			await r.step("an initScript can send to main before tabs_createWindow replies", async () => {
				const startup = `slabsTab.tab_sendStringToMain(function(json) {
					fetch(location.origin + '/report', {method: 'POST', headers: {'content-type': 'application/json'},
						body: JSON.stringify({who: 'tab124', event: 'STARTUP_SEND_RESULT', data: JSON.parse(json)})});
				}, 'startup-from-init');`;
				const made = await createTab(124, "T124", "", ["", startup]);
				if (isError(made)) return made.error;
				const reported = await observer.waitFor((evs) => evs.some((e) => e.who === "tab124" && e.event === "STARTUP_SEND_RESULT"), { timeoutMs: 10000 });
				const result = observer.events.find((e) => e.who === "tab124" && e.event === "STARTUP_SEND_RESULT");
				if (!reported || !result || isError(result.data)) return `startup send result ${JSON.stringify(result?.data)}`;
				const delivered = await until(async () => (await cdp.inbox()).find((m) => m[0] === "startup-from-init"), { timeoutMs: 10000 });
				if (!delivered || delivered[1] !== 124) return `main received ${JSON.stringify(delivered)}`;
				await cdp.evaluate("window.__sltInbox.length = 0");
				await cdp.call("tabs_destroyWindow", 124);
				created.delete(124);
		});

			await r.step("tab to main: arrives once with the sender uid, and the sender's callback fires", async () => {
				const res = await t101.callOn("slabsTab", "tab_sendStringToMain", TRICKY);
				if (res.__timeout) return "the sender's callback never fired";
				if (isError(res)) return res.error;
				const got = await until(async () => (await cdp.inbox()).length >= 1, { timeoutMs: 10000, everyMs: 250 });
				if (!got) return "main received nothing";
				await settle(SETTLE_MS);
				const inbox = await cdp.inbox();
				if (inbox.length !== 1) return `main received ${inbox.length} messages: ${JSON.stringify(inbox)}`;
				if (inbox[0].length !== 2 || inbox[0][0] !== TRICKY || inbox[0][1] !== 101) {
					return `got ${JSON.stringify(inbox[0])}, expected ${JSON.stringify([TRICKY, 101])}`;
				}
			});

			await r.step("a negative nonzero tab uid can send its actual uid to main", async () => {
				const uid = -2;
				const made = await createTab(uid, "T-2");
				if (isError(made)) return made.error;
				const tab = await attach(uid);
				const before = (await cdp.inbox()).length;
				const message = `from-${uid}-${Date.now()}`;
				const sent = await tab.callOn("slabsTab", "tab_sendStringToMain", message);
				if (sent.__timeout || isError(sent)) return `send failed: ${JSON.stringify(sent)}`;
				const received = await until(async () => (await cdp.inbox()).slice(before).find((m) => m[0] === message), { timeoutMs: 10000, everyMs: 250 });
				if (!received || received[1] !== uid) return `main received ${JSON.stringify(received)}`;
				tab.close();
				tabCdp.delete(uid);
				const destroyed = await cdp.call("tabs_destroyWindow", uid);
				if (isError(destroyed) || destroyed.__timeout) return `destroy failed: ${JSON.stringify(destroyed)}`;
				created.delete(uid);
			});

			await r.step("main to tab: arrives once as the string alone, and main's callback fires", async () => {
				const res = await cdp.call("tabs_sendStringToTab", 101, TRICKY);
				if (res.__timeout) return "main's callback never fired";
				if (isError(res)) return res.error;
				const got = await until(async () => (await t101.inbox()).length >= 1, { timeoutMs: 10000, everyMs: 250 });
				if (!got) return "the tab received nothing";
				await settle(SETTLE_MS);
				const inbox = await t101.inbox();
				if (inbox.length !== 1) return `the tab received ${inbox.length} messages: ${JSON.stringify(inbox)}`;
				if (inbox[0].length !== 1 || inbox[0][0] !== TRICKY) return `got ${JSON.stringify(inbox[0])}, expected ${JSON.stringify([TRICKY])}`;
			});

			await r.step("reloading a tab clears its old message receiver", async () => {
				const made = await createTab(125, "T125");
				if (isError(made)) return made.error;
				const oldPage = await attach(125);
				if ((await oldPage.listen("slabsTab", "tab_registerMsgReceiver")).__missing) return "tab_registerMsgReceiver is not exposed";
				if (isError(await cdp.call("tabs_sendStringToTab", 125, "before-reload"))) return "old receiver did not register";
				const first = await until(async () => (await oldPage.inbox()).find((m) => m[0] === "before-reload"), { timeoutMs: 10000 });
				if (!first) return "old receiver never received a message";
				if (isError(await cdp.call("tabs_loadUrl", 125, tabUrl(125, "&nav=7")))) return "reload failed";
				const loaded = await observer.waitFor((evs) => evs.some((e) => e.who === "tab125" && e.event === "LOADED" && e.data?.nav === "7"), { timeoutMs: 30000 });
				if (!loaded) return "the new document did not load";
				const noReceiver = await until(async () => {
					const sent = await cdp.call("tabs_sendStringToTab", 125, "after-reload");
					return isError(sent) ? sent : null;
				}, { timeoutMs: 10000, everyMs: 250 });
				if (!noReceiver) return "browser kept the old receiver after the document was released";
				oldPage.close();
				tabCdp.delete(125);
				const newPage = await attachTo(port, "tab.html?uid=125&nav=7");
				tabCdp.set(125, newPage);
				if ((await newPage.listen("slabsTab", "tab_registerMsgReceiver")).__missing) return "new page could not register";
				const sent = await cdp.call("tabs_sendStringToTab", 125, "after-reregister");
				if (isError(sent)) return `send after re-register: ${sent.error}`;
				const received = await until(async () => (await newPage.inbox()).find((m) => m[0] === "after-reregister"), { timeoutMs: 10000 });
				if (!received) return "new receiver did not get the message";
				await cdp.call("tabs_destroyWindow", 125);
				created.delete(125);
				newPage.close();
				tabCdp.delete(125);
			});

			let t102 = null;
			await r.step("a message to a tab with no receiver is an error", async () => {
				const res = await createTab(102, "T102");
				if (isError(res)) return res.error;
				t102 = await attach(102);
				const sent = await cdp.call("tabs_sendStringToTab", 102, "nobody home");
				if (!isError(sent)) return `expected an error, got ${JSON.stringify(sent)}`;
				if (!isError(await cdp.call("tabs_sendStringToTab", 999, "x"))) return "an unknown uid did not error";
			});

			await r.step("messages are routed to their addressee only", async () => {
				if (!t102) return "tab 102 is not attached";
				const registered = await t102.listen("slabsTab", "tab_registerMsgReceiver");
				if (registered.__missing) return "tab_registerMsgReceiver is not exposed";

				const to102 = `to-102 ${Date.now()}`;
				const to101 = `to-101 ${Date.now()}`;
				const from102 = `from-102 ${Date.now()}`;

				if (isError(await cdp.call("tabs_sendStringToTab", 102, to102))) return "send to 102 errored";
				if (isError(await cdp.call("tabs_sendStringToTab", 101, to101))) return "send to 101 errored";
				if (isError(await t102.callOn("slabsTab", "tab_sendStringToMain", from102))) return "send from 102 errored";
				await settle(SETTLE_MS);

				const in101 = (await t101.inbox()).map((m) => m[0]);
				const in102 = (await t102.inbox()).map((m) => m[0]);
				const inMain = await cdp.inbox();

				if (in102.length !== 1 || in102[0] !== to102) return `tab 102 received ${JSON.stringify(in102)}`;
				if (in101.includes(to102) || !in101.includes(to101)) return `tab 101 received ${JSON.stringify(in101)}`;
				const mine = inMain.filter((m) => m[0] === from102);
				if (mine.length !== 1 || mine[0][1] !== 102) return `main received ${JSON.stringify(inMain)}`;
			});

			/* ------------------------------------------------------------ destroy --- */

			await r.step("tabs_destroyWindow removes the window everywhere", async () => {
				const res = await cdp.call("tabs_destroyWindow", 101);
				if (isError(res) || res.__timeout) return JSON.stringify(res);
				created.delete(101);
				tabCdp.get(101)?.close();
				tabCdp.delete(101);

				const gone = await until(async () => !(await pageUrls()).some((u) => u.includes("tab.html?uid=101")), { timeoutMs: 15000 });
				if (!gone) return "the CDP target is still listed";
				const all = await queryAll();
				if (all.some((t) => t.uid === 101)) return `tabs_queryAll still lists 101: ${JSON.stringify(all)}`;
				if (!isError(await cdp.call("tabs_loadUrl", 101, tabUrl(101)))) return "tabs_loadUrl on the destroyed uid did not error";
				if (!isError(await cdp.call("tabs_destroyWindow", 101))) return "a second destroy did not error";
			});

			await r.step("the main window cannot be destroyed, and an unknown uid is an error", async () => {
				if (!isError(await cdp.call("tabs_destroyWindow", 0))) return "uid 0 did not error";
				if (!isError(await cdp.call("tabs_destroyWindow", 999))) return "uid 999 did not error";
				const v = await cdp.call("sl_getVersionInfo");
				if (v.__timeout || v.__missing) return "main stopped answering";
			});

			await r.step("the user closing a tab destroys it and tells main", async () => {
				const title = "SLT-close-103";
				const res = await createTab(103, title);
				if (isError(res)) return res.error;
				const before = (await cdp.inbox()).length;

				if (!closeWindow(workDir, title, obs?.pid)) return `no window titled "${title}" to close`;

				const told = await until(async () => (await cdp.inbox()).slice(before).some((m) => m[0] === TAB_CLOSED && m[1] === 103), { timeoutMs: 15000, everyMs: 250 });
				if (!told) return `main was not told, inbox tail ${JSON.stringify((await cdp.inbox()).slice(before))}`;
				created.delete(103);

				const gone = await until(async () => !(await pageUrls()).some((u) => u.includes("tab.html?uid=103")), { timeoutMs: 15000 });
				if (!gone) return "the CDP target is still listed";
				if ((await queryAll()).some((t) => t.uid === 103)) return "tabs_queryAll still lists 103";

				// Its uid is free again, which shows the registry entry went with the window.
				const again = await createTab(103, "T103 again", "&again=1");
				if (isError(again)) return `could not reuse uid 103: ${again.error}`;
				if (isError(await cdp.call("tabs_destroyWindow", 103))) return "destroy of the reused uid errored";
				created.delete(103);
			});

			await r.step("closing a busy tab with an unload handler tells main once, frees its uid, and leaves main alone", async () => {
				const title = "SLT-busy-close-105";
				const res = await createTab(105, title);
				if (isError(res)) return res.error;
				const t = await attach(105);
				await t.evaluate("window.onunload = () => {}; setTimeout(() => { const end = Date.now() + 3000; while (Date.now() < end); }, 0); 1");
				const before = (await cdp.inbox()).length;

				if (!closeWindow(workDir, title, obs?.pid)) return `no window titled "${title}" to close`;
				const told = await until(async () => (await cdp.inbox()).slice(before).some((m) => m[0] === TAB_CLOSED && m[1] === 105), { timeoutMs: 15000, everyMs: 250 });
				if (!told) return "main was not told";
				created.delete(105);
				t.close();
				tabCdp.delete(105);

				const gone = await until(async () => !(await pageUrls()).some((u) => u.includes("tab.html?uid=105")), { timeoutMs: 15000 });
				if (!gone) return "the CDP target is still listed";
				await settle(SETTLE_MS);
				const tellings = (await cdp.inbox()).slice(before).filter((m) => m[0] === TAB_CLOSED && m[1] === 105);
				if (tellings.length !== 1) return `main was told ${tellings.length} times`;

				// A close that reached the main window would hide it, or take it away.
				if ((await cdp.call("tabs_getIsWindowHidden", 0)).result !== false) return "main was hidden by the tab's close";
				if (!windowTitles(workDir, obs?.pid).includes("Streamlabs")) return "the main window is gone";
				const v = await cdp.call("sl_getVersionInfo");
				if (v.__timeout || v.__missing) return "main stopped answering";

				const again = await createTab(105, "T105 again", "&again=1");
				if (isError(again)) return `could not reuse uid 105: ${again.error}`;
				await cdp.call("tabs_destroyWindow", 105);
				created.delete(105);
			});

			await r.step("20 rounds of create and user close under WM_CLOSE each tell main once", async () => {
				for (let i = 1; i <= 20; i++) {
					const title = `SLT-wm-churn-${i}`;
					const res = await createTab(106, title, `&wm=${i}`);
					if (isError(res)) return `round ${i}: ${res.error}`;
					const before = (await cdp.inbox()).length;
					if (!closeWindow(workDir, title, obs?.pid)) return `round ${i}: no window titled "${title}" to close`;
					const told = await until(async () => (await cdp.inbox()).slice(before).some((m) => m[0] === TAB_CLOSED && m[1] === 106), { timeoutMs: 15000, everyMs: 100 });
					created.delete(106);
					if (!told) return `round ${i}: main was not told`;
				}
				const v = await cdp.call("sl_getVersionInfo");
				if (v.__timeout || v.__missing) return "main stopped answering";
				if ((await cdp.call("tabs_getIsWindowHidden", 0)).result !== false) return "main was hidden";
			});

			await r.step("a destroy right behind a create leaves no browser or window behind, and tells main nothing", async () => {
				const title = "SLT-early-close-107";
				const before = (await cdp.inbox()).length;
				const calls = [["tabs_createWindow", 107, tabUrl(107, "&early=1"), title], ["tabs_destroyWindow", 107]];
				const [create, destroy] = await cdp.evaluate(`Promise.all(${JSON.stringify(calls)}.map((c) => __slt.call(...c)))`, { awaitPromise: true });
				if (create.__timeout) return "the create was never answered";
				if (isError(create) && create.error !== CLOSED_BEFORE_CREATED) return `create: ${JSON.stringify(create)}`;
				if (isError(destroy)) return `destroy: ${destroy.error}`;

				await settle(SETTLE_MS);
				if ((await pageUrls()).some((u) => u.includes("tab.html?uid=107"))) return "a browser for the destroyed tab exists";
				if (windowTitles(workDir, obs?.pid).includes(title)) return "the window is still there";
				if ((await queryAll()).some((t) => t.uid === 107)) return "tabs_queryAll still lists 107";
				if ((await cdp.inbox()).slice(before).some((m) => m[0] === TAB_CLOSED)) return "main was told a tab closed";

				const again = await createTab(107, "T107 again", "&again=1");
				if (isError(again)) return `could not reuse uid 107: ${again.error}`;
				await cdp.call("tabs_destroyWindow", 107);
				created.delete(107);
			});

			// SL_PLUGIN_TEST_TAB_PROFILE_DELAY_MS holds back the profile of a key starting slt-delay- (8s here), and
			// SL_PLUGIN_TEST_TAB_PROFILE_TIMEOUT_MS shortens the wait for it (4s here), see launchObs.
			const PROFILE_DELAY_MS = 8000;
			const stamp0 = Date.now();
			const delayKey = (suffix) => `slt-delay-${stamp0}-${suffix}`;
			const startCreate = (uid, title, key) => cdp.evaluate(`window.__pend = window.__pend || {}; window.__pend[${uid}] = {t: Date.now(), res: null};
				__slt.call("tabs_createWindow", ${uid}, ${JSON.stringify(tabUrl(uid, "&delay=1"))}, ${JSON.stringify(title)}, "", "", false, ${JSON.stringify(key)})
					.then((r) => { window.__pend[${uid}].res = r; window.__pend[${uid}].ms = Date.now() - window.__pend[${uid}].t; }); 1`);
			const reply = (uid, timeoutMs) => until(async () => {
				const p = await cdp.evaluate(`window.__pend[${uid}]`);
				return p?.res ? p : null;
			}, { timeoutMs, everyMs: 200 });
			const noOrphan = async (uid, title) => {
				if ((await pageUrls()).some((u) => u.includes(`tab.html?uid=${uid}`))) return "a browser for the tab exists";
				if (windowTitles(workDir, obs?.pid).includes(title)) return "the tab's window is still there";
				if ((await queryAll()).some((t) => t.uid === uid)) return `tabs_queryAll still lists ${uid}`;
				return "";
			};

			await r.step("a tab destroyed while its profile is initializing is answered with the closed error, tells main nothing, and makes no browser", async () => {
				const title = "SLT-init-close-108";
				const before = (await cdp.inbox()).length;
				const calls = [["tabs_createWindow", 108, tabUrl(108, "&delay=1"), title, "", "", false, delayKey("a")], ["tabs_destroyWindow", 108]];
				const [create, destroy] = await cdp.evaluate(`Promise.all(${JSON.stringify(calls)}.map((c) => __slt.call(...c)))`, { awaitPromise: true });
				if (create.error !== CLOSED_BEFORE_CREATED) return `create: ${JSON.stringify(create)}`;
				if (isError(destroy)) return `destroy: ${destroy.error}`;

				await settle(PROFILE_DELAY_MS + 1000);
				const orphan = await noOrphan(108, title);
				if (orphan) return orphan;
				if ((await cdp.inbox()).slice(before).some((m) => m[0] === TAB_CLOSED)) return "main was told a tab closed";
			});

			await r.step("the user closing a tab's window before its profile is ready gets the same answer and no tabClosed", async () => {
				const title = "SLT-init-wmclose-109";
				const before = (await cdp.inbox()).length;
				await startCreate(109, title, delayKey("b"));
				if (!(await until(async () => windowTitles(workDir, obs?.pid).includes(title) || null, { timeoutMs: 10000, everyMs: 200 }))) return "the window never appeared";
				if (!closeWindow(workDir, title, obs?.pid)) return `no window titled "${title}" to close`;
				const p = await reply(109, 10000);
				if (!p) return "the create was never answered";
				if (p.res.error !== CLOSED_BEFORE_CREATED) return `create: ${JSON.stringify(p.res)}`;

				await settle(PROFILE_DELAY_MS + 1000);
				const orphan = await noOrphan(109, title);
				if (orphan) return orphan;
				if ((await cdp.inbox()).slice(before).some((m) => m[0] === TAB_CLOSED)) return "main was told a tab closed";
			});

			await r.step("a tab whose profile never initializes is answered with an error in time, frees its uid, and leaves no browser", async () => {
				const title = "SLT-init-timeout-112";
				const key = delayKey("c");
				const before = (await cdp.inbox()).length;
				await startCreate(112, title, key);
				const p = await reply(112, 15000);
				if (!p) return "the create was never answered";
				if (p.res.error !== "the tab's profile did not initialize in time") return `create: ${JSON.stringify(p.res)}`;
				if (p.ms < 3000 || p.ms > 8000) return `the error took ${p.ms} ms, expected about 4000`;
				if (!(await until(async () => (await noOrphan(112, title)) === "" || null, { timeoutMs: 5000, everyMs: 250 }))) return await noOrphan(112, title);

				await settle(PROFILE_DELAY_MS + 1000);
				if (await noOrphan(112, title)) return "the profile finishing later made a browser";
				if ((await cdp.inbox()).slice(before).some((m) => m[0] === TAB_CLOSED)) return "main was told a tab closed";

				// The profile is ready by now, so the same key attaches at once, on the uid that was freed.
				const started = Date.now();
				const again = await createTab(112, "T112 again", "&again=1", ["", "", false, key]);
				if (isError(again)) return `a create with the same key failed: ${again.error}`;
				if (Date.now() - started > 3000) return "a create with a ready profile still waited";
				await cdp.call("tabs_destroyWindow", 112);
				created.delete(112);
			});

			/* ------------------------------------------------------------- url allow-list --- */

			// Everything but https on the CDN host. The harness's own origin is let through by
			// SL_PLUGIN_TEST_TAB_ORIGIN, which is how these tests load pages at all.
			const BAD_URLS = [
				"http://absolute/C:/x.html", "file:///C:/Windows/win.ini", "data:text/html,<b>x</b>", "javascript:1", "chrome://version",
				"devtools://devtools/bundled/inspector.html", "about:blank", "", "ws://platform-cdn.streamlabs.com/",
				"http://platform-cdn.streamlabs.com/", "https://platform-cdn.streamlabs.com.example.com/",
				"https://example.com/?https://platform-cdn.streamlabs.com/", "https://platform-cdn.streamlabs.com@example.com/",
				"https://user:pw@platform-cdn.streamlabs.com/", "//platform-cdn.streamlabs.com/", "https://streamlabs.com/",
				"https://platform-cdn.streamlabs.com:8443/", "http://127.0.0.1:1/tab.html",
			];

			await r.step("tabs_createWindow refuses every url that is not https on the CDN host", async () => {
				for (const url of BAD_URLS) {
					const res = await cdp.call("tabs_createWindow", 140, url, "bad");
					if (!isError(res)) {
						await cdp.call("tabs_destroyWindow", 140);
						return `${JSON.stringify(url)} was accepted: ${JSON.stringify(res)}`;
					}
				}
				// None of the refusals may have taken the uid.
				if ((await queryAll()).some((t) => t.uid === 140)) return "a refused create left uid 140 listed";
				const ok = await createTab(140, "T140");
				if (isError(ok)) return `uid 140 was not free after the refusals: ${ok.error}`;
				await cdp.call("tabs_destroyWindow", 140);
				created.delete(140);
			});

			await r.step("tabs_createWindow accepts the CDN origin, however its host and default port are spelled", async () => {
				for (const url of ["https://platform-cdn.streamlabs.com/", "HTTPS://PLATFORM-CDN.STREAMLABS.COM:443/index.html"]) {
					const res = await cdp.call("tabs_createWindow", 141, url, "cdn");
					created.add(141);
					if (isError(res) || res.__timeout) return `${url}: ${JSON.stringify(res)}`;
					const d = await cdp.call("tabs_destroyWindow", 141);
					created.delete(141);
					if (isError(d)) return `${url}: destroy ${JSON.stringify(d)}`;
				}
			});

			await r.step("tabs_loadUrl refuses the same urls, and leaves the tab where it was", async () => {
				const res = await createTab(142, "T142");
				if (isError(res)) return res.error;
				for (const url of BAD_URLS) {
					if (!isError(await cdp.call("tabs_loadUrl", 142, url))) return `${JSON.stringify(url)} was accepted by tabs_loadUrl`;
				}
				await settle(1000);
				const mine = (await queryAll()).find((t) => t.uid === 142);
				if (mine?.url !== tabUrl(142)) return `the tab is at ${mine?.url}`;
				await cdp.call("tabs_destroyWindow", 142);
				created.delete(142);
			});

			/* ------------------------------------------------------------ navigation lock --- */

			await r.step("a tab's main frame cannot navigate off the approved origin, by script or by location", async () => {
				const res = await createTab(143, "T143");
				if (isError(res)) return res.error;
				const t = await attach(143);

				// Same host name, different origin (localhost is not 127.0.0.1), so it would load if allowed.
				const otherOrigin = observer.origin.replace("127.0.0.1", "localhost");
				const targets = [`${otherOrigin}/tab.html?uid=143&off=1`, "https://example.com/", "http://absolute/C:/x.html", "file:///C:/Windows/win.ini"];

				for (const target of targets) {
					await t.evaluate(`location.href = ${JSON.stringify(target)}`).catch(() => {});
					await settle(1500);
				}
				await t.evaluate(`location.assign(${JSON.stringify(targets[0])})`).catch(() => {});
				await t.evaluate(`location.replace(${JSON.stringify(targets[0])})`).catch(() => {});
				await settle(2000);

				if (tabEvents(143, "LOADED").some((e) => e.data?.off === "1" || e.data?.href !== tabUrl(143))) return `the tab loaded somewhere else: ${JSON.stringify(tabEvents(143, "LOADED").map((e) => e.data?.href))}`;
				const href = await t.evaluate("location.href");
				if (href !== tabUrl(143)) return `the tab is at ${href}`;
				if (observer.events.some((e) => e.event === "served" && String(e.data).includes("off=1"))) return "the off-origin page was requested from the server";

				// The tab still works, and still moves within its origin.
				const n = loads(143).length;
				if (isError(await cdp.call("tabs_loadUrl", 143, tabUrl(143, "&nav=7")))) return "loadUrl within the origin errored";
				if (!(await observer.waitFor(() => loads(143).length > n, { timeoutMs: 20000 }))) return "no load within the origin afterwards";
				t.close();
				tabCdp.delete(143);
				await cdp.call("tabs_destroyWindow", 143);
				created.delete(143);
			});

			/* ------------------------------------------------------------ close flag --- */

			await r.step("a tab created with hideOnClose is only hidden when the user closes it, and main is not told", async () => {
				const title = "SLT-hide-on-close-130";
				const res = await createTab(130, title, "", ["", "", true]);
				if (isError(res)) return res.error;
				const before = (await cdp.inbox()).length;

				if (!closeWindow(workDir, title, obs?.pid)) return `no window titled "${title}" to close`;

				const hidden = await until(async () => (await cdp.call("tabs_getIsWindowHidden", 130)).result === true, { timeoutMs: 10000, everyMs: 250 });
				if (!hidden) return "the tab was not hidden";
				await settle(SETTLE_MS);
				const told = (await cdp.inbox()).slice(before).filter((m) => m[1] === 130);
				if (told.length) return `main was told: ${JSON.stringify(told)}`;
				if (!(await queryAll()).some((t) => t.uid === 130)) return "the tab is no longer listed";
				if (!windowTitles(workDir, obs?.pid).includes(title)) return "the window is gone";

				// Still a working tab: it can be shown again and closed again without being destroyed.
				if (isError(await cdp.call("tabs_showWindow", 130))) return "show errored";
				if ((await cdp.call("tabs_getIsWindowHidden", 130)).result !== false) return "show did not unhide it";
				if (!closeWindow(workDir, title, obs?.pid)) return "the second close found no window";
				const again = await until(async () => (await cdp.call("tabs_getIsWindowHidden", 130)).result === true, { timeoutMs: 10000, everyMs: 250 });
				if (!again) return "the second close did not hide it";

				if (isError(await cdp.call("tabs_destroyWindow", 130))) return "destroy errored";
				created.delete(130);
			});

			await r.step("a tab created with hideOnClose false is destroyed when the user closes it, as by default", async () => {
				const title = "SLT-destroy-on-close-131";
				const res = await createTab(131, title, "", ["", "", false]);
				if (isError(res)) return res.error;
				const before = (await cdp.inbox()).length;

				if (!closeWindow(workDir, title, obs?.pid)) return `no window titled "${title}" to close`;
				const told = await until(async () => (await cdp.inbox()).slice(before).some((m) => m[0] === TAB_CLOSED && m[1] === 131), { timeoutMs: 15000, everyMs: 250 });
				if (!told) return "main was not told";
				created.delete(131);
				if ((await queryAll()).some((t) => t.uid === 131)) return "the tab is still listed";
			});

			/* -------------------------------------------------------------- start hidden --- */

			// Checked as soon as tabs_createWindow replies: a window shown and then hidden again would already be visible by then.
			await r.step("a tab created with startHidden runs its page without ever being shown, and opens on tabs_showWindow", async () => {
				const title = "SLT-start-hidden-135";
				const res = await createTab(135, title, "", ["", "window.__slInit = (window.__slInit || 0) + 1;", false, "", true]);
				if (isError(res)) return res.error;

				const hiddenState = windowState(workDir, title, obs?.pid);
				if (!hiddenState.found) return `no window titled "${title}"`;
				if (hiddenState.visible || hiddenState.minimized) return `the window was shown: ${JSON.stringify(hiddenState)}`;
				if ((await cdp.call("tabs_getIsWindowHidden", 135)).result !== true) return "tabs_getIsWindowHidden is not true";
				if (loads(135).at(-1)?.data?.init !== 1) return `the hidden page's initScript count is ${loads(135).at(-1)?.data?.init}`;

				if (isError(await cdp.call("tabs_showWindow", 135))) return "show errored";
				const shown = await until(async () => windowState(workDir, title, obs?.pid).visible, { timeoutMs: 10000, everyMs: 250 });
				if (!shown) return "tabs_showWindow did not show it";
				if (windowState(workDir, title, obs?.pid).minimized) return "it was shown minimized";
				if ((await cdp.call("tabs_getIsWindowHidden", 135)).result !== false) return "tabs_getIsWindowHidden is still true";

				const sized = await until(async () => {
					const native = clientSize(workDir, title, obs?.pid);
					const s = lastState(135);
					return native.width >= 320 && s && Math.abs(s.innerWidth * s.dpr - native.width) <= 24 ? { native, s } : null;
				}, { timeoutMs: 10000, everyMs: 250 });
				if (!sized) return `the page does not fill the shown window: native ${JSON.stringify(clientSize(workDir, title, obs?.pid))}, page ${JSON.stringify(lastState(135))}`;

				if (isError(await cdp.call("tabs_destroyWindow", 135))) return "destroy errored";
				created.delete(135);
			});

			await r.step("startHidden false, like leaving it out, opens the tab shown", async () => {
				const title = "SLT-start-shown-136";
				const res = await createTab(136, title, "", ["", "", false, "", false]);
				if (isError(res)) return res.error;
				const state = windowState(workDir, title, obs?.pid);
				if (!state.visible || state.minimized) return `the window is not shown normally: ${JSON.stringify(state)}`;
				if (isError(await cdp.call("tabs_destroyWindow", 136))) return "destroy errored";
				created.delete(136);
			});

			/* ------------------------------------------------------------------ cookies --- */

			// Every tab here loads from the harness's host, and so does main, so a cookie one of them
			// sets is visible to any other that shares its profile.
			const stamp = Date.now();
			const cookiesOf = async (c) => {
				try { return await c.evaluate("document.cookie"); } catch (e) { throw new Error(`reading cookies at ${await c.evaluate("location.href")}: ${e.message}`); }
			};
			const setCookie = (c, name, value = "1") => c.evaluate(`document.cookie = ${JSON.stringify(`${name}=${value}; path=/; max-age=3600`)}`);
			const profileDir = (dir) => join(process.env.APPDATA, "StreamlabsOBS_CEF_Cache", dir);

			async function openTab(uid, key) {
				const res = await createTab(uid, `T${uid}`, `&c=${uid}`, key === undefined ? [] : ["", "", false, key]);
				if (isError(res)) throw new Error(`tab ${uid}: ${res.error}`);
				return attach(uid);
			}

			async function closeTab(uid) {
				tabCdp.get(uid)?.close();
				tabCdp.delete(uid);
				await cdp.call("tabs_destroyWindow", uid);
				created.delete(uid);
			}

			const keyA = `slt-${stamp}-a`;
			const keyB = `slt-${stamp}-b`;

			await r.step("a tab has its own cookies: not main's, not another key's, not a keyless tab's", async () => {
				await cdp.evaluate(`document.cookie = "slt_main=1; path=/; max-age=3600"`);
				if (!(await cookiesOf(cdp)).includes("slt_main=1")) return "main could not set its own cookie";

				const a = await openTab(170, keyA);
				if ((await cookiesOf(a)).includes("slt_main")) return "a tab with a key sees main's cookie";
				await setCookie(a, "slt_a");

				const b = await openTab(171, keyB);
				const seenByB = await cookiesOf(b);
				if (seenByB.includes("slt_main") || seenByB.includes("slt_a")) return `a tab with another key sees ${seenByB}`;
				await setCookie(b, "slt_b");

				const n1 = await openTab(172);
				const seenByN1 = await cookiesOf(n1);
				if (seenByN1.includes("slt_")) return `a tab with no key sees ${seenByN1}`;
				await setCookie(n1, "slt_n");

				const n2 = await openTab(173);
				const seenByN2 = await cookiesOf(n2);
				if (seenByN2.includes("slt_")) return `a second tab with no key sees ${seenByN2}`;

				const mainSees = await cookiesOf(cdp);
				if (mainSees.includes("slt_a") || mainSees.includes("slt_b") || mainSees.includes("slt_n")) return `main sees a tab's cookie: ${mainSees}`;

				for (const uid of [170, 171, 172, 173]) await closeTab(uid);
			});

			await r.step("tabs with the same key share cookies, which outlive the tabs, while a keyless tab's do not", async () => {
				const a1 = await openTab(174, keyA);
				const a2 = await openTab(175, keyA);
				if (!(await cookiesOf(a2)).includes("slt_a=1")) return `the second tab with key A sees ${await cookiesOf(a2)}`;
				if ((await cookiesOf(a2)).includes("slt_b")) return "key A sees key B's cookie";
				await setCookie(a1, "slt_shared", "x");
				await settle(300);
				if (!(await cookiesOf(a2)).includes("slt_shared=x")) return "a cookie set by one tab was not seen by the other with the same key";
				await closeTab(174);
				await closeTab(175);

				const again = await openTab(176, keyA);
				const seen = await cookiesOf(again);
				if (!seen.includes("slt_a=1") || !seen.includes("slt_shared=x")) return `after every tab with key A was closed, a new one sees ${JSON.stringify(seen)}`;
				await closeTab(176);

				const keyless = await openTab(177);
				const seenKeyless = await cookiesOf(keyless);
				if (seenKeyless.includes("slt_")) return `a new keyless tab sees ${seenKeyless}; a keyless profile must not outlive its tab`;
				await closeTab(177);
			});

			await r.step("a keyed tab's profile is a directory under the cache root, and keys that differ never share one", async () => {
				const dirs = await until(async () => existsSync(profileDir(`app-${keyA}`)) || null, { timeoutMs: 15000, everyMs: 500 });
				if (!dirs) return `no profile directory at ${profileDir(`app-${keyA}`)}`;

				// Keys that would collide if they were only made filesystem-safe by dropping or replacing characters.
				const keys = [`slt-${stamp}-K`, `slt-${stamp}-k`, `slt-${stamp}-k.`, `slt-${stamp}-k_`, `slt-${stamp}-k/`, `slt-${stamp}-k\\`];
				for (const [i, key] of keys.entries()) {
					const t = await openTab(180 + i, key);
					const seen = await cookiesOf(t);
					if (seen.includes("slt_k")) return `key ${JSON.stringify(key)} already sees ${seen}`;
					await setCookie(t, "slt_k", String(i));
					await closeTab(180 + i);
				}
				for (const [i, key] of keys.entries()) {
					const t = await openTab(280 + i, key);
					const seen = await cookiesOf(t);
					if (seen !== `slt_k=${i}`) return `key ${JSON.stringify(key)} sees ${JSON.stringify(seen)}, expected only its own`;
					await closeTab(280 + i);
				}
			});

			await r.step("a context key cannot climb out of the cache root, and one over 64 bytes is an error", async () => {
				const cacheRoot = join(process.env.APPDATA, "StreamlabsOBS_CEF_Cache");
				const evil = `..\\..\\slt-escape-${stamp}`;
				await openTab(190, `../../slt-escape-${stamp}`);
				const escaped = `app-_2e_2e_2f_2e_2e_2fslt-escape-${stamp}`;
				if (!(await until(async () => existsSync(profileDir(escaped)) || null, { timeoutMs: 15000, everyMs: 500 }))) return `the escaped profile ${profileDir(escaped)} was not made`;
				await closeTab(190);
				await openTab(191, evil);
				await closeTab(191);
				for (const where of [join(cacheRoot, `slt-escape-${stamp}`), join(process.env.APPDATA, `slt-escape-${stamp}`), join(cacheRoot, "apps", `slt-escape-${stamp}`), join(cacheRoot, "apps", escaped)]) {
					if (existsSync(where)) return `a profile was created at ${where}`;
				}

				const long = await cdp.call("tabs_createWindow", 192, tabUrl(192), "long", "", "", false, `slt-${"k".repeat(61)}`);
				if (!isError(long)) {
					await cdp.call("tabs_destroyWindow", 192);
					return `a 65 byte key was accepted: ${JSON.stringify(long)}`;
				}
				if ((await queryAll()).some((t) => t.uid === 192)) return "a refused create left uid 192 listed";
				const edge = await createTab(192, "T192", "", ["", "", false, `slt-${"k".repeat(60)}`]);
				if (isError(edge)) return `a 64 byte key was refused: ${edge.error}`;
				await cdp.call("tabs_destroyWindow", 192);
				created.delete(192);
			});

			/* ------------------------------------------------------------------ churn --- */

			await r.step("create and destroy churn leaves the proxy answering", async () => {
				for (let i = 1; i <= 5; i++) {
					const res = await createTab(103, `churn ${i}`, `&churn=${i}`);
					if (isError(res)) return `round ${i}: ${res.error}`;
					const d = await cdp.call("tabs_destroyWindow", 103);
					if (isError(d) || d.__timeout) return `round ${i}: destroy ${JSON.stringify(d)}`;
					created.delete(103);
				}
				// Destroyed before its page had any time to load.
				const quick = await cdp.call("tabs_createWindow", 104, tabUrl(104, "&quick=1"), "quick");
				if (isError(quick)) return `quick create: ${quick.error}`;
				const quickGone = await cdp.call("tabs_destroyWindow", 104);
				if (isError(quickGone)) return `quick destroy: ${quickGone.error}`;

				const v = await cdp.call("sl_getVersionInfo");
				if (v.__timeout || v.__missing) return "sl_getVersionInfo stopped answering";
				const scenes = await cdp.call("obs_enum_scenes");
				if (!Array.isArray(scenes)) return `obs_enum_scenes answered ${JSON.stringify(scenes)}`;
			});

			/* ------------------------------------------------------------------ roles --- */

			await r.step("a tab sending to main while it is destroyed is never reported as main (sender uid 0)", async () => {
				const res = await createTab(150, "T150");
				if (isError(res)) return res.error;
				const t = await attach(150);
				const before = (await cdp.inbox()).length;
				await t.evaluate("window.__n = 0; setInterval(() => slabsTab.tab_sendStringToMain('spam-' + (++window.__n)), 2); 1");

				const flowing = await until(async () => (await cdp.inbox()).slice(before).some((m) => String(m[0]).startsWith("spam-")), { timeoutMs: 10000, everyMs: 100 });
				if (!flowing) return "the tab's messages never reached main";
				if (isError(await cdp.call("tabs_destroyWindow", 150))) return "destroy errored";
				created.delete(150);
				t.close();
				tabCdp.delete(150);
				await settle(SETTLE_MS);

				const spam = (await cdp.inbox()).slice(before).filter((m) => String(m[0]).startsWith("spam-"));
				const wrong = spam.filter((m) => m[1] !== 150);
				if (wrong.length) return `${wrong.length} of ${spam.length} messages carried uid ${wrong[0][1]}, first ${JSON.stringify(wrong[0])}`;
			});

			await r.step("main exposes slabsGlobal only on the configured origin across navigation", async () => {
				const home = await cdp.evaluate("location.href");
				const away = `${observer.origin.replace("127.0.0.1", "localhost")}/page.html`;
				const onPage = (href) => until(async () => {
					try {
						const s = await cdp.evaluate("({href: location.href, ready: document.readyState, g: typeof window.slabsGlobal, t: typeof window.slabsTab, slt: typeof window.__slt})");
						return s.href === href && s.ready === "complete" && s.slt === "object" ? s : null;
					} catch { return null; }
				}, { timeoutMs: 20000, everyMs: 250 });

				for (const [name, href, expectApi] of [["the other origin", away, false], ["the original page", home, true]]) {
					await cdp.evaluate(`location.href = ${JSON.stringify(href)}`).catch(() => {});
					const s = await onPage(href);
					if (!s) return `${name} never loaded`;
					if (s.g !== (expectApi ? "object" : "undefined")) return `slabsGlobal is ${s.g} on ${name}`;
					if (s.t !== "undefined") return `slabsTab is ${s.t} on ${name}`;
					if (!expectApi) continue;
					const names = await cdp.evaluate("__slt.names()");
					const missing = TABS_NAMES.filter((n) => !names.includes(n));
					if (missing.length) return `on ${name}, missing on slabsGlobal: ${missing.join(", ")}`;
					const v = await cdp.call("sl_getVersionInfo");
					if (v.__timeout || v.__missing || isError(v)) return `on ${name}, sl_getVersionInfo answered ${JSON.stringify(v)}`;
				}

				await cdp.listen("slabsGlobal", "tabs_registerMsgReceiver");
				const res = await createTab(151, "T151");
				if (isError(res)) return `a tab could not be made from the returned main: ${res.error}`;
				const t = await attach(151);
				if ((await t.evaluate("typeof window.slabsGlobal")) !== "undefined") return "a tab made after the navigation has slabsGlobal";
				if (JSON.stringify(await t.evaluate("Object.keys(window.slabsTab).sort()")) !== JSON.stringify(TAB_KEYS)) return "a tab made after the navigation has the wrong slabsTab";
				t.close();
				tabCdp.delete(151);
				await cdp.call("tabs_destroyWindow", 151);
				created.delete(151);
			});

			await r.step("window.close() in main's page neither hides nor closes main, and its api keeps working", async () => {
				if ((await cdp.call("tabs_getIsWindowHidden", 0)).result !== false) return "main was hidden before the test";
				await cdp.evaluate("window.close(); 1");
				await settle(SETTLE_MS);

				if ((await cdp.call("tabs_getIsWindowHidden", 0)).result !== false) return "main was hidden by window.close()";
				if (!windowTitles(workDir, obs?.pid).includes("Streamlabs")) return "the main window is gone";
				const s = await cdp.evaluate("({g: typeof window.slabsGlobal, href: location.href})");
				if (s.g !== "object") return `slabsGlobal is ${s.g} after window.close()`;
				const v = await cdp.call("sl_getVersionInfo");
				if (v.__timeout || v.__missing || isError(v)) return `sl_getVersionInfo answered ${JSON.stringify(v)}`;
				const res = await createTab(152, "T152");
				if (isError(res)) return `a tab could not be made after window.close(): ${res.error}`;
				await cdp.call("tabs_destroyWindow", 152);
				created.delete(152);
			});

			await r.step("window.close() in a tab's page closes it like the user would: tabClosed once, window and uid gone", async () => {
				const title = "SLT-script-close-153";
				const res = await createTab(153, title);
				if (isError(res)) return res.error;
				const t = await attach(153);
				const before = (await cdp.inbox()).length;
				await t.evaluate("setTimeout(() => window.close(), 0); 1");

				const told = await until(async () => (await cdp.inbox()).slice(before).some((m) => m[0] === TAB_CLOSED && m[1] === 153), { timeoutMs: 15000, everyMs: 250 });
				if (!told) return "main was not told";
				created.delete(153);
				t.close();
				tabCdp.delete(153);
				const gone = await until(async () =>
					!(await pageUrls()).some((u) => u.includes("tab.html?uid=153")) && !windowTitles(workDir, obs?.pid).includes(title),
					{ timeoutMs: 15000, everyMs: 250 });
				if (!gone) {
					if ((await pageUrls()).some((u) => u.includes("tab.html?uid=153"))) return "the tab's browser is still there";
					return "the tab's window is still there";
				}
				await settle(SETTLE_MS);
				if ((await cdp.inbox()).slice(before).filter((m) => m[0] === TAB_CLOSED && m[1] === 153).length !== 1) return "main was not told exactly once";
				const again = await createTab(153, "T153 again", "&again=1");
				if (isError(again)) return `could not reuse uid 153: ${again.error}`;
				await cdp.call("tabs_destroyWindow", 153);
				created.delete(153);
			});

			/* ------------------------------------------------------ main's own browser api --- */

			await r.step("main viewport follows a resize while hidden and then shown", async () => {
				const hide = await cdp.call("browser_setHiddenState", true);
				if (isError(hide) || hide.__timeout) return `hide: ${JSON.stringify(hide)}`;
				let show;
				try {
					const resize = await cdp.call("browser_resizeBrowser", 960, 640);
					if (isError(resize) || resize.__timeout) return `resize: ${JSON.stringify(resize)}`;
				} finally {
					show = await cdp.call("browser_setHiddenState", false);
				}
				if (isError(show) || show.__timeout) return `show: ${JSON.stringify(show)}`;
				const near = (value, expected) => Math.abs(value - expected) <= 24;
				const ok = await until(async () => {
					const size = await mainSize();
					return near(size.w, 960) && near(size.h, 640);
				}, { timeoutMs: 10000, everyMs: 250 });
				if (!ok) {
					const size = await mainSize();
					return `main is ${size.w}x${size.h}, expected about 960x640 after reveal`;
				}
			});

			await r.step("browser_resizeBrowser still resizes the main window, within its bounds", async () => {
				if (!isError(await cdp.call("browser_resizeBrowser", 100, 100))) return "100x100 did not error";
				const res = await cdp.call("browser_resizeBrowser", 1000, 700);
				if (isError(res) || res.__timeout) return JSON.stringify(res);
				const near = (v, want) => Math.abs(v - want) <= 24;
				const ok = await until(async () => {
					const s = await mainSize();
					return near(s.w, 1000) && near(s.h, 700);
				}, { timeoutMs: 10000, everyMs: 250 });
				if (!ok) {
					const s = await mainSize();
					return `main is ${s.w}x${s.h}, expected about 1000x700`;
				}
			});
		} finally {
			// Whatever a failed step left open must not outlive the suite.
			for (const uid of created) await cdp.call("tabs_destroyWindow", uid).catch(() => {});
			for (const c of tabCdp.values()) c.close();
			await r.step("the main window's saved visibility is restored", async () => {
				try {
					const setAndWait = async (hidden) => {
						const response = await cdp.call("browser_setHiddenState", hidden);
						if (isError(response) || response.__timeout) return `set visibility to ${hidden}: ${JSON.stringify(response)}`;
						const expected = hidden ? "1" : "0";
						const persisted = await until(() => {
							try { return existsSync(savedWindowStatePath) && readFileSync(savedWindowStatePath, "utf8").trim() === expected; }
							catch { return false; }
						}, { timeoutMs: 5000, everyMs: 50 });
						return persisted ? null : `saved visibility did not become ${expected}`;
					};
					// The API replies before Qt writes the file; first observe a different value.
					const intermediate = await setAndWait(!mainWasHidden);
					if (intermediate) return intermediate;
					const restored = await setAndWait(mainWasHidden);
					if (restored) return restored;
				} finally {
					if (originalWindowState === null) rmSync(savedWindowStatePath, { force: true });
					else writeFileSync(savedWindowStatePath, originalWindowState);
				}
			});
			// Best effort: a junction is removed as a link, so its target is untouched.
			try { rmSync(iconDirPath, { recursive: true, force: true }); rmSync(outsidePath, { force: true }); removeTestProfiles(); } catch { /* still in use */ }
		}

		await r.step("no tab windows are left", async () => {
			const all = await until(async () => {
				const res = await queryAll();
				return Array.isArray(res) && res.length === 0 ? res : null;
			}, { timeoutMs: 10000 });
			if (!all) return `tabs_queryAll still lists ${JSON.stringify(await queryAll())}`;
		});

		return r.list;
	},
};
