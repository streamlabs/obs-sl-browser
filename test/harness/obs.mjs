/*
 * Finding, starting and stopping OBS.
 *
 * The plugin's api only exists inside a running OBS, so every suite needs one. This is the
 * part none of them should be writing themselves.
 */

import { existsSync, readFileSync, writeFileSync, mkdirSync, rmSync } from "node:fs";
import { spawn, execFileSync } from "node:child_process";
import { dirname, join, resolve } from "node:path";
import { createServer } from "node:net";

import { windowList, closeWindow } from "./windows.mjs";

/** Blocks the thread. Needed in teardown, which runs from signal handlers and cannot await. */
export const sleepSync = (ms) => Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);
export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

export function alive(pid) {
	if (!pid) return false;
	try {
		process.kill(pid, 0);
		return true;
	} catch {
		return false;
	}
}

/** Every process descended from pid, found while their parent links still exist. */
function descendantsOf(pid) {
	if (!pid) return [];
	try {
		const out = execFileSync("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command",
			"Get-CimInstance Win32_Process | Select-Object ProcessId,ParentProcessId | ConvertTo-Json -Compress"],
			{ encoding: "utf8", timeout: 30000, windowsHide: true });
		const rows = [].concat(JSON.parse(out.trim()));
		const found = new Set([pid]);
		for (let grew = true; grew;) {
			grew = false;
			for (const p of rows) {
				if (found.has(p.ParentProcessId) && !found.has(p.ProcessId)) { found.add(p.ProcessId); grew = true; }
			}
		}
		found.delete(pid);
		return [...found];
	} catch {
		return [];
	}
}

/**
 * Wait for these processes to exit, then kill any that did not. Browser helpers can outlive
 * a gracefully closed obs64, out of reach of its process tree, and one still holding a file
 * in the config dir breaks the next suite's profile reset.
 */
function reap(pids, { waitMs = 10000 } = {}) {
	const deadline = Date.now() + waitMs;
	while (pids.some(alive) && Date.now() < deadline) sleepSync(250);
	for (const pid of pids.filter(alive)) {
		try { execFileSync("taskkill", ["/PID", String(pid), "/F"], { stdio: "ignore" }); } catch { /* gone */ }
	}
}

/**
 * Where obs64.exe is, in order of preference: what the caller passed, $OBS_EXE, then the
 * rundir CI\dev_build.ps1 produces - builds\obs-studio-<obs.ver>\build_x64\rundir\<config>.
 */
export function resolveObsExe({ repoRoot, explicit, config = "RelWithDebInfo" }) {
	if (explicit) return explicit;
	if (process.env.OBS_EXE) return process.env.OBS_EXE;

	let version;
	try {
		version = readFileSync(join(repoRoot, "obs.ver"), "utf8").trim();
	} catch {
		return null;
	}
	return join(repoRoot, "builds", `obs-studio-${version}`,
		"build_x64", "rundir", config, "bin", "64bit", "obs64.exe");
}

/** Path and start time (FILETIME) of a live process, or null. Start time tells a pid from its reuse. */
function processInfo(pid) {
	try {
		const out = execFileSync("powershell.exe", ["-NoProfile", "-Command",
			`$p = Get-Process -Id ${Number(pid)} -ErrorAction Stop; "$($p.Path)|$($p.StartTime.ToFileTimeUtc())"`],
		{ encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] }).trim();
		const [path, start] = out.split("|");
		return path && start ? { path, start } : null;
	} catch {
		return null;
	}
}

const samePath = (a, b) => resolve(a).toLowerCase() === resolve(b).toLowerCase();

/**
 * Kill the OBS a previous run recorded in pidFile, if that exact process is still alive. Matches
 * on pid, executable and start time: the developer runs this rundir by hand and has their own OBS.
 */
export function reapStaleObs({ pidFile, exe, say = () => {} }) {
	let rec;
	try {
		rec = JSON.parse(readFileSync(pidFile, "utf8"));
	} catch {
		return;
	}
	const info = alive(rec.pid) ? processInfo(rec.pid) : null;
	if (info && samePath(info.path, exe) && samePath(rec.exe, exe) && info.start === rec.start) {
		say(`killing OBS ${rec.pid} left behind by an earlier run`);
		try { execFileSync("taskkill", ["/PID", String(rec.pid), "/T", "/F"], { stdio: "ignore" }); } catch { /* gone */ }
	}
	rmSync(pidFile, { force: true });
}

/**
 * A detached watcher that kills OBS's tree once this process is gone without having stopped it
 * (a hard kill skips every handler). It exits by itself as soon as either process is gone.
 */
function spawnWatchdog(obsPid) {
	// HasExited as well as a failed lookup: a dead process another handle still references stays findable by pid.
	const script =
		"function Gone($p) { -not $p -or $p.HasExited }; " +
		`$n = Get-Process -Id ${process.pid} -ErrorAction SilentlyContinue; $o = Get-Process -Id ${obsPid} -ErrorAction SilentlyContinue; ` +
		"while (-not (Gone $n) -and -not (Gone $o)) { Start-Sleep -Seconds 1 }; " +
		"if ((Gone $n) -and -not (Gone $o)) { taskkill /PID $o.Id /T /F | Out-Null }";
	try {
		// Detached so it breaks away from any job object that dies with this process. Through cmd
		// because a console-less powershell exits without running its command.
		const w = spawn("cmd.exe", ["/d", "/c", "powershell.exe", "-NoProfile", "-NonInteractive", "-Command", script],
			{ detached: true, stdio: "ignore", windowsHide: true });
		w.once("error", () => {});
		w.unref();
		return w.pid;
	} catch {
		return null;
	}
}

/** The rundir root - the directory holding bin\, data\ and obs-plugins\ - for an obs64.exe. */
export function rundirOf(exe) {
	return join(dirname(exe), "..", "..");
}

/**
 * Check the path before anyone derives a rundir from it. A mistyped --obs would otherwise
 * have a config tree seeded next to it, somewhere the harness has no business writing,
 * before anything noticed the executable was not there.
 */
export function assertObsExe(exe) {
	if (!exe) throw new Error("could not work out where obs64.exe is. Pass --obs <path>.");
	if (!existsSync(exe)) {
		throw new Error(
			`obs64.exe not found at\n    ${exe}\n` +
			`Build it with  .\\CI\\dev_build.ps1 -Run  (once, so the rundir is populated), ` +
			`or pass --obs <path>.`);
	}
}

/** A port nothing is listening on right now. Racy by nature, but only against other processes. */
export function freePort() {
	return new Promise((resolve, reject) => {
		const s = createServer();
		s.once("error", reject);
		s.listen(0, "127.0.0.1", () => {
			const { port } = s.address();
			s.close(() => resolve(port));
		});
	});
}

export async function devtoolsUp(port) {
	try {
		const r = await fetch(`http://127.0.0.1:${port}/json/version`, { signal: AbortSignal.timeout(1200) });
		return r.ok ? r.json() : null;
	} catch {
		return null;
	}
}

/**
 * Start OBS and wait for its DevTools port.
 *
 * The flags are not optional:
 *   --portable            config lives in <rundir>\config, not the developer's real profile
 *   --disable-shutdown-check  a run ends by killing OBS, which is an unclean shutdown; without
 *                         this the next start stops on the safe-mode modal and looks hung
 *   --multi               don't argue with an OBS the developer already has open
 *   --disable-updater     no network on the critical path
 *   --minimize-to-tray    keeps the OBS window off the desktop; SL_PLUGIN_TEST_OFFSCREEN does the same for ours.
 *                         Left out for showObs: docks on a hidden main window never become visible
 */
export async function launchObs({ exe, pageUrl, collection, port, pidFile, showObs = false, timeoutMs = 120000, say = () => {}, onSpawn = () => {} }) {
	assertObsExe(exe);

	const args = ["--portable", "--disable-shutdown-check", "--multi", "--disable-updater"];
	if (!showObs) args.push("--minimize-to-tray");
	if (collection) args.push("--collection", collection);

	say(`starting ${exe}`);

	// "Exists but will not run" reaches us two different ways. On Windows a bad executable
	// format throws from spawn() itself; a failure discovered later - the file going away
	// after assertObsExe saw it, a permission denial - arrives as an "error" event, and an
	// "error" event with no listener is thrown, which would end the run rather than the suite.
	let child;
	try {
		child = spawn(exe, args, {
			cwd: dirname(exe), // OBS resolves data\, obs-plugins\ and its portable config relative to cwd
			// Tab windows may only load approved origins, so the harness's own is approved for the run
			env: { ...process.env, SL_PLUGIN_DEFAULT_URL: pageUrl, SL_PLUGIN_EMBED_ORIGINS: `http://localhost:${new URL(pageUrl).port}`, SL_PLUGIN_REMOTE_DEBUGGING_PORT: String(port), SL_PLUGIN_TEST_OFFSCREEN: "1", SL_PLUGIN_TEST_TAB_ORIGIN: new URL(pageUrl).origin, SL_PLUGIN_TEST_TAB_PROFILE_DELAY_MS: "8000", SL_PLUGIN_TEST_TAB_PROFILE_TIMEOUT_MS: "4000" },
			detached: true,
			stdio: "ignore",
		});
	} catch (e) {
		throw new Error(`could not start ${exe}: ${e.message}`);
	}

	let spawnError = null;
	child.once("error", (e) => { spawnError = e; });

	child.unref();

	let watchdogPid = null;
	if (child.pid) {
		watchdogPid = spawnWatchdog(child.pid);
		const info = processInfo(child.pid);
		if (pidFile && info) {
			mkdirSync(dirname(pidFile), { recursive: true });
			writeFileSync(pidFile, JSON.stringify({ pid: child.pid, exe, start: info.start }));
		}
	}

	const stopWatchdog = () => {
		if (watchdogPid && alive(watchdogPid)) {
			try { execFileSync("taskkill", ["/PID", String(watchdogPid), "/T", "/F"], { stdio: "ignore" }); } catch { /* gone */ }
		}
		watchdogPid = null;
	};

	const obs = {
		pid: child.pid,
		exe,
		/** Leave OBS running past this process (--keep-open): the watchdog would otherwise kill it. */
		release() { stopWatchdog(); },
		/** OBS has already exited on its own; drop the watchdog and the record without signalling a pid that may be reused. */
		exited() {
			this.pid = null;
			stopWatchdog();
			if (pidFile) rmSync(pidFile, { force: true });
		},
		stop() {
			if (!this.pid) return;
			const pid = this.pid;
			this.pid = null;
			const helpers = descendantsOf(pid);
			// No /F on the first pass: that sends WM_CLOSE so OBS saves and exits properly.
			try { execFileSync("taskkill", ["/PID", String(pid), "/T"], { stdio: "ignore", timeout: 15000 }); } catch { /* gone */ }
			for (let i = 0; i < 30 && alive(pid); i++) sleepSync(200);
			if (alive(pid)) {
				try { execFileSync("taskkill", ["/PID", String(pid), "/T", "/F"], { stdio: "ignore", timeout: 15000 }); } catch { /* gone */ }
			}
			reap(helpers);
			// The watchdog exits by itself once OBS is gone; this just doesn't wait a second for it.
			stopWatchdog();
			if (pidFile) rmSync(pidFile, { force: true });
		},
	};

	// Hand the caller a stoppable handle before the wait below, not after it. The child is
	// detached, so a Ctrl-C during the startup window would otherwise leave OBS running.
	onSpawn(obs);

	const deadline = Date.now() + timeoutMs;
	while (Date.now() < deadline) {
		if (spawnError) {
			obs.pid = null;
			throw new Error(`could not start ${exe}: ${spawnError.message}`);
		}
		const v = await devtoolsUp(port);
		if (v) {
			say(`devtools up on ${port} after ${Math.round((timeoutMs - (deadline - Date.now())) / 1000)}s`);
			return obs;
		}
		if (!alive(child.pid)) {
			obs.pid = null;
			throw new Error(
				"OBS exited before opening the DevTools port. Start it by hand to see why - " +
				"a crash-recovery or safe-mode dialog is the usual cause.");
		}
		await sleep(500);
	}
	obs.stop();
	throw new Error(
		`OBS did not open port ${port} within ${timeoutMs / 1000}s. ` +
		`It may be sitting on a dialog; start it by hand once, then retry.`);
}

/**
 * Close OBS the way a user does: post WM_CLOSE to its main window and wait for it to exit,
 * so it saves its config on the way out. stop() ends up in the same place but gives up
 * after six seconds and kills it.
 */
export async function closeObsLikeUser(obs, { workDir, timeoutMs = 60000 }) {
	const pid = obs.pid;
	const main = windowList(workDir, pid).find((w) => w.title.startsWith("OBS "));
	if (!main) throw new Error("OBS has no main window to close");
	const helpers = descendantsOf(pid);
	closeWindow(workDir, main.title, pid);

	const deadline = Date.now() + timeoutMs;
	while (alive(pid) && Date.now() < deadline) await sleep(250);
	if (alive(pid)) {
		obs.stop();
		throw new Error(`OBS did not exit within ${timeoutMs / 1000}s of its window being closed`);
	}
	obs.exited();
	reap(helpers);
}
