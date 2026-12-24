#pragma once

#include "browser-client.hpp"
#include "browser-app.hpp"
#include "SlBrowserWidget.h"

#include <QWidget>
#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

// What a tab window is made with, beyond its uid and url
struct TabWindowOptions
{
	std::string title;
	std::wstring iconPath;
	// Set before the browser is made, and only for the main window
	bool isMain = false;

	std::string initScript;
	bool hideOnClose = false;
	bool startHidden = false;
	std::string contextDir;

	// Called on the CEF UI thread once the browser exists, or has failed to
	std::function<void(const std::string &err)> onCreated;
};

struct BrowserElements
{
	~BrowserElements();
	int32_t uid = 0;
	SlBrowserWidget *widget = nullptr;
	CefRefPtr<CefBrowser> browser = nullptr;
	CefRefPtr<BrowserClient> client = nullptr;

	// Set once widget and browser both exist. The widget is made on the Qt thread and the browser on the CEF UI thread, so neither can be trusted before this
	std::atomic<bool> ready = false;

	// Mirrors widget->isHidden() so it can be read from any thread
	std::atomic<bool> hidden = true;
	// Keep older Qt visibility events from overwriting a newer queued main-window request
	std::mutex hiddenStateMutex;
	int pendingHiddenOperations = 0;

	// Set before the browser is made, and only for the main window
	bool isMain = false;

	std::string initScript;
	bool hideOnClose = false;
	std::string contextDir;
	std::function<void(const std::string &err)> onCreated;

	// Set when the tab is destroyed, so a browser still waiting for its profile is never made
	std::atomic<bool> closed = false;

	// The user or the tab's page closed it, so main is told once it is gone
	std::atomic<bool> notifyClosed = false;
};

class SlBrowser
{
public:
	SlBrowser(const SlBrowser &) = delete;
	SlBrowser &operator=(const SlBrowser &) = delete;

	void run(int argc, char *argv[]);
	static std::string getDefaultUrl();
	static std::string getApiOrigin();
	static std::string getEmbedOrigins();
	static bool isApprovedTabUrl(const std::string &url);
	static std::string tabContextDirName(const std::string &key);
	std::string resolveTabIconPath(const std::string &path, std::wstring &resolved) const;
	std::string createTabWindow(const int32_t uid, const std::string &url, TabWindowOptions options);
	// With expected, only that very tab is destroyed, not a newer one that reused the uid
	std::string queueDestroyCefBrowser(const int32_t uuid, const std::shared_ptr<BrowserElements> &expected = nullptr, bool notifyClosed = false);
	bool closeTabWindow(const int32_t uid, const std::shared_ptr<BrowserElements> &expected = nullptr);
	void setMainPageSuccess(const bool b) { m_mainPageSuccess = b; }
	void setMainLoadingInProgress(const bool b) { m_mainLoadingInProgress = b; }
	void saveHiddenState(const bool b) const;
	void createCefBrowser(const int32_t uuid, std::shared_ptr<BrowserElements> browserElements, const std::string &url, const bool startHidden, const bool keepOnTop);

	using WindowTask = std::function<void(QWidget &)>;
	bool postWindowTask(WindowTask task);
	bool showWindowFromPlugin();
	static void activateWindow(QWidget &window);
	bool isBrowserReady() const { return m_browserReady; }

	bool getSavedHiddenState() const;
	bool getMainPageSuccess() const { return m_mainPageSuccess; }
	bool getMainLoadingInProgress() const { return m_mainLoadingInProgress; }

	int32_t getBrowserCefId(const int32_t uid);
	int32_t getUuidFromCefId(const int32_t cefId);

	std::shared_ptr<BrowserElements> getBrowserElements(const int32_t uid);
	std::map<int32_t, std::shared_ptr<BrowserElements>> getExtraBrowsers();

	std::string popLastError();

public:
	std::atomic<bool> m_allowHideBrowser = true;
	int32_t m_obs64_PIDt = 0;
	std::atomic<bool> m_cefInit = false;
	CefRefPtr<BrowserApp> m_app = nullptr;
	std::shared_ptr<BrowserElements> m_mainBrowser = nullptr;
	std::map<int32_t, std::shared_ptr<BrowserElements>> m_browsers;

public:
	static SlBrowser &instance()
	{
		static SlBrowser instance;
		return instance;
	}

private:
	SlBrowser();
	~SlBrowser();

	bool browserInit();
	void browserShutdown();
	void browserManagerThread();
	void finishWindowStartup(SlBrowserWidget &widget);
	void stopWindowTasks();

	std::string registerBrowser(const int32_t uuid, std::shared_ptr<BrowserElements> browserElements);

	static void createCefBrowser_internal(std::shared_ptr<BrowserElements> browserElements, const std::string &url, const bool startHidden, const bool keepOnTop);
	static void attachCefBrowser(std::shared_ptr<BrowserElements> browserElements, const std::string &url, const bool startHidden, const bool keepOnTop, CefRefPtr<CefRequestContext> request_context);
	static void attachCefBrowserWithWindow(std::shared_ptr<BrowserElements> browserElements, const std::string &url, const bool startHidden, const bool keepOnTop, CefRefPtr<CefRequestContext> request_context, CefWindowHandle parentWindow, int width, int height);
	static void cleanupCefBrowser_Internal(std::shared_ptr<BrowserElements> browserElements);

	std::wstring getCacheDir() const;
	void withTabRequestContext(const std::string &contextDir, std::function<void(CefRefPtr<CefRequestContext>)> onReady) const;

	static void DebugInputThread();
	static void CheckForObsThread();

	bool m_mainPageSuccess = false;
	bool m_mainLoadingInProgress = false;
	std::filesystem::path m_cefCachePath;
	std::atomic<bool> m_browserReady = false;

	// Serialize posting with startup and shutdown of the Qt receiver.
	std::mutex m_windowMutex;
	std::vector<WindowTask> m_pendingWindowTasks;
	bool m_windowReady = false;
	std::atomic<bool> m_windowClosing = false;

	std::mutex m_mutex;
	std::string m_lastError;
};
