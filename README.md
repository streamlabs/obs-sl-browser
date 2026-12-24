## Dev Notes

Defining SL_PLUGIN_DEFAULT_URL as an env variable will override the default URL loaded by the plugin's browser.

Test only: defining SL_PLUGIN_TEST_TAB_ORIGIN (scheme://host[:port]) adds that one origin to the ones `tabs_createWindow` and `tabs_loadUrl` accept, so the e2e harness can serve tab pages from its own http server. Nothing else widens the list, and it is unset in normal use.

Remote debugging is off by default. To debug the plugin's pages, set `SL_PLUGIN_REMOTE_DEBUGGING_PORT` to a port from 1024 to 65535 before launching OBS. In CMD, run `set "SL_PLUGIN_REMOTE_DEBUGGING_PORT=9223"` in the same window as `obs64.exe`; `setx` only affects future shells. Open `http://localhost:9223/json/list` to find the main page and each open app window, then use that page's DevTools link.

When the Windows UI watchdog detects a stall, it gives the bundled `sl-browser.exe` helper up to two seconds to capture a temporary UI-thread minidump before displaying the Force Close prompt. Force-close reports use the Sentry tag `crash_reason:ui_watchdog_force_close` and include the time the prompt was open. The initial snapshot is attached as `ui-freeze.dmp` when available. It is discarded when the user declines or the UI recovers.

On Windows, Streamlabs ties each crash report to the original exception thread and attempts one upload per crashing process. In stock OBS, the native crash handler runs before the Streamlabs upload. After the upload attempt, the crash path terminates the process with OBS's requested exit status and skips CRT and DLL teardown.

## Local Build Instructions

1. Build OBS (clone recursive).
2. Copy this project into the OBS `plugins` folder.
3. Update OBS plugin folder's `CMakeLists.txt`.
4. Run CMake configure/generate again.
5. Build the plugin.

## Windows CI Packages

The CI build stages four runtime files from `build_x64/plugins/obs-sl-browser/RelWithDebInfo`:
`sl-browser-plugin.dll`, `sl-browser.exe`, `sl-browser-page.exe`, and
`streamlabs-app-icon.png`. The `.lib`, `.exp`, and `.pdb` files in that build directory are not
installer payloads. CMake also stages files in OBS's `rundir`; that tree has a different layout
from the compiler output directory.

For an OBS 33 installer, select the OBS installation root (the directory containing
`bin/64bit/obs64.exe`). The installer places the DLL in `obs-plugins/64bit`, which OBS 33 still
scans for third-party plugins, and the two helpers and icon in `core/obs-browser`, beside CEF.
Older OBS installers continue to install the four files into the selected plugins directory.
The signed ZIP contains the four flat runtime files for the existing update pipeline; it is
not an OBS installation tree.

When OBS runs as administrator on Windows, the plugin starts `sl-browser.exe` with the
desktop user's standard token and OBS's `bin/64bit` working directory when available.

## Commits and PRs

- Merge changes that are intended to affect all version branches into `main`.
- To apply these changes to other version branches:
  - Checkout and update the local `main` branch.
  - Run `.\ci\rebase.ps1`.
 
## Building All Versions to AWS

- Run `./ci/start_builds.ps1` with a parameter for your GitHub PAT.

## Creating Internal Builds

To create internal builds, simply follow the publishing steps below and then stop after finishing 'Create Internal Meta'.

## Publishing

Always follow these steps in order

1. Rebase
2. Build All
3. Run 'Create Internal Meta' github action
4. Run 'Publish'

After publishing, the public metadata that defines which revision is the latest needs to be updated. See updater service readme.
