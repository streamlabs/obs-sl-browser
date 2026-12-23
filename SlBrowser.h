#pragma once

#include "browser-client.hpp"
#include "browser-app.hpp"

#include <QWidget>

#include <atomic>
#include <functional>
#include <mutex>
#include <vector>

class SlBrowser
{
public:
	void run(int argc, char *argv[]);

	static std::string getDefaultUrl();
	using WindowTask = std::function<void(QWidget &)>;
	bool postWindowTask(WindowTask task);
	bool showWindowFromPlugin();
	static void activateWindow(QWidget &window);
	bool isBrowserReady() const { return m_browserReady; }

	bool getSavedHiddenState() const;
	void saveHiddenState(const bool b) const;

	bool getMainPageSuccess() const { return m_mainPageSuccess; }
	bool getMainLoadingInProgress() const { return m_mainLoadingInProgress; }

	void setMainPageSuccess(const bool b) { m_mainPageSuccess = b; }
	void setMainLoadingInProgress(const bool b) { m_mainLoadingInProgress = b; }

public:
	CefRefPtr<BrowserApp> m_app = nullptr;
	CefRefPtr<CefBrowser> m_browser = nullptr;
	CefRefPtr<BrowserClient> browserClient = nullptr;
	int32_t m_obs64_PIDt = 0;
	bool m_allowHideBrowser = true;
	std::atomic<bool> m_cefInit = false;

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
	static void CreateCefBrowser(CefWindowHandle parentWindow, int width, int height);
	void finishWindowStartup();
	void stopWindowTasks();

	std::wstring getCacheDir() const;

	static void DebugInputThread();
	static void CheckForObsThread();

	bool m_mainPageSuccess = false;
	bool m_mainLoadingInProgress = false;
	std::atomic<bool> m_browserReady = false;

	QWidget *m_widget = nullptr;
	// Serialize posting with startup and shutdown of the Qt receiver.
	std::mutex m_windowMutex;
	std::vector<WindowTask> m_pendingWindowTasks;
	bool m_windowReady = false;
	bool m_windowClosing = false;

public:
	// Disallow copying
	SlBrowser(const SlBrowser &) = delete;
	SlBrowser &operator=(const SlBrowser &) = delete;
};
