#include "GrpcBrowser.h"
#include "JavascriptApi.h"
#include "SlBrowser.h"

#include <include/base/cef_callback.h>
#include <include/wrapper/cef_closure_task.h>
#include <filesystem>
#include <utility>

/***
* Server
* Receiving messages from the plugin
*/

static grpc::Status postBrowserTask(base::OnceClosure task)
{
	if (!SlBrowser::instance().isBrowserReady() || !CefPostTask(TID_UI, std::move(task)))
		return grpc::Status(grpc::StatusCode::UNAVAILABLE, "CEF browser is unavailable");
	return grpc::Status::OK;
}

class grpc_proxy_objImpl final : public grpc_proxy_obj::Service
{
	grpc::Status com_grpc_js_executeCallback(grpc::ServerContext *context, const grpc_js_api_ExecuteCallback *request, grpc_js_api_Reply *response) override
	{
		return postBrowserTask(base::BindOnce([](int functionId, const std::string &json) {
			const auto &main = SlBrowser::instance().m_mainBrowser;
			if (!main || !main->client)
				return;
			if (auto browser = main->client->PopCallback(functionId))
			{
				CefRefPtr<CefProcessMessage> msg = CefProcessMessage::Create("executeCallback");
				auto args = msg->GetArgumentList();
				args->SetInt(0, functionId);
				args->SetString(1, json);
				SendBrowserProcessMessage(browser, PID_RENDERER, msg);
			}
			else
			{
				printf("com_grpc_js_executeCallback failed to find browser for function\n");
			}
		}, request->funcid(), request->jsonstr()));
	}

	grpc::Status com_grpc_run_javascriptOnBrowser(grpc::ServerContext *context, const grpc_run_javascriptOnBrowser *request, grpc_empty_Reply *response) override
	{
		return postBrowserTask(base::BindOnce([](const std::string &script) {
			const auto &main = SlBrowser::instance().m_mainBrowser;
			if (!main || !main->client)
				return;
			if (auto browser = main->client->GetMostRecentRenderKnown())
			{
				CefRefPtr<CefProcessMessage> msg = CefProcessMessage::Create("executeJavascript");
				msg->GetArgumentList()->SetString(0, script);
				SendBrowserProcessMessage(browser, PID_RENDERER, msg);
			}
			else
			{
				printf("com_grpc_run_javascriptOnBrowser failed to find a suitable browser\n");
			}
		}, request->str()));
	}

	grpc::Status com_grpc_obs_event(grpc::ServerContext *context, const grpc_obs_event *request, grpc_empty_Reply *response) override
	{
		BrowserClient::SendObsEventToReceiver(request->jsonstr());
		return grpc::Status::OK;
	}

	grpc::Status com_grpc_window_toggleVisibility(grpc::ServerContext *context, const grpc_window_toggleVisibility *request, grpc_empty_Reply *response) override
	{
		if (!SlBrowser::instance().showWindowFromPlugin())
			return grpc::Status(grpc::StatusCode::UNAVAILABLE, "Browser window is shutting down");
		return grpc::Status::OK;
	}
};

/***
* Client
* Sending messages to the plugin
*/

grpc_proxy_objClient::grpc_proxy_objClient(std::shared_ptr<grpc::Channel> channel) : stub_(grpc_plugin_obj::NewStub(channel))
{
	m_connected = channel->WaitForConnected(std::chrono::system_clock::now() + std::chrono::seconds(3));
}

bool grpc_proxy_objClient::send_js_api(const std::string &funcName, const std::string &params)
{
	grpc_js_api_Request request;
	request.set_funcname(funcName);
	request.set_params(params);

	grpc_js_api_Reply reply;
	grpc::ClientContext context;
	grpc::Status status = stub_->com_grpc_js_api(&context, request, &reply);

	if (!status.ok())
		return m_connected = false;

	return true;
}

// Grpc
//

GrpcBrowser::GrpcBrowser() {}

GrpcBrowser::~GrpcBrowser() {}

bool GrpcBrowser::startServer(int32_t listenPort)
{
	// Don't repeat
	if (m_listenPort != 0)
		return false;

	m_listenPort = listenPort;

	grpc::EnableDefaultHealthCheckService(true);
	grpc::reflection::InitProtoReflectionServerBuilderPlugin();

	m_builder = std::make_unique<grpc::ServerBuilder>();
	m_builder->AddListeningPort(std::string("localhost:") + std::to_string(m_listenPort), grpc::InsecureServerCredentials());
	m_builder->SetMaxReceiveMessageSize((int)JavascriptApi::kMaxReplyBytes + 64 * 1024);

	m_serverObj = std::make_unique<grpc_proxy_objImpl>();
	m_builder->RegisterService(m_serverObj.get());

	m_server = m_builder->BuildAndStart();

	return m_server != nullptr;
}

bool GrpcBrowser::connectToClient(int32_t portNumber)
{
	m_clientObj = std::make_unique<grpc_proxy_objClient>(grpc::CreateChannel("localhost:" + std::to_string(portNumber), grpc::InsecureChannelCredentials()));
	return m_clientObj != nullptr;
}

void GrpcBrowser::stop() {}
