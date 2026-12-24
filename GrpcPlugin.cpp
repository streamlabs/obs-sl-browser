#include "GrpcPlugin.h"
#include "JavascriptApi.h"
#include "PluginJsHandler.h"

#include <chrono>
#include <filesystem>
#include <system_error>
#include <utility>

/***
* Server
* Receiving messages from the browser
*/

class grpc_plugin_objImpl final : public grpc_plugin_obj::Service
{
	grpc::Status com_grpc_js_api(grpc::ServerContext *context, const grpc_js_api_Request *request, grpc_js_api_Reply *response) override
	{
		PluginJsHandler::instance().pushApiRequest(request->funcname(), request->params());
		return grpc::Status::OK;
	}
};

/***
* Client
* Sending messages to the browser
*/

grpc_plugin_objClient::grpc_plugin_objClient(std::shared_ptr<grpc::Channel> channel) : stub_(grpc_proxy_obj::NewStub(channel))
{
	m_connected = channel->WaitForConnected(std::chrono::system_clock::now() + std::chrono::seconds(3));
}

bool grpc_plugin_objClient::send_executeCallback(const int functionId, const std::string &jsonStr)
{
	grpc_js_api_ExecuteCallback request;
	request.set_funcid(functionId);
	request.set_jsonstr(jsonStr);

	grpc_js_api_Reply reply;
	grpc::ClientContext context;
	grpc::Status status = stub_->com_grpc_js_executeCallback(&context, request, &reply);

	if (!status.ok())
	{
		blog(LOG_ERROR, "send_executeCallback %d failed: %d %s", functionId, (int)status.error_code(), status.error_message().c_str());
		return m_connected = false;
	}

	return true;
}

bool grpc_plugin_objClient::send_executeJavascript(const std::string &codeStr, std::chrono::system_clock::time_point deadline)
{
	grpc_run_javascriptOnBrowser request;
	request.set_str(codeStr);

	grpc_empty_Reply reply;
	grpc::ClientContext context;
	context.set_deadline(deadline);
	grpc::Status status = stub_->com_grpc_run_javascriptOnBrowser(&context, request, &reply);

	if (!status.ok())
		return m_connected = false;

	return true;
}

bool grpc_plugin_objClient::send_windowToggleVisibility(std::chrono::system_clock::time_point deadline)
{
	grpc_window_toggleVisibility request;

	grpc_empty_Reply reply;
	grpc::ClientContext context;
	context.set_deadline(deadline);
	grpc::Status status = stub_->com_grpc_window_toggleVisibility(&context, request, &reply);

	if (!status.ok())
		return m_connected = false;

	return true;
}

bool grpc_plugin_objClient::send_obsEvent(const std::string &json)
{
	grpc_obs_event request;
	request.set_jsonstr(json);

	grpc_empty_Reply reply;
	grpc::ClientContext context;
	// A browser that stays connected but stops answering must not wedge ObsEvents::stop()
	context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
	grpc::Status status = stub_->com_grpc_obs_event(&context, request, &reply);

	if (!status.ok())
		return m_connected = false;

	return true;
}

// Grpc
//

GrpcPlugin::GrpcPlugin() {}

bool GrpcPlugin::startServer(int32_t listenPort)
{
	// Don't repeat
	if (m_listenPort != 0)
		return false;

	m_listenPort = listenPort;

	grpc::EnableDefaultHealthCheckService(true);
	grpc::reflection::InitProtoReflectionServerBuilderPlugin();

	m_builder = std::make_unique<grpc::ServerBuilder>();
	m_builder->AddListeningPort(std::string("localhost:") + std::to_string(m_listenPort), grpc::InsecureServerCredentials());

	m_serverObj = std::make_unique<grpc_plugin_objImpl>();
	m_builder->RegisterService(m_serverObj.get());

	m_server = m_builder->BuildAndStart();

	return m_server != nullptr;
}

bool GrpcPlugin::connectToClient(int32_t portNumber)
{
	std::lock_guard lock(m_sendMutex);
	if (m_sender.joinable())
		return false;

	m_clientObj = std::make_unique<grpc_plugin_objClient>(grpc::CreateChannel("localhost:" + std::to_string(portNumber), grpc::InsecureChannelCredentials()));
	m_senderRunning = true;
	try
	{
		m_sender = std::thread(&GrpcPlugin::senderThread, this);
	}
	catch (const std::system_error &)
	{
		m_senderRunning = false;
		m_clientObj.reset();
		return false;
	}

	// Release, paired with the acquire in getClient(): the worker thread reads m_clientObj
	// without the main thread's lock, so the pointer has to be visible before the flag is.
	m_clientReady.store(true, std::memory_order_release);
	return true;
}

void GrpcPlugin::sendJavascriptAsync(std::string javascript)
{
	enqueueSend(BrowserAction::Kind::ExecuteJavascript, std::move(javascript));
}

void GrpcPlugin::toggleWindowVisibilityAsync()
{
	enqueueSend(BrowserAction::Kind::ToggleVisibility);
}

void GrpcPlugin::enqueueSend(BrowserAction::Kind kind, std::string javascript)
{
	{
		std::lock_guard lock(m_sendMutex);
		if (!m_senderRunning)
			return;
		m_pendingSends.push_back({kind, std::move(javascript), std::chrono::system_clock::now() + std::chrono::seconds(3)});
	}
	m_sendReady.notify_one();
}

void GrpcPlugin::senderThread()
{
	std::unique_lock lock(m_sendMutex);
	while (m_senderRunning)
	{
		m_sendReady.wait(lock, [this]() { return !m_senderRunning || !m_pendingSends.empty(); });
		if (!m_senderRunning)
			break;

		auto action = std::move(m_pendingSends.front());
		m_pendingSends.pop_front();
		lock.unlock();
		if (action.deadline > std::chrono::system_clock::now())
		{
			if (action.kind == BrowserAction::Kind::ExecuteJavascript)
				m_clientObj->send_executeJavascript(action.javascript, action.deadline);
			else
				m_clientObj->send_windowToggleVisibility(action.deadline);
		}
		lock.lock();
	}
}

void GrpcPlugin::stop()
{
	{
		std::lock_guard lock(m_sendMutex);
		m_senderRunning = false;
		m_pendingSends.clear();
	}
	m_sendReady.notify_one();
	if (m_sender.joinable())
		m_sender.join();

	if (m_server != nullptr)
	{
		m_server->Shutdown();
		m_server->Wait();
		m_server.reset();
	}

	m_clientReady.store(false, std::memory_order_release);
	m_clientObj = nullptr;
	m_serverObj = nullptr;
	m_builder = nullptr;
}
