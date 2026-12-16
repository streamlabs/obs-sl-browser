#pragma once

#include "cef-headers.hpp"

#include <atomic>
#include <functional>
#include <deque>
#include <map>
#include <memory>
#include <mutex>

struct BrowserSource;
struct BrowserElements;

class BrowserClient : public CefClient, public CefDisplayHandler, public CefLifeSpanHandler, public CefRequestHandler, public CefResourceRequestHandler, public CefContextMenuHandler, public CefRenderHandler, public CefAudioHandler, public CefLoadHandler
#if SL_HAS_LOOPBACK_PERMISSION
	, public CefPermissionHandler
#endif
{

public:
	inline BrowserClient(bool reroute_audio_) : m_reroute_audio(reroute_audio_) {}

	// Must be set before the browser is created
	void SetIsMain(const bool b) { m_isMain = b; }
	void SetElements(std::weak_ptr<BrowserElements> elements) { m_elements = std::move(elements); }

	// Runs once on the CEF UI thread, when the browser is gone. Set on that thread too
	void SetOnBeforeClose(std::function<void()> fn) { m_onBeforeClose = std::move(fn); }

	/* CefClient */
	CefRefPtr<CefLoadHandler> GetLoadHandler() override;
	CefRefPtr<CefRenderHandler> GetRenderHandler() override;
	CefRefPtr<CefDisplayHandler> GetDisplayHandler() override;
	CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override;
	CefRefPtr<CefRequestHandler> GetRequestHandler() override;
#if SL_HAS_LOOPBACK_PERMISSION
	CefRefPtr<CefPermissionHandler> GetPermissionHandler() override;
#endif

	CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override;
	CefRefPtr<CefAudioHandler> GetAudioHandler() override;

	/* CefDisplayHandler */
	bool OnConsoleMessage(CefRefPtr<CefBrowser> browser, cef_log_severity_t level, const CefString &message, const CefString &source, int line) override;

	/* CefLifeSpanHandler */
	bool DoClose(CefRefPtr<CefBrowser> browser) override;
	bool OnBeforePopup(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
#if CHROME_VERSION_BUILD >= 6834
			   int popup_id,
#endif
			   const CefString &target_url, const CefString &target_frame_name, cef_window_open_disposition_t target_disposition, bool user_gesture, const CefPopupFeatures &popupFeatures, CefWindowInfo &windowInfo,
			   CefRefPtr<CefClient> &client, CefBrowserSettings &settings, CefRefPtr<CefDictionaryValue> &extra_info, bool *no_javascript_access) override;

	void OnBeforeClose(CefRefPtr<CefBrowser> browser) override;
	bool OnTooltip(CefRefPtr<CefBrowser> browser, CefString &text) override;
	bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefProcessId source_process, CefRefPtr<CefProcessMessage> message) override;

#if SL_HAS_LOOPBACK_PERMISSION
	/* CefPermissionHandler */
	bool OnShowPermissionPrompt(CefRefPtr<CefBrowser> browser, uint64_t prompt_id, const CefString &requesting_origin, uint32_t requested_permissions, CefRefPtr<CefPermissionPromptCallback> callback) override;
#endif

	/* CefRequestHandler */
	void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus status, int error_code, const CefString &error_string) override;
	CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, bool is_navigation, bool is_download, const CefString &request_initiator, bool &disable_default_handling) override;

	bool OnBeforeBrowse(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, bool user_gesture, bool is_redirect) override;

	/* CefResourceRequestHandler */
	CefResourceRequestHandler::ReturnValue OnBeforeResourceLoad(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, CefRefPtr<CefCallback> callback) override;

	/* CefContextMenuHandler */
	void OnBeforeContextMenu(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefContextMenuParams> params, CefRefPtr<CefMenuModel> model) override;

	/* CefRenderHandler */
	void GetViewRect(CefRefPtr<CefBrowser> browser, CefRect &rect) override;

	void OnPaint(CefRefPtr<CefBrowser> browser, PaintElementType type, const RectList &dirtyRects, const void *buffer, int width, int height) override;
	void OnAudioStreamPacket(CefRefPtr<CefBrowser> browser, const float **data, int frames, int64_t pts) override;
	void OnAudioStreamStopped(CefRefPtr<CefBrowser> browser) override;
	void OnAudioStreamStarted(CefRefPtr<CefBrowser> browser, const CefAudioParameters &params, int channels) override;
	void OnAudioStreamError(CefRefPtr<CefBrowser> browser, const CefString &message) override;

	const int kFramesPerBuffer = 1024;
	virtual bool GetAudioParameters(CefRefPtr<CefBrowser> browser, CefAudioParameters &params) override;

	/* CefLoadHandler */
	void OnLoadStart(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, TransitionType transition_type) override; 
	void OnLoadEnd(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int httpStatusCode) override;
	void OnLoadError(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, ErrorCode errorCode, const CefString &errorText, const CefString &failedUrl) override;

	int m_channels = 0;
	int m_sample_rate = 0;
	int m_frames_per_buffer = 0;

	ChannelLayout m_channel_layout;

	IMPLEMENT_REFCOUNTING(BrowserClient);

public:
	CefRefPtr<CefBrowser> GetMostRecentRenderKnown();
	CefRefPtr<CefBrowser> PopCallback(const int functionId);
	void RegisterCallback(const int functionId, CefRefPtr<CefBrowser> browser);
	void RemoveBrowserFromCallback(CefRefPtr<CefBrowser> browser);

public:
	static int32_t GetReceiverFuncIdForBrowser(const int32_t browserCefId);
	static void SendMsgToReceiver(CefRefPtr<CefBrowser> target, const std::string &msg, const int32_t senderUid);
	static void SendObsEventToReceiver(const std::string &json);

public:
	static std::string cefListValueToJSONString(CefRefPtr<CefListValue> listValue);

private:
	struct Receiver
	{
		int32_t funcId = 0;
		std::string token;
	};
	static Receiver GetMsgReceiver(const int32_t browserCefId);
	void UpdateExtraTexture();
	static void AssignMsgReceiverFunc(const int32_t browserCefId, const int32_t funcid, const std::string &token);
	static void AssignObsEventReceiverFunc(const int32_t browserCefId, const int32_t funcid, const std::string &token);
	static void DrainObsEvents();

	bool valid() const;

	bool m_reroute_audio = true;
	bool m_isMain = false;
	std::weak_ptr<BrowserElements> m_elements;
	std::atomic<int> m_rendererGeneration{0};
	std::function<void()> m_onBeforeClose;
	std::recursive_mutex m_recursiveMutex;
	std::map<int32_t, CefRefPtr<CefBrowser>> m_callbackDictionary;

	CefRefPtr<CefBrowser> m_MostRecentRenderKnowOf = nullptr;

	static std::mutex m_tabReceiverMutex;
	static std::map<int32_t, Receiver> m_tabReceiverDictionary;

	// Main's slot for events_registerReceiver, apart from its tabs_registerMsgReceiver one
	static std::mutex m_obsEventReceiverMutex;
	static int32_t m_obsEventReceiverBrowserId;
	static Receiver m_obsEventReceiver;
	static std::mutex m_obsEventPendingMutex;
	static std::deque<std::string> m_obsEventPending;
	static bool m_obsEventDrainScheduled;
	static bool m_obsEventOverflowed;

private:
	bool JS_BROWSER_RESIZE_BROWSER(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_BROWSER_BRING_FRONT(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_BROWSER_SET_WINDOW_POSITION(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_BROWSER_SET_ALLOW_HIDE_BROWSER(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_BROWSER_SET_HIDDEN_STATE(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_CREATE_WINDOW(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_DESTROY_WINDOW(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_RESIZE_WINDOW(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_LOAD_URL(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_HIDE_WINDOW(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_SHOW_WINDOW(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_IS_WINDOW_HIDDEN(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_REGISTER_MSG_RECEIVER(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TAB_SEND_STRING_TO_MAIN(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_MAIN_REGISTER_MSG_RECEIVER_FROM_TABS(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_GET_WINDOW_CEF_IDENTIFIER(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_MAIN_SEND_STRING_TO_TAB(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_EXECUTE_JS(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_QUERY_ALL(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_SET_ICON(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_TABS_SET_TITLE(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
	bool JS_EVENTS_REGISTER_RECEIVER(CefRefPtr<CefBrowser> &browser, int32_t &funcId, const std::vector<CefRefPtr<CefValue>> &argsWithoutFunc, std::string &jsonOutput, std::string &internalMsgType);
};
