/*
 * Top-level windows, as the OS sees them.
 *
 * Window titles and the user closing a window are not visible from any page, so the tab
 * tests ask Windows directly: list the titles, or post the WM_CLOSE a user clicking the
 * close button would cause. Windows PowerShell, so nothing needs installing.
 */

import { execFileSync } from "node:child_process";
import { writeFileSync, mkdirSync } from "node:fs";
import { join } from "node:path";

const SCRIPT = `
param([string]$Action, [string]$Title, [int]$OwnerPid = 0, [int]$Width = 0, [int]$Height = 0)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @"
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class SltWindows {
	delegate bool EnumProc(IntPtr h, IntPtr l);
	[StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left, Top, Right, Bottom; }
	[DllImport("user32.dll")] static extern bool EnumWindows(EnumProc p, IntPtr l);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
	[DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
	[DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, out Rect r);
	[DllImport("user32.dll", SetLastError = true)] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);
	[DllImport("user32.dll")] static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
	[DllImport("user32.dll")] static extern bool ShowWindow(IntPtr h, int cmd);
	[DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int ht, uint flags);
	[DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
	[DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
	public static List<KeyValuePair<long, string>> All() {
		var list = new List<KeyValuePair<long, string>>();
		EnumWindows((h, l) => {
			var sb = new StringBuilder(512);
			GetWindowText(h, sb, sb.Capacity);
			if (sb.Length > 0) list.Add(new KeyValuePair<long, string>(h.ToInt64(), sb.ToString()));
			return true;
		}, IntPtr.Zero);
		return list;
	}
	public static uint OwnerOf(long h) {
		uint pid;
		GetWindowThreadProcessId(new IntPtr(h), out pid);
		return pid;
	}
	public static string ClassOf(long h) {
		var sb = new StringBuilder(256);
		GetClassName(new IntPtr(h), sb, sb.Capacity);
		return sb.ToString();
	}
	public static int[] ClientSize(long h) {
		// A DPI-unaware PowerShell caller would receive virtualized logical pixels.
		IntPtr previous = SetThreadDpiAwarenessContext(new IntPtr(-4));
		if (previous == IntPtr.Zero) throw new Exception("cannot set per-monitor DPI awareness: " + Marshal.GetLastWin32Error());
		try {
			Rect r;
			if (!GetClientRect(new IntPtr(h), out r)) return new int[] { 0, 0 };
			return new int[] { r.Right - r.Left, r.Bottom - r.Top };
		} finally {
			if (SetThreadDpiAwarenessContext(previous) == IntPtr.Zero)
				throw new Exception("cannot restore DPI awareness: " + Marshal.GetLastWin32Error());
		}
	}
	// A selection of the tray icon, as Qt's tray icon window receives it from the shell (WM_APP + 101, NIN_SELECT). The icon id is not exposed, so each small one is tried
	public static bool TrayClick(long h) {
		bool sent = false;
		for (int id = 0; id < 8; id++) sent |= PostMessage(new IntPtr(h), 0x8000 + 101, new IntPtr(id), new IntPtr(0x0400));
		return sent;
	}
	public static bool Close(long h) { return PostMessage(new IntPtr(h), 0x0010, IntPtr.Zero, IntPtr.Zero); }
	public static bool Resize(long h, int w, int ht) {
		IntPtr previous = SetThreadDpiAwarenessContext(new IntPtr(-4));
		if (previous == IntPtr.Zero) throw new Exception("cannot set per-monitor DPI awareness: " + Marshal.GetLastWin32Error());
		try {
			ShowWindow(new IntPtr(h), 9); // SW_RESTORE, in case it is maximized
			return SetWindowPos(new IntPtr(h), IntPtr.Zero, 0, 0, w, ht, 0x0004 | 0x0010); // SWP_NOZORDER | SWP_NOACTIVATE
		} finally {
			if (SetThreadDpiAwarenessContext(previous) == IntPtr.Zero)
				throw new Exception("cannot restore DPI awareness: " + Marshal.GetLastWin32Error());
		}
	}
}
"@
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$all = [SltWindows]::All()
# The plugin's windows belong to its sl-browser child, so the pid of obs also covers its descendants.
$owned = @{}
if ($OwnerPid -ne 0) {
	$owned[[uint32]$OwnerPid] = $true
	$procs = @(Get-CimInstance Win32_Process | Select-Object ProcessId, ParentProcessId, CreationDate)
	$started = @{}
	foreach ($p in $procs) { $started[[uint32]$p.ProcessId] = $p.CreationDate }
	# Windows reuses pids, so a process whose parent exited can name an unrelated newer one; a real child starts after its parent.
	do {
		$grew = $false
		foreach ($p in $procs) {
			$parent = [uint32]$p.ParentProcessId
			if ($owned.ContainsKey($parent) -and -not $owned.ContainsKey([uint32]$p.ProcessId) -and $p.CreationDate -ge $started[$parent]) { $owned[[uint32]$p.ProcessId] = $true; $grew = $true }
		}
	} while ($grew)
}
function Test-Owned($h) { $OwnerPid -eq 0 -or $owned.ContainsKey([uint32][SltWindows]::OwnerOf($h)) }
if ($Action -eq 'close') {
	$hit = $all | Where-Object { $_.Value -eq $Title -and (Test-Owned $_.Key) } | Select-Object -First 1
	if ($hit) { [void][SltWindows]::Close($hit.Key) }
	ConvertTo-Json -Compress -InputObject @{ closed = [bool]$hit }
} elseif ($Action -eq 'resize') {
	$hit = $all | Where-Object { $_.Value -eq $Title -and (Test-Owned $_.Key) } | Select-Object -First 1
	$done = $hit -and [SltWindows]::Resize($hit.Key, $Width, $Height)
	ConvertTo-Json -Compress -InputObject @{ resized = [bool]$done }
} elseif ($Action -eq 'tray-click') {
	$hit = $all | Where-Object { $_.Value -eq $Title -and [SltWindows]::OwnerOf($_.Key) -eq $OwnerPid } | Select-Object -First 1
	if ($hit) { [void][SltWindows]::TrayClick($hit.Key) }
	ConvertTo-Json -Compress -InputObject @{ found = [bool]$hit }
} elseif ($Action -eq 'client-size') {
	$hit = $all | Where-Object { $_.Value -eq $Title -and (Test-Owned $_.Key) } | Select-Object -First 1
	$size = if ($hit) { [SltWindows]::ClientSize($hit.Key) } else { @(0, 0) }
	ConvertTo-Json -Compress -InputObject @{ width = $size[0]; height = $size[1] }
} elseif ($Action -eq 'state') {
	$hit = $all | Where-Object { $_.Value -eq $Title -and (Test-Owned $_.Key) } | Select-Object -First 1
	$h = if ($hit) { [IntPtr]::new($hit.Key) } else { [IntPtr]::Zero }
	ConvertTo-Json -Compress -InputObject @{ found = [bool]$hit; visible = [bool]($hit -and [SltWindows]::IsWindowVisible($h)); minimized = [bool]($hit -and [SltWindows]::IsIconic($h)) }
} else {
	# One process snapshot per call: a lookup per window takes seconds on a busy desktop.
	$names = @{}
	foreach ($p in Get-Process) { $names[[uint32]$p.Id] = $p.ProcessName }
	$rows = @(foreach ($w in $all) {
		$owner = [SltWindows]::OwnerOf($w.Key)
		if (-not (Test-Owned $w.Key)) { continue }
		$name = $names[[uint32]$owner]
		@{ title = $w.Value; pid = [int]$owner; class = [SltWindows]::ClassOf($w.Key); process = if ($name) { $name } else { '' } }
	})
	ConvertTo-Json -Compress -InputObject $rows
}
`;

function run(workDir, args) {
	mkdirSync(workDir, { recursive: true });
	const scriptPath = join(workDir, "windows.ps1");
	writeFileSync(scriptPath, SCRIPT);
	const out = execFileSync("powershell.exe",
		["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", scriptPath, ...args],
		{ encoding: "utf8", timeout: 30000, windowsHide: true });
	return JSON.parse(out.trim());
}

/** {title, pid, class, process} for every top-level window that has a title, or only those of one process and its children. */
export function windowList(workDir, pid = 0) {
	const r = run(workDir, ["list", "", String(pid)]);
	return Array.isArray(r) ? r : [r];
}

/** The titles of every top-level window that has one, or only those of the process with this pid and its children. */
export function windowTitles(workDir, pid = 0) {
	return windowList(workDir, pid).map((w) => w.title);
}

/** One window as "title" (class, process pid), for failure messages. */
export function describeWindow(w) {
	return `"${w.title}" (${w.class}, ${w.process} ${w.pid})`;
}

/** Post WM_CLOSE to the first window with exactly this title, of this process or its children if a pid is given. True if there was one. */
export function closeWindow(workDir, title, pid = 0) {
	return run(workDir, ["close", title, String(pid)]).closed;
}

/** {found, visible, minimized} for the first window with exactly this title, of this process or its children if a pid is given. Hidden windows are found too. */
export function windowState(workDir, title, pid = 0) {
	return run(workDir, ["state", title, String(pid)]);
}

/** Sets the outer size, in physical pixels, of the first window with exactly this title, of this process or its children if a pid is given. True if there was one. */
export function resizeWindow(workDir, title, width, height, pid = 0) {
	return run(workDir, ["resize", title, String(pid), String(width), String(height)]).resized;
}

/** Clicks the tray icon of the process with this pid, which obs answers by showing or hiding its window. True if it has one. */
export function clickTrayIcon(workDir, pid) {
	return run(workDir, ["tray-click", "QTrayIconMessageWindow", String(pid)]).found;
}

/** Native client dimensions, in physical pixels, for a top-level window, of this process or its children if a pid is given. */
export function clientSize(workDir, title, pid = 0) {
	return run(workDir, ["client-size", title, String(pid)]);
}
