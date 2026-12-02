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

const NAME = "slt-dock-geometry";
const RIGHT = 2;
const TOLERANCE = 6;

const near = (w, want) => Math.abs(w - want) <= TOLERANCE;

export default {
	name: "dock-geometry",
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

		// What the Streamlabs page does to restore a dock; hidden first is how it finds a closed one.
		const restore = async (w, h, { hidden }) => {
			if (hidden) await ctx.cdp.call("dock_toggleDockVisibility", NAME, false);
			await ctx.cdp.call("dock_setArea", NAME, RIGHT);
			await ctx.cdp.call("dock_resize", NAME, w, h);
			await ctx.cdp.call("dock_toggleDockVisibility", NAME, true);
		};

		await r.step("a dock is created and shown docked on the right", async () => {
			const made = await ctx.cdp.call("dock_newBrowserDock", "Dock geometry", `${ctx.observer.origin}/_harness/inpage.js`, NAME);
			if (made.error) return made.error;
			await ctx.cdp.call("dock_setArea", NAME, RIGHT);
			await ctx.cdp.call("dock_toggleDockVisibility", NAME, true);
			const d = await until(async () => { const x = await dock(); return x?.visible && x; }, { timeoutMs: 10000 });
			if (!d) return "the dock never became visible";
			if (d.floating) return "the dock is floating";
		});

		await r.step("restoring a hidden narrow dock to 380px takes effect", async () => {
			await restore(200, 0, { hidden: false });
			r.info("width after narrowing", String(await settledWidth(200)));
			await restore(380, (await dock()).height, { hidden: true });
			const got = await settledWidth(380);
			r.info("width after hidden restore", String(got));
			const win = await ctx.cdp.call("qt_getMainWindowGeometry");
			const docks = (await ctx.cdp.call("dock_queryAll")).filter((d) => d.visible).map((d) => `${d.name}:${d.width}`);
			r.info("main window / visible docks", `${win.width}x${win.height}; ${docks.join(" ")}`);
			if (!near(got, 380)) return `expected ~380, got ${got}`;
		});

		await r.step("restoring a visible dock to 330px takes effect", async () => {
			await restore(330, (await dock()).height, { hidden: false });
			const got = await settledWidth(330);
			r.info("width after visible restore", String(got));
			if (!near(got, 330)) return `expected ~330, got ${got}`;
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
