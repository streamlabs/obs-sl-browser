/*
 * Who is holding a file open.
 *
 * A wipe of the config dir that fails with EBUSY says nothing about the culprit, and on a CI
 * runner there is nobody to ask. The Restart Manager is what Explorer uses for "this file is in
 * use by ...", so it names the processes; any process running out of the rundir is listed too,
 * since a leftover from an earlier launch is the usual suspect. Windows PowerShell, as in
 * windows.mjs, so nothing needs installing.
 */

import { execFileSync } from "node:child_process";
import { mkdtempSync, readdirSync, statSync, writeFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";

const MAX_FILES = 200;

const SCRIPT = `
param([string]$ListFile, [string]$Rundir)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class SltRestartManager {
	[StructLayout(LayoutKind.Sequential)] struct FileTime { public uint Low, High; }
	[StructLayout(LayoutKind.Sequential)] struct UniqueProcess { public uint Pid; public FileTime Start; }
	[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct ProcessInfo {
		public UniqueProcess Process;
		[MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)] public string AppName;
		[MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)] public string ServiceShortName;
		public uint ApplicationType;
		public uint AppStatus;
		public uint TSSessionId;
		[MarshalAs(UnmanagedType.Bool)] public bool Restartable;
	}
	[DllImport("rstrtmgr.dll", CharSet = CharSet.Unicode)] static extern int RmStartSession(out uint h, int flags, System.Text.StringBuilder key);
	[DllImport("rstrtmgr.dll")] static extern int RmEndSession(uint h);
	[DllImport("rstrtmgr.dll", CharSet = CharSet.Unicode)] static extern int RmRegisterResources(uint h, uint nFiles, string[] files, uint nApps, IntPtr apps, uint nServices, IntPtr services);
	[DllImport("rstrtmgr.dll")] static extern int RmGetList(uint h, out uint needed, ref uint count, [In, Out] ProcessInfo[] info, out uint reasons);
	public static List<uint> Holders(string[] files) {
		var pids = new List<uint>();
		uint h;
		int rc = RmStartSession(out h, 0, new System.Text.StringBuilder(33));
		if (rc != 0) throw new Exception("RmStartSession " + rc);
		try {
			rc = RmRegisterResources(h, (uint)files.Length, files, 0, IntPtr.Zero, 0, IntPtr.Zero);
			if (rc != 0) throw new Exception("RmRegisterResources " + rc);
			uint needed = 0, count = 0, reasons;
			rc = RmGetList(h, out needed, ref count, null, out reasons);
			for (int attempt = 0; rc == 234 && attempt < 5; attempt++) { // ERROR_MORE_DATA
				var info = new ProcessInfo[needed];
				count = needed;
				rc = RmGetList(h, out needed, ref count, info, out reasons);
				if (rc == 0) for (int i = 0; i < count; i++) pids.Add(info[i].Process.Pid);
			}
			if (rc != 0) throw new Exception("RmGetList " + rc);
		} finally { RmEndSession(h); }
		return pids;
	}
}
"@
$files = @(Get-Content -LiteralPath $ListFile -Encoding UTF8 | Where-Object { $_ })
$procs = @{}
foreach ($p in Get-CimInstance Win32_Process) { $procs[[uint32]$p.ProcessId] = $p }
$holders = @()
$error_ = $null
try { $holders = @([SltRestartManager]::Holders($files)) } catch { $error_ = $_.Exception.Message }
function Describe($id) {
	$p = $procs[[uint32]$id]
	if ($p) { @{ pid = [int]$id; name = $p.Name; path = [string]$p.ExecutablePath } } else { @{ pid = [int]$id; name = ''; path = '' } }
}
$underRundir = @()
if ($Rundir) {
	$prefix = $Rundir.TrimEnd('\\') + '\\'
	$underRundir = @($procs.Values | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) } | ForEach-Object { Describe $_.ProcessId })
}
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
ConvertTo-Json -Compress -Depth 4 -InputObject @{ holders = @($holders | ForEach-Object { Describe $_ }); underRundir = $underRundir; error = $error_ }
`;

/** Every file under path, or the path itself if it is a file; capped, since one hit is enough to name a holder. */
function filesUnder(path, out = []) {
	if (out.length >= MAX_FILES) return out;
	let st;
	try { st = statSync(path); } catch { return out; }
	if (!st.isDirectory()) { out.push(path); return out; }
	let names = [];
	try { names = readdirSync(path); } catch { /* unreadable: nothing to register */ }
	for (const n of names) filesUnder(join(path, n), out);
	return out;
}

const fmt = (p) => `pid ${p.pid} ${p.name || "(exited)"}${p.path ? ` ${p.path}` : ""}`;

/**
 * A multi-line description of what holds `path` (a file, or a directory's files) open, and of
 * every process running out of `rundir`. Never throws: a diagnostic failing must not hide the
 * error it was asked about.
 */
export function describeHolders(path, rundir = "") {
	const scratch = mkdtempSync(join(tmpdir(), "slt-holders-"));
	try {
		const files = filesUnder(path);
		writeFileSync(join(scratch, "files.txt"), files.join("\n"), "utf8");
		writeFileSync(join(scratch, "holders.ps1"), SCRIPT);
		const out = execFileSync("powershell.exe",
			["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", join(scratch, "holders.ps1"), join(scratch, "files.txt"), rundir],
			{ encoding: "utf8", timeout: 30000, windowsHide: true });
		const r = JSON.parse(out.trim());
		const holders = [].concat(r.holders ?? []);
		const under = [].concat(r.underRundir ?? []);
		const lines = [];
		if (r.error) lines.push(`Restart Manager failed: ${r.error}`);
		else if (!holders.length) lines.push(`Restart Manager found no process holding ${path} (${files.length} file(s) checked)`);
		else lines.push(`held by:`, ...holders.map((p) => `  ${fmt(p)}`));
		if (rundir) lines.push(under.length ? `processes running from ${rundir}:` : `no process is running from ${rundir}`, ...under.map((p) => `  ${fmt(p)}`));
		return lines.join("\n");
	} catch (e) {
		return `could not determine what holds ${path}: ${e.message}`;
	} finally {
		rmSync(scratch, { recursive: true, force: true });
	}
}
