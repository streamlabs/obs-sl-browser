/*
 * Does a plugin dock get the size it is asked for, and keep it across an OBS restart?
 *
 * The first part replays the sequence the Streamlabs page uses to restore its docks - setArea,
 * resize, show - from a narrow dock. The second closes OBS the way a user does, starts it again
 * on the same profile, and checks the dock came back at that width.
 */

import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { results, until } from "../../harness/suite.mjs";
import { resizeWindow, windowList } from "../../harness/windows.mjs";

const NAME = "slt-dock-geometry";
const RIGHT = 2;
const TOLERANCE = 6;
const NARROW = 100;
const WINDOW_WIDTH = 1024;
const WINDOW_HEIGHT = 768;

const near = (w, want) => Math.abs(w - want) <= TOLERANCE;

export default {
	name: "dock-geometry",
	showObs: true,
	description: "dock resize takes effect, and the width survives a restart",
	timeoutMs: 300000,

	async run(ctx) {
		const r = results();

		// ctx.cdp is replaced by ctx.restart(), so it is read through ctx every time.
		const dock = async () => {
			const docks = await ctx.cdp.call("dock_queryAll");
			return Array.isArray(docks) ? docks.find((d) => d.name === NAME) : null;
		};
		const width = async () => (await dock())?.width;

		// The layout applies a requested size a moment after the call returns.
		const settledWidth = async (want) => {
			await until(async () => near(await width(), want), { timeoutMs: 5000, everyMs: 100 });
			await new Promise((res) => setTimeout(res, 500));
			return width();
		};

		// The width once it has stopped changing.
		const stableWidth = async () => {
			let last = -1;
			await until(async () => { const w = await width(); const same = w === last; last = w; return same; }, { timeoutMs: 10000, everyMs: 400 });
			return last;
		};

		// What the Streamlabs page does to restore a dock; hidden first is how it finds a closed one.
		const restore = async (w, h, { hidden }) => {
			if (hidden) await ctx.cdp.call("dock_toggleDockVisibility", NAME, false);
			await ctx.cdp.call("dock_setArea", NAME, RIGHT);
			await ctx.cdp.call("dock_resize", NAME, w, h);
			await ctx.cdp.call("dock_toggleDockVisibility", NAME, true);
		};

		// A small main window on every machine, so the narrow case CI runs is the one run locally.
		if (ctx.obs?.pid) {
			const title = windowList(ctx.workDir, ctx.obs.pid).find((w) => w.title.startsWith("OBS "))?.title;
			if (title) resizeWindow(ctx.workDir, title, WINDOW_WIDTH, WINDOW_HEIGHT, ctx.obs.pid);
		}

		await r.step("a dock is created and shown docked on the right", async () => {
			const made = await ctx.cdp.call("dock_newBrowserDock", "Dock geometry", `${ctx.observer.origin}/_harness/inpage.js`, NAME);
			if (made.error) return made.error;
			const placed = await ctx.cdp.call("dock_setArea", NAME, RIGHT);
			if (placed.error) return placed.error;
			await ctx.cdp.call("dock_toggleDockVisibility", NAME, true);
			const d = await until(async () => { const x = await dock(); return x?.visible && !x.floating && x; }, { timeoutMs: 10000 });
			if (!d) return (await dock())?.visible ? "the dock is floating" : "the dock never became visible";
		});

		// What a right-area dock may take beside the central widget depends on the window and the other docks, so targets come from the room measured below.
		let hiddenTarget, visibleTarget;

		await r.step("restoring a hidden narrow dock takes effect", async () => {
			// How far this layout lets the dock grow: ask for far more than fits and see where it stops.
			await restore(4000, 0, { hidden: false });
			const most = await stableWidth();
			r.info("widest the layout allows", String(most));
			await restore(NARROW, 0, { hidden: false });
			const narrow = await settledWidth(NARROW);
			r.info("width after narrowing", String(narrow));
			const win = await ctx.cdp.call("qt_getMainWindowGeometry");
			const docks = (await ctx.cdp.call("dock_queryAll")).filter((d) => d.visible).map((d) => `${d.name}:${d.width}`);
			r.info("main window / visible docks", `${win.width}x${win.height}; ${docks.join(" ")}`);
			// A hidden dock gets less room than a visible one, so its target is the nearer.
			hiddenTarget = narrow + Math.round((most - narrow) * 0.25);
			if (hiddenTarget - narrow <= 2 * TOLERANCE) return `the dock only grew to ${most} when asked for 4000, too little to tell ${hiddenTarget} from the narrowed ${narrow}`;
			visibleTarget = narrow + Math.round((most - narrow) * 0.7);
			await restore(hiddenTarget, (await dock()).height, { hidden: true });
			const got = await settledWidth(hiddenTarget);
			r.info("width after hidden restore", `${got} (asked ${hiddenTarget})`);
			if (!near(got, hiddenTarget)) return `expected ~${hiddenTarget}, got ${got}`;
		});

		await r.step("restoring a visible dock takes effect", async () => {
			if (!visibleTarget) return "no target: the previous step did not get that far";
			await restore(visibleTarget, (await dock()).height, { hidden: false });
			const got = await settledWidth(visibleTarget);
			r.info("width after visible restore", `${got} (asked ${visibleTarget})`);
			if (!near(got, visibleTarget)) return `expected ~${visibleTarget}, got ${got}`;
		});

		if (!ctx.restart) {
			r.skip("the width survives a restart", "needs a launched OBS");
			return r.list;
		}

		const before = await width();
		r.info("width before close", String(before));

		const closed = await r.step("OBS closes like a user closing it, and starts again", async () => {
			ctx.say("closing OBS and starting it again on the same profile");
			await ctx.restart({ afterClose: () => ctx.say(`DockState after close: ${dockStateSummary(ctx.configDir)}`) });
		});
		if (closed.status !== "pass") return r.list;

		await r.step("the dock comes back at the width it had", async () => {
			const d = await until(() => dock(), { timeoutMs: 20000 });
			if (!d) return "the dock was not restored";
			const got = await settledWidth(before);
			r.info("width after relaunch", String(got));
			if (!near(got, before)) return `expected ~${before}, got ${got}`;
		});

		return r.list;
	},
};

function dockStateSummary(configDir) {
	const ini = readFileSync(join(configDir, "user.ini"), "utf8");
	const state = ini.match(/^DockState=(.*)$/m)?.[1] ?? "";
	const bytes = Buffer.from(state, "base64");
	return `${bytes.length} bytes, sha1 ${createHash("sha1").update(bytes).digest("hex").slice(0, 10)}`;
}
