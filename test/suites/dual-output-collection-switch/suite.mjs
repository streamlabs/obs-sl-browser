/*
 * Does a scene collection switch complete while the vertical canvas is showing a populated scene,
 * and while it is still fading out of one?
 *
 * Its own suite because a failure poisons the OBS session: a scene that outlives the switch makes
 * OBS leave saving disabled and swallow the CHANGED event, so nothing after it in the same run can
 * trust the canvas. Kept apart, a regression fails here and not in every suite behind it.
 *
 * Judged by state: the canvas has to come back within 15 s with collection_clear_failed false.
 * The OBS log is also checked for "Not all sources were cleared".
 *
 * Safety: scenes are created with a __slt_cs_ prefix, in collections that are the harness's
 * throwaway ones; the collection the run started in is selected again at the end.
 */

import { readFileSync } from "node:fs";
import { join } from "node:path";

import { rundirOf } from "../../harness/obs.mjs";
import { latestLog } from "../../harness/profile.mjs";
import { results, until } from "../../harness/suite.mjs";

const SETTLE_MS = 1500;

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

export default {
	name: "dual-output-collection-switch",
	description: "a collection switch with populated vertical scenes completes and the canvas re-attaches",
	collection: "DualOutput.json",
	timeoutMs: 180000,

	async run({ cdp, obs }) {
		const r = results();

		const state = () => cdp.call("dualoutput_getState");
		const attached = () => until(async () => (await state())?.available === true, { timeoutMs: 15000, everyMs: 100 });

		const ready = await until(async () => (await state())?.available === true && (await cdp.call("obs_enum_scenes"))?.length > 0, { timeoutMs: 30000, everyMs: 250 });
		if (!ready) {
			r.fail("the scene collection and vertical canvas loaded", `not ready after 30 s: ${JSON.stringify(await state()).slice(0, 200)}`);
			return r.list;
		}

		const original = (await cdp.call("obs_get_current_scene_collection")).name;
		// restored at the end, so a --no-launch run leaves that collection as it was
		const originalState = await state();

		// Two color inputs in a vertical scene, which becomes the canvas's active scene
		const populate = async (scene, tag) => {
			await cdp.call("obs_create_scene", scene, "vertical");

			for (const n of [`${tag}1`, `${tag}2`])
			{
				const created = await cdp.call("obs_source_create_detached", "color_source_v3", n, "{}", "slt");
				if (typeof created.uuid !== "string") return `create ${n}: ${JSON.stringify(created)}`;

				const added = await cdp.call("obs_scene_add", scene, n, "vertical");
				if (added?.error) return `add ${n}: ${JSON.stringify(added)}`;
			}
		};

		const switched = async (collection) => {
			await cdp.call("obs_add_scene_collection", collection);

			if (!(await attached())) return `the canvas did not re-attach in '${collection}': ${JSON.stringify(await state()).slice(0, 200)}`;
			if ((await state()).collection_clear_failed !== false) return `collection_clear_failed is ${JSON.stringify((await state()).collection_clear_failed)}`;
		};

		await r.step("dual output is on", async () => {
			if ((await state()).enabled !== true) await cdp.call("dualoutput_setEnabled", true);
			if ((await state()).enabled !== true) return "could not enable dual output";
		});

		await r.step("a collection switch away from a populated active vertical scene completes", async () => {
			const why = await populate("__slt_cs_live", "__slt_cs_a");
			if (why) return why;

			await cdp.call("obs_set_current_scene", "__slt_cs_live", "vertical");
			await sleep(SETTLE_MS);

			await cdp.call("dualoutput_setCanvasSize", 720, 1280);
			await cdp.call("dualoutput_setOutputMode", "enhanced_broadcasting");

			const before = await state();
			if (before.canvas.width !== 720 || before.output_mode !== "enhanced_broadcasting") return `could not move the settings off their defaults: ${JSON.stringify(before).slice(0, 200)}`;

			const failed = await switched("__slt_cs_a");
			if (failed) return failed;

			// a collection with no file inherits nothing but `enabled`
			const after = await state();
			if (after.canvas.width !== 1080 || after.canvas.height !== 1920) return `the canvas size was inherited: ${JSON.stringify(after.canvas)}`;
			if (after.output_mode !== "rtmp") return `the output mode was inherited: ${after.output_mode}`;
			if (after.enabled !== true) return "enabled did not carry over";
		});

		await r.step("a collection switch in the middle of a fade between vertical scenes completes", async () => {
			const why = await populate("__slt_cs_live", "__slt_cs_b");
			if (why) return why;

			await cdp.call("obs_create_scene", "__slt_cs_empty", "vertical");
			await cdp.call("obs_set_current_scene", "__slt_cs_live", "vertical");
			await sleep(SETTLE_MS);

			// not waited on: the switch has to land while the transition still holds both scenes
			await cdp.call("obs_set_current_scene", "__slt_cs_empty", "vertical");

			return switched("__slt_cs_b");
		});

		// OBS closes itself with a SourceLeak message when a source outlives the clear
		const log = latestLog(join(rundirOf(obs.exe), "config", "obs-studio", "logs"));

		if (log) r.check("the OBS log has no 'Not all sources were cleared'", !/Not all sources were cleared/.test(readFileSync(log, "utf8")), "a source outlived the collection clear");
		else r.skip("the OBS log has no 'Not all sources were cleared'", "no log file found");

		// a failed switch leaves the session unusable, so there is nothing to select back
		if ((await state())?.available === true && original)
		{
			await cdp.call("obs_set_current_scene_collection", original);

			if (await attached())
			{
				await cdp.call("dualoutput_setCanvasSize", originalState.canvas.width, originalState.canvas.height);
				await cdp.call("dualoutput_setOutputMode", originalState.output_mode);

				const restored = await state();
				r.check("the original collection's canvas size and output mode are restored",
					restored.canvas.width === originalState.canvas.width && restored.canvas.height === originalState.canvas.height && restored.output_mode === originalState.output_mode,
					JSON.stringify({ canvas: restored.canvas, output_mode: restored.output_mode }));
			}
		}

		return r.list;
	},
};
