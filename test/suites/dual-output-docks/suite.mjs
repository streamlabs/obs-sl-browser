/*
 * Do the vertical docks keep their place when dual output is turned off and on again?
 *
 * Disabling hides the docks instead of deleting them, so OBS keeps their area, size and floating
 * state, and enabling shows the ones that were open. The checks run against the dock list the page
 * sees: across a disable and enable, across a switch to a collection where dual output is off, and
 * across an OBS restart that happens while it is off. Also: the docks start floating at a usable
 * size, and a dock closed with its X while docked is docked again after a restart.
 */

import { copyFileSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { results, until } from "../../harness/suite.mjs";
import { sleep } from "../../harness/obs.mjs";
import { closeWindow, windowTitles } from "../../harness/windows.mjs";

const PREVIEW = "sl-dual-output-dock";
const SCENES = "sl-dual-output-scenes-dock";
const SOURCES = "sl-dual-output-sources-dock";
const TRANSITIONS = "sl-dual-output-transitions-dock";
const IDS = [PREVIEW, SCENES, SOURCES, TRANSITIONS];
const STATS = "statsDock";
const CLOSE_WARNING = "Closing Dockable Window";
const FRESH_SIZE = { [PREVIEW]: [360, 700], [SCENES]: [300, 400], [SOURCES]: [300, 400], [TRANSITIONS]: [300, 200] };
const LEFT = 1;
const RIGHT = 2;
const BOTTOM = 8;
const TOLERANCE = 6;
const SETTLE_MS = 800;
const OTHER = "SLT Docks B";

const near = (a, b) => Math.abs(a - b) <= TOLERANCE;

export default {
	name: "dual-output-docks",
	showObs: true,
	description: "the vertical docks keep their layout across disable/enable, collection switches and restarts",
	collection: "DualOutputDocks.json",
	timeoutMs: 300000,

	async run(ctx) {
		const r = results();

		// ctx.cdp is replaced by ctx.restart(), so it is read through ctx every time.
		const call = (...args) => ctx.cdp.call(...args);
		const state = () => call("dualoutput_getState");
		const setEnabled = async (on) => (await call("dualoutput_setEnabled", on))?.error;

		const listed = async () => {
			const docks = await call("dock_queryAll");
			return Array.isArray(docks) ? docks.filter((d) => IDS.includes(d.name)) : [];
		};

		const listedAll = async () => {
			const docks = await call("dock_queryAll");
			return Array.isArray(docks) ? docks : [];
		};

		// dock_queryAll subtracts the main window's screen position from every dock, so a restart that
		// moves or resizes the window would look like every dock moved. Undone here: a floating dock is
		// kept on screen coordinates, a docked one as its gap to the nearer edge of the window.
		const snapshot = async () => {
			const win = await call("qt_getMainWindowGeometry");
			const out = {};
			for (const d of await listed()) {
				let x = d.x + win.x;
				let y = d.y + win.y;
				let edgeX = "", edgeY = "";
				if (!d.floating) {
					const gapRight = win.width - x - d.width;
					const gapBottom = win.height - y - d.height;
					edgeX = gapRight < x ? "right" : "left";
					edgeY = gapBottom < y ? "bottom" : "top";
					if (edgeX === "right") x = gapRight;
					if (edgeY === "bottom") y = gapBottom;
				}
				out[d.name] = { visible: d.visible, floating: d.floating, edgeX, edgeY, x, y, width: d.width, height: d.height };
			}
			return out;
		};

		const diff = (want, got, { vertical = true } = {}) => {
			const bad = [];
			for (const id of IDS) {
				const a = want[id];
				const b = got[id];
				if (!a || !b) { bad.push(`${id}: ${a ? "missing now" : "missing before"}`); continue; }
				if (a.visible !== b.visible || a.floating !== b.floating) bad.push(`${id}: visible/floating ${a.visible}/${a.floating} -> ${b.visible}/${b.floating}`);
				else if (a.visible && (a.edgeX !== b.edgeX || (vertical && a.edgeY !== b.edgeY))) bad.push(`${id}: docked ${a.edgeX}/${a.edgeY} -> ${b.edgeX}/${b.edgeY}`);
				else if (a.visible && !(vertical ? ["x", "y", "width", "height"] : ["x", "width"]).every((k) => near(a[k], b[k]))) bad.push(`${id}: ${a.x},${a.y} ${a.width}x${a.height} -> ${b.x},${b.y} ${b.width}x${b.height}`);
			}
			return bad;
		};

		const attached = () => until(async () => (await state())?.available === true, { timeoutMs: 15000, everyMs: 100 });

		const allHidden = async () => {
			const s = await snapshot();
			return IDS.every((id) => s[id] && !s[id].visible);
		};

		const settled = async (want, options) => {
			await until(async () => diff(want, await snapshot(), options).length === 0, { timeoutMs: 5000, everyMs: 200 });
			await sleep(400);
			return diff(want, await snapshot(), options);
		};

		const switchTo = async (name) => {
			await call("obs_set_current_scene_collection", name);
			await sleep(SETTLE_MS);
			if (!(await attached())) return `the canvas did not attach in '${name}'`;
			if ((await call("obs_get_current_scene_collection")).name !== name) return `still not in '${name}'`;
		};

		const ready = await until(async () => (await state())?.available === true && (await state()).enabled === true && (await listed()).length === IDS.length, { timeoutMs: 30000, everyMs: 250 });
		if (!ready) {
			r.fail("dual output is enabled and all four docks exist", `not ready after 30 s: ${JSON.stringify(await state()).slice(0, 200)} / ${JSON.stringify(await snapshot()).slice(0, 300)}`);
			return r.list;
		}

		const original = (await call("obs_get_current_scene_collection")).name;
		let s0;

		await r.step("on a fresh profile the docks wait floating at a usable size, cascaded", async () => {
			const s = await snapshot();
			r.info("fresh placement", JSON.stringify(s));
			const bad = [];
			for (const id of IDS) {
				const d = s[id];
				const [w, h] = FRESH_SIZE[id];
				if (!d.floating) bad.push(`${id} is docked`);
				// The preview's height is capped at 90% of the screen.
				else if (!near(d.width, w) || (id === PREVIEW ? d.height < 400 || d.height > h + TOLERANCE : !near(d.height, h))) bad.push(`${id} is ${d.width}x${d.height}, want ${w}x${h}`);
			}
			const corners = new Set(IDS.map((id) => `${s[id].x},${s[id].y}`));
			if (corners.size !== IDS.length) bad.push("two docks share a position");
			if (bad.length) return bad.join("; ");
		});

		await r.step("a non-default layout is arranged", async () => {
			await call("dock_setArea", PREVIEW, RIGHT);
			await call("dock_setArea", SCENES, LEFT);
			await call("dock_setArea", TRANSITIONS, BOTTOM);
			for (const id of IDS) await call("dock_toggleDockVisibility", id, true);
			await sleep(SETTLE_MS);
			// stands in for the user closing it
			await call("dock_toggleDockVisibility", TRANSITIONS, false);
			await sleep(SETTLE_MS);
			s0 = await snapshot();
			r.info("layout", JSON.stringify(s0));
			const open = IDS.filter((id) => s0[id]?.visible);
			if (open.length !== 3 || s0[TRANSITIONS]?.visible) return `expected preview, scenes and sources open and transitions closed, got open: ${open.join(", ")}`;
			if (s0[PREVIEW].floating || s0[SCENES].floating) return "preview or scenes is floating, so the area was not applied";
		});
		if (!s0) return r.list;

		await r.step("disabling hides the docks and keeps them listed", async () => {
			const off = await setEnabled(false);
			if (off) return `setEnabled(false): ${off}`;
			const s = await snapshot();
			const missing = IDS.filter((id) => !s[id]);
			if (missing.length) return `no longer listed: ${missing.join(", ")}`;
			if (!(await allHidden())) return `still visible: ${JSON.stringify(s)}`;
		});

		await r.step("a dock cannot be shown while disabled", async () => {
			await call("dock_toggleDockVisibility", PREVIEW, true);
			const hidden = await until(async () => (await snapshot())[PREVIEW]?.visible === false, { timeoutMs: 2000, everyMs: 100 });
			if (!hidden) return "the preview dock stayed visible";
		});

		await r.step("enabling puts the docks back where they were", async () => {
			const on = await setEnabled(true);
			if (on) return `setEnabled(true): ${on}`;
			const bad = await settled(s0);
			if (bad.length) return bad.join("; ");
		});

		await r.step("a collection where dual output is off hides the docks, and the layout returns with the first", async () => {
			try
			{
				await call("obs_add_scene_collection", OTHER);
				await sleep(SETTLE_MS);
				if (!(await attached())) return "the canvas did not attach in the new collection";

				await setEnabled(false);
				if (!(await allHidden())) return "the docks are visible in the disabled collection";

				for (let round = 1; round <= 2; round++)
				{
					let why = await switchTo(original);
					if (why) return `round ${round}: ${why}`;
					const bad = await settled(s0);
					if (bad.length) return `round ${round}: back in '${original}': ${bad.join("; ")}`;

					why = await switchTo(OTHER);
					if (why) return `round ${round}: ${why}`;
					if (!(await allHidden())) return `round ${round}: the docks are visible in the disabled collection`;
				}
			}
			finally
			{
				if ((await call("obs_get_current_scene_collection")).name !== original) await switchTo(original);
			}
		});

		if (!ctx.restart) {
			r.skip("the layout survives a restart while disabled", "needs a launched OBS");
			return r.list;
		}

		await r.step("a restart while disabled keeps the docks hidden, and enabling restores the layout", async () => {
			const off = await setEnabled(false);
			if (off) return `setEnabled(false): ${off}`;
			if (!(await allHidden())) return "the docks are visible after disabling";

			let remembered = "";
			ctx.say("closing OBS and starting it again on the same profile");
			await ctx.restart({ afterClose: () => { remembered = rememberedDocks(ctx.configDir); } });
			r.info("DocksToRestore after close", remembered || "(none)");
			if (!remembered) return "no DocksToRestore was saved while disabled";

			const up = await until(async () => (await state())?.available === true && (await listed()).length === IDS.length, { timeoutMs: 30000, everyMs: 250 });
			if (!up) return `after relaunch: ${JSON.stringify(await state()).slice(0, 200)} / ${Object.keys(await snapshot()).join(", ")}`;
			await sleep(SETTLE_MS);
			if ((await state()).enabled !== false) return "dual output came back enabled";
			if (!(await allHidden())) return `docks visible after relaunch: ${JSON.stringify(await snapshot())}`;

			const on = await setEnabled(true);
			if (on) return `setEnabled(true): ${on}`;
			// OBS moves a dock vertically when it is shown after a restart that closed it hidden, with or without this feature, so only the rest is compared.
			const bad = await settled(s0, { vertical: false });
			if (bad.length) return bad.join("; ");
		});

		await r.step("a dock closed with its X while docked comes back docked after a restart", async () => {
			const one = async (id) => (await listedAll()).find((d) => d.name === id);
			const pid = () => ctx.obs?.pid ?? 0;
			const dismissCloseWarning = async () => {
				for (let i = 0; i < 10 && windowTitles(ctx.workDir, pid()).includes(CLOSE_WARNING); i++) {
					closeWindow(ctx.workDir, CLOSE_WARNING, pid());
					await sleep(200);
				}
			};

			// Qt only records a dock as closed when close() hid it, and only a floating dock has a native X to post WM_CLOSE to.
			// So close it floating, then dock it while hidden: what is saved is the same as a docked dock closed with its X.
			const closeThenDock = async (id, title) => {
				await call("dock_toggleDockVisibility", id, true);
				const d = await until(async () => { const x = await one(id); return x?.visible && x; }, { timeoutMs: 5000, everyMs: 100 });
				if (!d?.floating) return `${id} is not floating, so it has no X to close`;
				await sleep(SETTLE_MS);
				if (!closeWindow(ctx.workDir, title, pid())) return `no window titled '${title}'`;
				if (!(await until(async () => (await one(id))?.visible === false, { timeoutMs: 5000, everyMs: 100 }))) return `${id} did not close`;
				await sleep(500);
				await dismissCloseWarning();
				await call("dock_setArea", id, BOTTOM);
				await sleep(SETTLE_MS);
				const after = await one(id);
				if (after?.visible || after?.floating) return `${id} after docking it hidden: ${JSON.stringify(after)}`;
			};

			// OBS's stats dock is the control: closable, made floating before DockState is applied like every plugin dock, and never touched by dual output.
			let why = await closeThenDock(STATS, "Stats");
			if (why) return `control: ${why}`;
			why = await closeThenDock(SOURCES, "Vertical Sources");
			if (why) return why;

			const off = await setEnabled(false);
			if (off) return `setEnabled(false): ${off}`;

			ctx.say("closing OBS with the sources and stats docks closed while docked, and dual output off");
			await ctx.restart({ afterClose: () => copyFileSync(join(ctx.configDir, "user.ini"), join(ctx.workDir, "user-closed-dock.ini")) });

			const up = await until(async () => (await state())?.available === true && (await listed()).length === IDS.length, { timeoutMs: 30000, everyMs: 250 });
			if (!up) return "dual output did not come back after the restart";
			await sleep(SETTLE_MS);
			await dismissCloseWarning();

			const on = await setEnabled(true);
			if (on) return `setEnabled(true): ${on}`;
			await sleep(SETTLE_MS);
			if ((await one(SOURCES))?.visible) return "the closed sources dock reopened on enable";

			await call("dock_toggleDockVisibility", STATS, true);
			await call("dock_toggleDockVisibility", SOURCES, true);
			await sleep(SETTLE_MS * 2);
			const stats = await one(STATS);
			const sources = await one(SOURCES);
			r.info("shown after the restart", JSON.stringify({ stats, sources }));
			// Stock OBS/Qt, left alone: SlDualController::setUpDockFrame works around it for the vertical docks only.
			r.info("control: OBS's stats dock", stats?.floating ? `came back floating at ${stats.width}x${stats.height}` : "came back docked");

			if (!sources?.visible) return "the sources dock did not show";
			if (sources.floating) return `the sources dock came back floating at ${sources.width}x${sources.height}`;
		});

		return r.list;
	},
};

function rememberedDocks(configDir) {
	const ini = readFileSync(join(configDir, "user.ini"), "utf8");
	return ini.match(/^\[SlDualOutput\][^[]*?^DocksToRestore=(.*)$/ms)?.[1]?.trim() ?? "";
}