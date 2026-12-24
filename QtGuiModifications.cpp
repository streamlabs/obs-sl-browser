#include "QtGuiModifications.h"
#include "GrpcPlugin.h"

// Stl
#include <string>
#include <utility>

// Obs
#include <obs.hpp>
#include <obs-frontend-api.h>
#include <obs-module.h>

// Qt
#include <QMainWindow>
#include <QDockWidget>
#include <QCheckBox>
#include <QMessageBox>
#include <QComboBox>
#include <QFontDatabase>
#include <QApplication>
#include <QProcess>
#include <QPushButton>
#include <QVBoxLayout>
#include <QObject>
#include <QTimer>

#include "QtPostTask.h"

// Windows
#include <Windows.h>

using namespace json11;

QtGuiModifications::QtGuiModifications()
{
	init();
}

QtGuiModifications::~QtGuiModifications()
{

}

void QtGuiModifications::init()
{
	/**
	* GUI Button
	*/

	QMainWindow *mainWindow = (QMainWindow *)obs_frontend_get_main_window();
	QDockWidget *controlsDock = (QDockWidget *)mainWindow->findChild<QDockWidget *>("controlsDock");

	m_obs_streamButton = (QPushButton *)controlsDock->findChild<QPushButton *>("streamButton");

	if (m_obs_streamButton)
		m_obs_streamButton->setVisible(false);

	QVBoxLayout *buttonsVLayout = (QVBoxLayout *)controlsDock->findChild<QVBoxLayout *>("buttonsVLayout");

	if (buttonsVLayout)
	{
		m_sl_streamButton = new QPushButton();
		m_sl_streamButton->setFixedHeight(28);
		buttonsVLayout->insertWidget(0, m_sl_streamButton);

		QObject::connect(m_sl_streamButton, &QPushButton::clicked, []() {
			QtGuiModifications::instance().onStartStreamingRequest();
		});

		copyStylesOfObsButton();
	}

	/**
	* Hotkey redirection
	*/

	constexpr const char *STR_HOTKEY_NAME_START_STREAMING = "OBSBasic.StartStreaming";

	obs_enum_hotkeys(
		[](void *data, obs_hotkey_id id, obs_hotkey_t *key) -> bool {
			if (obs_hotkey_get_registerer_type(key) == OBS_HOTKEY_REGISTERER_FRONTEND)
			{
				if (strcmp(obs_hotkey_get_name(key), STR_HOTKEY_NAME_START_STREAMING) == 0)
				{
					QtGuiModifications::instance().m_streamingHotkeyId = id;
					return false;
				}
			}

			return true;
		},
		nullptr);

	signal_handler_connect(
		obs_get_signal_handler(), "hotkey_register",
		[](void *data, calldata_t *param) {
			auto key = static_cast<obs_hotkey_t *>(calldata_ptr(param, "key"));

			if (obs_hotkey_get_registerer_type(key) == OBS_HOTKEY_REGISTERER_FRONTEND)
			{
				if (strcmp(obs_hotkey_get_name(key), STR_HOTKEY_NAME_START_STREAMING) == 0)
					QtGuiModifications::instance().m_streamingHotkeyId = obs_hotkey_get_id(key);
			}
		},
		nullptr);

	obs_hotkey_set_callback_routing_func(
		[](void *data, obs_hotkey_id id, bool pressed) {
			if (id == QtGuiModifications::instance().m_streamingHotkeyId)
			{
				if (pressed)
					QtPostTask([]() { QtGuiModifications::instance().onStartStreamingRequest(); });
			}
			else
			{
				QtPostTask(
					[id, pressed]() {
						obs_hotkey_trigger_routed_callback(id, pressed);
				});
			}
		},
		nullptr);

	obs_hotkey_enable_callback_rerouting(true);

	/**
	* Mirror the OBS stream button
	*/

	if (m_sl_streamButton && m_obs_streamButton)
	{
		auto *styleTimer = new QTimer(m_sl_streamButton);
		QObject::connect(styleTimer, &QTimer::timeout, m_obs_streamButton, []() {
			if (!QtGuiModifications::instance().m_closing)
				QtGuiModifications::instance().copyStylesOfObsButton();
		});
		styleTimer->start(100);
	}
}

void QtGuiModifications::outsideInvokeClickStreamButton()
{
	m_streamKeyCache.clear();

	obs_service_t *service = obs_frontend_get_streaming_service();
	OBSDataAutoRelease settings = obs_service_get_settings(service);

	if (const char *key = obs_data_get_string(settings, "key"))
		m_streamKeyCache = key;

	QtGuiModifications::instance().m_obs_streamButton->click();
}

void QtGuiModifications::setJavascriptToCallOnStreamClick(const std::string &str)
{
	std::lock_guard<std::recursive_mutex> grd(m_mutex);
	m_jsToCallOnStreamClick = str;
}

/*static*/
void QtGuiModifications::handle_obs_frontend_event(obs_frontend_event event, void *data)
{
	switch (event)
	{
	case OBS_FRONTEND_EVENT_EXIT:
		QtGuiModifications::instance().stop();
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTING:
	{
		if (!QtGuiModifications::instance().m_streamKeyCache.empty())
		{
			obs_service_t *service = obs_frontend_get_streaming_service();
			OBSDataAutoRelease settings = obs_service_get_settings(service);
			obs_data_set_string(settings, "key", QtGuiModifications::instance().m_streamKeyCache.c_str());
			obs_service_update(service, settings);

			QtGuiModifications::instance().m_streamKeyCache.clear();
		}

		break;
	}
	}
}

void QtGuiModifications::onStartStreamingRequest()
{
	if (m_closing)
		return;

	std::string javascript;
	{
		std::lock_guard<std::recursive_mutex> grd(m_mutex);
		javascript = m_jsToCallOnStreamClick;
	}
	if (!javascript.empty())
	{
		GrpcPlugin::instance().sendJavascriptAsync(std::move(javascript));
		return;
	}

	QtGuiModifications::instance().m_obs_streamButton->click();
	copyStylesOfObsButton();
}

void QtGuiModifications::copyStylesOfObsButton()
{
	const auto text = m_obs_streamButton->text();
	if (m_sl_streamButton->text() != text)
		m_sl_streamButton->setText(text);

	m_sl_streamButton->setEnabled(true);

	const auto styleSheet = m_obs_streamButton->styleSheet();
	if (m_sl_streamButton->styleSheet() != styleSheet)
		m_sl_streamButton->setStyleSheet(styleSheet);

	auto *menu = m_obs_streamButton->menu();
	if (m_sl_streamButton->menu() != menu)
		m_sl_streamButton->setMenu(menu);
}

void QtGuiModifications::stop()
{
	m_closing = true;
}
