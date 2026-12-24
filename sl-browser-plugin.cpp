#include <obs.hpp>
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <obs-config.h>
#include <util\platform.h>
#include <util\util.hpp>

#include <Windows.h>
#include <stdio.h>
#include <string>
#include <filesystem>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include "GrpcPlugin.h"
#include "PluginJsHandler.h"
#include "ObsEvents.h"
#include "WebServer.h"
#include "ConsoleToggle.h"
#include "CrashHandler.h"
#include "QtGuiModifications.h"

#include <QMainWindow>
#include <QMenuBar>
#include <QMenu>
#include <QAction>
#include <QToolbar>

#include "sl-dual-output/SlDualOutput.hpp"

PROCESS_INFORMATION g_browserProcessInfo;
static std::thread g_browserWatchThread;
static std::atomic<bool> g_browserTerminating = false;

static bool get_token_user(HANDLE token, std::vector<BYTE> &buffer)
{
	DWORD required = 0;
	if (GetTokenInformation(token, TokenUser, nullptr, 0, &required))
	{
		SetLastError(ERROR_INVALID_DATA);
		return false;
	}
	if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !required)
		return false;

	buffer.resize(required);
	return GetTokenInformation(token, TokenUser, buffer.data(), required, &required);
}

using unique_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

static bool launch_browser_process(const std::wstring &process_path, const std::wstring &command_line, const std::wstring &working_dir, STARTUPINFOW &startup_info, DWORD &launch_error)
{
	const auto launch_with_obs_token = [&]() {
		std::wstring mutable_command_line = command_line;
		const BOOL started = CreateProcessW(process_path.c_str(), mutable_command_line.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, working_dir.c_str(), &startup_info, &g_browserProcessInfo);
		launch_error = started ? ERROR_SUCCESS : GetLastError();
		return !!started;
	};
	const auto fallback = [&](const char *step) {
		const DWORD error = GetLastError();
		blog(LOG_WARNING, "[SL_PLUGIN]: %s failed with error %lu; trying OBS token", step, error);
		return launch_with_obs_token();
	};

	HANDLE raw_process_token = nullptr;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_process_token))
		return fallback("OpenProcessToken");
	unique_handle process_token(raw_process_token, CloseHandle);

	TOKEN_ELEVATION elevation{};
	DWORD returned = 0;
	if (!GetTokenInformation(process_token.get(), TokenElevation, &elevation, sizeof(elevation), &returned))
		return fallback("Query OBS elevation");
	if (!elevation.TokenIsElevated)
		return launch_with_obs_token();

	DWORD shell_pid = 0;
	const HWND shell_window = GetShellWindow();
	if (!shell_window || !GetWindowThreadProcessId(shell_window, &shell_pid) || !shell_pid)
	{
		SetLastError(ERROR_NOT_FOUND);
		return fallback("Find desktop shell");
	}

	HANDLE raw_shell_process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, shell_pid);
	if (!raw_shell_process)
		return fallback("Open desktop shell");
	unique_handle shell_process(raw_shell_process, CloseHandle);

	HANDLE raw_shell_token = nullptr;
	if (!OpenProcessToken(shell_process.get(), TOKEN_QUERY | TOKEN_DUPLICATE, &raw_shell_token))
		return fallback("Open desktop shell token");
	unique_handle shell_token(raw_shell_token, CloseHandle);

	std::vector<BYTE> obs_user;
	std::vector<BYTE> shell_user;
	if (!get_token_user(process_token.get(), obs_user) || !get_token_user(shell_token.get(), shell_user))
		return fallback("Query token users");
	const auto *obs_token_user = reinterpret_cast<const TOKEN_USER *>(obs_user.data());
	const auto *shell_token_user = reinterpret_cast<const TOKEN_USER *>(shell_user.data());
	if (!EqualSid(obs_token_user->User.Sid, shell_token_user->User.Sid))
	{
		SetLastError(ERROR_ACCESS_DENIED);
		return fallback("Match desktop shell user");
	}

	TOKEN_ELEVATION shell_elevation{};
	if (!GetTokenInformation(shell_token.get(), TokenElevation, &shell_elevation, sizeof(shell_elevation), &returned))
		return fallback("Query desktop shell elevation");
	if (shell_elevation.TokenIsElevated)
	{
		SetLastError(ERROR_ACCESS_DENIED);
		return fallback("Require standard desktop shell token");
	}

	HANDLE raw_browser_token = nullptr;
	// Match Chromium's access mask for a medium primary token used by CreateProcessWithTokenW.
	if (!DuplicateTokenEx(shell_token.get(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID, nullptr, SecurityImpersonation, TokenPrimary, &raw_browser_token))
		return fallback("Duplicate desktop shell token");
	unique_handle browser_token(raw_browser_token, CloseHandle);

	blog(LOG_INFO, "[SL_PLUGIN]: Launching browser with the desktop shell's standard user token");
	// The desktop shell already loaded this user's profile. LOGON_WITH_PROFILE
	// requires additional token rights and backup/restore privileges.
	// A null environment inherits OBS's process variables, including browser overrides.
	std::wstring mutable_command_line = command_line;
	if (CreateProcessWithTokenW(browser_token.get(), 0, process_path.c_str(), mutable_command_line.data(), CREATE_NEW_CONSOLE, nullptr, working_dir.c_str(), &startup_info, &g_browserProcessInfo))
	{
		launch_error = ERROR_SUCCESS;
		return true;
	}
	return fallback("CreateProcessWithTokenW");
}

#if LIBOBS_API_VER >= MAKE_SEMANTIC_VERSION(32, 0, 4) && LIBOBS_API_MAJOR_VER <= 33
// libobs frees the monitoring-dedup source before the audio thread drops its pointer (obsproject/obs-studio#14309).
static void audio_task_barrier(void *) {}

static void handle_source_destroy(void *, calldata_t *cd)
{
	obs_source_t *source = static_cast<obs_source_t *>(calldata_ptr(cd, "source"));
	if (!source || !(obs_source_get_output_flags(source) & OBS_SOURCE_DO_NOT_SELF_MONITOR) || !obs_get_audio())
		return;

	// Barriers instead of signalling from the audio thread: 32.x runs audio tasks under task_mutex, so that would deadlock.
	obs_queue_task(OBS_TASK_AUDIO, audio_task_barrier, nullptr, true);
	obs_source_audio_output_capture_device_changed(source, nullptr);
	obs_queue_task(OBS_TASK_AUDIO, audio_task_barrier, nullptr, true);
}
#endif

OBS_DECLARE_MODULE()
MODULE_EXPORT const char *obs_module_description(void)
{
	return "Streamlabs";
}

bool obs_module_load(void)
{
#ifdef GITHUB_REVISION
	blog(LOG_INFO, "%s module git sha is %s for OBS %s, revision %s", obs_module_description(), std::string(GITHUB_REVISION).c_str(), std::string(SL_OBS_VERSION).c_str(), std::string(SL_REVISION).c_str());
#else
	blog(LOG_INFO, "%s module is a debug build, version information unknown.", obs_module_description());
#endif

#if LIBOBS_API_VER >= MAKE_SEMANTIC_VERSION(32, 0, 4) && LIBOBS_API_MAJOR_VER <= 33
	signal_handler_connect(obs_get_signal_handler(), "source_destroy", handle_source_destroy, nullptr);
#endif

	PluginJsHandler::instance().loadFonts();
	PluginJsHandler::instance().loadSlabsBrowserDocks();
	return true;
}

static std::wstring get_browser_process_path()
{
	std::error_code absoluteEc;
	const std::filesystem::path absolute_path = std::filesystem::absolute(WindowsFunctions::PathFromUtf8(obs_get_module_binary_path(obs_current_module())), absoluteEc);

	if (absolute_path.empty())
		return {};
	blog(LOG_ERROR, "[SL_PLUGIN]: obs_module_post_load Module path: %s", WindowsFunctions::PathToUtf8(absolute_path).c_str());
	std::filesystem::path process_dir = absolute_path.parent_path();
	if (obs_module_t *browser_module = obs_get_module("obs-browser"))
	{
		if (const char *browser_path = obs_get_module_binary_path(browser_module))
		{
			const auto browser_dir = WindowsFunctions::PathFromUtf8(browser_path).parent_path();
			std::error_code existsError;
			if (!browser_dir.empty() && std::filesystem::exists(browser_dir / "sl-browser.exe", existsError))
				process_dir = browser_dir;
		}
	}
	return (process_dir / "sl-browser.exe").wstring();
}

static std::wstring get_obs_binary_directory()
{
	std::wstring obs_exe_path(MAX_PATH, L'\0');
	DWORD obs_exe_path_length = 0;
	for (;;)
	{
		obs_exe_path_length = GetModuleFileNameW(nullptr, obs_exe_path.data(), static_cast<DWORD>(obs_exe_path.size()));
		if (obs_exe_path_length == 0 || obs_exe_path_length < obs_exe_path.size())
			break;
		if (obs_exe_path.size() >= 32768)
		{
			SetLastError(ERROR_INSUFFICIENT_BUFFER);
			obs_exe_path_length = 0;
			break;
		}
		obs_exe_path.resize(obs_exe_path.size() * 2);
	}
	if (obs_exe_path_length == 0)
	{
		const DWORD path_error = GetLastError();
		blog(LOG_ERROR, "[SL_PLUGIN]: Could not determine the OBS executable directory, error %lu", path_error);
		return {};
	}
	obs_exe_path.resize(obs_exe_path_length);
	return std::filesystem::path(obs_exe_path).parent_path().wstring();
}

void obs_module_post_load(void)
{
	/***
	* Initializing crash handler information
	*/

	blog(LOG_INFO, "Starting %s plugin...", obs_module_description());
			
	CrashHandler::instance().setUploadTitle("OBS has crashed!");
	CrashHandler::instance().setUploadMsg("Would you like to upload a detailed report to Streamlabs for further review?");
	CrashHandler::instance().setObsRuntimeVersion(obs_get_version_string());
	CrashHandler::instance().setSentryUri("https://o114354.ingest.sentry.io/api/4506154577756160/minidump/?sentry_key=9860cbedfdebf06a6f209d004b921add");
	
	// Path to OBS log file, find the most recently updated log file
	BPtr<char> logdirUtf8 = os_get_config_path_ptr("obs-studio/logs/");
	const std::filesystem::path logdir = WindowsFunctions::PathFromUtf8(logdirUtf8);
	std::filesystem::path latest_file;
	auto latest_time = std::filesystem::file_time_type::min();

	try
	{
		if (!std::filesystem::exists(logdir))
			throw std::runtime_error("Log directory does not exist.");
		if (!std::filesystem::is_directory(logdir))
			throw std::runtime_error("Specified path is not a directory.");

		std::filesystem::directory_iterator dir_it(logdir);

		// Find the most recently updated file
		for (const auto &entry : dir_it)
		{
			if (entry.is_regular_file())
			{
				auto last_write_time = entry.last_write_time();
				if (latest_file.empty() || last_write_time > latest_time)
				{
					latest_file = entry.path();
					latest_time = last_write_time;
				}
			}
		}
	}
	catch (const std::filesystem::filesystem_error &e)
	{
		blog(LOG_ERROR, "obs-studio/logs/ - Filesystem error: %s", e.what());
	}
	catch (const std::runtime_error &e)
	{
		blog(LOG_ERROR, "obs-studio/logs/ - Runtime error: %s", e.what());
	}
	catch (...)
	{
		blog(LOG_ERROR, "obs-studio/logs/ - An unknown error occurred.");
	}


	if (!latest_file.empty())
		CrashHandler::instance().addLogfilePath(latest_file);

	// Path to CEF log file, find the most recently updated log file
	const std::filesystem::path roamingPath = WindowsFunctions::RoamingAppDataPath();

	if (!roamingPath.empty())
		CrashHandler::instance().addLogfilePath(roamingPath / L"StreamlabsOBS_CEF_Cache" / L"cef.log");

	if (obs_module_t *obsBrowserModule = obs_get_module("obs-browser"))
	{
		BPtr<char> obsBrowserLogRel = obs_module_get_config_path(obsBrowserModule, "debug.log");
		BPtr<char> obsBrowserLogUtf8 = obsBrowserLogRel ? os_get_abs_path_ptr(obsBrowserLogRel) : nullptr;

		if (obsBrowserLogUtf8)
			CrashHandler::instance().addLogfilePath(WindowsFunctions::PathFromUtf8(obsBrowserLogUtf8));
	}

	/***
	* Plugin begnis
	*/

	QtGuiModifications::instance();
	std::wstring process_path;
	std::wstring obs_binary_dir;
	try
	{
		process_path = get_browser_process_path();
		obs_binary_dir = get_obs_binary_directory();
	}
	catch (const std::filesystem::filesystem_error &e)
	{
		blog(LOG_ERROR, "[SL_PLUGIN]: Could not resolve browser process paths: %s", e.what());
	}
	PluginJsHandler::instance().start(process_path, obs_binary_dir);
	ObsEvents::instance().start();

	obs_frontend_add_event_callback(PluginJsHandler::instance().handle_obs_frontend_event, nullptr);
	obs_frontend_add_event_callback(QtGuiModifications::instance().handle_obs_frontend_event, nullptr);

	auto chooseProxyPort = []() {
		int32_t result = 0;
		struct sockaddr_in local;
		SOCKET sockt = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);

		if (sockt == INVALID_SOCKET)
			return result;

		local.sin_addr.s_addr = htonl(INADDR_ANY);
		local.sin_family = AF_INET;
		local.sin_port = htons(0);

		// Bind
		if (::bind(sockt, (struct sockaddr *)&local, sizeof(local)) == SOCKET_ERROR)
			return result;

		struct sockaddr_in my_addr;
		memset(&my_addr, NULL, sizeof(my_addr));
		int len = sizeof(my_addr);
		getsockname(sockt, (struct sockaddr *)&my_addr, &len);
		result = ntohs(my_addr.sin_port);

		closesocket(sockt);
		return result;
	};

	bool browserGood = false;
	int32_t myListenPort = chooseProxyPort();
	int32_t targetListenPort = chooseProxyPort();
 
	blog(LOG_INFO, "%s: Sending %d and %d to proxy", obs_module_description(), myListenPort, targetListenPort);

	STARTUPINFOW si;
	memset(&si, NULL, sizeof(si));
	si.cb = sizeof(si);

	if (GrpcPlugin::instance().startServer(myListenPort))
	{
		try
		{
			if (!process_path.empty() && !obs_binary_dir.empty())
			{
				std::wstring startparams = L"sl-browser " + std::to_wstring(GetCurrentProcessId()) + L" " + std::to_wstring(myListenPort) + L" " + std::to_wstring(targetListenPort);
				blog(LOG_ERROR, "[SL_PLUGIN]: obs_module_post_load process_path: %s", WindowsFunctions::PathToUtf8(process_path).c_str());
				blog(LOG_ERROR, "[SL_PLUGIN]: obs_module_post_load startparams: %ls", startparams.c_str());
				DWORD launch_error = ERROR_SUCCESS;
				browserGood = launch_browser_process(process_path, startparams, obs_binary_dir, si, launch_error);
				if (!browserGood)
				{
					blog(LOG_ERROR, "[SL_PLUGIN]: Browser process launch failed with error %lu", launch_error);
					SetLastError(launch_error);
				}
			}
		}
		catch (...)
		{
			blog(LOG_ERROR, "%s: obs_module_post_load catch while launching server", obs_module_description());
		}

		if (browserGood && !GrpcPlugin::instance().connectToClient(targetListenPort))
		{
			browserGood = FALSE;
			blog(LOG_ERROR, "%s: obs_module_post_load can't connect to process, GetLastError = %lu", obs_module_description(), GetLastError());

			// Terminates the process
			TerminateProcess(g_browserProcessInfo.hProcess, EXIT_SUCCESS);
			CloseHandle(g_browserProcessInfo.hProcess);
			CloseHandle(g_browserProcessInfo.hThread);
		}
		blog(LOG_ERROR, "[SL_PLUGIN]: obs_module_post_load exit startServer");
	} else {
		blog(LOG_ERROR, "[SL_PLUGIN]: obs_module_post_load failed to start server");
	}

	std::string errorMsg = "Failed to initialize plugin " + std::string(obs_module_description()) + "\nRestart the application and try again.";

	if (!browserGood)
	{
		::MessageBoxA(NULL, errorMsg.c_str(), "Streamlabs Error", MB_ICONERROR | MB_TOPMOST);
		blog(LOG_ERROR, "Streamlabs: obs_module_post_load can't start proxy process, GetLastError = %lu", GetLastError());
		return;
	}

	g_browserWatchThread = std::thread([]() {
		WaitForSingleObject(g_browserProcessInfo.hProcess, INFINITE);

		DWORD exitCode = 0;
		GetExitCodeProcess(g_browserProcessInfo.hProcess, &exitCode);
		if (!g_browserTerminating)
			blog(LOG_ERROR, "[SL_PLUGIN]: sl-browser process exited unexpectedly, exit code = %lu (1000 + N = CefInitialize failed with CEF exit code N)", exitCode);
	});

	// Streamlabs button to toggle visibility
	QMainWindow * window = (QMainWindow *)obs_frontend_get_main_window();
	QAction *action = new QAction("Streamlabs", window);
	QObject::connect(action, &QAction::triggered, []() {
		GrpcPlugin::instance().toggleWindowVisibilityAsync();
	});

	window->menuBar()->addAction(action);
	
	// Dual Output WIP
	SlDualOutput::instance().setAvailabilityCallback([](bool available, const std::string &error) { ObsEvents::instance().dualOutputAvailabilityChanged(available, error); });
	SlDualOutput::instance().initialize();
}

void obs_module_unload(void)
{
	// Terminates the browser process (it shouldn't exist)
	g_browserTerminating = true;
	::TerminateProcess(g_browserProcessInfo.hProcess, EXIT_SUCCESS);
	if (g_browserWatchThread.joinable())
		g_browserWatchThread.join();
	::CloseHandle(g_browserProcessInfo.hProcess);
	::CloseHandle(g_browserProcessInfo.hThread);

	// JS handler needs to be stopped before Grpc or crash
	PluginJsHandler::instance().stop();
	ObsEvents::instance().stop();
	GrpcPlugin::instance().stop();
	WebServer::instance().stop();
	SlDualOutput::instance().shutdown();

#if LIBOBS_API_VER >= MAKE_SEMANTIC_VERSION(32, 0, 4) && LIBOBS_API_MAJOR_VER <= 33
	signal_handler_disconnect(obs_get_signal_handler(), "source_destroy", handle_source_destroy, nullptr);
#endif
}
