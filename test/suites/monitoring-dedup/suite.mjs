/*
 * Does OBS survive destroying the "Audio Output Capture" source that libobs is using to deduplicate
 * monitored audio, both while it runs and while it closes with that source in the scene?
 *
 * libobs keeps an unreferenced pointer to that source and clears it from a task on the audio thread,
 * after the source has already been freed. The plugin clears it itself and waits for the audio thread before the free.
 *
 * Judged by survival: OBS has to answer after every create/destroy, exit when asked to close, and
 * leave nothing in its crashes directory. The OBS log must also show the deduplication being applied.
 *
 * Needs an audio device. The monitoring device is "default", so a runner with none cannot apply it.
 *
 * SLB_DEDUP_CREATES and SLB_DEDUP_RESTARTS set the iteration counts (300 and 20).
 */

import { existsSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import { join } from "node:path";

import { alive, rundirOf } from "../../harness/obs.mjs";
import { latestLog } from "../../harness/profile.mjs";
import { results, until } from "../../harness/suite.mjs";

const CREATES = Number(process.env.SLB_DEDUP_CREATES ?? 300);
const RESTARTS = Number(process.env.SLB_DEDUP_RESTARTS ?? 20);

const APPLIED = "Deduplication logic is being applied";
const CAPTURE = JSON.stringify({ device_id: "default" });

// two seconds of a quiet 440 Hz tone, 16-bit mono PCM
function tone() {
	const rate = 44100;
	const samples = rate * 2;
	const buf = Buffer.alloc(44 + samples * 2);
	buf.write("RIFF", 0);
	buf.writeUInt32LE(36 + samples * 2, 4);
	buf.write("WAVEfmt ", 8);
	buf.writeUInt32LE(16, 16);
	buf.writeUInt16LE(1, 20);
	buf.writeUInt16LE(1, 22);
	buf.writeUInt32LE(rate, 24);
	buf.writeUInt32LE(rate * 2, 28);
	buf.writeUInt16LE(2, 32);
	buf.writeUInt16LE(16, 34);
	buf.write("data", 36);
	buf.writeUInt32LE(samples * 2, 40);
	for (let i = 0; i < samples; i++) buf.writeInt16LE(Math.round(Math.sin((2 * Math.PI * 440 * i) / rate) * 3000), 44 + i * 2);
	return buf;
}

const input = (id, name, settings, monitoring) => ({
	id,
	versioned_id: id,
	name,
	settings,
	enabled: true,
	muted: false,
	volume: 1.0,
	flags: 0,
	mixers: 255,
	sync: 0,
	monitoring_type: monitoring,
	balance: 0.5,
	hotkeys: {},
	private_settings: {},
});

const item = (name, id) => ({ name, visible: true, locked: false, id, pos: { x: 0, y: 0 }, scale: { x: 1, y: 1 }, align: 5 });

function collectionWith(base, wav) {
	const collection = JSON.parse(base);
	const scene = collection.sources[0];

	scene.settings.items = [item("Loop", 1), item("Capture", 2)];
	scene.settings.id_counter = 2;
	collection.sources.push(
		input("ffmpeg_source", "Loop", { local_file: wav, is_local_file: true, looping: true, close_when_inactive: false, hw_decode: false }, 2),
		input("wasapi_output_capture", "Capture", { device_id: "default" }, 0),
	);

	return JSON.stringify(collection, null, 2);
}

const crashFiles = (configDir) => {
	const dir = join(configDir, "crashes");
	return existsSync(dir) ? readdirSync(dir) : [];
};

const logText = (configDir) => {
	const log = latestLog(join(configDir, "logs"));
	return log ? readFileSync(log, "utf8") : "";
};

export default {
	name: "monitoring-dedup",
	description: "destroying the monitoring deduplication source, live and at shutdown, does not crash OBS",
	collection: "collection.json",
	timeoutMs: 3600000,

	async run(ctx) {
		const r = results();
		const { workDir, configDir, dir } = ctx;

		if (!ctx.restart) {
			r.skip("the deduplication source survives destruction", "needs a launched OBS");
			return r.list;
		}

		const wav = join(workDir, "tone.wav");
		writeFileSync(wav, tone());

		const base = readFileSync(join(dir, "collection.json"), "utf8");
		const profileIni = join(configDir, "basic", "profiles", "SLTest", "basic.ini");

		// OBS reads the monitoring device and the collection at startup, so both are installed while it is down
		const install = () => {
			mkdirSync(join(configDir, "basic", "scenes"), { recursive: true });
			writeFileSync(join(configDir, "basic", "scenes", "collection.json"), collectionWith(base, wav));
			writeFileSync(profileIni, `${readFileSync(profileIni, "utf8")}\n[Audio]\nMonitoringDeviceId=default\nMonitoringDeviceName=Default\n`);
		};

		await ctx.restart({ afterClose: install });

		const ready = await until(async () => (await ctx.cdp.call("obs_enum_scenes"))?.length > 0, { timeoutMs: 60000, everyMs: 500 });
		if (!ready) {
			r.fail("obs came back up with the monitored fixture", "no scenes after 60 s");
			return r.list;
		}

		await r.step("the log shows the deduplication being applied", async () => {
			if (!(await until(() => logText(configDir).includes(APPLIED), { timeoutMs: 30000, everyMs: 500 }))) return `no '${APPLIED}' in the OBS log`;
		});

		const surviving = (name) => alive(ctx.obs.pid) || `OBS died during ${name}`;

		await r.step(`${CREATES} live create/destroy cycles of an Audio Output Capture on the monitoring device`, async () => {
			const applied = () => logText(configDir).split(APPLIED).length - 1;
			const before = applied();

			for (let i = 0; i < CREATES; i++)
			{
				const name = `DedupCap${i}`;
				const created = await ctx.cdp.call("obs_source_create_detached", "wasapi_output_capture", name, CAPTURE, "dedup");
				if (typeof created?.uuid !== "string") return `create ${name}: ${JSON.stringify(created)}`;

				const destroyed = await ctx.cdp.call("obs_source_destroy", name);
				if (destroyed?.error) return `destroy ${name}: ${destroyed.error}`;

				const gone = await until(async () => !(await ctx.cdp.call("obs_query_all_sources")).some((s) => s.name === name), { timeoutMs: 10000, everyMs: 50 });
				if (!gone) return `${name} still listed 10 s after destroy`;

				if (i % 25 === 0 && alive(ctx.obs.pid) === false) return `OBS died at cycle ${i}`;
			}

			const gained = applied() - before;
			r.info("deduplication applied during the cycles", String(gained));
			if (gained <= 0) return "no deduplication was applied during the cycles, so the stress test exercised nothing";
			const registered = logText(configDir).split(/\r?\n/).filter((l) => /source DedupCap\d+ is also used/.test(l)).length;
			if (registered === 0) return "no DedupCap source registered for deduplication";
			r.info("DedupCap sources that registered", String(registered));
			const ok = surviving("the cycles");
			if (typeof ok === "string") return ok;
			if (crashFiles(configDir).length) return `crashes: ${crashFiles(configDir).join(", ")}`;
		});

		for (let i = 1; i <= RESTARTS; i++)
		{
			const ok = await r.step(`close ${i} of ${RESTARTS} with the deduplication source in the scene`, async () => {
				const before = crashFiles(configDir).length;
				await ctx.restart();
				if (crashFiles(configDir).length !== before) return `crashes: ${crashFiles(configDir).join(", ")}`;
				if (!(await until(async () => (await ctx.cdp.call("obs_enum_scenes"))?.length > 0, { timeoutMs: 60000, everyMs: 500 }))) return "OBS did not come back";
			});

			if (ok.status !== "pass") break;
		}

		return r.list;
	},
};
