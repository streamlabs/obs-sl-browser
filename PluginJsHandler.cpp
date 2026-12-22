#include "PluginJsHandler.h"
#include "QtGuiModifications.h"
#include "ObsEvents.h"

// Local
#include "JavascriptApi.h"
#include "GrpcPlugin.h"
#include "WebServer.h"
#include "WindowsFunctions.h"
#include "SlDockEventFilter.h"

// Windows
#include <ShlObj.h>
#include <shellapi.h>
#include <Psapi.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")

// Stl
#include <chrono>
#include <climits>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>
#include <codecvt>
#include <filesystem>
#include <memory>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cwctype>
#include <vector>
#include <set>

// Obs
#include <obs.hpp>
#include <obs-frontend-api.h>
#include <util/dstr.h>
#include <util/config-file.h>

#include "../obs-browser/panel/browser-panel-internal.hpp"

// Dual output
#include "SlDualOutput.hpp"

// Mirrors SlDualOutput.cpp: below the canvas API floor libobs has no obs_canvas_* at all, and this file is
//	compiled on those branches too. The facade stays callable there; the raw canvas calls have to be compiled out.
#ifndef SL_DUAL_ENABLED
#define SL_DUAL_ENABLED 1
#endif

// Qt
#include <QMainWindow>
#include <QTimer>
#include <QThread>
#include <QDockWidget>
#include <QCheckBox>
#include <QMessageBox>
#include <QComboBox>
#include <QFontDatabase>
#include <QApplication>
#include <QProcess>

using namespace json11;

namespace
{
void setSourceMonitoringEnabled(obs_source_t *source, bool enabled)
{
#if LIBOBS_API_MAJOR_VER >= 33
	obs_source_set_monitoring_enabled(source, enabled);
#else
	obs_source_set_monitoring_type(source, enabled ? OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT : OBS_MONITORING_TYPE_NONE);
#endif
}

bool sourceMonitoringEnabled(const obs_source_t *source)
{
#if LIBOBS_API_MAJOR_VER >= 33
	return obs_source_get_monitoring_enabled(source);
#else
	return obs_source_get_monitoring_type(source) != OBS_MONITORING_TYPE_NONE;
#endif
}

constexpr int kMinReplayBufferSeconds = 5;
constexpr int kMaxReplayBufferSeconds = 21600;

const char *replayBufferConfigSection(config_t *config)
{
	return astrcmpi(config_get_string(config, "Output", "Mode"), "Advanced") == 0 ? "AdvOut" : "SimpleOutput";
}

bool isTransitionType(const std::string &id)
{
	const char *type;
	for (size_t i = 0; obs_enum_transition_types(i, &type); i++)
	{
		if (id == type)
			return true;
	}
	return false;
}
} // namespace

/**
* Canvas targeting
*
* Sources live in one global namespace, but scenes belong to the canvas that created them:
*	obs_get_source_by_name only searches public sources plus the main canvas, so a scene on the dual
*	canvas is unreachable through it. Every scene-addressing api call therefore takes a trailing,
*	optional canvas name, and resolves through here.
*/

static const char* kCanvasVertical = "vertical";

static bool isVerticalCanvas(const std::string& canvasName)
{
	return canvasName == kCanvasVertical;
}

static bool isKnownCanvas(const std::string& canvasName)
{
	return canvasName.empty() || isVerticalCanvas(canvasName);
}

static std::string unknownCanvasError(const std::string& canvasName)
{
	return Json(Json::object({{"error", "Unknown canvas '" + canvasName + "', expected \"\" or \"vertical\""}})).dump();
}

// Vertical edits are not persisted unless the frontend is told something changed - SlDualUndo.cpp
// schedules this after every edit made through the dock, and the api path has to do the same or the
// change is lost at the next collection load. Main-canvas edits are OBS's own to save.
static void saveVerticalEdit(const std::string& canvasName)
{
	if (isVerticalCanvas(canvasName))
		obs_frontend_save();
}

// New reference, or null. Empty canvas keeps the historical main-canvas behaviour.
// An unrecognised name resolves nothing rather than falling back to main: a typo must not silently edit the wrong canvas.
static obs_source_t* resolveSceneSource(const std::string& canvasName, const std::string& sceneName)
{
	if (canvasName.empty())
		return obs_get_source_by_name(sceneName.c_str());

	if (!isVerticalCanvas(canvasName))
	{
		blog(LOG_WARNING, "[sl-browser] unknown canvas '%s', expected \"\" or \"vertical\"", canvasName.c_str());
		return nullptr;
	}

#if !SL_DUAL_ENABLED
	return nullptr;
#else
	obs_canvas_t* canvas = SlDualOutput::instance().canvas();

	if (!canvas)
		return nullptr;

	struct Ctx
	{
		const std::string& want;
		obs_source_t* found;
	} ctx{sceneName, nullptr};

	obs_canvas_enum_scenes(
		canvas,
		[](void* param, obs_source_t* source)
		{
			Ctx* c = static_cast<Ctx*>(param);
			const char* name = obs_source_get_name(source);

			if (name && c->want == name)
			{
				c->found = obs_source_get_ref(source);
				return false;
			}

			return true;
		},
		&ctx);

	return ctx.found;
#endif
}

PluginJsHandler::PluginJsHandler() {}

PluginJsHandler::~PluginJsHandler()
{
	stop();

	if (!m_detached.empty())
		blog(LOG_WARNING, "[sl-browser] %zu detached sources still held at unload", m_detached.size());

	if (m_childJob)
		CloseHandle(m_childJob);

	if (m_restartApp)
		QProcess::startDetached(*m_restartProgramStr, *m_restartArguments);
}

std::wstring PluginJsHandler::getDownloadsDir() const
{
	wchar_t path[MAX_PATH];

	if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, path)))
		return std::wstring(path) + L"\\StreamlabsOBS";

	return L"";
}

std::wstring PluginJsHandler::getFontsDir() const
{
	auto downloadsDir = getDownloadsDir();

	if (!downloadsDir.empty())
		return downloadsDir + L"\\Fonts";

	return L"";
}

/*static*/
QDockWidget* PluginJsHandler::findDock(const std::string &objectName)
{
	QMainWindow* mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// Note: Be careful about when and where this is called per thread safety with qt
	QList<QDockWidget *> docks = mainWindow->findChildren<QDockWidget *>();
	foreach(QDockWidget * dock, docks)
	{
		if (dock->objectName().toStdString() == objectName)
			return dock;
	}

	return nullptr;
}

static long long nowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void PluginJsHandler::start()
{
	m_running = true;
	m_workerThread = std::thread(&PluginJsHandler::workerThread, this);

	// Runs on the UI thread, so a stale timestamp means the UI is not pumping events.
	m_lastUiHeartbeatMs = nowMs();
	m_uiHeartbeatTimer = new QTimer();
	QObject::connect(m_uiHeartbeatTimer, &QTimer::timeout, m_uiHeartbeatTimer, [this]() { m_lastUiHeartbeatMs = nowMs(); });
	m_uiHeartbeatTimer->start(1000);

	m_freezeCheckThread = std::thread(&PluginJsHandler::freezeCheckThread, this);

	signal_handler_connect(obs_get_signal_handler(), "source_remove", onDetachedSourceRemove, this);
}

void PluginJsHandler::stop()
{
	// stop() runs again from the destructor after obs_shutdown(), when the signal handler is gone.
	if (m_running.exchange(false))
		signal_handler_disconnect(obs_get_signal_handler(), "source_remove", onDetachedSourceRemove, this);

	if (m_workerThread.joinable())
		m_workerThread.join();

	if (m_freezeCheckThread.joinable())
		m_freezeCheckThread.join();

	// Deleting the timer leaves no queued callback that could run after the module unloads.
	if (m_uiHeartbeatTimer)
	{
		if (m_uiHeartbeatTimer->thread() == QThread::currentThread())
			delete m_uiHeartbeatTimer;
		else
			m_uiHeartbeatTimer->deleteLater();

		m_uiHeartbeatTimer = nullptr;
	}
}

void PluginJsHandler::pushApiRequest(const std::string &funcName, const std::string &params)
{
	std::lock_guard<std::mutex> grd(m_queueMtx);
	m_queudRequests.push_back({funcName, params});
}

void PluginJsHandler::workerThread()
{
	while (m_running)
	{
		using namespace std::chrono;

		// A request can arrive before connectToClient() has published the channel we answer on.
		// Leave it queued rather than computing a reply with nowhere to send it - the browser is
		// waiting on a callback, so dropping one is a hang and running one early was a crash.
		if (!GrpcPlugin::instance().clientReady())
		{
			std::this_thread::sleep_for(1ms);
			continue;
		}

		std::vector<std::pair<std::string, std::string>> latestBatch;

		{
			std::lock_guard<std::mutex> grd(m_queueMtx);
			latestBatch.swap(m_queudRequests);
		}

		if (latestBatch.empty())
		{
			std::this_thread::sleep_for(1ms);
		}
		else
		{
			for (auto &itr : latestBatch)
				executeApiRequest(itr.first, itr.second);
		}
	}
}

namespace
{
constexpr long long kFrozenMs = 30000;
// The heartbeat ticks every second; anything older means the UI thread is stalled right now.
constexpr long long kResponsiveMs = 3000;
// How long the UI must stay responsive before the prompt closes itself, so a flapping freeze keeps it up.
constexpr long long kRecoveredMs = 5000;

struct FreezePrompt
{
	const std::atomic<bool> &running;
	const std::atomic<long long> &lastHeartbeatMs;
	long long responsiveSinceMs = 0;
	bool dismissed = false;
};

thread_local FreezePrompt *t_freezePrompt = nullptr;

BOOL CALLBACK endFreezePromptWindow(HWND hwnd, LPARAM)
{
	wchar_t className[16] = {};
	if (GetClassNameW(hwnd, className, _countof(className)) && wcscmp(className, L"#32770") == 0)
		EndDialog(hwnd, IDNO);

	return TRUE;
}

// Thread timer: dispatched by MessageBox's own modal loop on the watchdog thread.
void CALLBACK freezePromptTimer(HWND, UINT, UINT_PTR, DWORD)
{
	FreezePrompt *prompt = t_freezePrompt;
	if (!prompt || prompt->dismissed)
		return;

	const long long now = nowMs();
	if (now - prompt->lastHeartbeatMs < kResponsiveMs)
	{
		if (!prompt->responsiveSinceMs)
			prompt->responsiveSinceMs = now;
	}
	else
	{
		prompt->responsiveSinceMs = 0;
	}

	const bool recovered = prompt->responsiveSinceMs && now - prompt->responsiveSinceMs >= kRecoveredMs;
	if (prompt->running && !recovered)
		return;

	prompt->dismissed = true;
	EnumThreadWindows(GetCurrentThreadId(), endFreezePromptWindow, 0);
}
}

void PluginJsHandler::freezeCheckThread()
{
	while (m_running)
	{
		if (nowMs() - m_lastUiHeartbeatMs > kFrozenMs)
		{
			blog(LOG_ERROR, "PluginJsHandler::freezeCheckThread - UI seems frozen.");

			FreezePrompt prompt{m_running, m_lastUiHeartbeatMs};
			t_freezePrompt = &prompt;
			const UINT_PTR timer = SetTimer(nullptr, 0, 250, freezePromptTimer);
			int result = MessageBoxA(0, "The UI is not responding.\nForce OBS to close? A crash report will be written.", "Frozen", MB_YESNO | MB_ICONERROR);
			KillTimer(nullptr, timer);
			t_freezePrompt = nullptr;

			if (!m_running)
				break;

			if (prompt.dismissed)
			{
				blog(LOG_INFO, "PluginJsHandler::freezeCheckThread - UI recovered, freeze prompt closed.");
				continue;
			}

			if (result == IDYES)
			{
				if (nowMs() - m_lastUiHeartbeatMs < kResponsiveMs)
				{
					blog(LOG_INFO, "PluginJsHandler::freezeCheckThread - UI is responding again, ignoring force close.");
					continue;
				}

				// Try to invoke crash handler (works often enough to get reports we need)
				*((unsigned int *)0) = 0xDEAD;
				abort();
			}

			// Keep monitoring, but don't ask again until this freeze is over.
			while (m_running && nowMs() - m_lastUiHeartbeatMs > kFrozenMs)
				std::this_thread::sleep_for(std::chrono::milliseconds(100));

			continue;
		}

		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
}

void PluginJsHandler::executeApiRequest(const std::string &funcName, const std::string &params)
{
	std::string err;
	Json jsonParams = Json::parse(params, err);

	if (!err.empty())
	{
		blog(LOG_ERROR, "PluginJsHandler::executeApiRequest invalid params %s", params.c_str());
		return;
	}

	const auto &param1Value = jsonParams["param1"];

	if (param1Value.is_null())
	{
		blog(LOG_ERROR, "PluginJsHandler::executeApiRequest Error: 'param1' key not found. %s", params.c_str());
		return;
	}


#ifndef GITHUB_REVISION
	blog(LOG_INFO, "executeApiRequest (start) %s: %s\n", funcName.c_str(), params.c_str());
#endif

	std::string jsonReturnStr;

	switch (JavascriptApi::getFunctionId(funcName)) {
		case JavascriptApi::JS_QUERY_DOCKS: JS_QUERY_DOCKS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DOCK_EXECUTEJAVASCRIPT: JS_DOCK_EXECUTEJAVASCRIPT(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DOCK_SETURL: JS_DOCK_SETURL(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DOWNLOAD_ZIP: JS_DOWNLOAD_ZIP(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_RUN_STREAMLABS_EXE: JS_RUN_STREAMLABS_EXE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DUALOUTPUT_GET_STATE: JS_DUALOUTPUT_GET_STATE(jsonParams,jsonReturnStr); break;
		case JavascriptApi::JS_DUALOUTPUT_SET_ENABLED: JS_DUALOUTPUT_SET_ENABLED(jsonParams,jsonReturnStr); break;
		case JavascriptApi::JS_DUALOUTPUT_SET_CANVAS_SIZE: JS_DUALOUTPUT_SET_CANVAS_SIZE(jsonParams,jsonReturnStr); break;
		case JavascriptApi::JS_DUALOUTPUT_SET_OUTPUT_MODE: JS_DUALOUTPUT_SET_OUTPUT_MODE(jsonParams,jsonReturnStr); break;
		case JavascriptApi::JS_DUALOUTPUT_SET_STREAM_SETTINGS: JS_DUALOUTPUT_SET_STREAM_SETTINGS(jsonParams,jsonReturnStr); break;
		case JavascriptApi::JS_DUALOUTPUT_GET_STREAM_SETTINGS: JS_DUALOUTPUT_GET_STREAM_SETTINGS(jsonParams,jsonReturnStr); break;
		case JavascriptApi::JS_DUALOUTPUT_START_STREAM: JS_DUALOUTPUT_START_STREAM(jsonParams,jsonReturnStr); break;
		case JavascriptApi::JS_DUALOUTPUT_STOP_STREAM: JS_DUALOUTPUT_STOP_STREAM(jsonParams,jsonReturnStr); break;
		case JavascriptApi::JS_DUALOUTPUT_REMOVE_SCENE: JS_DUALOUTPUT_REMOVE_SCENE(jsonParams,jsonReturnStr); break;
		case JavascriptApi::JS_DUALOUTPUT_SET_SCENE_LINK:
			JS_DUALOUTPUT_SET_SCENE_LINK(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_DUALOUTPUT_GET_SCENE_LINKS:
			JS_DUALOUTPUT_GET_SCENE_LINKS(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_DOWNLOAD_FILE: JS_DOWNLOAD_FILE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_READ_FILE: JS_READ_FILE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DELETE_FILES: JS_DELETE_FILES(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DROP_FOLDER: JS_DROP_FOLDER(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_QUERY_DOWNLOADS_FOLDER: JS_QUERY_DOWNLOADS_FOLDER(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_LOGS_REPORT_STRING: JS_GET_LOGS_REPORT_STRING(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_OBS_SOURCE_CREATE_DETACHED:
			JS_OBS_SOURCE_CREATE_DETACHED(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_SOURCE_RELEASE_DETACHED:
			JS_OBS_SOURCE_RELEASE_DETACHED(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_SOURCE_CREATE: JS_OBS_SOURCE_CREATE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_OBS_SOURCE_DESTROY: JS_OBS_SOURCE_DESTROY(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DOCK_SETAREA: JS_DOCK_SETAREA(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DOCK_RESIZE: JS_DOCK_RESIZE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DOCK_NEW_BROWSER_DOCK: JS_DOCK_NEW_BROWSER_DOCK(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_MAIN_WINDOW_GEOMETRY: JS_GET_MAIN_WINDOW_GEOMETRY(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_TOGGLE_USER_INPUT: JS_TOGGLE_USER_INPUT(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_TOGGLE_DOCK_VISIBILITY: JS_TOGGLE_DOCK_VISIBILITY(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DOCK_SWAP: JS_DOCK_SWAP(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DESTROY_DOCK: JS_DESTROY_DOCK(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DOCK_RENAME: JS_DOCK_RENAME(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_DOCK_SETTITLE: JS_DOCK_SETTITLE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SET_STREAMSETTINGS: JS_SET_STREAMSETTINGS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_STREAMSETTINGS: JS_GET_STREAMSETTINGS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SL_VERSION_INFO: JS_SL_VERSION_INFO(jsonParams, jsonReturnStr); break;		
		case JavascriptApi::JS_START_WEBSERVER: JS_START_WEBSERVER(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_STOP_WEBSERVER: JS_STOP_WEBSERVER(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_LAUNCH_OS_BROWSER_URL: JS_LAUNCH_OS_BROWSER_URL(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_AUTH_TOKEN: JS_GET_AUTH_TOKEN(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_CLEAR_AUTH_TOKEN: JS_CLEAR_AUTH_TOKEN(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SET_CURRENT_SCENE: JS_SET_CURRENT_SCENE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_CREATE_SCENE: JS_CREATE_SCENE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SCENE_ADD: JS_SCENE_ADD(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SOURCE_GET_PROPERTIES: JS_SOURCE_GET_PROPERTIES(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SOURCE_GET_SETTINGS: JS_SOURCE_GET_SETTINGS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SOURCE_SET_SETTINGS: JS_SOURCE_SET_SETTINGS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_INSTALL_FONT: JS_INSTALL_FONT(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_SCENE_COLLECTIONS: JS_GET_SCENE_COLLECTIONS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_CURRENT_SCENE_COLLECTION: JS_GET_CURRENT_SCENE_COLLECTION(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SET_CURRENT_SCENE_COLLECTION: JS_SET_CURRENT_SCENE_COLLECTION(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_ADD_SCENE_COLLECTION: JS_ADD_SCENE_COLLECTION(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SET_SCENEITEM_POS: JS_SET_SCENEITEM_POS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SET_SCENEITEM_ROT: JS_SET_SCENEITEM_ROT(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SET_SCENEITEM_VISIBILITY: JS_SET_SCENEITEM_VISIBILITY(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SET_SCENEITEM_CROP: JS_SET_SCENEITEM_CROP(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SET_SCENEITEM_SCALE_FILTER: JS_SET_SCENEITEM_SCALE_FILTER(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SET_SCENEITEM_BLENDING_MODE: JS_SET_SCENEITEM_BLENDING_MODE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SET_SCENEITEM_BLENDING_METHOD: JS_SET_SCENEITEM_BLENDING_METHOD(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SET_SCALE: JS_SET_SCALE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_SCENEITEM_POS: JS_GET_SCENEITEM_POS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_SCENEITEM_ROT: JS_GET_SCENEITEM_ROT(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_SCENEITEM_CROP: JS_GET_SCENEITEM_CROP(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_SCENEITEM_SCALE_FILTER: JS_GET_SCENEITEM_SCALE_FILTER(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_SCENEITEM_BLENDING_MODE: JS_GET_SCENEITEM_BLENDING_MODE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_SCENEITEM_BLENDING_METHOD: JS_GET_SCENEITEM_BLENDING_METHOD(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_SCALE: JS_GET_SCALE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SCENE_GET_SOURCES: JS_SCENE_GET_SOURCES(jsonParams, jsonReturnStr); break;	
		case JavascriptApi::JS_QUERY_ALL_SOURCES: JS_QUERY_ALL_SOURCES(jsonParams, jsonReturnStr); break;		
		case JavascriptApi::JS_OBS_SCENE_GET_ITEMS: JS_OBS_SCENE_GET_ITEMS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_OBS_SCENEITEM_REMOVE: JS_OBS_SCENEITEM_REMOVE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_OBS_SCENEITEM_UPDATE: JS_OBS_SCENEITEM_UPDATE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_OBS_GET_OUTPUT_STATE:
			JS_OBS_GET_OUTPUT_STATE(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_IS_LOADED:
			JS_OBS_IS_LOADED(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_REPLAY_BUFFER_START:
			JS_OBS_REPLAY_BUFFER_START(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_REPLAY_BUFFER_STOP:
			JS_OBS_REPLAY_BUFFER_STOP(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_REPLAY_BUFFER_SAVE:
			JS_OBS_REPLAY_BUFFER_SAVE(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_REPLAY_BUFFER_GET_SETTINGS:
			JS_OBS_REPLAY_BUFFER_GET_SETTINGS(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_REPLAY_BUFFER_SET_DURATION:
			JS_OBS_REPLAY_BUFFER_SET_DURATION(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_STREAMING_START:
			JS_OBS_STREAMING_START(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_STREAMING_STOP:
			JS_OBS_STREAMING_STOP(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_RECORDING_START:
			JS_OBS_RECORDING_START(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_RECORDING_STOP:
			JS_OBS_RECORDING_STOP(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_RECORDING_PAUSE:
			JS_OBS_RECORDING_PAUSE(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_RECORDING_UNPAUSE:
			JS_OBS_RECORDING_UNPAUSE(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_HOTKEY_REGISTER_FOR_APP:
			JS_OBS_HOTKEY_REGISTER_FOR_APP(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_HOTKEY_UNREGISTER_FOR_APP:
			JS_OBS_HOTKEY_UNREGISTER_FOR_APP(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_QT_GET_THEME:
			JS_QT_GET_THEME(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_SOURCE_UPDATE:
			JS_OBS_SOURCE_UPDATE(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_SOURCE_GET_INFO:
			JS_OBS_SOURCE_GET_INFO(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_GET_AVAILABLE_SOURCE_TYPES:
			JS_OBS_GET_AVAILABLE_SOURCE_TYPES(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_GET_SOURCE_DIMENSIONS: JS_GET_SOURCE_DIMENSIONS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_CANVAS_DIMENSIONS: JS_GET_CANVAS_DIMENSIONS(jsonParams,jsonReturnStr); break;
		case JavascriptApi::JS_GET_CURRENT_SCENE: JS_GET_CURRENT_SCENE(jsonParams,jsonReturnStr); break;
		case JavascriptApi::JS_OBS_BRING_FRONT: JS_OBS_BRING_FRONT(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_OBS_TOGGLE_HIDE_SELF: JS_OBS_TOGGLE_HIDE_SELF(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_OBS_GET_TRANSITIONS:
			JS_OBS_GET_TRANSITIONS(jsonParams, jsonReturnStr);
			break;
		case JavascriptApi::JS_OBS_ADD_TRANSITION: JS_OBS_ADD_TRANSITION(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_OBS_SET_CURRENT_TRANSITION: JS_OBS_SET_CURRENT_TRANSITION(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_OBS_REMOVE_TRANSITION: JS_OBS_REMOVE_TRANSITION(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_TRANSITION_GET_SETTINGS: JS_TRANSITION_GET_SETTINGS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_TRANSITION_SET_SETTINGS: JS_TRANSITION_SET_SETTINGS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_ENUM_SCENES: JS_ENUM_SCENES(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_RESTART_OBS: JS_RESTART_OBS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_IS_OBS_STREAMING: JS_GET_IS_OBS_STREAMING(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SAVE_SL_BROWSER_DOCKS: JS_SAVE_SL_BROWSER_DOCKS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_QT_SET_JS_ON_CLICK_STREAM: JS_QT_SET_JS_ON_CLICK_STREAM(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_QT_INVOKE_CLICK_ON_STREAM_BUTTON: JS_QT_INVOKE_CLICK_ON_STREAM_BUTTON(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SOURCE_FILTER_ADD: JS_SOURCE_FILTER_ADD(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SOURCE_FILTER_REMOVE: JS_SOURCE_FILTER_REMOVE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_QT_GET_COOKIE_VALUE: JS_QT_GET_COOKIE_VALUE(jsonParams, jsonReturnStr); break;			
		case JavascriptApi::JS_BROWSERSOURCE_SEND_MESSAGE: JS_BROWSERSOURCE_SEND_MESSAGE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_PATH_JOIN: JS_PATH_JOIN(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_GET_ENV_VAR: JS_GET_ENV_VAR(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_MKDIR: JS_MKDIR(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_PATH_EXISTS: JS_PATH_EXISTS(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_REMOVE_PATH: JS_REMOVE_PATH(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_MOVE_PATH: JS_MOVE_PATH(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_SHA256_FILE: JS_SHA256_FILE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_WRITE_FILE: JS_WRITE_FILE(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_IS_PROCESS_RUNNING: JS_IS_PROCESS_RUNNING(jsonParams, jsonReturnStr); break;
		case JavascriptApi::JS_STOP_PROCESS: JS_STOP_PROCESS(jsonParams, jsonReturnStr); break;
		default: jsonReturnStr = Json(Json::object{{"error", "Unknown Javascript Function"}}).dump(); break;
	}

#ifndef GITHUB_REVISION
	blog(LOG_INFO, "executeApiRequest (finish) %s: jsonReturnStr = %s\n", funcName.c_str(), jsonReturnStr.c_str());
#endif

	// We're done, send callback
	if (param1Value.int_value() > 0)
	{
		auto *client = GrpcPlugin::instance().getClient();

		if (!client)
		{
			blog(LOG_ERROR, "PluginJsHandler::executeApiRequest no channel to answer %s on", funcName.c_str());
			return;
		}

		if (jsonReturnStr.size() > JavascriptApi::kMaxReplyBytes)
		{
			blog(LOG_ERROR, "PluginJsHandler::executeApiRequest reply to %s is too large (%zu bytes)", funcName.c_str(), jsonReturnStr.size());
			jsonReturnStr = Json(Json::object{{"error", "The reply was too large to deliver (" + std::to_string(jsonReturnStr.size()) + " bytes)"}}).dump();
		}
		else if (!isValidUtf8(jsonReturnStr))
		{
			blog(LOG_ERROR, "PluginJsHandler::executeApiRequest reply to %s is not valid UTF-8", funcName.c_str());
			jsonReturnStr = Json(Json::object{{"error", "The reply was not valid UTF-8"}}).dump();
		}

		if (!client->send_executeCallback(param1Value.int_value(), jsonReturnStr))
		{
			blog(LOG_ERROR, "PluginJsHandler::executeApiRequest could not deliver the reply to %s", funcName.c_str());
			client->send_executeCallback(param1Value.int_value(), Json(Json::object{{"error", "The reply could not be delivered"}}).dump());
		}
	}
}

void PluginJsHandler::JS_QT_GET_COOKIE_VALUE(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string class_name = param2Value.string_value();
	std::string cookie_name = param3Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	CefRefPtr<CefCookieManager> mgr;

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, &mgr, &class_name, cookie_name]() {
			for (auto *w : mainWindow->findChildren<QWidget *>())
			{
				if (std::string(w->metaObject()->className()) != class_name)
					continue;

				QCefWidgetInternal *cefWidget = nullptr;

				for (auto *child : w->findChildren<QWidget *>())
				{
					if (std::string(child->metaObject()->className()) == "QCefWidgetInternal")
					{
						cefWidget = (QCefWidgetInternal *)child;
						break;
					}
				}
				if (!cefWidget || !cefWidget->cefBrowser)
					continue;

				auto host = cefWidget->cefBrowser->GetHost();
				if (!host)
					continue;

				auto ctx = host->GetRequestContext();

				if (!ctx)
					continue;

				mgr = ctx->GetCookieManager(nullptr);

				if (mgr)
					break;
			}
		},
		Qt::BlockingQueuedConnection);

	if (!mgr)
	{
		out_jsonReturn = Json(Json::object({{"error", "QCefWidgetInternal object not found with that class name"}})).dump();
		return;
	}
	
	class CookieVisitor : public CefCookieVisitor
	{
	public:
		std::string target;
		std::string value;
		bool found = false;

		std::mutex mtx;
		std::condition_variable cv;
		bool done = false;

		CookieVisitor(const char *name) : target(name) {}

		bool Visit(const CefCookie &cookie, int count, int total, bool &deleteCookie) override
		{
			if (CefString(&cookie.name).ToString() == target)
			{
				value = CefString(&cookie.value).ToString();
				found = true;
			}

			if (found || count >= total - 1)
			{
				std::lock_guard<std::mutex> lk(mtx);
				done = true;
				cv.notify_all();
				return false;
			}
			return true;
		}

		bool Wait(int timeout_ms = 5000)
		{
			std::unique_lock<std::mutex> lk(mtx);
			return cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [this] { return done; });
		}

		IMPLEMENT_REFCOUNTING(CookieVisitor);
	};

	CefRefPtr<CookieVisitor> visitor = new CookieVisitor(cookie_name.c_str());

	if (!mgr->VisitAllCookies(visitor))
	{
		out_jsonReturn = Json(Json::object({{"error", "Unknown CEF error prevented VisitAllCookies"}})).dump();
		return;
	}

	visitor->Wait(5000);

	if (visitor->found)
		out_jsonReturn = Json(Json::object({{"value", visitor->value}})).dump();
	else
		out_jsonReturn = Json(Json::object({{"error", "Cookie with that name not found in that QCefWidgetInternal"}})).dump();
}

void PluginJsHandler::JS_START_WEBSERVER(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];

	WebServer::instance().setExpectedReferer(param3Value.string_value());
	WebServer::instance().setRedirectUrl(param4Value.string_value());

	if (WebServer::instance().isAlreadyStarted())
	{
		out_jsonReturn = Json(Json::object{{"port", WebServer::instance().getPort()}}).dump();
		return;
	}

	if (!WebServer::instance().start(param2Value.int_value()))
	{
		out_jsonReturn = Json(Json::object{{"error", WebServer::instance().getErr()}}).dump();
		return;
	}

	out_jsonReturn = Json(Json::object{{"port", WebServer::instance().getPort()}}).dump();
}

void PluginJsHandler::JS_STOP_WEBSERVER(const json11::Json &params, std::string &out_jsonReturn)
{
	WebServer::instance().stop();
}

void PluginJsHandler::JS_LAUNCH_OS_BROWSER_URL(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string url = param2Value.string_value();

	// Check if URL has a protocol prefix
	if (url.find("http://") != 0 && url.find("https://") != 0)
		url = "https://" + url;

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, url, &out_jsonReturn]() {
			mainWindow->setWindowState(mainWindow->windowState() & ~Qt::WindowMinimized);
			mainWindow->show();
			mainWindow->raise();
			mainWindow->activateWindow();

			// Win32 workaround
			HWND hWnd = reinterpret_cast<HWND>(mainWindow->winId());
			DWORD foregroundThread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
			DWORD currentThread = GetCurrentThreadId();

			if (foregroundThread != currentThread)
			{
				AttachThreadInput(currentThread, foregroundThread, TRUE);
				SetForegroundWindow(hWnd);
				AttachThreadInput(currentThread, foregroundThread, FALSE);
			}
			else
			{
				SetForegroundWindow(hWnd);
			}

			// The member conversion, not a local wstring_convert: that one throws on input that
			// is not valid utf-8, and this string came from the page.
			std::wstring wurl = utf8_to_ws(url);

			SHELLEXECUTEINFO info = {};
			info.cbSize = sizeof(SHELLEXECUTEINFO);
			info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
			info.lpVerb = L"open";
			info.lpFile = wurl.c_str();
			info.lpDirectory = nullptr;
			info.nShow = SW_SHOWNORMAL;

			if (!ShellExecuteEx(&info))
				out_jsonReturn = Json(Json::object{{"error", "Failed to open."}}).dump();
		},
		Qt::BlockingQueuedConnection);

}

void PluginJsHandler::JS_GET_AUTH_TOKEN(const json11::Json &params, std::string &out_jsonReturn)
{
	out_jsonReturn = Json(Json::object{{"token", WebServer::instance().getToken()}}).dump();
}

void PluginJsHandler::JS_CLEAR_AUTH_TOKEN(const json11::Json &params, std::string &out_jsonReturn)
{
	WebServer::instance().clearToken();
	out_jsonReturn = Json(Json::object{{"status", "success"}}).dump();
}

void PluginJsHandler::JS_SL_VERSION_INFO(const json11::Json &params, std::string &out_jsonReturn)
{
#ifdef GITHUB_REVISION
	out_jsonReturn = Json(Json::object{{"branch", SL_OBS_VERSION}, {"git_sha", GITHUB_REVISION}, {"rev", SL_REVISION}}).dump();
#else
	out_jsonReturn = Json(Json::object{{"branch", "debug"}, {"git_sha", "debug"}, {"rev", "debug"}}).dump();
#endif
}

void PluginJsHandler::JS_GET_STREAMSETTINGS(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, &out_jsonReturn]() {
			obs_service_t *service_t = obs_frontend_get_streaming_service();

			if (service_t)
			{
				obs_data_t *settings = obs_service_get_settings(service_t);

				std::string service = obs_data_get_string(settings, "service");
				std::string protocol = obs_data_get_string(settings, "protocol");
				std::string server = obs_data_get_string(settings, "server");
				bool use_auth = obs_data_get_bool(settings, "use_auth");
				std::string username = obs_data_get_string(settings, "username");
				std::string password = obs_data_get_string(settings, "password");
				std::string key = obs_data_get_string(settings, "key");

				out_jsonReturn = Json(Json::object{{"service", service}, {"protocol", protocol}, {"server", server}, {"use_auth", use_auth}, {"username", username}, {"password", password}, {"key", key}}).dump();
			}
			else
			{
				out_jsonReturn = Json(Json::object({{"error", "No service exists"}})).dump();
			}
		},
		Qt::BlockingQueuedConnection);
}

// Whether OBS's BasicOutputHandler builds its multitrack output for this service (rule changed in 32.0.0 and 32.0.1).
static bool ebOutputBuilds(obs_service_t *service)
{
	if (!service)
		return false;

	bool profileEnabled = false;
	bool profileFlagSet = false;

	if (config_t *profile = obs_frontend_get_profile_config())
	{
		profileEnabled = config_get_bool(profile, "Stream1", "EnableMultitrackVideo");
		profileFlagSet = config_has_user_value(profile, "Stream1", "EnableMultitrackVideo");
	}

	const char *serviceId = obs_service_get_id(service);
	bool isCustom = serviceId && strcmp(serviceId, "rtmp_custom") == 0;

	OBSDataAutoRelease settings = obs_service_get_settings(service);
	bool hasUrl = obs_data_has_user_value(settings, "multitrack_video_configuration_url");

	const uint32_t obsVersion = obs_get_version();

	if (obsVersion < MAKE_SEMANTIC_VERSION(32, 0, 0))
		return profileFlagSet ? profileEnabled : hasUrl;

	if (obsVersion < MAKE_SEMANTIC_VERSION(32, 0, 1))
		return profileEnabled && hasUrl;

	return profileEnabled && (hasUrl || isCustom);
}

// OBS builds its outputs when a profile loads, so a service swap that flips ebOutputBuilds() leaves the live handler wrong until the next profile switch.
static bool g_ebOutputsStale = false;
static bool g_ebProfileSwitching = false;

void PluginJsHandler::JS_SET_STREAMSETTINGS(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];
	const auto &param5Value = params["param5"];
	const auto &param6Value = params["param6"];
	const auto &param7Value = params["param7"];
	const auto &param8Value = params["param8"];
	const auto &param9Value = params["param9"];

	// "rtmp_custom" : "rtmp_common"
	std::string type = param2Value.string_value();
	std::string protocol = param3Value.string_value();
	std::string server = param4Value.string_value();
	bool use_auth = param5Value.bool_value();
	std::string username = param6Value.string_value();
	std::string password = param7Value.string_value();
	std::string key = param8Value.string_value();

	// services.json name, only for rtmp_common; otherwise "service" stays the type id
	std::string namedService = type == "rtmp_common" ? param9Value.string_value() : "";
	std::string service = namedService.empty() ? type : namedService;

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, &type, &service, &namedService, &protocol, &server, use_auth, &username, &password, &key, &out_jsonReturn]() {
			obs_service_t *oldService = obs_frontend_get_streaming_service();
			OBSDataAutoRelease hotkeyData = obs_hotkeys_save_service(oldService);

			OBSDataAutoRelease settings = obs_data_create();

			obs_data_set_string(settings, "service", service.c_str());
			obs_data_set_string(settings, "protocol", protocol.c_str());
			obs_data_set_string(settings, "server", server.c_str());
			obs_data_set_bool(settings, "use_auth", use_auth);
			obs_data_set_string(settings, "username", username.c_str());
			obs_data_set_string(settings, "password", password.c_str());
			obs_data_set_string(settings, "key", key.c_str());

			OBSServiceAutoRelease newService = obs_service_create(type.c_str(), "default_service", settings, hotkeyData);

			if (!newService)
			{
				out_jsonReturn = Json(Json::object({{"error", "Could not create the " + type + " service"}})).dump();
				return;
			}

			// rtmp_common fills this in only once it found the name in services.json
			if (!namedService.empty() && !obs_data_has_user_value(settings, "multitrack_video_disclaimer"))
			{
				out_jsonReturn = Json(Json::object({{"error", "Unknown rtmp_common service: " + namedService}})).dump();
				return;
			}

			const bool buildsBefore = ebOutputBuilds(oldService);

			obs_frontend_set_streaming_service(newService);
			obs_frontend_save_streaming_service();

			if (ebOutputBuilds(newService) != buildsBefore)
				g_ebOutputsStale = true;

			OBSDataAutoRelease applied = obs_service_get_settings(newService);
			const char *configUrl = obs_data_get_string(applied, "multitrack_video_configuration_url");

			out_jsonReturn = Json(Json::object({
						      {"type", obs_service_get_id(newService)},
						      {"service", obs_data_get_string(applied, "service")},
						      {"server", obs_data_get_string(applied, "server")},
						      {"eb_config_url_present", configUrl && *configUrl},
					      }))
						 .dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_QUERY_DOCKS(const Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, &out_jsonReturn]() {
			std::vector<Json> dockInfo;

			QList<QDockWidget *> docks = mainWindow->findChildren<QDockWidget *>();
			foreach(QDockWidget * dock, docks)
			{
				bool isSlabs = false;
				std::string name = dock->objectName().toStdString();
				std::string url;

				// Translate the global coordinates to coordinates relative to the main window
				QRect globalGeometry = dock->geometry();
				QRect mainWindowGeometry = mainWindow->geometry();
				int x = globalGeometry.x() - mainWindowGeometry.x();
				int y = globalGeometry.y() - mainWindowGeometry.y();
				int width = dock->width();
				int height = dock->height();
				bool floating = dock->isFloating();
				bool visible = dock->isVisible();
				std::string dockName = dock->objectName().toStdString();
				std::string dockTitle = dock->windowTitle().toStdString();

				if (dock->property("isSlabs").isValid())
				{
					isSlabs = true;
					QCefWidgetInternal *widget = (QCefWidgetInternal *)dock->widget();

					if (auto browser = widget->cefBrowser)
					{
						if (auto mainframe = browser->GetMainFrame())
							url = mainframe->GetURL();
					}
				}

				// Create a Json object for this dock widget and add it to the panelInfo vector
				dockInfo.push_back(Json::object{{"name", name}, {"x", x}, {"y", y}, {"width", width}, {"height", height}, {"floating", floating},
					{"isSlabs", isSlabs}, {"url", url}, {"visible", visible}, {"title", dockTitle}});
			}

			// Convert the panelInfo vector to a Json object and dump string
			Json ret = dockInfo;
			out_jsonReturn = ret.dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_DOCK_SWAP(const Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string objectName1 = param2Value.string_value();
	std::string objectName2 = param3Value.string_value();

	// Assume failure until we find the docks and swap them
	out_jsonReturn = Json(Json::object({{"error", "Did not find docks with objectNames: " + objectName1 + " and " + objectName2}})).dump();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, objectName1, objectName2, &out_jsonReturn]() {
			QDockWidget *dock1 = nullptr;
			QDockWidget *dock2 = nullptr;

			QList<QDockWidget *> docks = mainWindow->findChildren<QDockWidget *>();
			foreach(QDockWidget * dock, docks)
			{
				if (dock->objectName().toStdString() == objectName1)
					dock1 = dock;
				else if (dock->objectName().toStdString() == objectName2)
					dock2 = dock;

				if (dock1 && dock2)
					break;
			}

			if (dock1 && dock2)
			{
				QRect geo1 = dock1->geometry();
				QRect geo2 = dock2->geometry();

				// Swap the geometries
				dock1->setGeometry(geo2);
				dock2->setGeometry(geo1);

				out_jsonReturn = Json(Json::object{{"status", "success"}}).dump();
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_DOCK_RESIZE(const Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];

	std::string objectName = param2Value.string_value();
	int width = param3Value.int_value();
	int height = param4Value.int_value();

	// An error for now, if we succeed this is overwritten
	out_jsonReturn = Json(Json::object({{"error", "Did not find dock with objectName: " + objectName}})).dump();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, objectName, width, height, &out_jsonReturn]() {

			if (auto dock = findDock(objectName))
			{
				SlDockEventFilter::requestSize(dock, width, height);
				out_jsonReturn = Json(Json::object{{"status", "success"}}).dump();
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_DOCK_SETAREA(const Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string objectName = param2Value.string_value();
	int areaMask = param3Value.int_value();

	// An error for now, if we succeed this is overwritten
	out_jsonReturn = Json(Json::object({{"error", "Did not find dock with objectName: " + objectName}})).dump();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, objectName, areaMask, &out_jsonReturn]() {
			// Find the panel by name (assuming the name is stored as a property)
			QList<QDockWidget *> docks = mainWindow->findChildren<QDockWidget *>();
			foreach(QDockWidget * dock, docks)
			{
				if (dock->objectName().toStdString() == objectName)
				{
					if (dock->isFloating())
						dock->setFloating(false);

					// Map the input area mask to the corresponding Qt::DockWidgetArea
					Qt::DockWidgetArea dockArea = static_cast<Qt::DockWidgetArea>(areaMask & Qt::DockWidgetArea_Mask);
					mainWindow->addDockWidget(dockArea, dock);
					out_jsonReturn = Json(Json::object{{"status", "success"}}).dump();
					break;
				}
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_DOCK_EXECUTEJAVASCRIPT(const Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string objectName = param2Value.string_value();
	std::string javascriptcode = param3Value.string_value();

	if (javascriptcode.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid params"}})).dump();
		return;
	}

	// An error for now, if we succeed this is overwritten
	out_jsonReturn = Json(Json::object({{"error", "Did not find dock with objectName: " + objectName}})).dump();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, javascriptcode, objectName, &out_jsonReturn]() {

			if (auto dock = findDock(objectName))
			{
				if (dock->property("isSlabs").isValid())
				{
					QCefWidgetInternal *widget = (QCefWidgetInternal *)dock->widget();

					if (auto browser = widget->cefBrowser)
					{
						if (auto mainframe = browser->GetMainFrame())
						{
							mainframe->ExecuteJavaScript(javascriptcode.c_str(), mainframe->GetURL().c_str(), 0);
							out_jsonReturn = Json(Json::object{{"status", "Found dock and ran ExecuteJavaScript on " + mainframe->GetURL().ToString()}}).dump();
						}
					}
				}
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_TOGGLE_USER_INPUT(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();
	bool enable = params["param2"].bool_value();

	QMetaObject::invokeMethod(
		mainWindow, [mainWindow, enable]() { ::EnableWindow(reinterpret_cast<HWND>(mainWindow->winId()), enable); }, Qt::BlockingQueuedConnection);
}


void PluginJsHandler::JS_DOCK_NEW_BROWSER_DOCK(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];

	std::string title = param2Value.string_value();
	std::string url = param3Value.string_value();
	std::string objectName = param4Value.string_value();

	if (objectName.empty() || title.empty() || url.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid params"}})).dump();
		return;
	}

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, objectName, title, url, &out_jsonReturn]() {

			// Check duplication
			if (findDock(objectName))
			{
				out_jsonReturn = Json(Json::object({{"error", "Already exists"}})).dump();
				return;
			}

			obs_frontend_add_dock_by_id(objectName.c_str(), title.c_str(), nullptr);

			if (auto dock = findDock(objectName))
			{
				static QCef *qcef = obs_browser_init_panel();

				QCefWidget *browser = qcef->create_widget(dock, url, nullptr);

				dock->setWidget(browser);
				dock->setWindowTitle(title.c_str());
				dock->setObjectName(objectName.c_str());
				dock->setProperty("isSlabs", true);

				dock->resize(460, 600);
				dock->setMinimumSize(80, 80);
				dock->setWindowTitle(title.c_str());
				dock->setAllowedAreas(Qt::AllDockWidgetAreas);
				dock->installEventFilter(new SlDockEventFilter(dock));

				//mainWindow->addDockWidget(Qt::LeftDockWidgetArea, dock);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_QT_INVOKE_CLICK_ON_STREAM_BUTTON(const Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();
	out_jsonReturn = Json(Json::object{{"status", "failure"}}).dump();

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, &out_jsonReturn]() {
			if (QApplication::activeModalWidget())
			{
				out_jsonReturn = Json(Json::object{{"error", "activeModalWidget"}}).dump();
			}
			else
			{
				QtGuiModifications::instance().outsideInvokeClickStreamButton();
				out_jsonReturn = Json(Json::object{{"status", "success"}}).dump();
			}
		},
		Qt::BlockingQueuedConnection);

}

void PluginJsHandler::JS_QT_SET_JS_ON_CLICK_STREAM(const Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string jsstr = param2Value.string_value();

	QtGuiModifications::instance().setJavascriptToCallOnStreamClick(jsstr);
	out_jsonReturn = Json(Json::object{{"status", "success"}}).dump();
}

void PluginJsHandler::JS_GET_MAIN_WINDOW_GEOMETRY(const Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, &out_jsonReturn]() {
			int x = mainWindow->geometry().x();
			int y = mainWindow->geometry().y();
			int width = mainWindow->width();
			int height = mainWindow->height();
			out_jsonReturn = Json(Json::object{{{"x", x}, {"y", y}, {"width", width}, {"height", height}}}).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_DOCK_SETURL(const Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string objectName = param2Value.string_value();
	std::string url = param3Value.string_value();

	if (url.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid params"}})).dump();
		return;
	}

	// An error for now, if we succeed this is overwritten
	out_jsonReturn = Json(Json::object({{"error", "Did not find dock with objectName: " + objectName}})).dump();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, url, objectName, &out_jsonReturn]() {

			if (auto dock = findDock(objectName))
			{
				if (dock->property("isSlabs").isValid())
				{
					QCefWidgetInternal *widget = (QCefWidgetInternal *)dock->widget();
					widget->setURL(url.c_str());
					out_jsonReturn = Json(Json::object{{"status", "success"}}).dump();
				}
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_TOGGLE_DOCK_VISIBILITY(const Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string objectName = param2Value.string_value();
	bool visible = param3Value.bool_value();

	// An error for now, if we succeed this is overwritten
	out_jsonReturn = Json(Json::object({{"error", "Did not find dock with objectName: " + objectName}})).dump();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, visible, objectName, &out_jsonReturn]() {
			QList<QDockWidget *> docks = mainWindow->findChildren<QDockWidget *>();
			foreach(QDockWidget * dock, docks)
			{
				if (dock->objectName().toStdString() == objectName)
				{
					dock->setVisible(visible);
					out_jsonReturn = Json(Json::object{{"status", "success"}}).dump();
					break;
				}
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_DOCK_SETTITLE(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string objectName = param2Value.string_value();
	std::string newTitle = param3Value.string_value();

	// An error for now, if we succeed this is overwritten
	out_jsonReturn = Json(Json::object({{"error", "Did not find dock with objectName: " + objectName}})).dump();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, newTitle, objectName, &out_jsonReturn]() {
			QList<QDockWidget *> docks = mainWindow->findChildren<QDockWidget *>();
			foreach(QDockWidget * dock, docks)
			{
				if (dock->objectName().toStdString() == objectName)
				{
					//QAction *action = reinterpret_cast<QAction *>(dock->property("actionptr").toULongLong());
					//action->setText(newTitle.c_str());
					dock->setWindowTitle(newTitle.c_str());
					out_jsonReturn = Json(Json::object({{"status", "success"}})).dump();
					break;
				}
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_DOCK_RENAME(const json11::Json &params, std::string &out_jsonReturn)
{
	out_jsonReturn = Json(Json::object({{"error", "deprecated"}})).dump();
}

void PluginJsHandler::JS_DESTROY_DOCK(const Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string objectName = param2Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, objectName, &out_jsonReturn]() {
			//obs_frontend_remove_dock(objectName.c_str());
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SOURCE_GET_SETTINGS(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string sourceName = param2Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, sourceName, &out_jsonReturn]() {
			OBSSourceAutoRelease existingSource = obs_get_source_by_name(sourceName.c_str());
			if (existingSource == nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + sourceName}})).dump();
				return;
			}

			obs_data_t *settingsSource = obs_source_get_settings(existingSource);
			if (settingsSource == nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Error getting settings from " + sourceName}})).dump();
				return;
			}

			out_jsonReturn = Json(obs_data_get_json(settingsSource)).dump();
			obs_data_release(settingsSource);
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SOURCE_SET_SETTINGS(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	std::string sourceName = param2Value.string_value();
	std::string settingsJson = param3Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, sourceName, settingsJson, &out_jsonReturn]() {
			OBSSourceAutoRelease existingSource = obs_get_source_by_name(sourceName.c_str());
			if (existingSource == nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + sourceName}})).dump();
				return;
			}

			obs_data_t *newSettings = obs_data_create_from_json(settingsJson.c_str());
			if (newSettings == nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Error parsing settings JSON"}})).dump();
				return;
			}

			obs_source_update(existingSource, newSettings);
			obs_data_release(newSettings);

			out_jsonReturn = Json(Json::object({{"success", true}})).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_TRANSITION_GET_SETTINGS(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string sourceName = param2Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, sourceName, &out_jsonReturn]() {
			obs_frontend_source_list transitions = {};
			obs_frontend_get_transitions(&transitions);

			OBSSourceAutoRelease transition;
			for (size_t i = 0; i < transitions.sources.num; i++)
			{
				obs_source_t *source = transitions.sources.array[i];
				if (obs_source_get_name(source) == sourceName)
				{
					transition = obs_source_get_ref(source);
					break;
				}
			}

			obs_frontend_source_list_free(&transitions);

			if (!transition)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find transition named " + sourceName}})).dump();
				return;
			}

			obs_data_t *settingsSource = obs_source_get_settings(transition);
			if (settingsSource == nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Error getting settings from " + sourceName}})).dump();
				return;
			}

			out_jsonReturn = Json(obs_data_get_json(settingsSource)).dump();
			obs_data_release(settingsSource);
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_TRANSITION_SET_SETTINGS(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	std::string sourceName = param2Value.string_value();
	std::string settingsJson = param3Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, sourceName, settingsJson, &out_jsonReturn]() {
			obs_frontend_source_list transitions = {};
			obs_frontend_get_transitions(&transitions);

			OBSSourceAutoRelease transition;
			for (size_t i = 0; i < transitions.sources.num; i++)
			{
				obs_source_t *source = transitions.sources.array[i];
				if (obs_source_get_name(source) == sourceName)
				{
					transition = obs_source_get_ref(source);
					break;
				}
			}

			obs_frontend_source_list_free(&transitions);

			if (!transition)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find transition named " + sourceName}})).dump();
				return;
			}

			obs_data_t *newSettings = obs_data_create_from_json(settingsJson.c_str());
			if (newSettings == nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Error parsing settings JSON"}})).dump();
				return;
			}

			obs_source_update(transition, newSettings);
			obs_data_release(newSettings);

			out_jsonReturn = Json(Json::object({{"success", true}})).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_SET_CURRENT_TRANSITION(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string sourceName = param2Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[sourceName, &out_jsonReturn]() {
			obs_frontend_source_list transitions = {};
			obs_frontend_get_transitions(&transitions);

			OBSSourceAutoRelease transition;
			for (size_t i = 0; i < transitions.sources.num; i++)
			{
				obs_source_t *source = transitions.sources.array[i];
				if (obs_source_get_name(source) == sourceName)
				{
					transition = obs_source_get_ref(source);
					break;
				}
			}

			obs_frontend_source_list_free(&transitions);

			if (!transition)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find transition named " + sourceName}})).dump();
				return;
			}

			obs_frontend_set_current_transition(transition);
			out_jsonReturn = Json(Json::object({{"success", true}})).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SAVE_SL_BROWSER_DOCKS(const json11::Json& params, std::string& out_jsonReturn)
{
	saveSlabsBrowserDocks();
	out_jsonReturn = Json(Json::object({{"success", true}})).dump();
}

void PluginJsHandler::JS_GET_IS_OBS_STREAMING(const json11::Json &params, std::string &out_jsonReturn)
{
	out_jsonReturn = Json(Json::object({{"value", obs_frontend_streaming_active()}})).dump();
}

void PluginJsHandler::JS_SOURCE_FILTER_ADD(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	std::string sourceName = param2Value.string_value();
	std::string filterName = param3Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[sourceName, filterName, &out_jsonReturn]() {
			OBSSourceAutoRelease source = obs_get_source_by_name(sourceName.c_str());

			if (!source)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find source named " + sourceName}})).dump();
				return;
			}

			OBSSourceAutoRelease filter = obs_get_source_by_name(filterName.c_str());

			if (!filter)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find filter named " + filterName}})).dump();
				return;
			}

			if (obs_source_get_type(filter) != OBS_SOURCE_TYPE_FILTER)
			{
				out_jsonReturn = Json(Json::object({{"error", filterName + " is not a filter"}})).dump();
				return;
			}

			if (obs_source_t *parent = obs_filter_get_parent(filter))
			{
				out_jsonReturn = Json(Json::object({{"error", "Filter is already attached to " + std::string(obs_source_get_name(parent))}})).dump();
				return;
			}

			obs_source_filter_add(source, filter);

			if (obs_filter_get_parent(filter) != source.Get())
			{
				out_jsonReturn = Json(Json::object({{"error", "Filter is not compatible with the source"}})).dump();
				return;
			}

			out_jsonReturn = Json(Json::object({{"success", true}})).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SOURCE_FILTER_REMOVE(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	std::string sourceName = param2Value.string_value();
	std::string filterName = param3Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[sourceName, filterName, &out_jsonReturn]() {
			OBSSourceAutoRelease source = obs_get_source_by_name(sourceName.c_str());

			if (!source)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find source named " + sourceName}})).dump();
				return;
			}

			OBSSourceAutoRelease filter = obs_get_source_by_name(filterName.c_str());

			if (!filter)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find filter named " + filterName}})).dump();
				return;
			}

			if (obs_filter_get_parent(filter) != source.Get())
			{
				out_jsonReturn = Json(Json::object({{"error", "Filter is not attached to " + sourceName}})).dump();
				return;
			}

			obs_source_filter_remove(source, filter);
			out_jsonReturn = Json(Json::object({{"success", true}})).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_REMOVE_TRANSITION(const json11::Json &params, std::string &out_jsonReturn)
{
#if LIBOBS_API_MAJOR_VER >= 32
	out_jsonReturn = Json(Json::object({{"error", "obs_remove_transition is not supported on this OBS version"}})).dump();
#else
	const auto &param2Value = params["param2"];
	std::string sourceName = param2Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, sourceName, &out_jsonReturn]() {
			obs_frontend_source_list transitions = {};
			obs_frontend_get_transitions(&transitions);

			OBSSourceAutoRelease transition;
			for (size_t i = 0; i < transitions.sources.num; i++)
			{
				obs_source_t *source = transitions.sources.array[i]; 
				if (obs_source_get_name(source) == sourceName)
				{
					transition = obs_source_get_ref(source);
					break;
				}
			}

			obs_frontend_source_list_free(&transitions);

			if (!transition)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find transition named " + sourceName}})).dump();
				return;
			}
						
			// TODO: OBS needs frontend support for this, I'm looking for their transitions widget and manipulating it here with duplicated code from the UI
			QList<QWidget *> allWidgets = mainWindow->findChildren<QWidget *>();
			foreach(QWidget * widget, allWidgets)
			{
				if (widget->objectName().toStdString() == "transitions")
				{
					QComboBox *transitions = (QComboBox *)widget;
					int idx = transitions->findData(QVariant::fromValue<OBSSource>(transition.Get()));

					if (idx == -1)
					{
						out_jsonReturn = Json(Json::object({{"error", "Transition not found in the transitions widget"}})).dump();
						return;
					}

					transitions->removeItem(idx);
					out_jsonReturn = Json(Json::object({{"success", true}})).dump();
					return;
				}
			}

			out_jsonReturn = Json(Json::object({{"error", "Unable to find transitions widget"}})).dump();
		},
		Qt::BlockingQueuedConnection);
#endif
}

void PluginJsHandler::JS_OBS_GET_TRANSITIONS(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[&out_jsonReturn]() {
			obs_frontend_source_list list = {};
			obs_frontend_get_transitions(&list);
			OBSSourceAutoRelease current = obs_frontend_get_current_transition();

			Json::array transitions;
			for (size_t i = 0; i < list.sources.num; i++)
			{
				obs_source_t *source = list.sources.array[i];
				transitions.push_back(Json::object({
					{"name", obs_source_get_name(source)},
					{"uuid", obs_source_get_uuid(source)},
					{"id", obs_source_get_id(source)},
					{"current", source == current.Get()},
					{"configurable", obs_source_configurable(source)},
					{"fixed", obs_transition_fixed(source)},
				}));
			}

			obs_frontend_source_list_free(&list);
			out_jsonReturn = Json(Json::object({{"transitions", transitions}, {"duration", obs_frontend_get_transition_duration()}})).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_ADD_TRANSITION(const json11::Json& params, std::string& out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	std::string id = param2Value.string_value();
	std::string sourceName = param3Value.string_value();

	if (!isTransitionType(id))
	{
		out_jsonReturn = Json(Json::object({{"error", "Not a transition type: " + id}})).dump();
		return;
	}

	if (sourceName.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "The transition needs a name"}})).dump();
		return;
	}

#if LIBOBS_API_MAJOR_VER >= 32
	out_jsonReturn = Json(Json::object({{"error", "obs_add_transition is not supported on this OBS version"}})).dump();
#else
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, id, sourceName, &out_jsonReturn]() {

			obs_frontend_source_list transitions = {};
			obs_frontend_get_transitions(&transitions);

			OBSSourceAutoRelease transition;
			for (size_t i = 0; i < transitions.sources.num; i++)
			{
				obs_source_t *source = transitions.sources.array[i];
				if (obs_source_get_name(source) == sourceName)
				{
					transition = obs_source_get_ref(source);
					break;
				}
			}

			obs_frontend_source_list_free(&transitions);

			if (transition != nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Transition already exists named " + sourceName}})).dump();
				return;
			}

			// TODO: OBS needs frontend support for this, I'm looking for their transitions widget and manipulating it here with duplicated code from the UI
			QList<QWidget *> allWidgets = mainWindow->findChildren<QWidget *>();
			foreach(QWidget * widget, allWidgets)
			{
				if (widget->objectName().toStdString() == "transitions")
				{
					QComboBox *transitions = (QComboBox *)widget;
					obs_source_t *source = obs_source_create_private(id.c_str(), sourceName.c_str(), NULL);

					if (!source)
					{
						out_jsonReturn = Json(Json::object({{"error", "Failed to create the object"}})).dump();	
						return;
					}

					auto onTransitionStop = [](void *data, calldata_t *) {
						QMainWindow *window = (QMainWindow *)data;
						QMetaObject::invokeMethod(window, "TransitionStopped", Qt::QueuedConnection);
					};

					auto onTransitionFullStop = [](void *data, calldata_t *) {
						QMainWindow *window = (QMainWindow *)data;
						QMetaObject::invokeMethod(window, "TransitionFullyStopped", Qt::QueuedConnection);
					};

					signal_handler_t *handler = obs_source_get_signal_handler(source);
					signal_handler_connect(handler, "transition_video_stop", onTransitionStop, mainWindow);
					signal_handler_connect(handler, "transition_stop", onTransitionFullStop, mainWindow);

					transitions->addItem(sourceName.c_str(), QVariant::fromValue(OBSSource(source)));
					//transitions->setCurrentIndex(transitions->count() - 1);

					obs_source_release(source);

					out_jsonReturn = Json(Json::object({{"success", true}})).dump();
					return;
				}
			}

			out_jsonReturn = Json(Json::object({{"error", "Unable to find transitions widget"}})).dump();
		},
		Qt::BlockingQueuedConnection);
#endif
}

void PluginJsHandler::JS_OBS_TOGGLE_HIDE_SELF(const json11::Json& params, std::string& out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();
	bool boolval = param2Value.bool_value();
	
	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, boolval, &out_jsonReturn]() {
			mainWindow->setHidden(boolval);
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_BRING_FRONT(const json11::Json& params, std::string& out_jsonReturn)
{
	DWORD currentProcessId = ::GetCurrentProcessId();

	EnumWindows(
		[](HWND hWnd, LPARAM lParam) -> BOOL {
			DWORD processId;
			::GetWindowThreadProcessId(hWnd, &processId);

			if (processId == (DWORD)lParam)
				WindowsFunctions::ForceForegroundWindow(hWnd);
			
			return TRUE;
		},
		(LPARAM)currentProcessId);
}

void PluginJsHandler::JS_GET_CURRENT_SCENE(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param2"].string_value();

	// These handlers take no scene name, so there is no resolveSceneSource to reject an unknown
	//	canvas for them: without this the vertical branch is simply skipped and main is read instead.
	if (!isKnownCanvas(canvas_name))
	{
		out_jsonReturn = unknownCanvasError(canvas_name);
		return;
	}

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, mainWindow, &out_jsonReturn]() {
			if (isVerticalCanvas(canvas_name))
			{
				std::string name = SlDualOutput::instance().activeSceneName();

				if (name.empty())
					out_jsonReturn = Json(Json::object({{"error", "Empty current scene."}})).dump();
				else
					out_jsonReturn = Json(Json::object({{"name", name}})).dump();
				return;
			}

			OBSSourceAutoRelease current_scene_source = obs_frontend_get_current_scene();

			if (current_scene_source == nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Empty current scene."}})).dump();
				return;
			}

			auto rawName = obs_source_get_name(current_scene_source);
			out_jsonReturn = Json(Json::object({{"name", rawName ? rawName : ""}})).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SET_CURRENT_SCENE(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string scene_name = param2Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param3"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, mainWindow, scene_name, &out_jsonReturn]() {
			if (isVerticalCanvas(canvas_name))
			{
				// Goes through the controller: it also drives the transition, the docks and persistence.
				if (!SlDualOutput::instance().sceneSetActive(scene_name))
					out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
				return;
			}

			OBSSourceAutoRelease source = resolveSceneSource(canvas_name, scene_name);
			if (!source)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(source))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
				obs_frontend_set_current_scene(source);
		},
		Qt::BlockingQueuedConnection);
}

static Json sceneItemToJson(obs_sceneitem_t *item);

void PluginJsHandler::JS_SCENE_ADD(const json11::Json& params, std::string& out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param4"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[this, canvas_name, mainWindow, scene_name, source_name, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			OBSSourceAutoRelease source = obs_get_source_by_name(source_name.c_str());
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!source)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + source_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);

				if (obs_scene_find_source(scene_obj, source_name.c_str()))
				{
					out_jsonReturn = Json(Json::object({{"error", "The source is already in the scene"}})).dump();
					return;
				}

				obs_sceneitem_t *scene_item = obs_scene_add(scene_obj, source);
				saveVerticalEdit(canvas_name);
				if (!scene_item)
					out_jsonReturn = Json(Json::object({{"error", "Failed to add source to scene"}})).dump();
				else
				{
					releaseDetached(source);
					out_jsonReturn = Json(Json::object({{"item", sceneItemToJson(scene_item)}})).dump();
				}
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SOURCE_GET_PROPERTIES(const json11::Json& params, std::string& out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string source_name = param2Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, source_name, &out_jsonReturn]() {
			OBSSourceAutoRelease existingSource = obs_get_source_by_name(source_name.c_str());

			if (existingSource == nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Source not found: " + source_name}})).dump();
				return;
			}

			obs_properties_t *prp = obs_source_properties(existingSource);
			obs_data_t *settings = obs_source_get_settings(existingSource);

			Json::array jsonProperties;

			const char *buf = nullptr;
			for (obs_property_t *p = obs_properties_first(prp); (p != nullptr); obs_property_next(&p))
			{
				Json::object propJson;
				const char *name = obs_property_name(p);

				switch (obs_property_get_type(p))
				{
				case OBS_PROPERTY_BOOL:
				{
					propJson = {{name, obs_data_get_bool(settings, name)}};
					break;
				}
				case OBS_PROPERTY_INT:
				{
					Json::object valueObj;
					valueObj["type"] = "integer";
					valueObj["value"] = (int)obs_data_get_int(settings, name);
					valueObj["min"] = obs_property_int_min(p);
					valueObj["max"] = obs_property_int_max(p);
					valueObj["step"] = obs_property_int_step(p);
					propJson[name] = valueObj;
					break;
				}
				case OBS_PROPERTY_FLOAT:
				{
					Json::object valueObj = {{"type", "float"}, {"value", obs_data_get_double(settings, name)}, {"min", obs_property_float_min(p)}, {"max", obs_property_float_max(p)}, {"step", obs_property_float_step(p)}};
					propJson[name] = valueObj;
					break;
				}
				case OBS_PROPERTY_TEXT:
				{
					const char *valueBuf = obs_data_get_string(settings, name);
					std::string value = valueBuf ? valueBuf : "";
					Json::object valueObj = {{"type", "text"}, {"value", value}};
					propJson[name] = valueObj;
					break;
				}
				case OBS_PROPERTY_PATH: {
					const char *valueBuf = obs_data_get_string(settings, name);
					const char *filterBuf = obs_property_path_filter(p);
					const char *defaultPathBuf = obs_property_path_default_path(p);

					Json::object valueObj = {{"type", "path"}, {"value", valueBuf ? valueBuf : ""}, {"filter", filterBuf ? filterBuf : ""}, {"default_path", defaultPathBuf ? defaultPathBuf : ""}};
					propJson[name] = valueObj;
					break;
				}
				case OBS_PROPERTY_LIST:
				{
					enum ListType
					{
						InvalidListType,
						Editable,
						List,
					};

					enum Format
					{
						InvalidFormat,
						Integer,
						Float,
						String,
					};

					Json::array itemsArray;
					size_t items = obs_property_list_item_count(p);

					ListType fieldType = ListType(obs_property_list_type(p));
					Format format = Format(obs_property_list_format(p));

					for (size_t idx = 0; idx < items; ++idx)
					{
						const char *itemBuf = obs_property_list_item_name(p, idx);
						Json::object entry = {{"name", itemBuf ? itemBuf : ""}, {"enabled", !obs_property_list_item_disabled(p, idx)}};

						switch (format)
						{
						case Format::Integer:
							entry["value_int"] = (int)obs_property_list_item_int(p, idx);
							break;
						case Format::Float:
							entry["value_float"] = obs_property_list_item_float(p, idx);
							break;
						case Format::String:
							entry["value_string"] = (itemBuf = obs_property_list_item_string(p, idx)) ? itemBuf : "";
							break;
						}
						itemsArray.push_back(entry);
					}

					Json::object listObj = {{"type", "list"},
								{"field_type", static_cast<int>(fieldType)}, // Assuming you want to store the enum value
								{"format", static_cast<int>(format)},
								{"items", itemsArray}};

					propJson[name] = listObj;
					break;
				}

				case OBS_PROPERTY_COLOR_ALPHA:
				case OBS_PROPERTY_COLOR:
				{
					propJson["type"] = "ColorProperty";
					propJson["field_type"] = (int)obs_property_int_type(p);
					propJson["value"] = (int)obs_data_get_int(settings, name);
					break;
				}
				case OBS_PROPERTY_BUTTON:
					propJson["type"] = "ButtonProperty";
					break;
				case OBS_PROPERTY_FONT:
				{
					obs_data_t *font_obj = obs_data_get_obj(settings, name);
					propJson["type"] = "FontProperty";
					propJson["face"] = (buf = obs_data_get_string(font_obj, "face")) != nullptr ? buf : "";
					propJson["style"] = (buf = obs_data_get_string(font_obj, "style")) != nullptr ? buf : "";
					propJson["path"] = (buf = obs_data_get_string(font_obj, "path")) != nullptr ? buf : "";
					propJson["size"] = (int)obs_data_get_int(font_obj, "size");
					propJson["flags"] = (int)obs_data_get_int(font_obj, "flags");
					break;
				}
				case OBS_PROPERTY_EDITABLE_LIST:
				{
					propJson["type"] = "EditableListProperty";
					propJson["field_type"] = int(obs_property_editable_list_type(p));
					propJson["filter"] = (buf = obs_property_editable_list_filter(p)) != nullptr ? buf : "";
					propJson["default_path"] = (buf = obs_property_editable_list_default_path(p)) != nullptr ? buf : "";

					obs_data_array_t *array = obs_data_get_array(settings, name);
					size_t count = obs_data_array_count(array);
					json11::Json::array valuesArray;

					for (size_t idx = 0; idx < count; ++idx)
					{
						obs_data_t *item = obs_data_array_item(array, idx);
						valuesArray.push_back((buf = obs_data_get_string(item, "value")) != nullptr ? buf : "");
					}
					propJson["values"] = valuesArray;
					break;
				}

				case OBS_PROPERTY_FRAME_RATE:
				{
					propJson["type"] = "FrameRateProperty";
					size_t num_ranges = obs_property_frame_rate_fps_ranges_count(p);
					json11::Json::array rangesArray;

					for (size_t idx = 0; idx < num_ranges; idx++)
					{
						auto min = obs_property_frame_rate_fps_range_min(p, idx);
						auto max = obs_property_frame_rate_fps_range_max(p, idx);

						json11::Json::object minObj;
						minObj["numerator"] = (int)min.numerator;
						minObj["denominator"] = (int)min.denominator;

						json11::Json::object maxObj;
						maxObj["numerator"] = (int)max.numerator;
						maxObj["denominator"] = (int)max.denominator;

						json11::Json::object rangeObj;
						rangeObj["minimum"] = minObj;
						rangeObj["maximum"] = maxObj;

						rangesArray.push_back(rangeObj);
					}

					propJson["ranges"] = rangesArray;

					size_t num_options = obs_property_frame_rate_options_count(p);
					json11::Json::array optionsArray;

					for (size_t idx = 0; idx < num_options; idx++)
					{
						auto min = obs_property_frame_rate_fps_range_min(p, idx), max = obs_property_frame_rate_fps_range_max(p, idx);
						json11::Json::object optionObj;

						optionObj["name"] = (buf = obs_property_frame_rate_option_name(p, idx)) != nullptr ? buf : "";
						optionObj["description"] = (buf = obs_property_frame_rate_option_description(p, idx)) != nullptr ? buf : "";

						optionsArray.push_back(optionObj);
					}
					propJson["options"] = optionsArray;

					media_frames_per_second fps = {};
					if (obs_data_get_frames_per_second(settings, name, &fps, nullptr))
						propJson["current_fps"] = json11::Json::object{{"numerator", (int)fps.numerator}, {"denominator", (int)fps.denominator}};

					break;
				}
				}

				jsonProperties.push_back(propJson);
			}

			Json output = jsonProperties;
			out_jsonReturn = output.dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_CREATE_SCENE(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string scene_name = param2Value.string_value();

	if (scene_name.empty() || scene_name.size() > 1024)
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid scene name " + scene_name}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param3"].string_value();

	// Creation is the one path where an unresolved scene means "the name is free, go ahead", so an
	//	unknown canvas must be rejected outright: resolveSceneSource returning null is not enough here.
	if (!isKnownCanvas(canvas_name))
	{
		out_jsonReturn = unknownCanvasError(canvas_name);
		return;
	}

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, mainWindow, scene_name, &out_jsonReturn]() {
			if (isVerticalCanvas(canvas_name))
			{
				if (!SlDualOutput::instance().available())
					out_jsonReturn = Json(Json::object({{"error", "Dual output canvas unavailable"}})).dump();
				else if (!SlDualOutput::instance().sceneCreate(scene_name))
					out_jsonReturn = Json(Json::object({{"error", "Failed to create scene."}})).dump();
				return;
			}

			OBSSourceAutoRelease existing = resolveSceneSource(canvas_name, scene_name);

			if (existing != nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Source with that name exists"}})).dump();
				return;
			}

			OBSSceneAutoRelease scene = obs_scene_create(scene_name.c_str());
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Failed to create scene."}})).dump();
						
		},
		Qt::BlockingQueuedConnection);
}

// One job object shared by every exe we launch. KILL_ON_JOB_CLOSE ties them all to our lifetime,
// so this handle is created once and released in the destructor rather than per launch.
HANDLE PluginJsHandler::getChildJob()
{
	if (m_childJob)
		return m_childJob;

	HANDLE job = CreateJobObjectW(nullptr, nullptr);

	if (!job)
		return nullptr;

	JOBOBJECT_EXTENDED_LIMIT_INFORMATION jobInfo = {};
	jobInfo.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;

	if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jobInfo, sizeof(jobInfo)))
	{
		// Without the limit the job buys us nothing, so don't hold a handle to it.
		CloseHandle(job);
		return nullptr;
	}

	m_childJob = job;
	return m_childJob;
}

// A process handle is signalled once the process ends, so this answers the question exactly.
// GetExitCodeProcess cannot: STILL_ACTIVE is 259, which is also a legal exit code, so a child
// that exits with 259 would read as running for as long as the plugin is up.
static bool isChildRunning(HANDLE process)
{
	return WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
}

// Release the children that have already exited. A zero timeout makes each check a state query
// rather than a wait, so this stays cheap even over a map that has got out of hand, and it is
// the same predicate sys_isProcessRunning answers with - nothing is dropped here that it would
// still call running.
size_t PluginJsHandler::reapExitedChildren()
{
	size_t reaped = 0;

	for (auto it = m_childProcesses.begin(); it != m_childProcesses.end();)
	{
		if (isChildRunning(it->second))
		{
			++it;
			continue;
		}

		CloseHandle(it->second);
		it = m_childProcesses.erase(it);
		++reaped;
	}

	return reaped;
}

void PluginJsHandler::JS_RUN_STREAMLABS_EXE(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string fileName = param2Value.string_value();
	const bool hideWindow = params["param3"].bool_value();

	std::wstring folderPath = getDownloadsDir();

	// Confined like every other path this api takes: only something we put in the Streamlabs
	// folder may be launched. A name relative to that folder and an absolute path inside it -
	// which is the shape fs_downloadZip hands back - both resolve; anything else is refused.
	std::filesystem::path resolved;
	std::string err;

	if (!resolveWithinDownloads(folderPath, fileName, resolved, err))
	{
		out_jsonReturn = Json(Json::object({{"success", false}, {"error", err}})).dump();
		return;
	}

	std::wstring fullPath = resolved.wstring();

	// Tie the child's lifetime to ours: the launched exe is terminated if this (parent) process goes away.
	HANDLE hJob = getChildJob();

	STARTUPINFOW si = {sizeof(si)};
	PROCESS_INFORMATION pi = {};
	DWORD creationFlags = CREATE_SUSPENDED;

	if (hideWindow)
	{
		// SW_HIDE hides a GUI window; CREATE_NO_WINDOW suppresses the console a console app would otherwise get.
		si.dwFlags |= STARTF_USESHOWWINDOW;
		si.wShowWindow = SW_HIDE;
		creationFlags |= CREATE_NO_WINDOW;
	}

	BOOL success = CreateProcessW(fullPath.c_str(), nullptr, nullptr, nullptr, FALSE, creationFlags, nullptr, folderPath.c_str(), &si, &pi);

	if (success)
	{
		if (hJob)
			AssignProcessToJobObject(hJob, pi.hProcess);

		ResumeThread(pi.hThread);
		CloseHandle(pi.hThread);

		// Drained since the last pile-up, so a fresh one should warn from the floor again rather
		// than inherit a raised mark. Checked here rather than after the sweep below: the map
		// also shrinks through sys_stopProcess and sys_isProcessRunning, neither of which comes
		// anywhere near this branch.
		if (m_childProcesses.size() < kChildReapAt)
			m_childWarnAt = kChildReapAt;

		m_childProcesses[pi.dwProcessId] = pi.hProcess;

		// Nothing here on a normal launch: the branch is not taken until a caller has piled up
		// kChildReapAt of them without ever asking about one.
		if (m_childProcesses.size() >= kChildReapAt)
		{
			const size_t reaped = reapExitedChildren();
			const size_t live = m_childProcesses.size();

			if (live >= m_childWarnAt)
			{
				// Sweeping released nothing like enough, so these really are still running: a
				// caller leaking processes rather than handles, which is worth seeing in a log.
				blog(LOG_WARNING, "PluginJsHandler::JS_RUN_STREAMLABS_EXE %zu child processes are still running (released %zu)", live, reaped);
				m_childWarnAt = live * 2;
			}
		}

		out_jsonReturn = Json(Json::object({{"success", true}, {"pid", (int)pi.dwProcessId}})).dump();
	}
	else
	{
		out_jsonReturn = Json(Json::object({{"success", false}, {"error", "CreateProcess failed with error " + std::to_string(GetLastError())}})).dump();
	}
}

void PluginJsHandler::JS_DOWNLOAD_ZIP(const Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string url = param2Value.string_value();

	// Optional SHA-256 (hex). When provided, the downloaded zip must match it before we unpack anything.
	std::string expectedSha = params["param3"].string_value();
	std::wstring folderPath = getDownloadsDir();

	if (!folderPath.empty())
	{
		using namespace std::chrono;

		// Current time in miliseconds
		system_clock::time_point now = system_clock::now();
		auto duration = now.time_since_epoch();
		auto millis = duration_cast<milliseconds>(duration).count();
		std::wstring millis_str = std::to_wstring(millis);

		// ThreadID + MsTime should be unique, same threaID within 1ms window is a statistical improbability
		std::wstring subFolderPath = folderPath + L"\\" + std::to_wstring(GetCurrentThreadId()) + millis_str;
		std::wstring zipFilepath = subFolderPath + L"\\download.zip";

		CreateDirectoryW(folderPath.c_str(), NULL);
		CreateDirectoryW(subFolderPath.c_str(), NULL);

		if (WindowsFunctions::DownloadFile(url, ws_to_utf8(zipFilepath)))
		{
			// Verify the checksum (if one was supplied) before trusting the archive.
			bool shaOk = true;
			std::string shaError;

			if (!expectedSha.empty())
			{
				std::string actualSha;
				std::string hashErr;

				if (!sha256File(zipFilepath, actualSha, hashErr))
				{
					shaOk = false;
					shaError = "Failed to hash downloaded file: " + hashErr;
				}
				else
				{
					// Lowercase the expected hex so the compare is case-insensitive (actualSha is already lowercase).
					std::string expectedLower = expectedSha;
					for (char &c : expectedLower)
					{
						if (c >= 'A' && c <= 'Z')
							c = (char)(c - 'A' + 'a');
					}

					if (actualSha != expectedLower)
					{
						shaOk = false;
						shaError = "SHA-256 mismatch: expected " + expectedLower + ", got " + actualSha;
					}
				}
			}

			if (!shaOk)
			{
				out_jsonReturn = Json(Json::object({{"error", shaError}})).dump();
			}
			else
			{
				std::vector<std::filesystem::path> filepaths;
				std::string unzipError;
				bool unzipped = false;

				try
				{
					unzipped = WindowsFunctions::Unzip(ws_to_utf8(zipFilepath), std::filesystem::path(subFolderPath), filepaths, unzipError);
				}
				catch (const std::exception &)
				{
					unzipError = "Unexpected error while unpacking";
				}

				if (unzipped)
				{
					// Build json string now
					Json::array json_array;

					for (const auto &filepath : filepaths)
					{
						std::wstring native = filepath.wstring();

						// Use '\' for all just because
						std::replace(native.begin(), native.end(), L'/', L'\\');

						Json::object obj;
						obj["path"] = ws_to_utf8(native);
						json_array.push_back(obj);
					}

					out_jsonReturn = Json(json_array).dump();
				}
				else
				{
					out_jsonReturn = Json(Json::object({{"error", "Unzip file failed: " + unzipError}})).dump();
				}
			}
		}
		else
		{
			out_jsonReturn = Json(Json::object({{"error", "Http download file failed"}})).dump();
		}

		// zip file itself not needed
		::_wremove(zipFilepath.c_str());
	}
	else
	{
		out_jsonReturn = Json(Json::object({{"error", "File system can't access Local AppData folder"}})).dump();
	}
}

void PluginJsHandler::JS_DOWNLOAD_FILE(const Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string url = param2Value.string_value();
	std::string filename = param3Value.string_value();
	std::wstring folderPath = getDownloadsDir();

	if (filename.empty() || url.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid params"}})).dump();
		return;
	}

	/*
	 * The filename comes from the page and is concatenated onto a directory we made, so without
	 * this a caller could walk back out of the Streamlabs folder with '..' and have the download
	 * written anywhere it can reach.
	 *
	 * Checked as a leaf name rather than by resolving and comparing, because that is the whole
	 * contract here: the api documents a filename, and the directory it goes in is created empty
	 * for this one call, so a name carrying a separator or a drive had nowhere to land anyway.
	 * filename() differs from the path itself for exactly those, and '.' and '..' survive it.
	 */
	const std::filesystem::path leaf = utf8_to_ws(filename);

	if (leaf != leaf.filename() || leaf.filename() == L"." || leaf.filename() == L"..")
	{
		// The rejected name is not quoted back: it is the caller's bytes, and json11 emits string
		// bytes as they are, so echoing them can make the reply itself malformed.
		out_jsonReturn = Json(Json::object({{"error", "Invalid filename (a plain file name is expected)"}})).dump();
		return;
	}

	if (!folderPath.empty())
	{
		using namespace std::chrono;

		// Current time in miliseconds
		system_clock::time_point now = system_clock::now();
		auto duration = now.time_since_epoch();
		auto millis = duration_cast<milliseconds>(duration).count();
		std::wstring millis_str = std::to_wstring(millis);

		// ThreadID + MsTime should be unique, same threaID within 1ms window is a statistical improbability
		std::wstring subFolderPath = folderPath + L"\\" + std::to_wstring(GetCurrentThreadId()) + millis_str;
		std::wstring downloadPath = subFolderPath + L"\\" + leaf.wstring();

		CreateDirectoryW(folderPath.c_str(), NULL);
		CreateDirectoryW(subFolderPath.c_str(), NULL);

		// ws_to_utf8 on the way out too: json11 has no wstring constructor, so a std::wstring
		// matches its vector-like one and this answered with an array of utf-16 code units
		// rather than the path string the api documents.
		if (WindowsFunctions::DownloadFile(url, ws_to_utf8(downloadPath)))
			out_jsonReturn = Json(Json::object({{"path", ws_to_utf8(downloadPath)}})).dump();
		else
			out_jsonReturn = Json(Json::object({{"error", "Http download file failed"}})).dump();
	}
	else
	{
		out_jsonReturn = Json(Json::object({{"error", "File system can't access Local AppData folder"}})).dump();
	}
}

void PluginJsHandler::JS_INSTALL_FONT(const json11::Json& params, std::string& out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string filepath = param2Value.string_value();

	if (filepath.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid param"}})).dump();
		return;
	}

	if (WindowsFunctions::InstallFont(filepath.c_str()))
	{
		int id = QFontDatabase::addApplicationFont(filepath.c_str());

		if (id != -1)
		{
			std::wstring fontDir = getFontsDir();
			const std::filesystem::path src = utf8_to_ws(filepath);

			try
			{
				// Create the fonts directory if it does not exist
				std::filesystem::create_directories(fontDir);

				// Copy the file, overwrite if it already exists
				std::filesystem::path destPath = fontDir;
				destPath /= src.filename();
				std::filesystem::copy(src, destPath, std::filesystem::copy_options::overwrite_existing);
			}
			catch (const std::filesystem::filesystem_error &e)
			{
				out_jsonReturn = Json(Json::object({{"error", e.what()}})).dump();
				return;
			}

			out_jsonReturn = Json(Json::object{{"status", "success"}}).dump();
		}
		else
		{
			out_jsonReturn = Json(Json::object({{"error", "QFontDatabase addApplicationFont failed"}})).dump();
		}
	}
	else
	{
		out_jsonReturn = Json(Json::object({{"error", "WinApi AddFontResourceA failed"}})).dump();
	}
}

void PluginJsHandler::JS_READ_FILE(const Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];

	std::string filepath = param2Value.string_value();
	std::string filecontents;

	std::ifstream file(std::filesystem::path(utf8_to_ws(filepath)), std::ios::binary | std::ios::ate);

	Json ret;

	if (file)
	{
		try
		{
			// Get the file size
			std::streamsize fileSize = file.tellg();
			file.seekg(0, std::ios::beg);

			// Check if file size is 1MB or higher
			if (fileSize >= 1048576)
			{
				ret = Json::object({{"error", "File size is 1MB or higher"}});
			}
			else
			{
				std::stringstream buffer;
				buffer << file.rdbuf();
				filecontents = buffer.str();

				if (isValidUtf8(filecontents))
					ret = Json::object({{"contents", filecontents}});
				else
					ret = Json::object({{"error", "File is not valid UTF-8 text"}});
			}
		}
		catch (...)
		{
			ret = Json::object({{"error", "Unable to read file. Checking for windows errors: '" + std::to_string(GetLastError()) + "'"}});
		}
	}
	else
	{
		ret = Json::object({{"error", "Unable to open file. Checking for windows errors: '" + std::to_string(GetLastError()) + "'"}});
	}

	out_jsonReturn = ret.dump();
}

void PluginJsHandler::JS_DELETE_FILES(const Json &params, std::string &out_jsonReturn)
{
	Json ret;
	std::vector<std::string> errors;
	std::vector<std::string> success;

	const auto &param2Value = params["param2"];

	std::string err;
	Json jsonArray = Json::parse(params["param2"].string_value().c_str(), err);

	if (!err.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid parameter: " + err}})).dump();
		return;
	}

	const auto &filepaths = jsonArray.array_items();

	for (const auto &filepathJson : filepaths)
	{
		if (filepathJson.is_object())
		{
			const auto &filepath = filepathJson["path"].string_value();

			std::filesystem::path normalizedPath;
			std::string ignoredErr;

			if (!resolveWithinDownloads(getDownloadsDir(), filepath, normalizedPath, ignoredErr))
			{
				errors.push_back("Invalid path: " + filepath);
			}
			else
			{
				try
				{
					if (std::filesystem::exists(normalizedPath))
					{
						std::filesystem::remove(normalizedPath);
						success.push_back(filepath);
					}
					else
					{
						errors.push_back("File not found: " + filepath);
					}
				}
				catch (const std::filesystem::filesystem_error &e)
				{
					errors.push_back("Error deleting file '" + filepath + "': " + e.what());
				}
			}
		}
	}

	out_jsonReturn = Json(Json::object({{"success", success}, {"errors", errors}})).dump();
}

void PluginJsHandler::JS_DROP_FOLDER(const Json &params, std::string &out_jsonReturn)
{
	const auto &filepath = params["param2"].string_value();

	const std::wstring downloadsDir = getDownloadsDir();
	std::filesystem::path normalizedPath;
	std::string ignoredErr;

	auto trimSeparators = [](std::wstring s) {
		while (!s.empty() && (s.back() == L'\\' || s.back() == L'/'))
			s.pop_back();
		return s;
	};

	if (!resolveWithinDownloads(downloadsDir, filepath, normalizedPath, ignoredErr))
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid path: " + filepath}})).dump();
	}
	else if (_wcsicmp(trimSeparators(normalizedPath.wstring()).c_str(), trimSeparators(std::filesystem::path(downloadsDir).lexically_normal().wstring()).c_str()) == 0)
	{
		out_jsonReturn = Json(Json::object({{"error", "Refusing to delete the Streamlabs folder itself: " + filepath}})).dump();
	}
	else
	{
		try
		{
			std::filesystem::remove_all(normalizedPath);
		}
		catch (const std::filesystem::filesystem_error &e)
		{
			out_jsonReturn = Json(Json::object({{"error", "Failed to delete '" + filepath + "': " + e.what()}})).dump();
		}
	}
}

void PluginJsHandler::JS_GET_LOGS_REPORT_STRING(const json11::Json& params, std::string& out_jsonReturn)
{
	std::string fullReport;

	namespace fs = std::filesystem;

	#define maxLogFileSize 2097152

	auto processLogFile = [](const fs::path &filePath, std::string &fullReport)
	{
		std::ifstream file(filePath, std::ios::binary | std::ios::ate);
		auto fileSize = file.tellg();

		if (fileSize > maxLogFileSize)
		{
			// File size is greater than 2 MB
			// Move to 2 MB before the end of the file
			file.seekg(-maxLogFileSize, std::ios::end);
		}
		else
		{
			// Start from the beginning if file is under 2 MB
			file.seekg(0, std::ios::beg);
		}

		// Read the file content
		std::vector<char> buffer(std::istreambuf_iterator<char>(file), {});
		fullReport += "-- " + ws_to_utf8(filePath.filename().wstring()) + " --\n\n";
		fullReport += ws_to_utf8(utf8_to_ws(std::string(buffer.begin(), buffer.end())));
		fullReport += "\n\n-- END OF FILE --\n\n";
	};

	const fs::path appDataPath = WindowsFunctions::RoamingAppDataPath();
	const wchar_t *programDataEnv = _wgetenv(L"PROGRAMDATA");
	const fs::path programDataPath = programDataEnv ? fs::path(programDataEnv) : fs::path();

	// Left empty when the base folder is unknown; fs::exists() is false for an empty path
	fs::path logDir, cefLogPath, migrationLogPath, streamlabsServiceDir;
	if (!appDataPath.empty())
	{
		logDir = appDataPath / L"obs-studio" / L"logs";
		cefLogPath = appDataPath / L"StreamlabsOBS_CEF_Cache" / L"cef.log";
		migrationLogPath = appDataPath / L"StreamlabsOBS_CEF_Cache" / L"profile-migration.log";
	}
	if (!programDataPath.empty())
		streamlabsServiceDir = programDataPath / L"StreamlabsService";

	std::string caughtError;

	try
	{
		std::size_t currentLogDirSize = 0;

		// Process OBS log files
		if (fs::exists(logDir) && fs::is_directory(logDir))
		{
			std::vector<fs::directory_entry> entries(fs::directory_iterator(logDir), {});
			std::sort(entries.begin(), entries.end(), [](const fs::directory_entry &a, const fs::directory_entry &b) { return fs::last_write_time(a) > fs::last_write_time(b); });

			for (const auto &entry : entries)
			{
				const auto &path = entry.path();
				if (path.extension() == ".txt")
				{
					std::ifstream file(path, std::ios::binary | std::ios::ate);
					auto fileSize = file.tellg();

					if (currentLogDirSize + fileSize > maxLogFileSize)
					{
						fullReport += "-- " + ws_to_utf8(path.filename().wstring()) + " --\n\n";
						fullReport += "File too large to fit in report.\n\n";
						continue;
					}

					processLogFile(path, fullReport);
					currentLogDirSize += fileSize;

					if (currentLogDirSize >= maxLogFileSize)
						break;
				}
			}
		}

		// Process the CEF log file
		if (fs::exists(cefLogPath))
			processLogFile(cefLogPath, fullReport);

		if (fs::exists(migrationLogPath))
			processLogFile(migrationLogPath, fullReport);

		// Process Streamlabs Service log and text files with size check
		if (fs::exists(streamlabsServiceDir) && fs::is_directory(streamlabsServiceDir))
		{
			std::size_t serviceLogSize = 0;

			for (const auto &entry : fs::directory_iterator(streamlabsServiceDir))
			{
				const auto &path = entry.path();

				if (path.extension() == ".log" || path.extension() == ".txt")
				{
					const std::size_t contribution = std::min<std::size_t>(entry.file_size(), maxLogFileSize);

					if (serviceLogSize + contribution > maxLogFileSize)
					{
						fullReport += "-- " + ws_to_utf8(path.filename().wstring()) + " --\n\n";
						fullReport += "File too large to fit in report.\n\n";
						continue;
					}

					processLogFile(path, fullReport);
					serviceLogSize += contribution;
				}
			}
		}
	}
	catch (const std::exception &e)
	{
		// MSVC builds what() from the path in the ANSI code page, which the reply guard rejects as a whole.
		caughtError = e.what();

		if (!isValidUtf8(caughtError))
		{
			const int needed = MultiByteToWideChar(CP_ACP, 0, caughtError.data(), (int)caughtError.size(), nullptr, 0);
			std::wstring wide((size_t)(needed > 0 ? needed : 0), L'\0');

			if (needed > 0)
				MultiByteToWideChar(CP_ACP, 0, caughtError.data(), (int)caughtError.size(), wide.data(), needed);

			caughtError = ws_to_utf8(wide);
		}
	}
	catch (...)
	{
		caughtError = "Unknown Exception";
	}

	if (fullReport.empty())
		out_jsonReturn = Json(Json::object({{"error", caughtError.empty() ? "Empty Report" : caughtError}})).dump();
	else if (!caughtError.empty())
		out_jsonReturn = Json(Json::object({{"content", fullReport}, {"warning", caughtError}})).dump();
	else
		out_jsonReturn = Json(Json::object({{"content", fullReport}})).dump();
}


void PluginJsHandler::JS_QUERY_DOWNLOADS_FOLDER(const Json &params, std::string &out_jsonReturn)
{
	std::wstring downloadsFolderFullPath = getDownloadsDir();
	std::vector<Json> pathsList;

	try
	{
		// Use recursive_directory_iterator for recursive traversal
		for (const auto &entry : std::filesystem::recursive_directory_iterator(downloadsFolderFullPath))
			pathsList.push_back(ws_to_utf8(entry.path().generic_wstring()));

		out_jsonReturn = Json(Json::array(pathsList)).dump();
	}
	catch (const std::filesystem::filesystem_error &e)
	{
		out_jsonReturn = Json(Json::object({{"error", "Failed to query downloads folder: " + std::string(e.what())}})).dump();
	}
}

void PluginJsHandler::JS_PATH_JOIN(const Json &params, std::string &out_jsonReturn)
{
	const std::string a = params["param2"].string_value();
	const std::string b = params["param3"].string_value();

	if (a.empty() && b.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid params"}})).dump();
		return;
	}

	std::filesystem::path joined;

	if (a.empty())
		joined = std::filesystem::path(utf8_to_ws(b));
	else if (b.empty())
		joined = std::filesystem::path(utf8_to_ws(a));
	else
		joined = std::filesystem::path(utf8_to_ws(a)) / std::filesystem::path(utf8_to_ws(b));

	joined = joined.make_preferred();

	out_jsonReturn = Json(Json::object({{"path", ws_to_utf8(joined.wstring())}})).dump();
}

void PluginJsHandler::JS_GET_ENV_VAR(const Json &params, std::string &out_jsonReturn)
{
	const std::string varName = params["param2"].string_value();

	if (varName.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid param"}})).dump();
		return;
	}

	std::wstring wName = utf8_to_ws(varName);

	// First call sizes the buffer (return value includes the null terminator when the var exists).
	DWORD needed = GetEnvironmentVariableW(wName.c_str(), nullptr, 0);

	if (needed == 0)
	{
		out_jsonReturn = Json(Json::object({{"error", "Environment variable not set: " + varName}})).dump();
		return;
	}

	std::wstring value(needed, L'\0');
	DWORD written = GetEnvironmentVariableW(wName.c_str(), value.data(), needed);

	// 'written' excludes the null terminator
	value.resize(written); 

	out_jsonReturn = Json(Json::object({{"value", ws_to_utf8(value)}})).dump();
}

void PluginJsHandler::JS_MKDIR(const Json &params, std::string &out_jsonReturn)
{
	const std::string inputPath = params["param2"].string_value();

	std::filesystem::path resolved;
	std::string err;

	if (!resolveWithinDownloads(getDownloadsDir(), inputPath, resolved, err))
	{
		out_jsonReturn = Json(Json::object({{"error", err}})).dump();
		return;
	}

	std::error_code ec;
	std::filesystem::create_directories(resolved, ec);

	// create_directories returns false (with no error_code) when the directory already exists - that's fine.
	if (ec)
		out_jsonReturn = Json(Json::object({{"error", "Failed to create directory: " + ec.message()}})).dump();
	else
		out_jsonReturn = Json(Json::object({{"success", true}})).dump();
}

void PluginJsHandler::JS_PATH_EXISTS(const Json &params, std::string &out_jsonReturn)
{
	const std::string inputPath = params["param2"].string_value();

	std::filesystem::path resolved;
	std::string err;

	// Confined like the rest, so this can't be used to probe for arbitrary files outside the folder.
	if (!resolveWithinDownloads(getDownloadsDir(), inputPath, resolved, err))
	{
		out_jsonReturn = Json(Json::object({{"error", err}})).dump();
		return;
	}

	std::error_code ec;
	bool exists = std::filesystem::exists(resolved, ec);
	bool isDirectory = exists && std::filesystem::is_directory(resolved, ec);

	out_jsonReturn = Json(Json::object({{"exists", exists}, {"isDirectory", isDirectory}})).dump();
}

void PluginJsHandler::JS_REMOVE_PATH(const Json &params, std::string &out_jsonReturn)
{
	const std::string inputPath = params["param2"].string_value();
	const bool recursive = params["param3"].bool_value();
	const bool force = params["param4"].bool_value();

	std::filesystem::path resolved;
	std::string err;

	if (!resolveWithinDownloads(getDownloadsDir(), inputPath, resolved, err))
	{
		out_jsonReturn = Json(Json::object({{"error", err}})).dump();
		return;
	}

	std::error_code ec;

	if (!std::filesystem::exists(resolved, ec))
	{
		// 'force' mirrors 'rm -f': a missing target is not an error.
		if (force)
			out_jsonReturn = Json(Json::object({{"success", true}})).dump();
		else
			out_jsonReturn = Json(Json::object({{"error", "Path not found: " + inputPath}})).dump();

		return;
	}

	const bool isDir = std::filesystem::is_directory(resolved, ec);

	if (isDir && recursive)
	{
		std::filesystem::remove_all(resolved, ec);
	}
	else if (isDir && !recursive)
	{
		// Without 'recursive' this only succeeds on an empty directory, matching 'rmdir' / 'rm' semantics.
		std::filesystem::remove(resolved, ec);

		if (ec)
		{
			out_jsonReturn = Json(Json::object({{"error", "Directory not empty (pass recursive=true): " + inputPath}})).dump();
			return;
		}
	}
	else
	{
		std::filesystem::remove(resolved, ec);
	}

	if (ec)
		out_jsonReturn = Json(Json::object({{"error", "Failed to remove '" + inputPath + "': " + ec.message()}})).dump();
	else
		out_jsonReturn = Json(Json::object({{"success", true}})).dump();
}

void PluginJsHandler::JS_MOVE_PATH(const Json &params, std::string &out_jsonReturn)
{
	const std::string srcInput = params["param2"].string_value();
	const std::string dstInput = params["param3"].string_value();

	const std::wstring downloadsDir = getDownloadsDir();

	std::filesystem::path srcResolved;
	std::filesystem::path dstResolved;
	std::string err;

	// Both endpoints must live inside the Streamlabs folder.
	if (!resolveWithinDownloads(downloadsDir, srcInput, srcResolved, err))
	{
		out_jsonReturn = Json(Json::object({{"error", "Source: " + err}})).dump();
		return;
	}

	if (!resolveWithinDownloads(downloadsDir, dstInput, dstResolved, err))
	{
		out_jsonReturn = Json(Json::object({{"error", "Destination: " + err}})).dump();
		return;
	}

	std::error_code ec;

	if (!std::filesystem::exists(srcResolved, ec))
	{
		out_jsonReturn = Json(Json::object({{"error", "Source path not found: " + srcInput}})).dump();
		return;
	}

	// Refuse to clobber an existing destination. The updater is expected to move the old target out of
	// the way first, which keeps the swap predictable and avoids accidentally destroying data on overwrite.
	if (std::filesystem::exists(dstResolved, ec))
	{
		out_jsonReturn = Json(Json::object({{"error", "Destination already exists: " + dstInput}})).dump();
		return;
	}

	std::filesystem::rename(srcResolved, dstResolved, ec);

	if (ec)
	{
		// rename() can't move across volumes; fall back to a recursive copy followed by deleting the source.
		std::error_code copyEc;
		std::filesystem::copy(srcResolved, dstResolved, std::filesystem::copy_options::recursive, copyEc);

		if (copyEc)
		{
			out_jsonReturn = Json(Json::object({{"error", "Failed to move '" + srcInput + "' to '" + dstInput + "': " + copyEc.message()}})).dump();
			return;
		}

		std::error_code removeEc;
		std::filesystem::remove_all(srcResolved, removeEc);

		if (removeEc)
		{
			out_jsonReturn = Json(Json::object({{"error", "Copied to destination but failed to remove source '" + srcInput + "': " + removeEc.message()}})).dump();
			return;
		}
	}

	out_jsonReturn = Json(Json::object({{"success", true}})).dump();
}

void PluginJsHandler::JS_SHA256_FILE(const Json &params, std::string &out_jsonReturn)
{
	const std::string inputPath = params["param2"].string_value();

	std::filesystem::path resolved;
	std::string err;

	if (!resolveWithinDownloads(getDownloadsDir(), inputPath, resolved, err))
	{
		out_jsonReturn = Json(Json::object({{"error", err}})).dump();
		return;
	}

	std::error_code ec;

	if (!std::filesystem::exists(resolved, ec) || std::filesystem::is_directory(resolved, ec))
	{
		out_jsonReturn = Json(Json::object({{"error", "File not found: " + inputPath}})).dump();
		return;
	}

	std::string digest;
	std::string hashErr;

	if (sha256File(resolved, digest, hashErr))
		out_jsonReturn = Json(Json::object({{"sha256", digest}})).dump();
	else
		out_jsonReturn = Json(Json::object({{"error", hashErr}})).dump();
}

void PluginJsHandler::JS_WRITE_FILE(const Json &params, std::string &out_jsonReturn)
{
	const std::string inputPath = params["param2"].string_value();
	const std::string contents = params["param3"].string_value();
	const bool append = params["param4"].bool_value();

	std::filesystem::path resolved;
	std::string err;

	if (!resolveWithinDownloads(getDownloadsDir(), inputPath, resolved, err))
	{
		out_jsonReturn = Json(Json::object({{"error", err}})).dump();
		return;
	}

	std::ios::openmode mode = std::ios::binary | std::ios::out;
	mode |= append ? std::ios::app : std::ios::trunc;

	std::ofstream file(resolved, mode);

	if (!file)
	{
		out_jsonReturn = Json(Json::object({{"error", "Unable to open file for writing (does the parent directory exist?): " + inputPath}})).dump();
		return;
	}

	file.write(contents.data(), (std::streamsize)contents.size());
	file.flush();

	if (!file)
	{
		out_jsonReturn = Json(Json::object({{"error", "Failed while writing file: " + inputPath}})).dump();
		return;
	}

	out_jsonReturn = Json(Json::object({{"success", true}, {"bytesWritten", (int)contents.size()}})).dump();
}

void PluginJsHandler::JS_IS_PROCESS_RUNNING(const Json &params, std::string &out_jsonReturn)
{
	DWORD pid = (DWORD)params["param2"].int_value();

	bool running = false;

	auto it = m_childProcesses.find(pid);

	if (it != m_childProcesses.end())
	{
		if (isChildRunning(it->second))
		{
			running = true;
		}
		else
		{
			// Process has exited - release it.
			CloseHandle(it->second);
			m_childProcesses.erase(it);
		}
	}

	out_jsonReturn = Json(Json::object({{"running", running}})).dump();
}

void PluginJsHandler::JS_STOP_PROCESS(const Json &params, std::string &out_jsonReturn)
{
	DWORD pid = (DWORD)params["param2"].int_value();

	auto it = m_childProcesses.find(pid);

	if (it == m_childProcesses.end())
	{
		out_jsonReturn = Json(Json::object({{"success", false}, {"error", "Unknown pid (not a process we started)"}})).dump();
		return;
	}

	BOOL terminated = TerminateProcess(it->second, 0);
	DWORD err = terminated ? 0 : GetLastError();

	// Either way we're done tracking this pid: release the handle and drop it from the cache.
	CloseHandle(it->second);
	m_childProcesses.erase(it);

	if (terminated)
		out_jsonReturn = Json(Json::object({{"success", true}})).dump();
	else
		out_jsonReturn = Json(Json::object({{"success", false}, {"error", "TerminateProcess failed with error " + std::to_string(err)}})).dump();
}

void PluginJsHandler::JS_OBS_SOURCE_CREATE(const Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, this, &params, &out_jsonReturn]() {
			const auto &id = params["param2"].string_value();
			const auto &name = params["param3"].string_value();
			const auto &settings_jsonStr = params["param4"].string_value();
			const auto &hotkey_data_jsonStr = params["param5"].string_value();

			// Name is also the guid, duplicates can't exist
			//	see "bool AddNew(QWidget *parent, const char *id, const char *name," in obs gui code
			OBSSourceAutoRelease existingSource = obs_get_source_by_name(name.c_str());

			if (existingSource != nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "name already exists, " + name}})).dump();
				return;
			}

			OBSSourceAutoRelease scene = obs_frontend_get_current_scene();

			if (scene == nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Empty current scene."}})).dump();
				return;
			}

			obs_data_t *settings = obs_data_create_from_json(settings_jsonStr.c_str());
			obs_data_t *hotkeys = obs_data_create_from_json(hotkey_data_jsonStr.c_str());

			obs_source_t *source = obs_source_create(id.c_str(), name.c_str(), settings, hotkeys);

			obs_data_release(hotkeys);
			obs_data_release(settings);

			if (!source)
			{
				out_jsonReturn = Json(Json::object({{"error", "obs_source_create returned null"}})).dump();
				return;
			}

			obs_data_t *settingsSource = obs_source_get_settings(source);

			Json jsonReturnValue = Json::object({{"settings", Json(obs_data_get_json(settingsSource))},
							     {"audio_mixers", Json(std::to_string(obs_source_get_audio_mixers(source)))},
							     {"deinterlace_mode", Json(std::to_string(obs_source_get_deinterlace_mode(source)))},
							     {"deinterlace_field_order", Json(std::to_string(obs_source_get_deinterlace_field_order(source)))}});

			out_jsonReturn = jsonReturnValue.dump();
			obs_data_release(settingsSource);

			obs_scene_t *scene_obj = obs_scene_from_source(scene);

			if (obs_scene_find_source(scene_obj, name.c_str()))
			{
				out_jsonReturn = Json(Json::object({{"error", "The source is already in the scene"}})).dump();
				return;
			}

			obs_sceneitem_t *scene_item = obs_scene_add(scene_obj, source);
			if (!scene_item)
				out_jsonReturn = Json(Json::object({{"error", "Failed to add source to scene"}})).dump();

			obs_source_release(source);
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::holdDetached(obs_source_t *source, const std::string &appKey)
{
	std::lock_guard<std::mutex> grd(m_detachedMtx);
	m_detached[source] = appKey;
}

// Releases outside the lock: libobs may take its own locks while destroying the source
bool PluginJsHandler::releaseDetached(obs_source_t *source)
{
	{
		std::lock_guard<std::mutex> grd(m_detachedMtx);

		if (m_detached.erase(source) == 0)
			return false;
	}

	obs_source_release(source);
	return true;
}

size_t PluginJsHandler::releaseDetachedForApp(const std::string &appKey)
{
	std::vector<obs_source_t *> sources;

	{
		std::lock_guard<std::mutex> grd(m_detachedMtx);

		for (auto it = m_detached.begin(); it != m_detached.end();)
		{
			if (appKey.empty() || it->second == appKey)
			{
				sources.push_back(it->first);
				it = m_detached.erase(it);
			}
			else
				++it;
		}
	}

	for (obs_source_t *source : sources)
		obs_source_release(source);

	return sources.size();
}

/*static*/
void PluginJsHandler::onDetachedSourceRemove(void *data, calldata_t *params)
{
	static_cast<PluginJsHandler *>(data)->releaseDetached((obs_source_t *)calldata_ptr(params, "source"));
}

void PluginJsHandler::updateDetachedGate(obs_frontend_event event)
{
	switch (event)
	{
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		m_obsLoaded = true;
		m_detachedReady = true;
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		m_detachedReady = m_obsLoaded.load();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN:
	case OBS_FRONTEND_EVENT_EXIT:
		m_detachedReady = false;
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		m_detachedReady = false;
		releaseDetachedForApp("");
		break;
	default:
		break;
	}
}

void PluginJsHandler::JS_OBS_SOURCE_CREATE_DETACHED(const Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[this, &params, &out_jsonReturn]() {
			const auto &id = params["param2"].string_value();
			const auto &name = params["param3"].string_value();
			const auto &settings_jsonStr = params["param4"].string_value();
			const auto &appKey = params["param5"].string_value();

			// Closed by the collection cleanup before OBS pumps events, so a create queued into that pump is refused
			if (!m_detachedReady)
			{
				out_jsonReturn = Json(Json::object({{"error", "OBS is not ready"}})).dump();
				return;
			}

			if (appKey.empty())
			{
				out_jsonReturn = Json(Json::object({{"error", "appKey is required"}})).dump();
				return;
			}

			// Scenes, groups, filters and transitions are not swept when a collection is cleared
			bool isInput = false;
			const char *typeId = nullptr;

			for (size_t idx = 0; obs_enum_input_types(idx, &typeId); ++idx)
			{
				if (id == typeId)
				{
					isInput = true;
					break;
				}
			}

			if (!isInput)
			{
				out_jsonReturn = Json(Json::object({{"error", "not an input source type, " + id}})).dump();
				return;
			}

			OBSSourceAutoRelease existingSource = obs_get_source_by_name(name.c_str());

			if (existingSource != nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "name already exists, " + name}})).dump();
				return;
			}

			obs_data_t *settings = obs_data_create_from_json(settings_jsonStr.c_str());
			obs_source_t *source = obs_source_create(id.c_str(), name.c_str(), settings, nullptr);
			obs_data_release(settings);

			if (!source)
			{
				out_jsonReturn = Json(Json::object({{"error", "obs_source_create returned null"}})).dump();
				return;
			}

			obs_data_t *settingsSource = obs_source_get_settings(source);

			Json jsonReturnValue = Json::object({{"uuid", Json(obs_source_get_uuid(source))},
							     {"settings", Json(obs_data_get_json(settingsSource))},
							     {"audio_mixers", Json(std::to_string(obs_source_get_audio_mixers(source)))},
							     {"deinterlace_mode", Json(std::to_string(obs_source_get_deinterlace_mode(source)))},
							     {"deinterlace_field_order", Json(std::to_string(obs_source_get_deinterlace_field_order(source)))}});

			out_jsonReturn = jsonReturnValue.dump();
			obs_data_release(settingsSource);

			holdDetached(source, appKey);
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_SOURCE_RELEASE_DETACHED(const Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[this, &params, &out_jsonReturn]() {
			const size_t released = releaseDetachedForApp(params["param2"].string_value());
			out_jsonReturn = Json(Json::object({{"released", (int)released}})).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_SOURCE_DESTROY(const Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, this, params, &out_jsonReturn]() {
			const auto &name = params["param2"].string_value();

			OBSSourceAutoRelease src = obs_get_source_by_name(name.c_str());

			if (src == nullptr)
			{
				out_jsonReturn = Json(Json::object({{"error", "Can't find source with name " + name}})).dump();
				return;
			}

			if (obs_source_get_type(src) == OBS_SOURCE_TYPE_TRANSITION)
			{
				obs_source_remove(src);
			}
			else if (obs_source_get_type(src) == OBS_SOURCE_TYPE_SCENE)
			{
				// Function from obs ui
				auto getSceneCount = []()
				{
					size_t ret;
					auto sceneEnumProc = [](void *param, obs_source_t *scene) {
						auto ret = static_cast<size_t *>(param);

						if (obs_source_is_group(scene))
							return true;

						(*ret)++;
						return true;
					};

					obs_enum_scenes(sceneEnumProc, &ret);
					return ret;
				};

				if (getSceneCount() < 2)
				{
					out_jsonReturn = Json(Json::object({{"error", "You cannot remove the last scene in the collection."}})).dump();
					return;
				}

				blog(LOG_INFO, "Releasing scene %s", obs_source_get_name(src));
				std::list<obs_sceneitem_t *> items;
				auto cb = [](obs_scene_t *scene, obs_sceneitem_t *item, void *data) {
					if (item)
					{
						std::list<obs_sceneitem_t *> *items = reinterpret_cast<std::list<obs_sceneitem_t *> *>(data);
						obs_sceneitem_addref(item);
						items->push_back(item);
					}
					return true;
				};
				obs_scene_t *scene = obs_scene_from_source(src);
				if (scene)
					obs_scene_enum_items(scene, cb, &items);

				for (auto item : items)
				{
					obs_sceneitem_remove(item);
					obs_sceneitem_release(item);
				}

				obs_source_remove(src);
			}
			else
			{
				obs_source_remove(src);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_GET_SCENE_COLLECTIONS(const json11::Json& params, std::string& out_jsonReturn)
{
	char **scene_collections = obs_frontend_get_scene_collections();

	std::vector<Json> result;

	for (int i = 0; scene_collections[i] != nullptr; ++i)
		result.push_back(Json::object{{"name", scene_collections[i]}});

	// Convert the panelInfo vector to a Json object and dump string
	Json ret = result;
	out_jsonReturn = ret.dump();
}

void PluginJsHandler::JS_GET_CURRENT_SCENE_COLLECTION(const json11::Json &params, std::string &out_jsonReturn)
{
	Json ret = Json::object{{"name", obs_frontend_get_current_scene_collection()}};
	out_jsonReturn = ret.dump();
}

void PluginJsHandler::JS_SET_CURRENT_SCENE_COLLECTION(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &name = params["param2"].string_value();

	if (name.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid param"}})).dump();
		return;
	}

	obs_frontend_set_current_scene_collection(name.c_str());
}

void PluginJsHandler::JS_ADD_SCENE_COLLECTION(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &name = params["param2"].string_value();

	if (name.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid param"}})).dump();
		return;
	}

	if (!obs_frontend_add_scene_collection(name.c_str()))
		out_jsonReturn = Json(Json::object({{"error", "Obs function failed"}})).dump();
	else
		out_jsonReturn = Json(Json::object{{"status", "success"}}).dump();
}

void PluginJsHandler::JS_SET_SCENEITEM_POS(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];
	const auto &param5Value = params["param5"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();
	float x = (float)param4Value.number_value();
	float y = (float)param5Value.number_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param6"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, mainWindow, scene_name, source_name, x, y, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed find the source in that scene"}})).dump();
					return;
				}

				vec2 pos;
				pos.x = x;
				pos.y = y;
				obs_sceneitem_set_pos(scene_item, &pos);
				saveVerticalEdit(canvas_name);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SET_SCENEITEM_VISIBILITY(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();
	const bool is_visible = param4Value.bool_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param5"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, is_visible, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed find the source in that scene"}})).dump();
					return;
				}

				obs_sceneitem_set_visible(scene_item, is_visible);
				saveVerticalEdit(canvas_name);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SET_SCENEITEM_ROT(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();
	float rotation = (float)param4Value.number_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param5"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, rotation, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed find the source in that scene"}})).dump();
					return;
				}

				obs_sceneitem_set_rot(scene_item, rotation);
				saveVerticalEdit(canvas_name);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SET_SCENEITEM_CROP(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];
	const auto &param5Value = params["param5"];
	const auto &param6Value = params["param6"];
	const auto &param7Value = params["param7"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();
	int left = param4Value.int_value();
	int top = param5Value.int_value();
	int right = param6Value.int_value();
	int bottom = param7Value.int_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param8"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, left, top, right, bottom, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed find the source in that scene"}})).dump();
					return;
				}

				struct obs_sceneitem_crop crop = {left, top, right, bottom};
				obs_sceneitem_set_crop(scene_item, &crop);
				saveVerticalEdit(canvas_name);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SET_SCENEITEM_SCALE_FILTER(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();
	int scale_type = param4Value.int_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param5"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, scale_type, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed to find the source in that scene"}})).dump();
					return;
				}

				obs_sceneitem_set_scale_filter(scene_item, (obs_scale_type)scale_type);
				saveVerticalEdit(canvas_name);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SET_SCENEITEM_BLENDING_MODE(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();
	int blending_type = param4Value.int_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param5"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, blending_type, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed to find the source in that scene"}})).dump();
					return;
				}

				obs_sceneitem_set_blending_mode(scene_item, (obs_blending_type)blending_type);
				saveVerticalEdit(canvas_name);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SET_SCENEITEM_BLENDING_METHOD(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();
	int blending_method = param4Value.int_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param5"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, blending_method, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed to find the source in that scene"}})).dump();
					return;
				}

				// Assuming obs_sceneitem_set_blending_method exists and accepts an enum type for blending method.
				obs_sceneitem_set_blending_method(scene_item, (obs_blending_method)blending_method);
				saveVerticalEdit(canvas_name);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SET_SCALE(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];
	const auto &param4Value = params["param4"];
	const auto &param5Value = params["param5"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();
	float x_scale = (float)param4Value.number_value();
	float y_scale = (float)param5Value.number_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param6"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, x_scale, y_scale, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed to find the source in that scene"}})).dump();
					return;
				}

				// Assuming obs_sceneitem_set_scale exists and can set x and y scale values.
				vec2 scale = {x_scale, y_scale};
				obs_sceneitem_set_scale(scene_item, &scale);
				saveVerticalEdit(canvas_name);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_GET_SCENEITEM_POS(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param4"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed to find the source in that scene"}})).dump();
					return;
				}

				// Assuming obs_sceneitem_get_pos exists and retrieves x and y position values.
				vec2 position;
				obs_sceneitem_get_pos(scene_item, &position);
				out_jsonReturn = Json(Json::object({{"x", position.x}, {"y", position.y}})).dump();
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_GET_SCENEITEM_ROT(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param4"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed to find the source in that scene"}})).dump();
					return;
				}

				// Assuming obs_sceneitem_get_rot exists and retrieves the rotation value.
				float rotation = obs_sceneitem_get_rot(scene_item);
				out_jsonReturn = Json(Json::object({{"rotation", rotation}})).dump();
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_GET_SCENEITEM_CROP(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param4"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed to find the source in that scene"}})).dump();
					return;
				}

				// Assuming obs_sceneitem_get_crop exists and retrieves the crop values.
				obs_sceneitem_crop crop_values;
				obs_sceneitem_get_crop(scene_item, &crop_values);

				out_jsonReturn = Json(Json::object({{"left", crop_values.left}, {"right", crop_values.right}, {"top", crop_values.top}, {"bottom", crop_values.bottom}})).dump();
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_GET_SOURCE_DIMENSIONS(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string source_name = param2Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[source_name, &out_jsonReturn]() {
			OBSSourceAutoRelease source = obs_get_source_by_name(source_name.c_str());
			if (!source)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find a source with name " + source_name}})).dump();
				return;
			}

			uint32_t width = obs_source_get_width(source);
			uint32_t height = obs_source_get_height(source);

			out_jsonReturn = Json(Json::object({{"width", static_cast<int>(width)}, {"height", static_cast<int>(height)}})).dump();
		},
		Qt::BlockingQueuedConnection);
}


void PluginJsHandler::JS_GET_SCALE(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param4"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed to find the source in that scene"}})).dump();
					return;
				}

				// Assuming obs_sceneitem_get_scale exists and retrieves the scale values.
				vec2 scale_values;
				obs_sceneitem_get_scale(scene_item, &scale_values);

				out_jsonReturn = Json(Json::object({{"x", scale_values.x}, {"y", scale_values.y}})).dump();
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_GET_SCENEITEM_SCALE_FILTER(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param4"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed to find the source in that scene"}})).dump();
					return;
				}

				// Assuming obs_sceneitem_get_scale_filter exists and retrieves the scale filter value.
				int scale_filter = static_cast<int>(obs_sceneitem_get_scale_filter(scene_item));
				out_jsonReturn = Json(Json::object({{"scale_filter", scale_filter}})).dump();
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_GET_SCENEITEM_BLENDING_MODE(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param4"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed to find the source in that scene"}})).dump();
					return;
				}

				// Assuming obs_sceneitem_get_blending_mode exists and retrieves the blending mode value.
				int blending_mode = static_cast<int>(obs_sceneitem_get_blending_mode(scene_item));
				out_jsonReturn = Json(Json::object({{"blending_mode", blending_mode}})).dump();
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_GET_SCENEITEM_BLENDING_METHOD(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	const auto &param3Value = params["param3"];

	std::string scene_name = param2Value.string_value();
	std::string source_name = param3Value.string_value();

	if (scene_name == source_name)
	{
		out_jsonReturn = Json(Json::object({{"error", "Scene and source inputs have same name"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param4"].string_value();

	// This code is executed in the context of the QMainWindow's thread.
	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, source_name, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
			else if (!obs_source_is_scene(scene))
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
			else
			{
				obs_scene_t *scene_obj = obs_scene_from_source(scene);
				obs_sceneitem_t *scene_item = obs_scene_find_source(scene_obj, source_name.c_str());

				if (!scene_item)
				{
					out_jsonReturn = Json(Json::object({{"error", "Failed to find the source in that scene"}})).dump();
					return;
				}

				// Assuming obs_sceneitem_get_blending_method exists and retrieves the blending method value.
				int blending_method = static_cast<int>(obs_sceneitem_get_blending_method(scene_item));
				out_jsonReturn = Json(Json::object({{"blending_method", blending_method}})).dump();
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_SCENE_GET_SOURCES(const json11::Json &params, std::string &out_jsonReturn)
{
	const auto &param2Value = params["param2"];
	std::string scene_name = param2Value.string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param3"].string_value();

	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, scene_name, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = resolveSceneSource(canvas_name, scene_name);
			if (!scene)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
				return;
			}
			else if (!obs_source_is_scene(scene))
			{
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
				return;
			}

			obs_scene_t *scene_obj = obs_scene_from_source(scene);

			std::vector<std::string> source_names;

			obs_scene_enum_items(
				scene_obj,
				[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
					if (obs_source_t *source = obs_sceneitem_get_source(item))
					{
						std::vector<std::string> *names = reinterpret_cast<std::vector<std::string> *>(param);
						auto str = obs_source_get_name(source);

						if (str != NULL)
							names->push_back(str);
					}
					return true; 
				},
				&source_names);

			out_jsonReturn = Json(Json::object({{"source_names", source_names}})).dump();
		},
		Qt::BlockingQueuedConnection);
}

static bool collectSceneItem(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	static_cast<std::vector<Json> *>(param)->push_back(sceneItemToJson(item));
	return true;
}

static Json sceneItemToJson(obs_sceneitem_t *item)
{
	obs_source_t *source = obs_sceneitem_get_source(item);

	vec2 pos, scale;
	obs_sceneitem_crop crop;
	obs_sceneitem_get_pos(item, &pos);
	obs_sceneitem_get_scale(item, &scale);
	obs_sceneitem_get_crop(item, &crop);

	const bool isGroup = obs_sceneitem_is_group(item);
	std::vector<Json> children;

	if (isGroup)
		obs_sceneitem_group_enum_items(item, collectSceneItem, &children);

	const char *name = obs_source_get_name(source);
	const char *uuid = obs_source_get_uuid(source);
	const char *id = obs_source_get_id(source);

	return Json::object({
		{"id", static_cast<int>(obs_sceneitem_get_id(item))},
		{"sourceName", name ? name : ""},
		{"sourceUuid", uuid ? uuid : ""},
		{"sourceId", id ? id : ""},
		{"visible", obs_sceneitem_visible(item)},
		{"locked", obs_sceneitem_locked(item)},
		{"pos", Json::object({{"x", pos.x}, {"y", pos.y}})},
		{"scale", Json::object({{"x", scale.x}, {"y", scale.y}})},
		{"rot", obs_sceneitem_get_rot(item)},
		{"crop", Json::object({{"left", crop.left}, {"top", crop.top}, {"right", crop.right}, {"bottom", crop.bottom}})},
		{"isGroup", isGroup},
		{"children", children},
	});
}

// Item ids are container-local: pass the group's name to address a group's children. Runs on the UI thread. Fills out_error and returns null when there is no such item
static obs_sceneitem_t *findSceneItem(const std::string &sceneName, const Json &itemId, OBSSourceAutoRelease &scene, std::string &out_error)
{
	scene = obs_get_source_by_name(sceneName.c_str());

	if (!scene)
		out_error = "Did not find an object with name " + sceneName;
	else if (!obs_source_is_scene(scene) && !obs_source_is_group(scene))
		out_error = "The object found is not a scene";
	else if (!itemId.is_number() || itemId.number_value() != std::floor(itemId.number_value()) || itemId.number_value() < 0 || itemId.number_value() > static_cast<double>(INT_MAX))
		out_error = "Invalid item id";
	else if (obs_sceneitem_t *item = obs_scene_find_sceneitem_by_id(obs_group_or_scene_from_source(scene), static_cast<int64_t>(itemId.number_value())))
		return item;
	else
		out_error = "Failed find the item in that scene";

	return nullptr;
}

void PluginJsHandler::JS_OBS_SCENE_GET_ITEMS(const json11::Json &params, std::string &out_jsonReturn)
{
	const std::string scene_name = params["param2"].string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[scene_name, &out_jsonReturn]() {
			OBSSourceAutoRelease scene = obs_get_source_by_name(scene_name.c_str());

			if (!scene)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + scene_name}})).dump();
				return;
			}
			else if (!obs_source_is_scene(scene))
			{
				out_jsonReturn = Json(Json::object({{"error", "The object found is not a scene"}})).dump();
				return;
			}

			std::vector<Json> items;
			obs_scene_enum_items(obs_scene_from_source(scene), collectSceneItem, &items);

			out_jsonReturn = Json(Json::object({{"items", items}})).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_SCENEITEM_REMOVE(const json11::Json &params, std::string &out_jsonReturn)
{
	const std::string scene_name = params["param2"].string_value();
	const Json itemId = params["param3"];

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[scene_name, itemId, &out_jsonReturn]() {
			OBSSourceAutoRelease scene;
			std::string error;

			if (obs_sceneitem_t *item = findSceneItem(scene_name, itemId, scene, error))
				obs_sceneitem_remove(item);
			else
				out_jsonReturn = Json(Json::object({{"error", error}})).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_SCENEITEM_UPDATE(const json11::Json &params, std::string &out_jsonReturn)
{
	const std::string scene_name = params["param2"].string_value();
	const Json itemId = params["param3"];

	std::string parseError;
	const Json patch = Json::parse(params["param4"].string_value(), parseError);

	if (!parseError.empty() || !patch.is_object())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid patch"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[scene_name, itemId, patch, &out_jsonReturn]() {
			OBSSourceAutoRelease scene;
			std::string error;
			obs_sceneitem_t *item = findSceneItem(scene_name, itemId, scene, error);

			if (!item)
			{
				out_jsonReturn = Json(Json::object({{"error", error}})).dump();
				return;
			}

			const Json &transform = patch["transform"].is_object() ? patch["transform"] : patch;
			const Json &position = transform["position"].is_object() ? transform["position"] : transform["pos"];
			const Json &rotation = transform["rotation"].is_number() ? transform["rotation"] : transform["rot"];
			const Json &scaleValue = transform["scale"];
			const Json &cropValue = transform["crop"];

			// One transform update for every key of the patch
			obs_sceneitem_defer_update_begin(item);

			if (patch["visible"].is_bool())
				obs_sceneitem_set_visible(item, patch["visible"].bool_value());

			if (patch["locked"].is_bool())
				obs_sceneitem_set_locked(item, patch["locked"].bool_value());

			if (position.is_object())
			{
				vec2 pos;
				obs_sceneitem_get_pos(item, &pos);

				if (position["x"].is_number())
					pos.x = (float)position["x"].number_value();
				if (position["y"].is_number())
					pos.y = (float)position["y"].number_value();

				obs_sceneitem_set_pos(item, &pos);
			}

			if (scaleValue.is_object())
			{
				vec2 scale;
				obs_sceneitem_get_scale(item, &scale);

				if (scaleValue["x"].is_number())
					scale.x = (float)scaleValue["x"].number_value();
				if (scaleValue["y"].is_number())
					scale.y = (float)scaleValue["y"].number_value();

				obs_sceneitem_set_scale(item, &scale);
			}

			if (rotation.is_number())
				obs_sceneitem_set_rot(item, (float)rotation.number_value());

			if (cropValue.is_object())
			{
				obs_sceneitem_crop crop;
				obs_sceneitem_get_crop(item, &crop);

				if (cropValue["left"].is_number())
					crop.left = cropValue["left"].int_value();
				if (cropValue["top"].is_number())
					crop.top = cropValue["top"].int_value();
				if (cropValue["right"].is_number())
					crop.right = cropValue["right"].int_value();
				if (cropValue["bottom"].is_number())
					crop.bottom = cropValue["bottom"].int_value();

				obs_sceneitem_set_crop(item, &crop);
			}

			obs_sceneitem_defer_update_end(item);
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_GET_OUTPUT_STATE(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(mainWindow, [&out_jsonReturn]() { out_jsonReturn = ObsEvents::instance().outputState().dump(); }, Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_IS_LOADED(const json11::Json &params, std::string &out_jsonReturn)
{
	out_jsonReturn = Json(Json::object({{"loaded", ObsEvents::instance().loaded()}})).dump();
}

// start, stop and save all answer once the request is made; the outcome is the outputStateChanged / replayBufferSaved event
void PluginJsHandler::replayBufferRequest(const char *what, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();
	const std::string request = what;

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, request, &out_jsonReturn]() {
			OBSOutputAutoRelease output = obs_frontend_get_replay_buffer_output();
			const bool active = obs_frontend_replay_buffer_active();

			if (request == "start" && active)
				out_jsonReturn = Json(Json::object({{"error", "The replay buffer is already running"}})).dump();
			else if (request != "start" && !active)
				out_jsonReturn = Json(Json::object({{"error", "The replay buffer is not running"}})).dump();
			else if (request == "start" && !output)
				out_jsonReturn = Json(Json::object({{"error", "The replay buffer is not enabled in the output settings"}})).dump();
			else
			{
				// obs may open a message box, and this call must not wait on it
				QMetaObject::invokeMethod(
					mainWindow,
					[request]() {
						if (request == "start")
						{
							obs_frontend_replay_buffer_start();
							ObsEvents::instance().settleFailedStart("replayBuffer", obs_frontend_replay_buffer_active());
						}
						else if (request == "stop")
							obs_frontend_replay_buffer_stop();
						else
							obs_frontend_replay_buffer_save();
					},
					Qt::QueuedConnection);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_REPLAY_BUFFER_START(const json11::Json &params, std::string &out_jsonReturn)
{
	replayBufferRequest("start", out_jsonReturn);
}

void PluginJsHandler::JS_OBS_REPLAY_BUFFER_STOP(const json11::Json &params, std::string &out_jsonReturn)
{
	replayBufferRequest("stop", out_jsonReturn);
}

void PluginJsHandler::JS_OBS_REPLAY_BUFFER_SAVE(const json11::Json &params, std::string &out_jsonReturn)
{
	replayBufferRequest("save", out_jsonReturn);
}

void PluginJsHandler::JS_OBS_REPLAY_BUFFER_GET_SETTINGS(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[&out_jsonReturn]() {
			config_t *config = obs_frontend_get_profile_config();
			const char *section = replayBufferConfigSection(config);
			OBSOutputAutoRelease output = obs_frontend_get_replay_buffer_output();

			Json::object settings = {
				{"enabled", config_get_bool(config, section, "RecRB")},
				{"available", output != nullptr},
				{"duration", (int)config_get_int(config, section, "RecRBTime")},
			};
			out_jsonReturn = Json(settings).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_REPLAY_BUFFER_SET_DURATION(const json11::Json &params, std::string &out_jsonReturn)
{
	const double seconds = params["param2"].number_value();
	const bool valid = params["param2"].is_number() && seconds == std::floor(seconds) && seconds >= kMinReplayBufferSeconds && seconds <= kMaxReplayBufferSeconds;

	if (!valid)
	{
		out_jsonReturn = Json(Json::object({{"error", "The duration must be a whole number of seconds from 5 to 21600"}})).dump();
		return;
	}

	const int duration = (int)seconds;
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[duration, &out_jsonReturn]() {
			config_t *config = obs_frontend_get_profile_config();
			config_set_int(config, replayBufferConfigSection(config), "RecRBTime", duration);

			if (config_save_safe(config, "tmp", nullptr) != CONFIG_SUCCESS)
			{
				out_jsonReturn = Json(Json::object({{"error", "Failed to save the profile settings"}})).dump();
				return;
			}

			out_jsonReturn = Json(Json::object()).dump();
		},
		Qt::BlockingQueuedConnection);
}

// With Enhanced Broadcasting obs emits STREAMING_STARTING only after an async setup, so a start is in flight before any event shows it
static bool s_streamStartInFlight = false;
static uint64_t s_streamStartId = 0;

// A failed setup raises a modal error and emits nothing, so the start is over once that modal has been dismissed
static void releaseStreamStartWhenSettled(QMainWindow *mainWindow, uint64_t id, int polls, bool sawModal)
{
	QTimer::singleShot(250, mainWindow, [mainWindow, id, polls, sawModal]() {
		if (id != s_streamStartId)
			return;

		const bool modal = QApplication::activeModalWidget() != nullptr;
		const bool begun = ObsEvents::instance().outputState()["streaming"]["state"].string_value() != "stopped" || obs_frontend_streaming_active();

		if (begun || (sawModal && !modal) || polls >= 120)
			s_streamStartInFlight = false;
		else
			releaseStreamStartWhenSettled(mainWindow, id, polls + 1, sawModal || modal);
	});
}

// start and stop answer once the request is made; the outcome is the outputStateChanged event
void PluginJsHandler::frontendOutputRequest(const char *output, const char *what, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();
	const std::string name = output;
	const std::string request = what;

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, name, request, &out_jsonReturn]() {
			const bool streaming = name == "streaming";
			const bool active = streaming ? obs_frontend_streaming_active() : obs_frontend_recording_active();
			const std::string state = ObsEvents::instance().outputState()[name]["state"].string_value();
			const bool paused = !streaming && obs_frontend_recording_paused();
			const auto fail = [&out_jsonReturn](const std::string &why) { out_jsonReturn = Json(Json::object({{"error", why}})).dump(); };

			if (request == "start" && (active || state == "starting" || (streaming && s_streamStartInFlight)))
				fail("Already " + std::string(active ? "running" : "starting") + ": " + name);
			else if (request != "start" && !active)
				fail("Not running: " + name);
			else if (request == "pause" && paused)
				fail("The recording is already paused");
			else if (request == "unpause" && !paused)
				fail("The recording is not paused");
			else if (request == "pause" || request == "unpause")
			{
				// Pausing opens no message box, so it can run here
				obs_frontend_recording_pause(request == "pause");

				if (obs_frontend_recording_paused() == paused)
					fail("The recording cannot be paused with this encoder setup");
			}
			else
			{
				if (streaming && request == "start")
				{
					s_streamStartInFlight = true;
					releaseStreamStartWhenSettled(mainWindow, ++s_streamStartId, 0, false);
				}
				else if (streaming)
				{
					s_streamStartInFlight = false;
					++s_streamStartId;
				}

				// obs may open a message box, and this call must not wait on it
				QMetaObject::invokeMethod(
					mainWindow,
					[request, streaming]() {
						if (request == "start")
						{
							if (streaming)
								obs_frontend_streaming_start();
							else
								obs_frontend_recording_start();
						}
						else if (streaming)
							obs_frontend_streaming_stop();
						else
							obs_frontend_recording_stop();
					},
					Qt::QueuedConnection);
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_STREAMING_START(const json11::Json &params, std::string &out_jsonReturn)
{
	frontendOutputRequest("streaming", "start", out_jsonReturn);
}

void PluginJsHandler::JS_OBS_STREAMING_STOP(const json11::Json &params, std::string &out_jsonReturn)
{
	frontendOutputRequest("streaming", "stop", out_jsonReturn);
}

void PluginJsHandler::JS_OBS_RECORDING_START(const json11::Json &params, std::string &out_jsonReturn)
{
	frontendOutputRequest("recording", "start", out_jsonReturn);
}

void PluginJsHandler::JS_OBS_RECORDING_STOP(const json11::Json &params, std::string &out_jsonReturn)
{
	frontendOutputRequest("recording", "stop", out_jsonReturn);
}

void PluginJsHandler::JS_OBS_RECORDING_PAUSE(const json11::Json &params, std::string &out_jsonReturn)
{
	frontendOutputRequest("recording", "pause", out_jsonReturn);
}

void PluginJsHandler::JS_OBS_RECORDING_UNPAUSE(const json11::Json &params, std::string &out_jsonReturn)
{
	frontendOutputRequest("recording", "unpause", out_jsonReturn);
}

void PluginJsHandler::JS_OBS_HOTKEY_REGISTER_FOR_APP(const json11::Json &params, std::string &out_jsonReturn)
{
	const std::string app_key = params["param2"].string_value();
	const std::string name = params["param3"].string_value();
	const std::string description = params["param4"].string_value();

	std::string parseError;
	const Json bindings = Json::parse(params["param5"].string_value(), parseError);

	if (!parseError.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid bindings"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(mainWindow, [app_key, name, description, bindings, &out_jsonReturn]() { out_jsonReturn = ObsEvents::instance().registerAppHotkey(app_key, name, description, bindings); }, Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_HOTKEY_UNREGISTER_FOR_APP(const json11::Json &params, std::string &out_jsonReturn)
{
	const std::string app_key = params["param2"].string_value();
	const bool hasName = params["param3"].is_string();
	const std::string name = params["param3"].string_value();

	if (app_key.empty() || (!hasName && !params["param3"].is_null()))
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid params"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(mainWindow, [app_key, hasName, name, &out_jsonReturn]() { out_jsonReturn = ObsEvents::instance().unregisterAppHotkeys(app_key, hasName ? &name : nullptr); }, Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_QT_GET_THEME(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(mainWindow, [&out_jsonReturn]() { out_jsonReturn = ObsEvents::theme().dump(); }, Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_SOURCE_UPDATE(const json11::Json &params, std::string &out_jsonReturn)
{
	const std::string source_name = params["param2"].string_value();

	std::string parseError;
	const Json patch = Json::parse(params["param3"].string_value(), parseError);

	if (!parseError.empty() || !patch.is_object())
	{
		out_jsonReturn = Json(Json::object({{"error", "Invalid patch"}})).dump();
		return;
	}

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[source_name, patch, &out_jsonReturn]() {
			OBSSourceAutoRelease source = obs_get_source_by_name(source_name.c_str());

			if (!source)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + source_name}})).dump();
				return;
			}

			// Checked all before any is applied
			std::string error;

			if (!patch["name"].is_null() && (!patch["name"].is_string() || patch["name"].string_value().empty()))
				error = "Invalid name";
			else if (patch["name"].is_string() && patch["name"].string_value() != source_name && OBSSourceAutoRelease(obs_get_source_by_name(patch["name"].string_value().c_str())))
				error = "An object named " + patch["name"].string_value() + " already exists";
			else if (!patch["muted"].is_null() && !patch["muted"].is_bool())
				error = "Invalid muted";
			else if (!patch["volume"].is_null() && (!patch["volume"].is_number() || !std::isfinite(patch["volume"].number_value()) || patch["volume"].number_value() < 0 || patch["volume"].number_value() > (std::numeric_limits<float>::max)()))
				error = "Invalid volume";
			else if (patch.object_items().count("monitoringType"))
				error = "Use monitoringEnabled instead of monitoringType";
			else if (!patch["monitoringEnabled"].is_null() && !patch["monitoringEnabled"].is_bool())
				error = "Invalid monitoringEnabled";

			if (!error.empty())
			{
				out_jsonReturn = Json(Json::object({{"error", error}})).dump();
				return;
			}

			if (patch["muted"].is_bool())
				obs_source_set_muted(source, patch["muted"].bool_value());

			if (patch["volume"].is_number())
				obs_source_set_volume(source, static_cast<float>(patch["volume"].number_value()));

			if (patch["monitoringEnabled"].is_bool())
				setSourceMonitoringEnabled(source, patch["monitoringEnabled"].bool_value());

			if (patch["name"].is_string() && patch["name"].string_value() != source_name)
				obs_source_set_name(source, patch["name"].string_value().c_str());
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_SOURCE_GET_INFO(const json11::Json &params, std::string &out_jsonReturn)
{
	const std::string source_name = params["param2"].string_value();

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[source_name, &out_jsonReturn]() {
			OBSSourceAutoRelease source = obs_get_source_by_name(source_name.c_str());

			if (!source)
			{
				out_jsonReturn = Json(Json::object({{"error", "Did not find an object with name " + source_name}})).dump();
				return;
			}

			const uint32_t flags = obs_source_get_output_flags(source);
			const char *uuid = obs_source_get_uuid(source);

			out_jsonReturn = Json(Json::object({
						      {"uuid", uuid ? uuid : ""},
						      {"flags", Json::object({{"audio", (flags & OBS_SOURCE_AUDIO) != 0}, {"video", (flags & OBS_SOURCE_VIDEO) != 0}, {"async", (flags & OBS_SOURCE_ASYNC) != 0}})},
						      {"width", static_cast<int>(obs_source_get_width(source))},
						      {"height", static_cast<int>(obs_source_get_height(source))},
						      {"muted", obs_source_muted(source)},
						      {"volume", obs_source_get_volume(source)},
						      {"monitoringEnabled", sourceMonitoringEnabled(source)},
					      }))
						 .dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_OBS_GET_AVAILABLE_SOURCE_TYPES(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[&out_jsonReturn]() {
			std::vector<Json> types;
			const char *id = nullptr;

			for (size_t idx = 0; obs_enum_input_types(idx, &id); ++idx)
			{
				const char *displayName = obs_source_get_display_name(id);
				types.push_back(Json::object({{"id", id}, {"name", displayName ? displayName : ""}}));
			}

			out_jsonReturn = Json(types).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_RESTART_OBS(const json11::Json& params, std::string& out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	if (HWND hwnd = reinterpret_cast<HWND>(mainWindow->winId()))
	{
		m_restartApp = true;
		m_restartProgramStr = std::make_unique<QString>(qApp->arguments()[0]);
		m_restartArguments = std::make_unique<QStringList>(qApp->arguments());
		PostMessage(hwnd, WM_CLOSE, 0, 0);
	}
}

static bool enumScenesProc(void *param, obs_source_t *source)
{
	std::vector<json11::Json> *sourcesList = reinterpret_cast<std::vector<json11::Json> *>(param);

	auto rawName = obs_source_get_name(source);
	auto rawId = obs_source_get_id(source);

	json11::Json sourceInfo = json11::Json::object({
		{"name", rawName ? rawName : ""},
		{"type", static_cast<int>(obs_source_get_type(source))},
		{"id", rawId ? rawId : ""},
	});

	sourcesList->push_back(sourceInfo);

	// Continue enumeration
	return true;
}

void PluginJsHandler::JS_ENUM_SCENES(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param2"].string_value();

	if (!isKnownCanvas(canvas_name))
	{
		out_jsonReturn = unknownCanvasError(canvas_name);
		return;
	}

	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, &out_jsonReturn]() {
			std::vector<json11::Json> sourcesList;

#if SL_DUAL_ENABLED
			// obs_enum_scenes is hardcoded to the main canvas, so go through the canvas explicitly to reach "vertical" too.
			// Both branches own their reference.
			OBSCanvasAutoRelease canvas = isVerticalCanvas(canvas_name) ? obs_canvas_get_ref(SlDualOutput::instance().canvas())
										    : obs_get_main_canvas();

			if (!canvas)
			{
				out_jsonReturn = Json(Json::array()).dump();
				return;
			}

			obs_canvas_enum_scenes(canvas, enumScenesProc, &sourcesList);
#else
			// Stub build: there is no vertical canvas, and obs_enum_scenes would answer for "vertical"
			// with the main canvas's scenes. Same empty answer the enabled build gives when the canvas is gone.
			if (isVerticalCanvas(canvas_name))
			{
				out_jsonReturn = Json(Json::array()).dump();
				return;
			}

			obs_enum_scenes(enumScenesProc, &sourcesList);
#endif

			out_jsonReturn = json11::Json(sourcesList).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_QUERY_ALL_SOURCES(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[&out_jsonReturn]() {
			std::vector<json11::Json> sourcesList;

			obs_enum_sources(
				[](void *param, obs_source_t *source) -> bool {
					std::vector<json11::Json> *sourcesList = reinterpret_cast<std::vector<json11::Json> *>(param);

					auto rawName = obs_source_get_name(source);
					auto rawId = obs_source_get_id(source);
					auto rawUuid = obs_source_get_uuid(source);

					json11::Json sourceInfo = json11::Json::object({
						{"name", rawName ? rawName : ""},
						{"type", static_cast<int>(obs_source_get_type(source))},
						{"id", rawId ? rawId : ""},
						{"uuid", rawUuid ? rawUuid : ""},
					});

					sourcesList->push_back(sourceInfo);
					return true; // Continue enumeration
				},
				&sourcesList);

			out_jsonReturn = json11::Json(sourcesList).dump();
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_GET_CANVAS_DIMENSIONS(const json11::Json &params, std::string &out_jsonReturn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	std::string canvas_name = params["param2"].string_value();

	if (!isKnownCanvas(canvas_name))
	{
		out_jsonReturn = unknownCanvasError(canvas_name);
		return;
	}

	QMetaObject::invokeMethod(
		mainWindow,
		[canvas_name, &out_jsonReturn]() {
			if (isVerticalCanvas(canvas_name))
			{
				SlDualConfig cfg = SlDualOutput::instance().config();
				out_jsonReturn = Json(Json::object({{"width", static_cast<int>(cfg.canvasWidth)}, {"height", static_cast<int>(cfg.canvasHeight)}})).dump();
				return;
			}

			obs_video_info ovi;
			if (obs_get_video_info(&ovi))
			{
				uint32_t canvas_width = ovi.base_width;
				uint32_t canvas_height = ovi.base_height;
				out_jsonReturn = Json(Json::object({{"width", static_cast<int>(canvas_width)}, {"height", static_cast<int>(canvas_height)}})).dump();
			}
			else
			{
				out_jsonReturn = Json(Json::object({{"error", "Failed to get canvas dimensions"}})).dump();
			}
		},
		Qt::BlockingQueuedConnection);
}

/***
* OBS Callbacks
**/

/*static*/
void PluginJsHandler::handle_obs_frontend_event(obs_frontend_event event, void *data)
{
	// Only a profile switch rebuilds the outputs, so only a CHANGING->CHANGED pair clears the flag. Rename and duplicate emit CHANGED alone.
	if (event == OBS_FRONTEND_EVENT_PROFILE_CHANGING)
		g_ebProfileSwitching = true;
	else if (event == OBS_FRONTEND_EVENT_PROFILE_CHANGED)
	{
		if (g_ebProfileSwitching)
			g_ebOutputsStale = false;

		g_ebProfileSwitching = false;
	}

	// Gate first, so a page reacting to obsLoaded can already create detached sources
	PluginJsHandler::instance().updateDetachedGate(event);
	ObsEvents::onFrontendEvent(event, data);
}

/***
* Save/Load
**/

// Handle the close event here before Qt sees it
LRESULT CALLBACK HandleWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
	static bool finishedSaving = false;
	static bool doOnce = false;

	// Intercept WM_CLOSE with our own logic
	if (uMsg == WM_CLOSE && !finishedSaving)
	{
		if (!doOnce)
		{
			auto perform = [](HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
				::Sleep(100);
				PluginJsHandler::instance().onWmClose();
				finishedSaving = true;
				::PostMessage(hwnd, WM_CLOSE, 0, 0);
			};

			std::thread(perform, hwnd, uMsg, wParam, lParam).detach();
		}

		doOnce = true;
		return 0;
	}

	// Allow normal messaging
	WNDPROC origWndProc = (WNDPROC)GetWindowLongPtr(hwnd, GWLP_USERDATA);
	return CallWindowProc(origWndProc, hwnd, uMsg, wParam, lParam);
}

void PluginJsHandler::onWmClose()
{
	stop();
	ObsEvents::instance().stop();
	QtGuiModifications::instance().stop();
	PluginJsHandler::instance().saveSlabsBrowserDocks();

	// Destroy CEF widgets before OBS gets to CefShutdown()
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow]() {
			QList<QDockWidget *> docks = mainWindow->findChildren<QDockWidget *>();
			for (auto *dock : docks)
			{
				if (dock->property("isSlabs").isValid())
				{
					delete dock->widget();
					dock->setWidget(nullptr);
				}
			}
		},
		Qt::BlockingQueuedConnection);
}

void PluginJsHandler::saveSlabsBrowserDocks()
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();

	QMetaObject::invokeMethod(
		mainWindow,
		[mainWindow, this]() {
			Json::array jarray;
			QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();
			QList<QDockWidget *> docks = mainWindow->findChildren<QDockWidget *>();

			foreach(QDockWidget * dock, docks)
			{
				if (dock->property("isSlabs").isValid())
				{
					QCefWidgetInternal *widget = (QCefWidgetInternal *)dock->widget();

					std::string url = "http://localhost:0/";

					if (auto browser = widget->cefBrowser)
					{
						if (auto mainframe = browser->GetMainFrame())
							url = mainframe->GetURL();
						else							
							blog(LOG_ERROR, "Found null GetMainFrame while saving slabs browser docks");
					}
					else
					{
						blog(LOG_ERROR, "Found null cefBrowser while saving slabs browser docks");
					}

					Json::object obj{
						{"title", dock->windowTitle().toStdString()},
						{"url", url},
						{"objectName", dock->objectName().toStdString()},
					};

					jarray.push_back(obj);
				}
			}
			
			// Json data
			std::string output = Json(jarray).dump();
			config_set_string(obs_frontend_get_global_config(), "BasicWindow", "SlabsBrowserDocks", output.c_str());

		},
		Qt::BlockingQueuedConnection);
}

// March 21st, 2024
//	Note, OBS loads the module before loading "DockState" and doing qt restoreState
//	OBS also saves all docks, even ours, into "DockState" on its own
//	So we don't worry about that because its doing it for us
void PluginJsHandler::loadSlabsBrowserDocks()
{
	// This is to intercept the shutdown event so that we can save it before OBS does anything
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();
	WNDPROC origWndProc = (WNDPROC)SetWindowLongPtr(reinterpret_cast<HWND>(mainWindow->winId()), GWLP_WNDPROC, (LONG_PTR)HandleWndProc);
	SetWindowLongPtr(reinterpret_cast<HWND>(mainWindow->winId()), GWLP_USERDATA, (LONG_PTR)origWndProc);

	const char *jsonStr = config_get_string(obs_frontend_get_global_config(), "BasicWindow", "SlabsBrowserDocks");

	std::string err;
	Json json = Json::parse(jsonStr, err);

	if (!err.empty())
		return;

	Json::array array = json.array_items();

	for (Json &item : array)
	{
		std::string title = item["title"].string_value();
		std::string url = item["url"].string_value();
		std::string objectName = item["objectName"].string_value();

		obs_frontend_add_dock_by_id(objectName.c_str(), title.c_str(), nullptr);

		if (auto dock = findDock(objectName))
		{
			static QCef *qcef = obs_browser_init_panel();

			QCefWidget *browser = qcef->create_widget(dock, url, nullptr);
			dock->setWidget(browser);
			dock->setWindowTitle(title.c_str());
			dock->setObjectName(objectName.c_str());
			dock->setProperty("isSlabs", true);

			dock->resize(460, 600);
			dock->setMinimumSize(80, 80);
			dock->setWindowTitle(title.c_str());
			dock->setAllowedAreas(Qt::AllDockWidgetAreas);
			dock->installEventFilter(new SlDockEventFilter(dock));
		}
		
		//dock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
	}
}

void PluginJsHandler::loadFonts()
{
	auto fontsDir = getFontsDir();

	if (fontsDir.empty())
		return;

	try
	{
		for (const auto &itr : std::filesystem::directory_iterator(fontsDir))
		{
			if (itr.path().extension() == ".ttf")
			{
				const auto utf8Path = itr.path().generic_u8string();
				const std::string filepath(utf8Path.begin(), utf8Path.end());

				if (WindowsFunctions::InstallFont(filepath.c_str()))
				{
					if (QFontDatabase::addApplicationFont(filepath.c_str()) == -1)
						blog(LOG_ERROR, "Streamlabs - QFontDatabase::addApplicationFont %s", filepath.c_str());
				}
				else
				{
					blog(LOG_ERROR, "Streamlabs - AddFontResourceW %s", filepath.c_str());
				}
			}
		}
	}
	catch (const std::filesystem::filesystem_error &)
	{}
}

/**
* Dual output
*
* Everything here runs on the UI thread, like the rest of the api: SlDualController is UI-thread only.
* Calls degrade to an "unavailable" error rather than failing silently, since the canvas is detached while
*	a scene collection loads or switches and the frontend can easily call in during that window.
*/

static std::string dualUnavailableError()
{
	return Json(Json::object({{"error", "Dual output unavailable"}})).dump();
}

static std::string dualSuccess()
{
	return Json(Json::object({{"status", "success"}})).dump();
}

static Json dualSceneLinksJson()
{
	std::vector<Json> links;

	for (const SlDualResolvedSceneLink &link : SlDualOutput::instance().sceneLinks())
	{
		links.push_back(Json::object({
			{"main_scene", link.mainName},
			{"main_uuid", link.mainUuid},
			{"vertical_scene", link.verticalName},
			{"vertical_uuid", link.verticalUuid},
		}));
	}

	return links;
}

// Marshals to the UI thread and runs fn there, like every other handler in this file.
template<typename Fn> static void onUiThread(Fn &&fn)
{
	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();
	QMetaObject::invokeMethod(mainWindow, std::forward<Fn>(fn), Qt::BlockingQueuedConnection);
}

void PluginJsHandler::JS_DUALOUTPUT_GET_STATE(const json11::Json &params, std::string &out_jsonReturn)
{
	onUiThread([&out_jsonReturn]() {
		SlDualOutput &dual = SlDualOutput::instance();
		SlDualConfig cfg = dual.config();

		std::vector<Json> scenes;

		for (const std::string &name : dual.sceneNames())
			scenes.push_back(Json(name));

		// eb_available = the live OBS output handler built its multitrack output and that output can get a config:
		//	a configuration url, or for rtmp_custom an enabled override.
		bool ebProfileEnabled = false;
		bool configOverride = false;

		if (config_t *profile = obs_frontend_get_profile_config())
		{
			ebProfileEnabled = config_get_bool(profile, "Stream1", "EnableMultitrackVideo");

			// OBS stores the override as a {"text": ...} wrapper
			const char *overrideJson = config_get_string(profile, "Stream1", "MultitrackVideoConfigOverride");
			OBSDataAutoRelease overrideData = obs_data_create_from_json(overrideJson ? overrideJson : "");
			const char *overrideText = overrideData ? obs_data_get_string(overrideData, "text") : "";
			configOverride = config_get_bool(profile, "Stream1", "MultitrackVideoConfigOverrideEnabled") && overrideText && *overrideText;
		}

		bool ebAvailable = false;

		// Borrowed, like the other obs_frontend_get_streaming_service() callers here.
		if (obs_service_t *service = obs_frontend_get_streaming_service())
		{
			const char *serviceId = obs_service_get_id(service);
			bool isCustom = serviceId && strcmp(serviceId, "rtmp_custom") == 0;

			OBSDataAutoRelease settings = obs_service_get_settings(service);
			const char *url = obs_data_get_string(settings, "multitrack_video_configuration_url");

			// Before 32.0.1 an rtmp_custom override also needs OBS's multitrack developer mode, which a plugin can't see.
			bool customServed = configOverride && obs_get_version() >= MAKE_SEMANTIC_VERSION(32, 0, 1);
			ebAvailable = !g_ebOutputsStale && ebOutputBuilds(service) && (isCustom ? customServed : (url && *url));
		}

		out_jsonReturn = Json(Json::object({
					      {"available", dual.available()},
					      {"enabled", cfg.enabled},
					      {"canvas", Json::object({{"width", static_cast<int>(cfg.canvasWidth)}, {"height", static_cast<int>(cfg.canvasHeight)}})},
					      {"active_scene", dual.activeSceneName()},
					      {"scenes", scenes},
					      {"scene_links", dualSceneLinksJson()},
					      {"stream_state", dual.streamState()},
					      {"output_mode", slDualOutputModeToString(cfg.outputMode)},
					      {"eb_available", ebAvailable},
					      {"eb_profile_enabled", ebProfileEnabled},
					      {"collection_clear_failed", dual.collectionClearFailed()},
				      }))
					 .dump();
	});
}

void PluginJsHandler::JS_DUALOUTPUT_SET_ENABLED(const json11::Json &params, std::string &out_jsonReturn)
{
	// Checked rather than coerced: bool_value() answers false for a missing or misspelled argument,
	// so a malformed call would tear down the output and remove the docks while looking deliberate.
	if (!params["param2"].is_bool())
	{
		out_jsonReturn = Json(Json::object({{"error", "param2 (enabled) must be a boolean"}})).dump();
		return;
	}

	bool enabled = params["param2"].bool_value();

	onUiThread([enabled, &out_jsonReturn]() {
		SlDualOutput &dual = SlDualOutput::instance();

		if (dual.setEnabled(enabled))
		{
			out_jsonReturn = dualSuccess();
			return;
		}

		// "Unavailable" is only right when dual output is not there at all; a refusal because the
		//	main stream is carrying the canvas is a different answer and the caller can act on it.
		if (!dual.available())
		{
			out_jsonReturn = dualUnavailableError();
			return;
		}

		out_jsonReturn = Json(Json::object({{"error", "Dual output cannot be disabled while the main OBS stream is carrying the vertical canvas"}})).dump();
	});
}

void PluginJsHandler::JS_DUALOUTPUT_SET_CANVAS_SIZE(const json11::Json &params, std::string &out_jsonReturn)
{
	int width = params["param2"].int_value();
	int height = params["param3"].int_value();

	if (width < 32 || height < 32 || width > 8192 || height > 8192)
	{
		out_jsonReturn = Json(Json::object({{"error", "Canvas size out of range (32..8192)"}})).dump();
		return;
	}

	onUiThread([width, height, &out_jsonReturn]() {
		SlDualOutput &dual = SlDualOutput::instance();

		// The canvas cannot be resized under a running output, and a request made anyway would
		//	otherwise report back the old size with nothing to say why.
		if (dual.streamState() != "idle")
		{
			out_jsonReturn = Json(Json::object({{"error", "Canvas size is locked while the vertical stream is live"}})).dump();
			return;
		}

		if (dual.canvasSizeLocked())
		{
			out_jsonReturn = Json(Json::object({{"error", "Canvas size is locked while the main stream is using the canvas"}})).dump();
			return;
		}

		SlDualConfig cfg = dual.config();
		cfg.canvasWidth = static_cast<uint32_t>(width);
		cfg.canvasHeight = static_cast<uint32_t>(height);

		if (!dual.applyConfig(cfg))
		{
			out_jsonReturn = dualUnavailableError();
			return;
		}

		// The canvas aligns and clamps what it was given; report back what actually took.
		SlDualConfig applied = dual.config();
		out_jsonReturn = Json(Json::object({{"width", static_cast<int>(applied.canvasWidth)}, {"height", static_cast<int>(applied.canvasHeight)}})).dump();
	});
}

void PluginJsHandler::JS_DUALOUTPUT_SET_OUTPUT_MODE(const json11::Json &params, std::string &out_jsonReturn)
{
	std::string mode = params["param2"].string_value();

	if (mode != "rtmp" && mode != "enhanced_broadcasting")
	{
		out_jsonReturn = Json(Json::object({{"error", "Expected rtmp or enhanced_broadcasting"}})).dump();
		return;
	}

	onUiThread([mode, &out_jsonReturn]() {
		SlDualOutput &dual = SlDualOutput::instance();

		if (dual.setOutputMode(slDualOutputModeFromString(mode)))
		{
			out_jsonReturn = dualSuccess();
			return;
		}

		// "Unavailable" is only right when dual output is not there at all; a refusal because the
		//	main stream is live is a different answer and the caller can act on it.
		if (!dual.available())
		{
			out_jsonReturn = dualUnavailableError();
			return;
		}

		out_jsonReturn = Json(Json::object({{"error", "Output mode cannot change while the main OBS stream is live"}})).dump();
	});
}

void PluginJsHandler::JS_DUALOUTPUT_SET_STREAM_SETTINGS(const json11::Json &params, std::string &out_jsonReturn)
{
	// Presence is the whole contract here: a key that was passed (and is not null) is applied, a key
	//	that was not is left alone. Nothing is inferred from the value, so "" clears a stored string
	//	instead of being indistinguishable from a key nobody supplied - which had left the api with no
	//	way to remove a stream key at all - and an out-of-range bitrate is rejected rather than a silent no-op.
	if (!params["param2"].is_string())
	{
		out_jsonReturn = Json(Json::object({{"error", "param2 (settings) must be a JSON string"}})).dump();
		return;
	}

	std::string err;
	const Json settings = Json::parse(params["param2"].string_value(), err);

	if (!err.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "param2 (settings) is not valid JSON: " + err}})).dump();
		return;
	}

	if (!settings.is_object())
	{
		out_jsonReturn = Json(Json::object({{"error", "param2 (settings) must be a JSON object"}})).dump();
		return;
	}

	static const std::set<std::string> stringKeys = {"server", "key", "username", "password", "encoder_id"};
	static const std::set<std::string> boolKeys = {"use_auth", "auto_start"};
	static const std::set<std::string> numberKeys = {"video_bitrate", "audio_bitrate", "audio_track"};

	for (const auto &[name, value] : settings.object_items())
	{
		const bool isString = stringKeys.count(name) > 0;
		const bool isBool = boolKeys.count(name) > 0;
		const bool isNumber = numberKeys.count(name) > 0;

		if (!isString && !isBool && !isNumber)
		{
			out_jsonReturn = Json(Json::object({{"error", "Unknown stream setting: " + name}})).dump();
			return;
		}

		if (value.is_null())
			continue;

		if (isString && !value.is_string())
		{
			out_jsonReturn = Json(Json::object({{"error", name + " must be a string"}})).dump();
			return;
		}

		if (isBool && !value.is_bool())
		{
			out_jsonReturn = Json(Json::object({{"error", name + " must be a boolean"}})).dump();
			return;
		}

		if (isNumber && !value.is_number())
		{
			out_jsonReturn = Json(Json::object({{"error", name + " must be a number"}})).dump();
			return;
		}
	}

	const auto &p_server = settings["server"];
	const auto &p_key = settings["key"];
	const auto &p_use_auth = settings["use_auth"];
	const auto &p_username = settings["username"];
	const auto &p_password = settings["password"];
	const auto &p_encoder = settings["encoder_id"];
	const auto &p_video_bitrate = settings["video_bitrate"];
	const auto &p_audio_bitrate = settings["audio_bitrate"];
	const auto &p_audio_track = settings["audio_track"];
	const auto &p_auto_start = settings["auto_start"];

	if (p_video_bitrate.is_number() && (p_video_bitrate.int_value() < kSlDualVideoBitrateMinKbps || p_video_bitrate.int_value() > kSlDualVideoBitrateMaxKbps))
	{
		out_jsonReturn = Json(Json::object({{"error", "video_bitrate must be between " + std::to_string(kSlDualVideoBitrateMinKbps) + " and " + std::to_string(kSlDualVideoBitrateMaxKbps)}})).dump();
		return;
	}

	if (p_audio_bitrate.is_number() && (p_audio_bitrate.int_value() < kSlDualAudioBitrateMinKbps || p_audio_bitrate.int_value() > kSlDualAudioBitrateMaxKbps))
	{
		out_jsonReturn = Json(Json::object({{"error", "audio_bitrate must be between " + std::to_string(kSlDualAudioBitrateMinKbps) + " and " + std::to_string(kSlDualAudioBitrateMaxKbps)}})).dump();
		return;
	}

	// Rejected rather than clamped: SlDualStreamOutput::start clamps to the same bound, so storing
	//	an out-of-range track would have getStreamSettings report a track that is not the one encoded.
	if (p_audio_track.is_number() && (p_audio_track.int_value() < 1 || p_audio_track.int_value() > (int)MAX_AUDIO_MIXES))
	{
		out_jsonReturn = Json(Json::object({{"error", "audio_track must be between 1 and " + std::to_string(MAX_AUDIO_MIXES)}})).dump();
		return;
	}

	const bool has_server = p_server.is_string();
	const bool has_key = p_key.is_string();
	const bool has_username = p_username.is_string();
	const bool has_password = p_password.is_string();
	const bool has_encoder = p_encoder.is_string();
	const bool has_use_auth = p_use_auth.is_bool();
	const bool has_auto_start = p_auto_start.is_bool();
	const bool has_video_bitrate = p_video_bitrate.is_number();
	const bool has_audio_bitrate = p_audio_bitrate.is_number();
	const bool has_audio_track = p_audio_track.is_number();

	std::string server = p_server.string_value();
	std::string key = p_key.string_value();
	std::string username = p_username.string_value();
	std::string password = p_password.string_value();
	std::string encoder_id = p_encoder.string_value();
	int video_bitrate = p_video_bitrate.int_value();
	int audio_bitrate = p_audio_bitrate.int_value();
	int audio_track = p_audio_track.int_value();
	bool use_auth = p_use_auth.bool_value();
	bool auto_start = p_auto_start.bool_value();

	onUiThread([=, &out_jsonReturn]() {
		SlDualOutput &dual = SlDualOutput::instance();
		SlDualConfig cfg = dual.config();

		if (has_server)
			cfg.server = server;

		if (has_key)
			cfg.key = key;

		if (has_username)
			cfg.authUsername = username;

		if (has_password)
			cfg.authPassword = password;

		// The one string that cannot be cleared: an empty encoder id is not a valid encode, and the
		//	stored value already falls back to obs_x264 when the named encoder is unavailable.
		if (has_encoder && !encoder_id.empty())
			cfg.encoderId = encoder_id;

		if (has_video_bitrate)
			cfg.videoBitrateKbps = video_bitrate;

		if (has_audio_bitrate)
			cfg.audioBitrateKbps = audio_bitrate;

		if (has_audio_track)
			cfg.audioTrack = audio_track;

		if (has_use_auth)
			cfg.useAuth = use_auth;

		if (has_auto_start)
			cfg.autoStart = auto_start;

		out_jsonReturn = dual.applyConfig(cfg) ? dualSuccess() : dualUnavailableError();
	});
}

void PluginJsHandler::JS_DUALOUTPUT_GET_STREAM_SETTINGS(const json11::Json &params, std::string &out_jsonReturn)
{
	onUiThread([&out_jsonReturn]() {
		SlDualConfig cfg = SlDualOutput::instance().config();

		out_jsonReturn = Json(Json::object({
			{"server", cfg.server},
			{"key", cfg.key},
			{"use_auth", cfg.useAuth},
			{"username", cfg.authUsername},
			{"password", cfg.authPassword},
			{"encoder_id", cfg.encoderId},
			{"video_bitrate", cfg.videoBitrateKbps},
			{"audio_bitrate", cfg.audioBitrateKbps},
			{"audio_track", cfg.audioTrack},
			{"auto_start", cfg.autoStart},
		})).dump();
	});
}

void PluginJsHandler::JS_DUALOUTPUT_START_STREAM(const json11::Json &params, std::string &out_jsonReturn)
{
	onUiThread([&out_jsonReturn]() {
		SlDualOutput &dual = SlDualOutput::instance();

		if (!dual.available())
		{
			out_jsonReturn = dualUnavailableError();
			return;
		}

		SlDualConfig cfg = dual.config();

		if (!cfg.enabled)
		{
			out_jsonReturn = Json(Json::object({{"error", "Dual output is disabled"}})).dump();
			return;
		}

		if (cfg.outputMode == SlDualOutputMode::EnhancedBroadcasting)
		{
			out_jsonReturn = Json(Json::object({{"error", "Output mode is enhanced_broadcasting, OBS streams this canvas"}})).dump();
			return;
		}

		if (cfg.server.empty())
		{
			out_jsonReturn = Json(Json::object({{"error", "No stream server configured"}})).dump();
			return;
		}

		// Acceptance is synchronous and can fail - the service, the encoders or obs_output_start
		//	itself - and none of that would show in stream_state, which would just read "idle".
		if (!dual.startStream())
		{
			out_jsonReturn = Json(Json::object({{"error", "Failed to start the vertical output, see the OBS log for the reason"}})).dump();
			return;
		}

		// Past here it is accepted only; the connection result arrives asynchronously.
		out_jsonReturn = Json(Json::object({{"stream_state", dual.streamState()}})).dump();
	});
}

void PluginJsHandler::JS_DUALOUTPUT_STOP_STREAM(const json11::Json &params, std::string &out_jsonReturn)
{
	onUiThread([&out_jsonReturn]() {
		SlDualOutput &dual = SlDualOutput::instance();

		if (!dual.stopStream())
		{
			out_jsonReturn = dualUnavailableError();
			return;
		}

		out_jsonReturn = Json(Json::object({{"stream_state", dual.streamState()}})).dump();
	});
}

void PluginJsHandler::JS_DUALOUTPUT_REMOVE_SCENE(const json11::Json &params, std::string &out_jsonReturn)
{
	std::string scene_name = params["param2"].string_value();

	onUiThread([scene_name, &out_jsonReturn]() {
		SlDualOutput &dual = SlDualOutput::instance();

		if (!dual.available())
		{
			out_jsonReturn = dualUnavailableError();
			return;
		}

		// The canvas refuses to drop its last scene, which is the usual reason this fails.
		out_jsonReturn = dual.sceneRemove(scene_name) ? dualSuccess() : Json(Json::object({{"error", "Failed to remove scene " + scene_name}})).dump();
	});
}

void PluginJsHandler::JS_DUALOUTPUT_SET_SCENE_LINK(const json11::Json &params, std::string &out_jsonReturn)
{
	if (!params["param2"].is_string() || params["param2"].string_value().empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "param2 (mainScene) must be a non-empty string"}})).dump();
		return;
	}

	// "" removes the link, so it has to be an explicit string rather than an omitted argument.
	if (!params["param3"].is_string())
	{
		out_jsonReturn = Json(Json::object({{"error", "param3 (verticalScene) must be a string"}})).dump();
		return;
	}

	std::string main_name = params["param2"].string_value();
	std::string vertical_name = params["param3"].string_value();

	onUiThread([main_name, vertical_name, &out_jsonReturn]() {
		switch (SlDualOutput::instance().setSceneLink(main_name, vertical_name))
		{
		case SlDualSceneLinkResult::Ok:
			out_jsonReturn = dualSuccess();
			break;
		case SlDualSceneLinkResult::MainNotFound:
			out_jsonReturn = Json(Json::object({{"error", "Did not find a main-canvas scene with name " + main_name}})).dump();
			break;
		case SlDualSceneLinkResult::VerticalNotFound:
			out_jsonReturn = Json(Json::object({{"error", "Did not find a vertical scene with name " + vertical_name}})).dump();
			break;
		case SlDualSceneLinkResult::Unavailable:
		default:
			out_jsonReturn = dualUnavailableError();
			break;
		}
	});
}

void PluginJsHandler::JS_DUALOUTPUT_GET_SCENE_LINKS(const json11::Json &params, std::string &out_jsonReturn)
{
	onUiThread([&out_jsonReturn]() {
		if (!SlDualOutput::instance().available())
		{
			out_jsonReturn = dualUnavailableError();
			return;
		}

		out_jsonReturn = Json(Json::object({{"links", dualSceneLinksJson()}})).dump();
	});
}

void PluginJsHandler::JS_BROWSERSOURCE_SEND_MESSAGE(const json11::Json &params, std::string &out_jsonReturn)
{
	const std::string sourceName = params["param2"].string_value();

	if (sourceName.empty())
	{
		out_jsonReturn = Json(Json::object({{"error", "param2 (sourceName) is required"}})).dump();
		return;
	}

	// An omitted or non-string message would otherwise become "" and be delivered as one.
	// Nothing later can contradict that: the channel is one way, so this return value is the
	// only signal the caller gets. An explicit "" is still a string, and still allowed.
	if (!params["param3"].is_string())
	{
		out_jsonReturn = Json(Json::object({{"error", "param3 (message) must be a string"}})).dump();
		return;
	}

	const std::string message = params["param3"].string_value();

	OBSSourceAutoRelease source = obs_get_source_by_name(sourceName.c_str());

	if (!source)
	{
		out_jsonReturn = Json(Json::object({{"error", "Did not find a source with name " + sourceName}})).dump();
		return;
	}

	const char *sourceId = obs_source_get_id(source);

	if (!sourceId || std::string(sourceId) != "browser_source")
	{
		out_jsonReturn = Json(Json::object({{"error", sourceName + " is not a browser source"}})).dump();
		return;
	}

	// Desktop's MessageToBrowser envelope, overlays are written against this exact shape.
	const std::string payload = Json(Json::object({{"message", message}})).dump();

	// javascript_event queues a CEF task itself, so no main thread hop.
	calldata_t cd;
	calldata_init(&cd);
	calldata_set_string(&cd, "eventName", "messageFromApp");
	calldata_set_string(&cd, "jsonString", payload.c_str());

	const bool delivered = proc_handler_call(obs_source_get_proc_handler(source), "javascript_event", &cd);
	calldata_free(&cd);

	if (!delivered)
	{
		out_jsonReturn = Json(Json::object({{"error", "javascript_event is unavailable, OBS 29.1.0 or newer is required"}})).dump();
		return;
	}

	OBSDataAutoRelease settings = obs_source_get_settings(source);

	if (obs_data_get_bool(settings, "shutdown") && !obs_source_showing(source))
	{
		const std::string warning = sourceName + " is hidden and set to shut down when not visible, so no page is running to receive this";
		out_jsonReturn = Json(Json::object({{"success", true}, {"warning", warning}})).dump();
		return;
	}

	out_jsonReturn = Json(Json::object({{"success", true}})).dump();
}

/***
* Helpers
*/

/*
 * Both of these used std::wstring_convert, which throws on input it cannot represent. Nothing
 * between an api handler and the worker thread catches, so that throw ended the process - and a
 * javascript string is allowed to carry an unpaired surrogate, which reaches us as exactly the
 * kind of input it refuses. A page could take OBS down with one malformed argument.
 *
 * The Win32 conversions do not throw. Without MB_ERR_INVALID_CHARS an unconvertible sequence
 * becomes U+FFFD, so a malformed path turns into a path that is merely wrong, and is then
 * refused by the containment check or by the file operation like any other bad path.
 *
 * Fixing it here rather than at each call site is deliberate: this is the only thing in the
 * conversion that could throw, and a catch in one caller would leave the next one to be written
 * exposed again.
 */
std::string PluginJsHandler::ws_to_utf8(const std::wstring &str)
{
	if (str.empty())
		return std::string();

	const int needed = WideCharToMultiByte(CP_UTF8, 0, str.data(), (int)str.size(), nullptr, 0, nullptr, nullptr);

	if (needed <= 0)
		return std::string();

	std::string out((size_t)needed, '\0');
	WideCharToMultiByte(CP_UTF8, 0, str.data(), (int)str.size(), out.data(), needed, nullptr, nullptr);
	return out;
}

std::wstring PluginJsHandler::utf8_to_ws(const std::string &str)
{
	if (str.empty())
		return std::wstring();

	const int needed = MultiByteToWideChar(CP_UTF8, 0, str.data(), (int)str.size(), nullptr, 0);

	if (needed <= 0)
		return std::wstring();

	std::wstring out((size_t)needed, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, str.data(), (int)str.size(), out.data(), needed);
	return out;
}

bool PluginJsHandler::isValidUtf8(const std::string &str)
{
	if (str.empty())
		return true;

	if (str.size() > (size_t)INT_MAX)
		return false;

	return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str.data(), (int)str.size(), nullptr, 0) > 0;
}

bool PluginJsHandler::resolveWithinDownloads(const std::wstring &downloadsDir, const std::string &inputPath, std::filesystem::path &out_resolved, std::string &out_error)
{
	if (downloadsDir.empty())
	{
		out_error = "File system can't access Local AppData folder";
		return false;
	}

	if (inputPath.empty())
	{
		out_error = "Invalid path: (empty)";
		return false;
	}

	// Win32 stops at an embedded NUL, so "\0x" would reach the filesystem as the root itself.
	if (inputPath.find('\0') != std::string::npos)
	{
		out_error = "Invalid path (contains a NUL character)";
		return false;
	}

	std::filesystem::path root = std::filesystem::path(downloadsDir).lexically_normal();
	std::filesystem::path candidate = (root / utf8_to_ws(inputPath)).lexically_normal();

	std::wstring rootStr = root.wstring();
	std::wstring candStr = candidate.wstring();

	// Trailing separators on the root would throw off the boundary check below.
	while (!rootStr.empty() && (rootStr.back() == L'\\' || rootStr.back() == L'/'))
		rootStr.pop_back();

	auto toLower = [](std::wstring s) {
		std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return (wchar_t)::towlower(c); });
		return s;
	};

	const std::wstring rootLower = toLower(rootStr);
	const std::wstring candLower = toLower(candStr);

	const bool contained = (candLower == rootLower) || (candLower.size() > rootLower.size() && candLower.compare(0, rootLower.size(), rootLower) == 0 && (candLower[rootLower.size()] == L'\\' || candLower[rootLower.size()] == L'/'));

	if (!contained)
	{
		out_error = "Invalid path (escapes the Streamlabs folder): " + inputPath;
		return false;
	}

	out_resolved = candidate;
	return true;
}

bool PluginJsHandler::sha256File(const std::filesystem::path &filePath, std::string &out_hexDigest, std::string &out_error)
{
	std::ifstream file(filePath, std::ios::binary);

	if (!file)
	{
		out_error = "Unable to open file";
		return false;
	}

	BCRYPT_ALG_HANDLE hAlg = nullptr;
	BCRYPT_HASH_HANDLE hHash = nullptr;

	NTSTATUS status = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);

	if (!BCRYPT_SUCCESS(status))
	{
		out_error = "BCryptOpenAlgorithmProvider failed";
		return false;
	}

	DWORD hashLen = 0;
	DWORD cbData = 0;
	status = BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, (PUCHAR)&hashLen, sizeof(hashLen), &cbData, 0);

	if (!BCRYPT_SUCCESS(status))
	{
		BCryptCloseAlgorithmProvider(hAlg, 0);
		out_error = "BCryptGetProperty failed";
		return false;
	}

	status = BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0);

	if (!BCRYPT_SUCCESS(status))
	{
		BCryptCloseAlgorithmProvider(hAlg, 0);
		out_error = "BCryptCreateHash failed";
		return false;
	}

	bool ok = true;
	std::vector<char> buffer(64 * 1024);

	while (file)
	{
		file.read(buffer.data(), (std::streamsize)buffer.size());
		std::streamsize got = file.gcount();

		if (got > 0)
		{
			status = BCryptHashData(hHash, (PUCHAR)buffer.data(), (ULONG)got, 0);

			if (!BCRYPT_SUCCESS(status))
			{
				out_error = "BCryptHashData failed";
				ok = false;
				break;
			}
		}
	}

	if (ok)
	{
		std::vector<unsigned char> digest(hashLen);
		status = BCryptFinishHash(hHash, digest.data(), hashLen, 0);

		if (BCRYPT_SUCCESS(status))
		{
			static const char *hex = "0123456789abcdef";
			out_hexDigest.clear();
			out_hexDigest.reserve((size_t)hashLen * 2);

			for (unsigned char b : digest)
			{
				out_hexDigest.push_back(hex[b >> 4]);
				out_hexDigest.push_back(hex[b & 0x0F]);
			}
		}
		else
		{
			out_error = "BCryptFinishHash failed";
			ok = false;
		}
	}

	BCryptDestroyHash(hHash);
	BCryptCloseAlgorithmProvider(hAlg, 0);
	return ok;
}
