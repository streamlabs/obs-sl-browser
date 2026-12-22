#include "SlDualOutput.hpp"

#ifndef SL_DUAL_ENABLED
#define SL_DUAL_ENABLED 1
#endif

#include <obs.hpp>
#include <obs-frontend-api.h>
#include <util/config-file.h>

#include <cstring>

SlDualEbDecision slDualEbDecision()
{
	SlDualEbDecision decision;
	config_t *profile = obs_frontend_get_profile_config();
	obs_service_t *service = obs_frontend_get_streaming_service(); // borrowed

	if (!profile)
		return decision;

	const bool flagSet = config_has_user_value(profile, "Stream1", "EnableMultitrackVideo");
	decision.profileEnabled = config_get_bool(profile, "Stream1", "EnableMultitrackVideo");

	if (!service)
		return decision;

	// OBS stores the override as a {"text": ...} wrapper
	const char *overrideJson = config_get_string(profile, "Stream1", "MultitrackVideoConfigOverride");
	OBSDataAutoRelease overrideData = obs_data_create_from_json(overrideJson ? overrideJson : "");
	const char *overrideText = overrideData ? obs_data_get_string(overrideData, "text") : "";
	const bool configOverride = config_get_bool(profile, "Stream1", "MultitrackVideoConfigOverrideEnabled") && overrideText && *overrideText;

	const char *serviceId = obs_service_get_id(service);
	const bool isCustom = serviceId && strcmp(serviceId, "rtmp_custom") == 0;

	OBSDataAutoRelease settings = obs_service_get_settings(service);
	const bool hasUrl = obs_data_has_user_value(settings, "multitrack_video_configuration_url");
	const char *url = obs_data_get_string(settings, "multitrack_video_configuration_url");

	const uint32_t obsVersion = obs_get_version();

	if (obsVersion < MAKE_SEMANTIC_VERSION(32, 0, 0))
		decision.willBuild = flagSet ? decision.profileEnabled : hasUrl;
	else if (obsVersion < MAKE_SEMANTIC_VERSION(32, 0, 1))
		decision.willBuild = decision.profileEnabled && hasUrl;
	else
		decision.willBuild = decision.profileEnabled && (hasUrl || isCustom);

	// Before 32.0.1 an rtmp_custom override also needs OBS's multitrack developer mode, which a plugin can't see.
	const bool customServed = configOverride && obsVersion >= MAKE_SEMANTIC_VERSION(32, 0, 1);
	decision.served = isCustom ? customServed : (url && *url);
	return decision;
}

#if !SL_DUAL_ENABLED
// Stub build (obs.ver below the canvas API floor): the public surface exists and does nothing, so the plugin's callers stay put.

// never instantiated
class SlDualController
{};

// The stub has no controller, so the output handler mirror lives here: a service swap after the handler was built leaves it stale.
static obs_weak_output_t *s_ebHandler = nullptr;
static bool s_ebWillAttempt = false;
// OBS's recording-output getter dereferences the output handler unchecked, and that doesn't exist until loading finishes.
static bool s_frontendLoaded = false;

static void stubRefreshEbMirror()
{
	if (!s_frontendLoaded)
		return;

	obs_output_t *handlerOutput = obs_frontend_get_recording_output();

	if (!handlerOutput)
		return;

	if (!s_ebHandler || !obs_weak_output_references_output(s_ebHandler, handlerOutput))
	{
		if (s_ebHandler)
			obs_weak_output_release(s_ebHandler);

		s_ebHandler = obs_output_get_weak_output(handlerOutput);
		s_ebWillAttempt = slDualEbDecision().willBuild;
	}

	obs_output_release(handlerOutput);
}

static void stubFrontendEvent(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING)
		s_frontendLoaded = true;

	if (event == OBS_FRONTEND_EVENT_PROFILE_CHANGED || event == OBS_FRONTEND_EVENT_FINISHED_LOADING)
		stubRefreshEbMirror();
}

SlDualOutput::SlDualOutput() = default;
SlDualOutput::~SlDualOutput() = default;

SlDualOutput &SlDualOutput::instance()
{
	static SlDualOutput s_instance;
	return s_instance;
}

void SlDualOutput::initialize()
{
	blog(LOG_INFO, SL_DUAL_LOG_PREFIX "built against OBS %s, below the canvas API floor; dual output is disabled", SL_DUAL_OBS_VERSION_RAW);
	obs_frontend_add_event_callback(stubFrontendEvent, nullptr);
}

void SlDualOutput::shutdown()
{
	obs_frontend_remove_event_callback(stubFrontendEvent, nullptr);

	if (s_ebHandler)
		obs_weak_output_release(s_ebHandler);

	s_ebHandler = nullptr;
	s_frontendLoaded = false;
}

void SlDualOutput::setAvailabilityCallback(std::function<void(bool, const std::string &)>) {}

bool SlDualOutput::available() const
{
	return false;
}
bool SlDualOutput::collectionClearFailed() const
{
	return false;
}
struct obs_canvas *SlDualOutput::canvas() const
{
	return nullptr;
}
bool SlDualOutput::sceneCreate(const std::string &)
{
	return false;
}
bool SlDualOutput::sceneRemove(const std::string &)
{
	return false;
}
bool SlDualOutput::sceneSetActive(const std::string &)
{
	return false;
}
std::string SlDualOutput::activeSceneName() const
{
	return std::string();
}
std::vector<std::string> SlDualOutput::sceneNames() const
{
	return std::vector<std::string>();
}
SlDualSceneLinkResult SlDualOutput::setSceneLink(const std::string &, const std::string &)
{
	return SlDualSceneLinkResult::Unavailable;
}
std::vector<SlDualResolvedSceneLink> SlDualOutput::sceneLinks() const
{
	return std::vector<SlDualResolvedSceneLink>();
}
SlDualConfig SlDualOutput::config() const
{
	return SlDualConfig();
}
bool SlDualOutput::applyConfig(const SlDualConfig &)
{
	return false;
}
bool SlDualOutput::setEnabled(bool)
{
	return false;
}
bool SlDualOutput::setOutputMode(SlDualOutputMode)
{
	return false;
}
bool SlDualOutput::canvasSizeLocked() const
{
	return false;
}
bool SlDualOutput::mainStreamBusy() const
{
	return obs_frontend_streaming_active();
}
SlDualEbState SlDualOutput::ebState()
{
	stubRefreshEbMirror();

	SlDualEbState state;
	state.willAttempt = s_ebWillAttempt;
	state.needsRebuild = slDualEbDecision().willBuild != s_ebWillAttempt;
	state.mainStream = "unknown";
	return state;
}
void SlDualOutput::refreshEbMirror()
{
	stubRefreshEbMirror();
}
bool SlDualOutput::startStream()
{
	return false;
}
bool SlDualOutput::stopStream()
{
	return false;
}
std::string SlDualOutput::streamState() const
{
	return "idle";
}

#else // SL_DUAL_ENABLED

#include "SlDualController.hpp"
#include "SlDualCanvas.hpp"
#include "SlDualStreamOutput.hpp"

#include <QApplication>
#include <QMetaObject>
#include <QThread>

SlDualOutput::SlDualOutput() = default;
SlDualOutput::~SlDualOutput() = default;

SlDualOutput &SlDualOutput::instance()
{
	static SlDualOutput s_instance;
	return s_instance;
}

void SlDualOutput::initialize()
{
	if (!qApp)
		return;

	if (QThread::currentThread() != qApp->thread())
	{
		QMetaObject::invokeMethod(qApp, []() { SlDualOutput::instance().initialize(); }, Qt::QueuedConnection);
		return;
	}

	if (m_controller)
		return;

	auto controller = std::make_unique<SlDualController>();

	if (!controller->init())
	{
		blog(LOG_ERROR, SL_DUAL_LOG_PREFIX "initialize failed");

		// the controller cleans itself up; initialize() may be retried
		return;
	}

	m_controller = std::move(controller);
}

void SlDualOutput::shutdown()
{
	if (!m_controller)
		return;

	m_controller->shutdown();
	m_controller.reset();
}

void SlDualOutput::setAvailabilityCallback(std::function<void(bool, const std::string &)> callback)
{
	m_availabilityCallback = std::move(callback);
}

void SlDualOutput::notifyAvailability(bool available, const std::string &error)
{
	if (m_availabilityCallback)
		m_availabilityCallback(available, error);
}

/**
* Control surface
*
* Guarded on the canvas rather than just the controller: between SCENE_COLLECTION_CHANGING and the next
*	attach the controller is alive but its canvas is detached, and callers must see that as unavailable.
*/

bool SlDualOutput::available() const
{
	return m_controller && m_controller->canvas && m_controller->canvas->valid();
}

bool SlDualOutput::collectionClearFailed() const
{
	return m_controller && m_controller->collectionClearFailed;
}

struct obs_canvas *SlDualOutput::canvas() const
{
	return available() ? m_controller->canvas->canvasHandle() : nullptr;
}

bool SlDualOutput::sceneCreate(const std::string &name)
{
	return available() && m_controller->sceneCreate(name);
}

bool SlDualOutput::sceneRemove(const std::string &name)
{
	return available() && m_controller->sceneRemove(name);
}

bool SlDualOutput::sceneSetActive(const std::string &name)
{
	if (!available())
		return false;

	m_controller->sceneSetActive(name);
	return m_controller->canvas->activeSceneName() == name;
}

std::string SlDualOutput::activeSceneName() const
{
	return available() ? m_controller->canvas->activeSceneName() : std::string();
}

std::vector<std::string> SlDualOutput::sceneNames() const
{
	return available() ? m_controller->canvas->sceneNames() : std::vector<std::string>();
}

SlDualSceneLinkResult SlDualOutput::setSceneLink(const std::string &mainName, const std::string &verticalName)
{
	if (!available())
		return SlDualSceneLinkResult::Unavailable;

	return m_controller->setSceneLink(mainName, verticalName);
}

std::vector<SlDualResolvedSceneLink> SlDualOutput::sceneLinks() const
{
	return available() ? m_controller->resolvedSceneLinks() : std::vector<SlDualResolvedSceneLink>();
}

SlDualConfig SlDualOutput::config() const
{
	// Readable without a canvas: the frontend needs the persisted settings before the collection finishes loading.
	return m_controller ? m_controller->config : SlDualConfig();
}

bool SlDualOutput::applyConfig(const SlDualConfig &next)
{
	// available(), like the other mutating entry points: with the canvas detached mid-collection-load
	// this would report success and write settings the incoming collection is about to overwrite.
	if (!available())
		return false;

	m_controller->applySettings(next);
	return true;
}

bool SlDualOutput::setEnabled(bool enabled)
{
	if (!available())
		return false;

	return m_controller->setEnabled(enabled);
}

bool SlDualOutput::setOutputMode(SlDualOutputMode mode)
{
	// available(), not just the controller: with the canvas detached the mode cannot be handed to the
	// multitrack path, and the load that ends the detached window overwrites it anyway.
	if (!available())
		return false;

	return m_controller->setOutputMode(mode);
}

bool SlDualOutput::canvasSizeLocked() const
{
	return available() && m_controller->canvasSizeLocked();
}

bool SlDualOutput::mainStreamBusy() const
{
	return m_controller ? m_controller->mainStreamBusy() : obs_frontend_streaming_active();
}

SlDualEbState SlDualOutput::ebState()
{
	if (!m_controller)
	{
		SlDualEbState state;
		state.willAttempt = slDualEbDecision().willBuild;
		return state;
	}

	return m_controller->ebState();
}

void SlDualOutput::refreshEbMirror()
{
	if (m_controller)
		m_controller->refreshEbMirror();
}

bool SlDualOutput::startStream()
{
	if (!available())
		return false;

	// What the start itself said, not a state sampled after it. streamBusy() was wrong both ways:
	// true for a Stopping output whose start had just been rejected, and it says nothing about
	// whether this call was the one accepted.
	return m_controller->startStream();
}

bool SlDualOutput::stopStream()
{
	if (!m_controller)
		return false;

	m_controller->stopStream();
	return true;
}

std::string SlDualOutput::streamState() const
{
	if (!m_controller || !m_controller->output)
		return "idle";

	switch (m_controller->output->state())
	{
	case SlDualStreamState::Starting:
		return "starting";
	case SlDualStreamState::Live:
		return "live";
	case SlDualStreamState::Reconnecting:
		return "reconnecting";
	case SlDualStreamState::Stopping:
		return "stopping";
	case SlDualStreamState::Idle:
	default:
		return "idle";
	}
}

#endif // SL_DUAL_ENABLED
