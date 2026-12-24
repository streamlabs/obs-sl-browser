#include "SlDualController.hpp"
#include "SlDualOutput.hpp"
#include "SlDualCanvas.hpp"
#include "SlDualStreamOutput.hpp"
#include "SlDualTransitions.hpp"
#include "SlDualDock.hpp"
#include "SlDualScenesDock.hpp"
#include "SlDualSourcesDock.hpp"
#include "SlDualTransitionsDock.hpp"

#include <util/config-file.h>
#include <util/platform.h>

#include <QApplication>
#include <QDataStream>
#include <QDockWidget>
#include <QIODevice>
#include <QMainWindow>
#include <QMetaObject>
#include <QScreen>
#include <QSignalMapper>
#include <QThread>
#include <QTimer>
#include <QWindow>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <sstream>

static const char *kSaveKey = "sl-dual-output";
static const char *kPreviewDockId = "sl-dual-output-dock";
static const char *kScenesDockId = "sl-dual-output-scenes-dock";
static const char *kSourcesDockId = "sl-dual-output-sources-dock";
static const char *kTransitionsDockId = "sl-dual-output-transitions-dock";
static const char *kDockIds[] = {kPreviewDockId, kScenesDockId, kSourcesDockId, kTransitionsDockId};

// Docks that were open when they were hidden for being disabled, kept in user.ini beside DockState.
static const char *kRestoreSection = "SlDualOutput";
static const char *kRestoreKey = "DocksToRestore";

// Never zero: ClearSceneData pumps posted events itself, which would run a 0 ms timer before the load finishes.
static constexpr int kCollectionCheckDelayMs = 500;

static QDockWidget *dockFrame(const char *id)
{
	auto *main = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	return main ? main->findChild<QDockWidget *>(id, Qt::FindDirectChildrenOnly) : nullptr;
}

// Floating size for a dock with no saved place. The preview holds a 9:16 picture 360 wide plus its control row.
static QSize defaultDockSize(const QString &id)
{
	if (id == kPreviewDockId)
		return {360, 700};
	if (id == kTransitionsDockId)
		return {300, 200};
	return {300, 400};
}

// OBS creates plugin docks at QWidget's default size, so a floating dock this narrow was never sized.
static const int kUnsizedFloatingWidth = 150;

static bool savedInDockState(const char *id)
{
	config_t *cfg = obs_frontend_get_user_config();
	const char *state = cfg ? config_get_string(cfg, "BasicWindow", "DockState") : nullptr;

	if (!state)
		return false;

	QByteArray name;
	QDataStream stream(&name, QIODevice::WriteOnly);
	stream << QString::fromUtf8(id);
	return QByteArray::fromBase64(state).contains(name);
}

static void placeAtDefault(QDockWidget *frame)
{
	QWidget *main = static_cast<QWidget *>(obs_frontend_get_main_window());
	const int index = (int)(std::find_if(std::begin(kDockIds), std::end(kDockIds), [frame](const char *id) { return frame->objectName() == id; }) - std::begin(kDockIds));
	const QRect screen = main->screen() ? main->screen()->availableGeometry() : QRect();
	QSize size = defaultDockSize(frame->objectName());

	if (screen.isValid())
		size = size.boundedTo({screen.width(), screen.height() * 9 / 10});

	// Cascaded around the main window's centre so the four never stack exactly.
	const int step = 32;
	QRect rect({0, 0}, size);
	rect.moveCenter(main->geometry().center() + QPoint(step, step) * (index - 1));

	if (screen.isValid())
		rect.moveTo(std::clamp(rect.x(), screen.left(), screen.left() + screen.width() - rect.width()), std::clamp(rect.y(), screen.top(), screen.top() + screen.height() - rect.height()));

	frame->setFloating(true);
	frame->setGeometry(rect);

	// A hidden widget keeps new geometry to itself; native events Reset Docks left pending would restore the window's old one.
	if (QWindow *window = frame->windowHandle())
		window->setGeometry(rect);

	blog(LOG_INFO, SL_DUAL_LOG_PREFIX "%s placed at its default floating size %dx%d", frame->objectName().toUtf8().constData(), rect.width(), rect.height());
}

// Runs once DockState is applied: docks it never saved, or saved at OBS's unsized default, get a usable floating place.
static void placeDocksWithoutSavedPlacement()
{
	for (const char *id : kDockIds)
	{
		QDockWidget *frame = dockFrame(id);

		if (frame && (!savedInDockState(id) || (frame->isFloating() && frame->width() < kUnsizedFloatingWidth)))
			placeAtDefault(frame);
	}
}

static std::vector<std::string> rememberedDockIds()
{
	std::vector<std::string> ids;
	config_t *cfg = obs_frontend_get_user_config();
	const char *value = cfg ? config_get_string(cfg, kRestoreSection, kRestoreKey) : nullptr;

	if (!value)
		return ids;

	std::stringstream stream(value);
	std::string id;

	while (std::getline(stream, id, ','))
	{
		if (!id.empty())
			ids.push_back(id);
	}

	return ids;
}

static void storeRememberedDockIds(const std::vector<std::string> &ids)
{
	config_t *cfg = obs_frontend_get_user_config();

	if (!cfg)
		return;

	if (ids.empty())
	{
		config_remove_value(cfg, kRestoreSection, kRestoreKey);
		return;
	}

	std::string joined;

	for (const std::string &id : ids)
		joined += (joined.empty() ? "" : ",") + id;

	config_set_string(cfg, kRestoreSection, kRestoreKey, joined.c_str());
}

static void frontendEventThunk(enum obs_frontend_event event, void *data)
{
	static_cast<SlDualController *>(data)->onFrontendEvent(event);
}

static void saveThunk(obs_data_t *saveData, bool saving, void *data)
{
	static_cast<SlDualController *>(data)->onSaveLoad(saveData, saving);
}

SlDualController::SlDualController() = default;

SlDualController::~SlDualController()
{
	shutdown();
}

bool SlDualController::init()
{
	if (!obs_initialized())
		return false;

	blog(LOG_INFO, SL_DUAL_LOG_PREFIX "initializing (built against OBS %s)", SL_DUAL_OBS_VERSION_RAW);

	transitions = std::make_unique<SlDualTransitions>();
	loadProfileDestination();
	restoreFromCollectionFile();
	transitions->rebuild(config);

	canvas = std::make_unique<SlDualCanvas>();

	// If the frontend hasn't loaded its scene collection yet (initialize() from obs_module_post_load),
	//	defer the canvas: the frontend clears all canvases when the collection loads.
	// FINISHED_LOADING attaches it.
	obs_source_t *currentScene = obs_frontend_get_current_scene();
	bool frontendLoaded = currentScene != nullptr;

	if (currentScene)
		obs_source_release(currentScene);

	m_frontendLoaded = frontendLoaded;

	if (frontendLoaded)
		ensureCanvas();

	output = std::make_unique<SlDualStreamOutput>();
	output->setStateCallback([](SlDualStreamState state, const std::string &msg) {
		// Output signals arrive on OBS threads; hop to the UI thread.
		QMetaObject::invokeMethod(
			qApp,
			[state, msg]() {
				if (SlDualController *controller = SlDualOutput::instance().m_controller.get())
					controller->onOutputState(state, msg);
			},
			Qt::QueuedConnection);
	});

	createDocks();
	syncDocksToEnabled();

	// Loaded already, so no FINISHED_LOADING will restore what a disabled session left hidden.
	if (m_frontendLoaded && !m_docksHidden)
		restoreRememberedDocks();

	obs_frontend_add_event_callback(frontendEventThunk, this);
	obs_frontend_add_save_callback(saveThunk, this);
	m_callbacksRegistered = true;
	hookMainChannel();
	connectMainStreamSignals();

	blog(LOG_INFO, SL_DUAL_LOG_PREFIX "ready (canvas %ux%u%s)", config.canvasWidth, config.canvasHeight, canvas->valid() ? "" : ", attach deferred until collection load");
	return true;
}

void SlDualController::ensureCanvas()
{
	if (!canvas)
		return;

	// Quiesce the preview while the canvas may be swapped out underneath.
	if (dock)
		dock->setPreviewActive(false);

	if (canvas->create(config.canvasWidth, config.canvasHeight))
	{
		const SlDualCanvas::Size created = canvas->size();
		config.canvasWidth = created.width;
		config.canvasHeight = created.height;

		bool firstSeed = !config.seeded;

		pruneSceneLinks();

		// The on-air scene decides, so a linked one wins over the saved scene. Set before ensureScenes, which cuts without a transition.
		const std::string onAirUuid = currentOnAirUuid();
		const std::string linkedName = linkedVerticalName(onAirUuid);

		if (!linkedName.empty())
		{
			blog(LOG_INFO, SL_DUAL_LOG_PREFIX "attach: following scene link to '%s'", linkedName.c_str());
			config.activeScene = linkedName;
		}

		m_lastOnAirUuid = onAirUuid;

		// seeds once or adopts scenes
		canvas->ensureScenes(config);
		applyTransition();
		canvas->verifyChannelIntegrity();
		config.activeScene = canvas->activeSceneName();

		if (firstSeed)
		{
			config.seeded = true;

			// persist the seed marker promptly
			obs_frontend_save();
		}

		// The UUID only exists once attached, so the multitrack handoff has to be (re)written here.
		applyOutputModeSetting();

		if (dock)
			dock->setPreviewActive(true);
	}

	publishAvailability(canvas->valid() ? std::string() : canvas->lastError());
}

void SlDualController::publishAvailability(const std::string &error)
{
	const bool available = canvas && canvas->valid();

	if (available == m_publishedAvailable && error == m_publishedError)
		return;

	m_publishedAvailable = available;
	m_publishedError = error;
	SlDualOutput::instance().notifyAvailability(available, error);
}

void SlDualController::shutdown()
{
	unhookMainChannel();
	disconnectMainStreamSignals();

	if (m_ebHandler)
	{
		obs_weak_output_release(m_ebHandler);
		m_ebHandler = nullptr;
	}

	if (m_callbacksRegistered)
	{
		obs_frontend_remove_event_callback(frontendEventThunk, this);
		obs_frontend_remove_save_callback(saveThunk, this);
		m_callbacksRegistered = false;
	}

	removeDocks();

	if (output)
	{
		output->hardStop();
		output.reset();
	}

	if (canvas)
	{
		canvas->destroy();
		canvas.reset();
	}

	// After the canvas: its channel held the selected instance.
	if (transitions)
		transitions.reset();
}

/**
* Actions
*/

bool SlDualController::startStream()
{
	if (!canvas || !canvas->valid() || !output || !config.enabled)
		return false;

	// OBS's multitrack path already sends this canvas; a second encode would double it.
	if (config.outputMode == SlDualOutputMode::EnhancedBroadcasting)
	{
		blog(LOG_WARNING, SL_DUAL_LOG_PREFIX "start ignored: output mode is enhanced_broadcasting");
		return false;
	}

	if (m_mainStreamPreparing)
	{
		blog(LOG_WARNING, SL_DUAL_LOG_PREFIX "start ignored: the main stream is preparing");
		return false;
	}

	return output->start(config, canvas->video());
}

void SlDualController::stopStream()
{
	if (output)
		output->requestStop();
}

bool SlDualController::streamBusy() const
{
	return output && output->state() != SlDualStreamState::Idle;
}

bool SlDualController::mainStreamBusy() const
{
	return m_mainStreamPreparing || m_mainStreamStarting || obs_frontend_streaming_active();
}

void SlDualController::refreshEbMirror()
{
	// OBS's recording-output getter dereferences the output handler unchecked, and that doesn't exist until loading finishes.
	if (!m_frontendLoaded)
		return;

	obs_output_t *handlerOutput = obs_frontend_get_recording_output();

	// Not built yet, so there is nothing to compare with.
	if (!handlerOutput)
		return;

	if (!m_ebHandler || !obs_weak_output_references_output(m_ebHandler, handlerOutput))
	{
		if (m_ebHandler)
			obs_weak_output_release(m_ebHandler);

		m_ebHandler = obs_output_get_weak_output(handlerOutput);
		m_ebWillAttempt = slDualEbDecision().willBuild;
		blog(LOG_INFO, SL_DUAL_LOG_PREFIX "OBS output handler seen, multitrack %s", m_ebWillAttempt ? "built" : "not built");
	}

	obs_output_release(handlerOutput);
}

SlDualEbState SlDualController::ebState()
{
	refreshEbMirror();

	SlDualEbState state;
	state.willAttempt = m_ebWillAttempt;
	state.needsRebuild = slDualEbDecision().willBuild != m_ebWillAttempt;

	if (config_t *profile = obs_frontend_get_profile_config(); profile && canvas && canvas->valid())
	{
		const char *claim = config_get_string(profile, "Stream1", "MultitrackExtraCanvas");
		const char *ours = obs_canvas_get_uuid(canvas->canvasHandle());
		state.canvasClaimed = claim && ours && strcmp(claim, ours) == 0;
	}

	if (m_mainRoute == MainRoute::Multitrack)
		state.mainStream = "multitrack";
	else if (m_mainRoute == MainRoute::Single)
		state.mainStream = "single";
	else if (m_mainStreamPreparing)
		state.mainStream = "preparing";

	state.verticalInMainStream = m_verticalInMainStream;
	return state;
}

void SlDualController::connectMainStreamSignals()
{
	QMainWindow *mainWindow = static_cast<QMainWindow *>(obs_frontend_get_main_window());

	if (!mainWindow)
		return;

	// QSignalMapper is a ready-made slot for a signal this plugin cannot name at compile time.
	auto hook = [mainWindow](std::unique_ptr<QSignalMapper> &mapper, const char *signal, auto handler) {
		mapper = std::make_unique<QSignalMapper>();
		mapper->setMapping(mainWindow, 0);
		if (!QObject::connect(mainWindow, signal, mapper.get(), SLOT(map())))
			blog(LOG_WARNING, SL_DUAL_LOG_PREFIX "could not connect to the main window signal %s", signal);

		QObject::connect(mapper.get(), &QSignalMapper::mappedInt, mapper.get(), handler);
	};

	hook(m_preparingSignal, SIGNAL(StreamingPreparing()), [this](int) { onMainStreamPreparing(); });
	hook(m_stoppedSignal, SIGNAL(StreamingStopped(bool)), [this](int) { onMainStreamStopped(); });
}

void SlDualController::disconnectMainStreamSignals()
{
	m_preparingSignal.reset();
	m_stoppedSignal.reset();
}

void SlDualController::onMainStreamPreparing()
{
	m_mainStreamPreparing = true;
	blog(LOG_INFO, SL_DUAL_LOG_PREFIX "main stream preparing");
}

// Also the only notice of a start that failed after STREAMING_STARTING: no STREAMING_STOPPED follows it.
void SlDualController::onMainStreamStopped()
{
	// A delayed stream emits StreamingStopped(true) when it starts draining; the output stops later and emits it again.
	// The frontend flag is set only on the real start, so a stop during the initial delay needs the output itself.
	if (obs_frontend_streaming_active())
		return;

	if (obs_output_t *streaming = obs_frontend_get_streaming_output())
	{
		const bool draining = obs_output_active(streaming);
		obs_output_release(streaming);

		if (draining)
			return;
	}

	m_mainStreamPreparing = false;
	m_mainStreamStarting = false;
	m_mainRoute = MainRoute::None;
	m_verticalInMainStream = false;
}

void SlDualController::recordMainStreamRoute()
{
	m_mainStreamPreparing = false;
	m_mainRoute = MainRoute::Single;
	m_verticalInMainStream = false;

	obs_output_t *streaming = obs_frontend_get_streaming_output();

	if (!streaming)
		return;

	const char *name = obs_output_get_name(streaming);

	if (name && strcmp(name, "rtmp multitrack video") == 0)
	{
		m_mainRoute = MainRoute::Multitrack;
		video_t *ours = canvas && canvas->valid() ? canvas->video() : nullptr;

		for (size_t i = 0; ours; ++i)
		{
			obs_encoder_t *encoder = obs_output_get_video_encoder2(streaming, i);

			if (!encoder)
				break;

			if (obs_encoder_parent_video(encoder) == ours)
			{
				m_verticalInMainStream = true;
				break;
			}
		}
	}

	obs_output_release(streaming);

	if (m_mainRoute == MainRoute::Single && config.enabled && config.outputMode == SlDualOutputMode::EnhancedBroadcasting)
		blog(LOG_WARNING, SL_DUAL_LOG_PREFIX "enhanced_broadcasting mode, but the main stream fell back to a single track; the vertical canvas is not being sent");
}

bool SlDualController::canvasSizeLocked() const
{
	return streamBusy() || (config.enabled && config.outputMode == SlDualOutputMode::EnhancedBroadcasting && mainStreamBusy());
}

void SlDualController::applySettings(const SlDualConfig &next)
{
	// Scene state is owned by the dock/editor; preserve it.
	std::string activeScene = config.activeScene;
	std::map<std::string, std::string> sceneLinks = std::move(config.sceneLinks);
	bool wasEnabled = config.enabled;

	// A running output cannot be resized under it. Sampled before the assignment below, and the old
	// size put back after, because storing the requested one would have config() report a size the
	// canvas never took - and nothing re-applies it on stop. The same lock the settings dialog and
	// the js api use, and it holds while the output is merely starting.
	bool sizeLocked = canvasSizeLocked();
	uint32_t lockedWidth = config.canvasWidth;
	uint32_t lockedHeight = config.canvasHeight;

	config = next;
	config.activeScene = activeScene;
	config.sceneLinks = std::move(sceneLinks);

	if (sizeLocked)
	{
		config.canvasWidth = lockedWidth;
		config.canvasHeight = lockedHeight;
	}
	else if (canvas)
	{
		canvas->resetVideo(config.canvasWidth, config.canvasHeight);

		const SlDualCanvas::Size applied = canvas->size();
		config.canvasWidth = applied.width;
		config.canvasHeight = applied.height;
	}

	applyOutputModeSetting();
	saveProfileDestination();

	if (config.enabled != wasEnabled)
	{
		bool want = config.enabled;

		// setEnabled saves; let it run against the already-applied config.
		config.enabled = wasEnabled;

		// A refusal leaves `enabled` where it was, but everything else in this config still has to persist.
		if (setEnabled(want))
			return;
	}

	// persist promptly via the save callback
	obs_frontend_save();
}

bool SlDualController::setEnabled(bool enabled)
{
	if (config.enabled == enabled)
		return true;

	// The multitrack path picked the canvas up when the main stream was prepared, so releasing the
	// claim here cannot take it back - the canvas would go on streaming with the docks gone and the
	// api reporting it off. Refused until the main stream stops, the same way a mode change is.
	if (!enabled && config.outputMode == SlDualOutputMode::EnhancedBroadcasting && mainStreamBusy())
	{
		blog(LOG_WARNING, SL_DUAL_LOG_PREFIX "disable refused: the main stream is carrying the canvas");
		return false;
	}

	config.enabled = enabled;

	if (!enabled)
	{
		if (output && output->state() != SlDualStreamState::Idle)
		{
			output->hardStop();
			onOutputState(SlDualStreamState::Idle, "Dual output disabled");
		}

		hideDocks();
	}
	else
	{
		showDocks();
		refreshSceneUi();
		refreshTransitionUi();

		// Links are followed while disabled too; this catches anything that was missed.
		m_lastOnAirUuid = currentOnAirUuid();
		followSceneLink(m_lastOnAirUuid, "enable");
	}

	// Releases the multitrack claim on the way out, and re-takes it on the way back in if the mode
	// still asks for it. Without this, disabling left OBS streaming the canvas.
	applyOutputModeSetting();

	blog(LOG_INFO, SL_DUAL_LOG_PREFIX "%s", enabled ? "enabled" : "disabled");
	obs_frontend_save();
	return true;
}

bool SlDualController::setOutputMode(SlDualOutputMode mode)
{
	if (config.outputMode == mode)
		return true;

	// OBS reads MultitrackExtraCanvas when it prepares the main stream, so once that stream is
	// running the claim cannot be taken back by clearing the profile value - the canvas stays
	// attached to the multitrack output. Allowing the switch anyway would let startStream() bring
	// our own encode up alongside it and send the canvas twice, which is the one thing this mode
	// exists to prevent. Refused until the main stream stops, the same way a resize is.
	if (mainStreamBusy())
	{
		blog(LOG_WARNING, SL_DUAL_LOG_PREFIX "output mode change refused: the main stream is live or starting");
		return false;
	}

	// Never leave our own encode running while handing the canvas to the multitrack path. hardStop
	// rather than requestStop: the latter is asynchronous for a live output, so the claim below
	// could be published while our encode was still winding down, and a main stream starting in
	// that gap would carry the canvas alongside it - the one thing this mode exists to prevent.
	if (mode == SlDualOutputMode::EnhancedBroadcasting && output)
		output->hardStop();

	config.outputMode = mode;
	applyOutputModeSetting();
	obs_frontend_save();
	return true;
}

void SlDualController::applyOutputModeSetting()
{
	config_t *profile = obs_frontend_get_profile_config();

	if (!profile || !canvas || !canvas->valid())
		return;

	const char *ours = obs_canvas_get_uuid(canvas->canvasHandle());

	if (!ours)
		return;

	const char *current = config_get_string(profile, "Stream1", "MultitrackExtraCanvas");
	std::string want;

	// config.enabled matters as much as the mode: disabling dual output only stops our own encode,
	// so leaving the canvas claimed here would have OBS go on streaming a canvas the user switched
	// off - and re-claim it at startup. setEnabled() calls back in to apply this.
	if (config.enabled && config.outputMode == SlDualOutputMode::EnhancedBroadcasting)
		want = ours;
	else if (current && strcmp(current, ours) == 0)
		want.clear();
	else
		// Unset, or pointing at a canvas that isn't ours. Not ours to clear.
		return;

	if (current && want == current)
		return;

	config_set_string(profile, "Stream1", "MultitrackExtraCanvas", want.c_str());
	config_save(profile);

	blog(LOG_INFO, SL_DUAL_LOG_PREFIX "output mode '%s', multitrack canvas %s", slDualOutputModeToString(config.outputMode), want.empty() ? "released" : "claimed");
}

void SlDualController::releaseMultitrackClaim()
{
	config_t *profile = obs_frontend_get_profile_config();

	if (!profile || !canvas || !canvas->valid())
		return;

	const char *ours = obs_canvas_get_uuid(canvas->canvasHandle());
	const char *current = config_get_string(profile, "Stream1", "MultitrackExtraCanvas");

	if (!ours || !current || strcmp(current, ours) != 0)
		return;

	config_set_string(profile, "Stream1", "MultitrackExtraCanvas", "");
	config_save(profile);
}

void SlDualController::sceneSetActive(const std::string &name)
{
	if (canvas && canvas->setActiveScene(name))
	{
		config.activeScene = canvas->activeSceneName();

		if (dock)
			dock->resetEditorState(false);
		obs_frontend_save();
	}

	refreshSceneUi();
}

bool SlDualController::sceneCreate(const std::string &name)
{
	bool ok = canvas && canvas->createScene(name);

	if (ok)
	{
		config.activeScene = canvas->activeSceneName();

		if (std::find(config.sceneOrder.begin(), config.sceneOrder.end(), name) == config.sceneOrder.end())
			config.sceneOrder.push_back(name);

		if (dock)
			dock->resetEditorState(false);
		obs_frontend_save();
	}

	refreshSceneUi();
	return ok;
}

void SlDualController::sceneRemoveActive()
{
	if (!canvas)
		return;

	// Quiesce the preview: the draw callback must not enumerate a scene that is being destroyed.
	if (dock)
	{
		dock->setPreviewActive(false);
		dock->resetEditorState(false);
	}

	std::string removed = canvas->activeSceneName();

	if (canvas->removeActiveScene())
	{
		config.activeScene = canvas->activeSceneName();
		config.sceneOrder.erase(std::remove(config.sceneOrder.begin(), config.sceneOrder.end(), removed), config.sceneOrder.end());
		obs_frontend_save();
	}

	if (dock)
		dock->setPreviewActive(true);

	refreshSceneUi();
}

bool SlDualController::sceneRemove(const std::string &name)
{
	if (!canvas || name.empty())
		return false;

	// Selecting the target first would run the transition and leave a different scene on air after the
	// delete; a background scene is removed where it stands.
	if (canvas->activeSceneName() == name)
	{
		sceneRemoveActive();
		return canvas->activeSceneName() != name;
	}

	if (!canvas->removeScene(name))
		return false;

	config.sceneOrder.erase(std::remove(config.sceneOrder.begin(), config.sceneOrder.end(), name), config.sceneOrder.end());
	obs_frontend_save();
	refreshSceneUi();
	return true;
}

bool SlDualController::sceneRename(const std::string &oldName, const std::string &newName)
{
	bool ok = canvas && canvas->renameScene(oldName, newName);

	if (ok)
	{
		config.activeScene = canvas->activeSceneName();
		std::replace(config.sceneOrder.begin(), config.sceneOrder.end(), oldName, newName);
		obs_frontend_save();
	}

	refreshSceneUi();
	return ok;
}

void SlDualController::transitionSelect(const std::string &name)
{
	config.transitionName = name;
	applyTransition();
	obs_frontend_save();
	refreshTransitionUi();
}

void SlDualController::transitionSetDuration(int ms)
{
	config.transitionDurationMs = ms;

	if (canvas)
		canvas->setTransitionDuration(ms);
	obs_frontend_save();
}

bool SlDualController::transitionAdd(const std::string &typeId, const std::string &name)
{
	if (!transitions || !transitions->add(typeId, name))
		return false;

	config.transitionName = name;
	applyTransition();
	obs_frontend_save();
	refreshTransitionUi();
	return true;
}

void SlDualController::transitionRemoveSelected()
{
	if (!transitions || !transitions->remove(config.transitionName))
		return;

	// Fall back the same way selection resolution does (Fade, else the first instance).
	config.transitionName = transitions->selectedName(config);
	applyTransition();
	obs_frontend_save();
	refreshTransitionUi();
}

void SlDualController::applyTransition()
{
	if (!canvas || !transitions)
		return;

	canvas->setTransitionDuration(config.transitionDurationMs);
	canvas->setTransition(transitions->selected(config));
}

/**
* Scene links
*/

// A live, non-group scene on the main canvas. Rejects scenes of other canvases and arbitrary sources.
static bool isLiveMainScene(obs_source_t *source)
{
	if (!source || !obs_source_is_scene(source) || obs_source_removed(source))
		return false;

	obs_canvas_t *owner = obs_source_get_canvas(source);
	obs_canvas_t *main = obs_get_main_canvas();
	bool isMain = owner && owner == main;

	// Studio mode's private duplicates also claim the main canvas, but only the public scene is found by name.
	if (isMain)
	{
		obs_source_t *named = obs_canvas_get_source_by_name(main, obs_source_get_name(source));
		isMain = named == source;
		obs_source_release(named);
	}

	obs_canvas_release(owner);
	obs_canvas_release(main);
	return isMain;
}

static bool isLiveMainSceneUuid(const std::string &uuid)
{
	if (uuid.empty())
		return false;

	obs_source_t *source = obs_get_source_by_uuid(uuid.c_str());
	bool live = isLiveMainScene(source);

	obs_source_release(source);
	return live;
}

// Studio mode with duplicate scenes puts a private copy on air. It is named after the original, so it maps back by name;
// the mapping is remembered because renaming the original leaves the copy with the old name.
std::string SlDualController::resolveMainSceneUuid(const std::string &uuid, const std::string &name) const
{
	if (isLiveMainSceneUuid(uuid))
		return uuid;

	auto known = m_privateScenePublicUuid.find(uuid);

	if (known != m_privateScenePublicUuid.end())
	{
		if (isLiveMainSceneUuid(known->second))
			return known->second;

		m_privateScenePublicUuid.erase(known);
	}

	if (name.empty())
		return std::string();

	obs_canvas_t *main = obs_get_main_canvas();
	obs_source_t *scene = main ? obs_canvas_get_source_by_name(main, name.c_str()) : nullptr;
	const char *sceneUuid = isLiveMainScene(scene) ? obs_source_get_uuid(scene) : nullptr;
	std::string result = sceneUuid ? sceneUuid : "";

	obs_source_release(scene);
	obs_canvas_release(main);

	if (!result.empty() && !uuid.empty())
		m_privateScenePublicUuid[uuid] = result;

	return result;
}

static void captureScene(obs_source_t *source, std::string &uuid, std::string &name)
{
	const char *sourceUuid = source ? obs_source_get_uuid(source) : nullptr;
	const char *sourceName = source ? obs_source_get_name(source) : nullptr;

	uuid = sourceUuid ? sourceUuid : "";
	name = sourceName ? sourceName : "";
}

std::string SlDualController::currentOnAirUuid() const
{
	std::string uuid;
	std::string name;

	obs_source_t *output = obs_get_output_source(0);

	if (output)
	{
		if (obs_source_get_type(output) == OBS_SOURCE_TYPE_TRANSITION)
		{
			// A fade to black has no active source, so nothing is on air to follow.
			obs_source_t *active = obs_transition_get_active_source(output);

			captureScene(active, uuid, name);
			obs_source_release(active);
		}
		else
		{
			captureScene(output, uuid, name);
		}

		obs_source_release(output);
	}
	else if (obs_source_t *current = obs_frontend_get_current_scene())
	{
		captureScene(current, uuid, name);
		obs_source_release(current);
	}

	return resolveMainSceneUuid(uuid, name);
}

std::string SlDualController::linkedVerticalName(const std::string &mainUuid) const
{
	auto link = config.sceneLinks.find(mainUuid);

	if (link == config.sceneLinks.end() || !canvas || !canvas->valid() || !isLiveMainSceneUuid(mainUuid))
		return std::string();

	return canvas->sceneNameByUuid(link->second);
}

void SlDualController::followSceneLink(const std::string &mainUuid, const char *trigger)
{
	const std::string name = linkedVerticalName(mainUuid);

	if (name.empty() || canvas->activeSceneName() == name)
		return;

	blog(LOG_INFO, SL_DUAL_LOG_PREFIX "following scene link to '%s' (%s)", name.c_str(), trigger);
	sceneSetActive(name);
}

std::vector<SlDualMainSceneLinkInfo> SlDualController::mainSceneLinkInfo() const
{
	std::vector<SlDualMainSceneLinkInfo> infos;

	if (!canvas || !canvas->valid())
		return infos;

	struct obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);

	for (size_t i = 0; i < scenes.sources.num; i++)
	{
		obs_source_t *scene = scenes.sources.array[i];

		if (!isLiveMainScene(scene))
			continue;

		const char *name = obs_source_get_name(scene);
		const char *uuid = obs_source_get_uuid(scene);

		if (!name || !uuid)
			continue;

		auto link = config.sceneLinks.find(uuid);
		infos.push_back({name, uuid, link == config.sceneLinks.end() ? std::string() : canvas->sceneNameByUuid(link->second)});
	}

	obs_frontend_source_list_free(&scenes);
	return infos;
}

void SlDualController::sceneSelectByUser(const std::string &name)
{
	if (!canvas || !canvas->valid())
		return;

	const std::string before = canvas->activeSceneName();

	sceneSetActive(name);

	if (before == name || canvas->activeSceneName() != name)
		return;

	switchMainToLinkedScene(name);
}

void SlDualController::switchMainToLinkedScene(const std::string &verticalName)
{
	const std::string verticalUuid = canvas->sceneUuid(verticalName);

	if (verticalUuid.empty())
		return;

	const bool studio = obs_frontend_preview_program_mode_active();

	// A T-bar drag moves the transition by hand; main stays where it is, as in onMainTransitionStarted.
	if (studio && obs_frontend_get_tbar_position() > 0)
		return;

	std::string changingUuid;

	if (studio)
	{
		obs_source_t *preview = obs_frontend_get_current_preview_scene();
		const char *previewUuid = preview ? obs_source_get_uuid(preview) : nullptr;
		const char *previewName = preview ? obs_source_get_name(preview) : nullptr;

		changingUuid = resolveMainSceneUuid(previewUuid ? previewUuid : "", previewName ? previewName : "");
		obs_source_release(preview);
	}
	else
	{
		changingUuid = currentOnAirUuid();
	}

	auto changing = config.sceneLinks.find(changingUuid);

	if (changing != config.sceneLinks.end() && changing->second == verticalUuid)
		return;

	for (const SlDualMainSceneLinkInfo &info : mainSceneLinkInfo())
	{
		if (info.verticalName != verticalName)
			continue;

		obs_source_t *target = obs_get_source_by_uuid(info.mainUuid.c_str());

		if (!target)
			return;

		blog(LOG_INFO, SL_DUAL_LOG_PREFIX "vertical selection: switching main %s to '%s'", studio ? "preview" : "program", info.mainName.c_str());

		if (studio)
			obs_frontend_set_current_preview_scene(target);
		else
			obs_frontend_set_current_scene(target);

		obs_source_release(target);
		return;
	}
}

void SlDualController::pruneSceneLinks()
{
	size_t pruned = 0;

	for (auto link = config.sceneLinks.begin(); link != config.sceneLinks.end();)
	{
		if (isLiveMainSceneUuid(link->first) && !canvas->sceneNameByUuid(link->second).empty())
		{
			++link;
			continue;
		}

		link = config.sceneLinks.erase(link);
		pruned++;
	}

	if (pruned)
		blog(LOG_INFO, SL_DUAL_LOG_PREFIX "dropped %zu scene link(s) whose scene no longer exists", pruned);
}

SlDualSceneLinkResult SlDualController::setSceneLink(const std::string &mainName, const std::string &verticalName)
{
	if (!canvas || !canvas->valid())
		return SlDualSceneLinkResult::Unavailable;

	obs_source_t *mainScene = obs_get_source_by_name(mainName.c_str());
	const char *mainUuidRaw = isLiveMainScene(mainScene) ? obs_source_get_uuid(mainScene) : nullptr;
	const std::string mainUuid = mainUuidRaw ? mainUuidRaw : "";

	obs_source_release(mainScene);

	if (mainUuid.empty())
		return SlDualSceneLinkResult::MainNotFound;

	if (verticalName.empty())
	{
		config.sceneLinks.erase(mainUuid);
		obs_frontend_save();

		if (scenesDock)
			scenesDock->refreshLinkIndicators();

		return SlDualSceneLinkResult::Ok;
	}

	const std::string verticalUuid = canvas->sceneUuid(verticalName);

	if (verticalUuid.empty())
		return SlDualSceneLinkResult::VerticalNotFound;

	config.sceneLinks[mainUuid] = verticalUuid;
	obs_frontend_save();

	if (scenesDock)
		scenesDock->refreshLinkIndicators();

	if (mainUuid == currentOnAirUuid())
	{
		m_lastOnAirUuid = mainUuid;
		followSceneLink(mainUuid, "link set");
	}

	return SlDualSceneLinkResult::Ok;
}

std::vector<SlDualResolvedSceneLink> SlDualController::resolvedSceneLinks() const
{
	std::vector<SlDualResolvedSceneLink> links;

	if (!canvas || !canvas->valid())
		return links;

	for (const auto &[mainUuid, verticalUuid] : config.sceneLinks)
	{
		obs_source_t *mainScene = obs_get_source_by_uuid(mainUuid.c_str());
		const char *mainName = isLiveMainScene(mainScene) ? obs_source_get_name(mainScene) : nullptr;
		const std::string verticalName = canvas->sceneNameByUuid(verticalUuid);

		if (mainName && !verticalName.empty())
			links.push_back({mainName, mainUuid, verticalName, verticalUuid});

		obs_source_release(mainScene);
	}

	return links;
}

void SlDualController::onProgramSceneChanged()
{
	if (!canvas || !canvas->valid())
		return;

	const std::string uuid = currentOnAirUuid();

	if (uuid.empty() || uuid == m_lastOnAirUuid)
		return;

	m_lastOnAirUuid = uuid;
	followSceneLink(uuid, "scene change");
}

void SlDualController::onMainTransitionStarted(const std::string &destUuid, const std::string &destName)
{
	// A T-bar drag moves the transition by hand; the vertical switch waits for the drag to complete.
	if (obs_frontend_preview_program_mode_active() && obs_frontend_get_tbar_position() > 0)
		return;

	followOnAirScene(destUuid, destName, "transition start");
}

void SlDualController::onMainTransitionStopped()
{
	// Read the settled channel: transition_stop fires before a cancelled T-bar drag resets to its source scene.
	followOnAirScene(currentOnAirUuid(), std::string(), "transition stop");
}

void SlDualController::followOnAirScene(const std::string &uuid, const std::string &name, const char *trigger)
{
	if (!canvas || !canvas->valid())
		return;

	const std::string target = resolveMainSceneUuid(uuid, name);

	if (target.empty() || target == m_lastOnAirUuid)
		return;

	m_lastOnAirUuid = target;
	followSceneLink(target, trigger);
}

void SlDualController::hookMainChannel()
{
	obs_canvas_t *main = obs_get_main_canvas();

	if (!main)
		return;

	signal_handler_connect(obs_canvas_get_signal_handler(main), "channel_change", onMainChannelChange, this);
	obs_canvas_release(main);
	m_mainChannelHooked = true;

	obs_source_t *current = obs_get_output_source(0);

	{
		std::lock_guard<std::mutex> lock(m_mainTransitionMutex);
		rehookMainTransition(current);
	}

	obs_source_release(current);
}

void SlDualController::unhookMainChannel()
{
	if (m_mainChannelHooked)
	{
		m_mainChannelHooked = false;

		if (obs_canvas_t *main = obs_get_main_canvas())
		{
			signal_handler_disconnect(obs_canvas_get_signal_handler(main), "channel_change", onMainChannelChange, this);
			obs_canvas_release(main);
		}
	}

	std::lock_guard<std::mutex> lock(m_mainTransitionMutex);
	rehookMainTransition(nullptr);
}

void SlDualController::rehookMainTransition(obs_source_t *transition)
{
	if (m_hookedMainTransition)
	{
		if (obs_source_t *previous = obs_weak_source_get_source(m_hookedMainTransition))
		{
			signal_handler_t *handler = obs_source_get_signal_handler(previous);
			signal_handler_disconnect(handler, "transition_start", onMainTransitionStart, nullptr);
			signal_handler_disconnect(handler, "transition_stop", onMainTransitionStop, nullptr);
			obs_source_release(previous);
		}

		obs_weak_source_release(m_hookedMainTransition);
		m_hookedMainTransition = nullptr;
	}

	if (!transition || obs_source_get_type(transition) != OBS_SOURCE_TYPE_TRANSITION)
		return;

	signal_handler_t *handler = obs_source_get_signal_handler(transition);
	signal_handler_connect(handler, "transition_start", onMainTransitionStart, nullptr);
	signal_handler_connect(handler, "transition_stop", onMainTransitionStop, nullptr);
	m_hookedMainTransition = obs_source_get_weak_source(transition);
}

// Runs under the canvas's channel mutex: only the source in params may be used, never obs_get_output_source().
void SlDualController::onMainChannelChange(void *data, calldata_t *params)
{
	if (calldata_int(params, "channel") != 0)
		return;

	SlDualController *controller = static_cast<SlDualController *>(data);
	obs_source_t *source = static_cast<obs_source_t *>(calldata_ptr(params, "source"));

	std::lock_guard<std::mutex> lock(controller->m_mainTransitionMutex);
	controller->rehookMainTransition(source);
}

// Any thread. The scene is captured here, since the transition may have moved on by the time the UI thread runs.
void SlDualController::onMainTransitionStart(void *, calldata_t *params)
{
	obs_source_t *transition = static_cast<obs_source_t *>(calldata_ptr(params, "source"));
	obs_source_t *destination = obs_transition_get_source(transition, OBS_TRANSITION_SOURCE_B);

	// Fade to black has no incoming scene.
	if (!destination)
		return;

	std::string destUuid;
	std::string destName;

	captureScene(destination, destUuid, destName);
	obs_source_release(destination);

	if (!qApp)
		return;

	QMetaObject::invokeMethod(
		qApp,
		[destUuid, destName]() {
			if (SlDualController *controller = SlDualOutput::instance().m_controller.get())
				controller->onMainTransitionStarted(destUuid, destName);
		},
		Qt::QueuedConnection);
}

// Also fires when a T-bar drag is cancelled, which emits no SCENE_CHANGED.
void SlDualController::onMainTransitionStop(void *, calldata_t *)
{
	if (!qApp)
		return;

	QMetaObject::invokeMethod(
		qApp,
		[]() {
			if (SlDualController *controller = SlDualOutput::instance().m_controller.get())
				controller->onMainTransitionStopped();
		},
		Qt::QueuedConnection);
}

/**
* Events
*/

void SlDualController::onFrontendEvent(enum obs_frontend_event event)
{
	switch (event)
	{
	case OBS_FRONTEND_EVENT_STREAMING_STARTING: {
		m_mainStreamStarting = true;
		recordMainStreamRoute();
		break;
	}
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED: {
		onMainStreamStopped();
		break;
	}
	case OBS_FRONTEND_EVENT_STREAMING_STARTED: {
		// Starting again over an output that is already starting or reconnecting would re-enter
		//	SlDualStreamOutput::start, which guards only Stopping and an already-active output.
		if (config.autoStart && !streamBusy() && !config.server.empty())
			startStream();
		break;
	}
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING: {
		// An output caught mid-connect is exactly the one that must not be left behind: it is not
		//	active yet, so a check for that would skip it and autoStart would let it go live on
		//	its own after the main stream had already stopped.
		if (config.autoStart && streamBusy())
			stopStream();
		break;
	}
	case OBS_FRONTEND_EVENT_SCENE_CHANGED: {
		// Read a turn later: a forced switch emits this before the frontend updates its current scene.
		QMetaObject::invokeMethod(
			qApp,
			[]() {
				if (SlDualController *controller = SlDualOutput::instance().m_controller.get())
					controller->onProgramSceneChanged();
			},
			Qt::QueuedConnection);
		break;
	}
	case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED: {
		if (scenesDock)
			scenesDock->refreshLinkIndicators();
		break;
	}
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING: {
		onCollectionChanging();
		break;
	}
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP: {
		onCollectionCleanup();
		break;
	}
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED: {
		onCollectionChanged();
		break;
	}
	case OBS_FRONTEND_EVENT_PROFILE_CHANGED: {
		loadProfileDestination();
		refreshEbMirror();
		break;
	}
	case OBS_FRONTEND_EVENT_FINISHED_LOADING: {
		m_frontendLoaded = true;
		refreshEbMirror();
		placeDocksWithoutSavedPlacement();

		// DockState is applied by now. It may have shown a dock while disabled, or hidden one a previous disabled session remembered.
		if (m_docksHidden)
			rememberAndHideOpenDocks();
		else
			restoreRememberedDocks();

		ensureCanvas();
		refreshSceneUi();
		break;
	}
	case OBS_FRONTEND_EVENT_EXIT: {
		onExit();
		break;
	}
	default: {
		break;
	}
	}
}

void SlDualController::onCollectionChanging()
{
	// The frontend is about to destroy its canvases and this collection's scenes.
	// Stop the output hard, quiesce the preview, drop canvas refs.
	m_privateScenePublicUuid.clear();
	// Read once: the two decisions below are not the same question. Anything not Idle has to be
	// stopped before its canvas goes away, but Stopping must not come back afterwards - the user
	// already asked for it to stop, and restarting it here would override that.
	SlDualStreamState state = output ? output->state() : SlDualStreamState::Idle;

	m_restartOutputAfterCollectionChange = state == SlDualStreamState::Starting || state == SlDualStreamState::Live || state == SlDualStreamState::Reconnecting;

	if (output && state != SlDualStreamState::Idle)
	{
		output->hardStop();
		onOutputState(SlDualStreamState::Idle, "Paused for scene collection change");
	}

	if (dock)
	{
		dock->setPreviewActive(false);

		// scenes are about to be destroyed
		dock->resetEditorState(true);
	}

	// The next collection may not want the canvas, and OBS would keep pointing at a dead one.
	releaseMultitrackClaim();

	if (canvas)
	{
		canvas->detach();
		publishAvailability();
	}

	// unbinds the source list from dying scenes
	refreshSceneUi();
}

// When a scene outlives the clear, OBS keeps saving disabled and drops every later frontend event, CHANGED included,
// so the absence of CHANGED is the only sign of it.
void SlDualController::onCollectionCleanup()
{
	if (m_exitCleanupDone)
		return;

	m_collectionChangePending = true;
	m_loadCallbackSeen = false;
	scheduleCollectionChangeCheck(++m_collectionChangeSerial);
}

void SlDualController::scheduleCollectionChangeCheck(unsigned serial)
{
	QTimer::singleShot(kCollectionCheckDelayMs, qApp, [serial]() {
		if (SlDualController *controller = SlDualOutput::instance().m_controller.get())
			controller->checkCollectionChange(serial);
	});
}

void SlDualController::checkCollectionChange(unsigned serial)
{
	if (!m_collectionChangePending || serial != m_collectionChangeSerial)
		return;

	// A nested loop (a dialog during the load) means the load may still be running.
	if (QThread::currentThread()->loopLevel() > 1)
	{
		scheduleCollectionChangeCheck(serial);
		return;
	}

	// Back in the top-level loop the load has returned, and it sends CHANGED before it does.
	m_collectionChangePending = false;
	collectionClearFailed = true;
	blog(LOG_ERROR, SL_DUAL_LOG_PREFIX "scene collection change did not complete (OBS kept saving disabled, likely orphaned sources); restart OBS");
}

void SlDualController::onCollectionChanged()
{
	m_collectionChangePending = false;

	if (collectionClearFailed)
	{
		collectionClearFailed = false;
		blog(LOG_INFO, SL_DUAL_LOG_PREFIX "scene collection change completed after all");
	}

	// OBS never calls the load callback for a collection with no file, so `config` still holds the previous
	// collection's settings. Only `enabled` follows the user across collections.
	if (!m_loadCallbackSeen)
	{
		const bool enabled = config.enabled;

		resetConfigToDefaults();
		config.enabled = enabled;

		if (transitions)
			transitions->rebuild(config);
	}

	// The save callback has already applied this collection's settings to `config` during load, defaults
	// included, so `enabled` can differ from the collection we came from and the docks have to follow it.
	syncDocksToEnabled();

	ensureCanvas();
	refreshSceneUi();

	if (m_restartOutputAfterCollectionChange)
	{
		m_restartOutputAfterCollectionChange = false;
		startStream();
	}
}

void SlDualController::onExit()
{
	if (m_exitCleanupDone)
		return;
	m_exitCleanupDone = true;
	m_collectionChangePending = false;

	unhookMainChannel();
	disconnectMainStreamSignals();

	// Full teardown while the frontend is still alive (the collection was already saved: SaveProjectNow runs before OBS_FRONTEND_EVENT_EXIT).
	// Holding canvas/scene refs into obs_module_unload extends libobs object lifetimes past the frontend's own teardown; release now,
	//	like the frontend does. shutdown() remains a safe no-op fallback.
	if (output)
	{
		output->hardStop();
		output.reset();
	}

	removeDocks();

	if (canvas)
	{
		canvas->destroy();
		canvas.reset();
	}

	if (transitions)
		transitions.reset();
}

void SlDualController::onOutputState(SlDualStreamState state, const std::string &msg)
{
	// These are queued to the UI thread, so one can arrive after the output it describes has been
	// stopped or replaced: a Live queued just before hardStop() would otherwise land on top of the
	// Idle that followed it and leave the dock contradicting the output. The output's own atomic
	// state is the authority - anything disagreeing with it is stale, and the notification for
	// whatever state won is already queued behind this one.
	if (!output || output->state() != state)
		return;

	if (dock)
		dock->setStreamState(state, msg);
}

/**
* Persistence
*/

void SlDualController::onSaveLoad(obs_data_t *saveData, bool saving)
{
	if (saving)
	{
		obs_data_t *data = buildSaveData();
		obs_data_set_obj(saveData, kSaveKey, data);
		obs_data_release(data);
	}
	else
	{
		m_loadCallbackSeen = true;

		obs_data_t *data = obs_data_get_obj(saveData, kSaveKey);

		if (data)
		{
			applyLoadedData(data);
			obs_data_release(data);
		}
		else
		{
			// These settings belong to the collection, so a collection that carries none gets the
			// defaults - not whatever the previous one left in `config`, which would then be written
			// into this collection's file at the next save.
			resetConfigToDefaults();

			if (transitions)
				transitions->rebuild(config);
		}
	}
}

void SlDualController::resetConfigToDefaults()
{
	SlDualConfig defaults;
	defaults.server = std::move(config.server);
	defaults.key = std::move(config.key);
	defaults.useAuth = config.useAuth;
	defaults.authUsername = std::move(config.authUsername);
	defaults.authPassword = std::move(config.authPassword);
	config = std::move(defaults);
}

static const char *kProfileSection = "SlDualOutput";

void SlDualController::loadProfileDestination()
{
	config_t *profile = obs_frontend_get_profile_config();

	if (!profile)
		return;

	auto get = [profile](const char *name) {
		const char *value = config_get_string(profile, kProfileSection, name);
		return std::string(value ? value : "");
	};

	config.server = get("Server");
	config.key = get("Key");
	config.useAuth = config_get_bool(profile, kProfileSection, "UseAuth");
	config.authUsername = get("AuthUsername");
	config.authPassword = get("AuthPassword");
}

void SlDualController::saveProfileDestination() const
{
	config_t *profile = obs_frontend_get_profile_config();

	if (!profile)
		return;

	config_set_string(profile, kProfileSection, "Server", config.server.c_str());
	config_set_string(profile, kProfileSection, "Key", config.key.c_str());
	config_set_bool(profile, kProfileSection, "UseAuth", config.useAuth);
	config_set_string(profile, kProfileSection, "AuthUsername", config.authUsername.c_str());
	config_set_string(profile, kProfileSection, "AuthPassword", config.authPassword.c_str());
	config_save(profile);
}

obs_data_t *SlDualController::buildSaveData() const
{
	obs_data_t *d = obs_data_create();
	obs_data_set_int(d, "version", 6);
	obs_data_set_int(d, "canvas_width", config.canvasWidth);
	obs_data_set_int(d, "canvas_height", config.canvasHeight);
	obs_data_set_string(d, "active_scene", config.activeScene.c_str());

	obs_data_array_t *order = obs_data_array_create();

	for (const std::string &name : config.sceneOrder)
	{
		obs_data_t *entry = obs_data_create();
		obs_data_set_string(entry, "name", name.c_str());
		obs_data_array_push_back(order, entry);
		obs_data_release(entry);
	}

	obs_data_set_array(d, "scene_order", order);
	obs_data_array_release(order);

	obs_data_array_t *links = obs_data_array_create();

	for (const auto &[mainUuid, verticalUuid] : config.sceneLinks)
	{
		obs_data_t *entry = obs_data_create();
		obs_data_set_string(entry, "main_uuid", mainUuid.c_str());
		obs_data_set_string(entry, "vertical_uuid", verticalUuid.c_str());
		obs_data_array_push_back(links, entry);
		obs_data_release(entry);
	}

	obs_data_set_array(d, "scene_links", links);
	obs_data_array_release(links);

	obs_data_set_string(d, "transition", config.transitionName.c_str());
	obs_data_set_int(d, "transition_duration", config.transitionDurationMs);

	obs_data_array_t *customs = obs_data_array_create();
	std::vector<SlDualTransitionInfo> infos = transitions ? transitions->customInfos() : config.customTransitions;

	for (const SlDualTransitionInfo &info : infos)
	{
		obs_data_t *entry = obs_data_create();
		obs_data_set_string(entry, "id", info.id.c_str());
		obs_data_set_string(entry, "name", info.name.c_str());
		obs_data_set_string(entry, "settings", info.settingsJson.c_str());
		obs_data_array_push_back(customs, entry);
		obs_data_release(entry);
	}

	obs_data_set_array(d, "custom_transitions", customs);
	obs_data_array_release(customs);
	obs_data_set_bool(d, "seeded", config.seeded);
	obs_data_set_string(d, "encoder_id", config.encoderId.c_str());
	obs_data_set_int(d, "video_bitrate", config.videoBitrateKbps);
	obs_data_set_int(d, "audio_bitrate", config.audioBitrateKbps);
	obs_data_set_int(d, "audio_track", config.audioTrack);
	obs_data_set_bool(d, "auto_start", config.autoStart);
	obs_data_set_string(d, "output_mode", slDualOutputModeToString(config.outputMode));
	obs_data_set_bool(d, "enabled", config.enabled);
	return d;
}

void SlDualController::applyLoadedData(obs_data_t *d)
{
	// The loaded object is the whole truth for this collection: start from the defaults so an older
	// save's missing keys come back as defaults rather than as the previously loaded collection's values.
	resetConfigToDefaults();

	// Absent keys fall back to the defaults set above.
	obs_data_set_default_int(d, "canvas_width", config.canvasWidth);
	obs_data_set_default_int(d, "canvas_height", config.canvasHeight);
	obs_data_set_default_string(d, "active_scene", config.activeScene.c_str());
	obs_data_set_default_bool(d, "seeded", config.seeded);
	obs_data_set_default_string(d, "encoder_id", config.encoderId.c_str());
	obs_data_set_default_int(d, "video_bitrate", config.videoBitrateKbps);
	obs_data_set_default_int(d, "audio_bitrate", config.audioBitrateKbps);
	obs_data_set_default_int(d, "audio_track", config.audioTrack);
	obs_data_set_default_bool(d, "auto_start", config.autoStart);
	obs_data_set_default_string(d, "output_mode", slDualOutputModeToString(config.outputMode));
	obs_data_set_default_bool(d, "enabled", config.enabled);

	config.canvasWidth = (uint32_t)obs_data_get_int(d, "canvas_width");
	config.canvasHeight = (uint32_t)obs_data_get_int(d, "canvas_height");
	config.activeScene = obs_data_get_string(d, "active_scene");

	// Absent (pre-v3 saves): keep whatever order is already known.
	obs_data_array_t *order = obs_data_get_array(d, "scene_order");

	if (order)
	{
		config.sceneOrder.clear();
		size_t n = obs_data_array_count(order);

		for (size_t i = 0; i < n; i++)
		{
			obs_data_t *entry = obs_data_array_item(order, i);
			const char *name = obs_data_get_string(entry, "name");

			if (name && *name)
				config.sceneOrder.push_back(name);
			obs_data_release(entry);
		}

		obs_data_array_release(order);
	}

	// Absent (pre-v6 saves): no links.
	obs_data_array_t *links = obs_data_get_array(d, "scene_links");

	if (links)
	{
		size_t count = obs_data_array_count(links);

		for (size_t i = 0; i < count; i++)
		{
			obs_data_t *entry = obs_data_array_item(links, i);
			const char *mainUuid = obs_data_get_string(entry, "main_uuid");
			const char *verticalUuid = obs_data_get_string(entry, "vertical_uuid");

			if (mainUuid && *mainUuid && verticalUuid && *verticalUuid)
				config.sceneLinks[mainUuid] = verticalUuid;
			obs_data_release(entry);
		}

		obs_data_array_release(links);
	}

	obs_data_set_default_string(d, "transition", config.transitionName.c_str());
	obs_data_set_default_int(d, "transition_duration", config.transitionDurationMs);
	config.transitionName = obs_data_get_string(d, "transition");
	config.transitionDurationMs = (int)obs_data_get_int(d, "transition_duration");

	// Cleared when absent: a save without the key means no custom instances existed.
	config.customTransitions.clear();
	obs_data_array_t *customs = obs_data_get_array(d, "custom_transitions");

	if (customs)
	{
		size_t count = obs_data_array_count(customs);

		for (size_t i = 0; i < count; i++)
		{
			obs_data_t *entry = obs_data_array_item(customs, i);
			SlDualTransitionInfo info;
			info.id = obs_data_get_string(entry, "id");
			info.name = obs_data_get_string(entry, "name");
			info.settingsJson = obs_data_get_string(entry, "settings");

			if (!info.id.empty() && !info.name.empty())
				config.customTransitions.push_back(info);
			obs_data_release(entry);
		}

		obs_data_array_release(customs);
	}

	if (transitions)
		transitions->rebuild(config);

	config.seeded = obs_data_get_bool(d, "seeded");
	config.encoderId = obs_data_get_string(d, "encoder_id");
	config.videoBitrateKbps = (int)obs_data_get_int(d, "video_bitrate");
	config.audioBitrateKbps = (int)obs_data_get_int(d, "audio_bitrate");
	config.audioTrack = (int)obs_data_get_int(d, "audio_track");
	config.autoStart = obs_data_get_bool(d, "auto_start");
	config.outputMode = slDualOutputModeFromString(obs_data_get_string(d, "output_mode"));
	config.enabled = obs_data_get_bool(d, "enabled");
}

void SlDualController::restoreFromCollectionFile()
{
	// The save callback's load side only fires for collections loaded while registered. initialize() may run long after the current collection loaded, so read our key straight from the collection file once.
	char *collectionName = obs_frontend_get_current_scene_collection();

	if (!collectionName)
		return;

	char scenesDir[512];

	if (os_get_config_path(scenesDir, sizeof(scenesDir), "obs-studio/basic/scenes") <= 0)
	{
		bfree(collectionName);
		return;
	}

	try
	{
		std::filesystem::path dir = std::filesystem::u8path(scenesDir);

		for (const auto &entry : std::filesystem::directory_iterator(dir))
		{
			if (!entry.is_regular_file() || entry.path().extension() != L".json")
				continue;

			const auto utf8Path = entry.path().u8string();
			const std::string filepath(utf8Path.begin(), utf8Path.end());
			obs_data_t *root = obs_data_create_from_json_file(filepath.c_str());

			if (!root)
				continue;

			const char *name = obs_data_get_string(root, "name");
			bool match = name && strcmp(name, collectionName) == 0;

			if (match)
			{
				obs_data_t *ours = obs_data_get_obj(root, kSaveKey);

				if (ours)
				{
					applyLoadedData(ours);
					obs_data_release(ours);
					blog(LOG_INFO, SL_DUAL_LOG_PREFIX "restored settings from collection '%s'", name);
				}
			}

			obs_data_release(root);

			if (match)
				break;
		}
	}
	catch (const std::exception &e)
	{
		blog(LOG_WARNING, SL_DUAL_LOG_PREFIX "scene collection scan failed: %s", e.what());
	}

	bfree(collectionName);
}

/**
* Docks
*/

void SlDualController::createDocks()
{
	if (dock)
		return;

	dock = new SlDualDock(*this);

	if (!obs_frontend_add_dock_by_id(kPreviewDockId, "Vertical", dock))
	{
		blog(LOG_ERROR, SL_DUAL_LOG_PREFIX "failed to add preview dock");
		delete dock;
		dock = nullptr;
		return;
	}

	setUpDockFrame(dockFrame(kPreviewDockId), kPreviewDockId);

	scenesDock = new SlDualScenesDock(*this);

	if (!obs_frontend_add_dock_by_id(kScenesDockId, "Vertical Scenes", scenesDock))
	{
		blog(LOG_ERROR, SL_DUAL_LOG_PREFIX "failed to add scenes dock");
		delete scenesDock;
		scenesDock = nullptr;
	}
	else
		setUpDockFrame(dockFrame(kScenesDockId), kScenesDockId);

	sourcesDock = new SlDualSourcesDock(*this, dock->preview());

	if (!obs_frontend_add_dock_by_id(kSourcesDockId, "Vertical Sources", sourcesDock))
	{
		blog(LOG_ERROR, SL_DUAL_LOG_PREFIX "failed to add sources dock");
		delete sourcesDock;
		sourcesDock = nullptr;
	}
	else
		setUpDockFrame(dockFrame(kSourcesDockId), kSourcesDockId);

	transitionsDock = new SlDualTransitionsDock(*this);

	if (!obs_frontend_add_dock_by_id(kTransitionsDockId, "Vertical Transitions", transitionsDock))
	{
		blog(LOG_ERROR, SL_DUAL_LOG_PREFIX "failed to add transitions dock");
		delete transitionsDock;
		transitionsDock = nullptr;
	}
	else
		setUpDockFrame(dockFrame(kTransitionsDockId), kTransitionsDockId);
}

void SlDualController::setUpDockFrame(QDockWidget *frame, const char *id)
{
	if (!frame)
		return;

	if (!m_frontendLoaded)
	{
		// Qt restores a dock saved docked-after-its-X with close() alone, so one OBS added floating would stay floating.
		// The size is what Reset Docks floats a never laid out dock at; real placement waits for FINISHED_LOADING.
		frame->resize(defaultDockSize(frame->objectName()));
		frame->setFloating(false);
	}
	else if (!static_cast<QMainWindow *>(obs_frontend_get_main_window())->restoreDockWidget(frame))
	{
		placeAtDefault(frame);
	}

	// Out-of-band shows while disabled (the web UI, DockState, Reset Docks) are hidden again and remembered.
	QObject::connect(frame, &QDockWidget::visibilityChanged, frame, [this, frame, id](bool visible) {
		if (!visible || !m_docksHidden || !m_frontendLoaded)
			return;

		QTimer::singleShot(0, frame, [this, frame, id]() {
			if (!m_docksHidden || frame->isHidden())
				return;

			std::vector<std::string> ids = rememberedDockIds();

			if (std::find(ids.begin(), ids.end(), id) == ids.end())
				ids.push_back(id);

			storeRememberedDockIds(ids);
			frame->setVisible(false);
		});
	});
}

void SlDualController::syncDocksToEnabled()
{
	if (config.enabled)
		showDocks();
	else
		hideDocks();
}

void SlDualController::hideDocks()
{
	if (!m_docksHidden)
	{
		m_docksHidden = true;
		setDockMenuEntriesVisible(false);
		blog(LOG_INFO, SL_DUAL_LOG_PREFIX "docks hidden while disabled");
	}

	if (m_frontendLoaded)
		rememberAndHideOpenDocks();
}

void SlDualController::showDocks()
{
	if (!m_docksHidden)
		return;

	m_docksHidden = false;
	setDockMenuEntriesVisible(true);

	if (m_frontendLoaded)
		restoreRememberedDocks();
}

void SlDualController::rememberAndHideOpenDocks()
{
	// Union with what is stored: at startup a stale DockState must not wipe the set.
	std::vector<std::string> ids = rememberedDockIds();

	for (const char *id : kDockIds)
	{
		QDockWidget *frame = dockFrame(id);

		// isHidden, not isVisible: a background tab is not visible but is open.
		if (!frame || frame->isHidden())
			continue;

		if (std::find(ids.begin(), ids.end(), id) == ids.end())
			ids.push_back(id);

		// Not close(): that makes OBSDock warn about closing docks.
		frame->setVisible(false);
	}

	storeRememberedDockIds(ids);
}

void SlDualController::restoreRememberedDocks()
{
	for (const std::string &id : rememberedDockIds())
	{
		if (QDockWidget *frame = dockFrame(id.c_str()))
			frame->setVisible(true);
	}

	storeRememberedDockIds({});
}

void SlDualController::setDockMenuEntriesVisible(bool visible)
{
	for (const char *id : kDockIds)
	{
		if (QDockWidget *frame = dockFrame(id))
			frame->toggleViewAction()->setVisible(visible);
	}
}

void SlDualController::removeDocks()
{
	if (transitionsDock)
	{
		obs_frontend_remove_dock(kTransitionsDockId);
		transitionsDock = nullptr;
	}

	// The frontend deletes each widget on remove; drop the sources dock first, it borrows the preview.
	if (sourcesDock)
	{
		obs_frontend_remove_dock(kSourcesDockId);
		sourcesDock = nullptr;
	}

	if (scenesDock)
	{
		obs_frontend_remove_dock(kScenesDockId);
		scenesDock = nullptr;
	}

	if (dock)
	{
		obs_frontend_remove_dock(kPreviewDockId);
		dock = nullptr;
	}
}

void SlDualController::refreshSceneUi()
{
	if (scenesDock)
		scenesDock->refresh();

	if (sourcesDock)
		sourcesDock->refreshBinding();

	refreshTransitionUi();
}

void SlDualController::refreshTransitionUi()
{
	if (transitionsDock)
		transitionsDock->refresh();
}
