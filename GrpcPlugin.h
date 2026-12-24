#pragma once

#include "sl_browser_api.grpc.pb.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>

#include <grpcpp/ext/proto_server_reflection_plugin.h>
#include <grpcpp/grpcpp.h>
#include <grpcpp/health_check_service_interface.h>

class grpc_plugin_objClient
{
public:
	grpc_plugin_objClient(std::shared_ptr<grpc::Channel> channel);

	bool send_executeCallback(const int functionId, const std::string &jsonStr);
	bool send_executeJavascript(const std::string &codeStr, std::chrono::system_clock::time_point deadline);
	bool send_windowToggleVisibility(std::chrono::system_clock::time_point deadline);
	bool send_obsEvent(const std::string &json);

private:
	std::atomic<bool> m_connected{false};
	std::unique_ptr<grpc_proxy_obj::Stub> stub_;
};

class GrpcPlugin
{
public:
	static GrpcPlugin &instance()
	{
		// obs_module_unload joins the sender outside the DLL loader lock.
		static GrpcPlugin *const plugin = new GrpcPlugin;
		return *plugin;
	}

	bool connectToClient(int32_t port);
	bool startServer(int32_t port);

	void sendJavascriptAsync(std::string javascript);
	void toggleWindowVisibilityAsync();
	void stop();

	// Null until connectToClient() has published the channel. The grpc server starts accepting
	// requests in startServer(), which is a browser launch and a connect handshake earlier, so
	// every caller has to expect null rather than assume startup finished in order.
	grpc_plugin_objClient *getClient() const
	{
		return m_clientReady.load(std::memory_order_acquire) ? m_clientObj.get() : nullptr;
	}

	bool clientReady() const { return m_clientReady.load(std::memory_order_acquire); }

private:
	GrpcPlugin();

	struct BrowserAction
	{
		enum class Kind { ExecuteJavascript, ToggleVisibility };
		Kind kind;
		std::string javascript;
		std::chrono::system_clock::time_point deadline;
	};

	void enqueueSend(BrowserAction::Kind kind, std::string javascript = {});
	void senderThread();

	int32_t m_listenPort{0};
	std::atomic<bool> m_clientReady{false};

	std::wstring m_modulePath;
	std::unique_ptr<grpc::Server> m_server;
	std::unique_ptr<grpc::ServerBuilder> m_builder;
	std::unique_ptr<grpc_plugin_obj::Service> m_serverObj;
	std::unique_ptr<grpc_plugin_objClient> m_clientObj;
	std::mutex m_sendMutex;
	std::condition_variable m_sendReady;
	std::deque<BrowserAction> m_pendingSends;
	bool m_senderRunning = false;
	std::thread m_sender;
};
