#pragma once

// Module-internal.
// Owns the dual-output state and logic: canvas, stream output, docks, persistence, frontend event handling.
// The SlDualOutput facade creates one of these in initialize() and destroys it in shutdown().

#include "SlDualConfig.hpp"
#include "SlDualOutput.hpp"

#include <obs.h>
#include <obs-frontend-api.h>

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

class SlDualCanvas;
class SlDualStreamOutput;
class SlDualTransitions;
class SlDualDock;
class SlDualScenesDock;
class SlDualSourcesDock;
class SlDualTransitionsDock;
class QDockWidget;
class QSignalMapper;
enum class SlDualStreamState;

struct SlDualMainSceneLinkInfo
{
	std::string mainName;
	std::string mainUuid;
	std::string verticalName;
};

class SlDualController
{
public: // lifecycle (called by the facade)
	// defined out of line: members are incomplete types here
	SlDualController();
	~SlDualController();

	SlDualController(const SlDualController &) = delete;
	SlDualController &operator=(const SlDualController &) = delete;

	bool init();
	void shutdown();

public: // actions, UI thread (dock / editor / settings dialog)
	// True when the output was accepted, which includes one that was already running. False when
	// the canvas, config or output mode refused it, or the output itself did.
	bool startStream();
	void stopStream();

	// Anything other than Idle. Deliberately not obs_output_active(), which is false while the
	// output is starting, reconnecting or stopping, and false for one that failed to connect - it
	// answers "is it carrying data", where every caller here means "is it in use".
	bool streamBusy() const;

	// The same question for OBS's own stream: preparing, starting or live. obs_frontend_streaming_active()
	// alone is false until the output's start signal, after OBS has already read MultitrackExtraCanvas.
	bool mainStreamBusy() const;

	// UI thread. Both re-read OBS's output handler identity, which only changes when OBS rebuilds its outputs.
	SlDualEbState ebState();
	void refreshEbMirror();

	// The canvas cannot be resized while our output or, in enhanced_broadcasting mode, the main stream is encoding it.
	bool canvasSizeLocked() const;

	void applySettings(const SlDualConfig &next);

	void sceneSetActive(const std::string &name);
	bool sceneCreate(const std::string &name);
	void sceneRemoveActive();
	bool sceneRemove(const std::string &name);
	bool sceneRename(const std::string &oldName, const std::string &newName);

	// A vertical scene picked in the scenes dock: activates it, then moves main to its first linked scene.
	// API and link-follow switches use sceneSetActive and never move main.
	void sceneSelectByUser(const std::string &name);

	// An empty vertical name removes the link. Linking the scene on program follows it at once; unlinking never switches.
	SlDualSceneLinkResult setSceneLink(const std::string &mainName, const std::string &verticalName);
	std::vector<SlDualResolvedSceneLink> resolvedSceneLinks() const;

	// Every live main scene in the main Scenes dock order, with the vertical scene it is linked to (empty if none). UI thread.
	std::vector<SlDualMainSceneLinkInfo> mainSceneLinkInfo() const;

	// Gates the docks and streaming; the canvas stays registered so its scenes persist.
	// False when a disable is refused because an enhanced-broadcasting main stream is carrying the canvas.
	bool setEnabled(bool enabled);

	// False when the main OBS stream is live, since the switch cannot take effect until it stops.
	bool setOutputMode(SlDualOutputMode mode);

	void transitionSelect(const std::string &name);
	void transitionSetDuration(int ms);
	bool transitionAdd(const std::string &typeId, const std::string &name);
	void transitionRemoveSelected();

public: // state shared with the docks, editor and source list
	SlDualConfig config;
	std::unique_ptr<SlDualCanvas> canvas;
	std::unique_ptr<SlDualStreamOutput> output;
	std::unique_ptr<SlDualTransitions> transitions;

	// True while a scene collection change is known not to have completed; see onCollectionCleanup.
	bool collectionClearFailed = false;

	// owned by the frontend once added
	SlDualDock *dock = nullptr;
	SlDualScenesDock *scenesDock = nullptr;
	SlDualSourcesDock *sourcesDock = nullptr;
	SlDualTransitionsDock *transitionsDock = nullptr;

public: // frontend events (invoked by the registered callbacks)
	void onFrontendEvent(enum obs_frontend_event event);
	void onSaveLoad(obs_data_t *saveData, bool saving);
	void onOutputState(SlDualStreamState state, const std::string &msg);

private: // event details
	void onCollectionChanging();
	void onCollectionCleanup();
	void onCollectionChanged();
	void onExit();

	void scheduleCollectionChangeCheck(unsigned serial);
	void checkCollectionChange(unsigned serial);

	// (Re)creates/adopts the canvas and applies current config to it.
	// Safe to call repeatedly; used at init, FINISHED_LOADING and collection changes, since the frontend owns canvas lifetime per collection.
	void ensureCanvas();

	// Tells the facade's callback when availability or its error changed since the last call, so repeated settle points stay quiet.
	void publishAvailability(const std::string &error = {});

private: // main stream attempt
	// OBSBasic's StreamingPreparing / StreamingStopped(bool) are Qt signals the frontend API does not expose.
	void connectMainStreamSignals();
	void disconnectMainStreamSignals();
	void onMainStreamPreparing();
	void onMainStreamStopped();

	// At STREAMING_STARTING: which route OBS took and whether it carries our canvas.
	void recordMainStreamRoute();

private: // scene links
	// Deferred and deduped on the on-air main scene: SCENE_CHANGED fires for every transition stop, and for forced
	// switches before channel 0 has settled.
	void onProgramSceneChanged();

	// UI thread. The start path follows the destination captured when the transition began; the stop path reads the settled channel.
	void onMainTransitionStarted(const std::string &destUuid, const std::string &destName);
	void onMainTransitionStopped();

	// Maps a captured scene to its public main scene UUID; empty if there is none.
	std::string resolveMainSceneUuid(const std::string &uuid, const std::string &name) const;

	// Resolves a captured scene to its public main scene and follows its link, once per change of on-air scene.
	void followOnAirScene(const std::string &uuid, const std::string &name, const char *trigger);

	// Switches the vertical canvas to the scene linked to the main scene, if there is one and it is not already active.
	void followSceneLink(const std::string &mainUuid, const char *trigger);

	// Main preview in studio mode, program otherwise: the first main scene linked to the vertical scene, unless the
	// scene that would change is already linked to it.
	void switchMainToLinkedScene(const std::string &verticalName);
	std::string linkedVerticalName(const std::string &mainUuid) const;
	void pruneSceneLinks();

	// What main is showing: channel 0's active source, which in studio mode is not the frontend's program scene
	// while a take is rejected or a fade from black is pending. Empty when nothing resolves to a main scene.
	std::string currentOnAirUuid() const;

	// The main canvas's channel 0 transition is hooked, since frontend transitions are private and never reach the global signals.
	void hookMainChannel();
	void unhookMainChannel();

	// m_mainTransitionMutex held.
	void rehookMainTransition(obs_source_t *transition);

	static void onMainChannelChange(void *data, calldata_t *params);
	static void onMainTransitionStart(void *data, calldata_t *params);
	static void onMainTransitionStop(void *data, calldata_t *params);

private: // persistence (scene collection, key "sl-dual-output")
	obs_data_t *buildSaveData() const;
	void applyLoadedData(obs_data_t *data);
	void restoreFromCollectionFile();

	// Every load starts here: the settings are per collection, so nothing may survive from the last one.
	// The stream destination is not a collection setting and is kept.
	void resetConfigToDefaults();

	// Server and credentials live in the profile, like OBS's own service.json.
	void loadProfileDestination();
	void saveProfileDestination() const;

private: // docks
	void createDocks();
	void removeDocks();

	// Disabled docks stay alive but hidden, so OBS keeps their place in the layout; the open ones are remembered in the user config.
	void hideDocks();
	void showDocks();
	void syncDocksToEnabled();
	void rememberAndHideOpenDocks();
	void restoreRememberedDocks();
	void setDockMenuEntriesVisible(bool visible);
	void setUpDockFrame(QDockWidget *frame, const char *id);

	// Refreshes the scenes dock and rebinds the sources dock after any scene set/canvas change.
	void refreshSceneUi();
	void refreshTransitionUi();

	// Applies the selected transition and duration to the canvas channel.
	void applyTransition();

	// Hands the canvas UUID to OBS's multitrack path, or clears it. Read live at stream start, so no restart is needed.
	void applyOutputModeSetting();

	// Clears the multitrack claim if it still points at the current canvas, which is about to go away.
	void releaseMultitrackClaim();

private:
	bool m_callbacksRegistered = false;
	bool m_exitCleanupDone = false;
	bool m_docksHidden = false;
	// DockState is applied only after the frontend has finished loading; until then docks are only flagged.
	bool m_frontendLoaded = false;
	bool m_restartOutputAfterCollectionChange = false;
	bool m_collectionChangePending = false;
	unsigned m_collectionChangeSerial = 0;
	// Cleared at CLEANUP, set by the load callback; still clear at CHANGED means the collection had no file.
	bool m_loadCallbackSeen = true;
	// Set from STREAMING_STARTING and cleared at STOPPED, covering the window obs_frontend_streaming_active() misses.
	bool m_mainStreamStarting = false;
	bool m_publishedAvailable = false;
	std::string m_publishedError;
	// Set from StreamingPreparing, which fires before OBS reads the canvas claim and the GoLive request goes out.
	bool m_mainStreamPreparing = false;
	enum class MainRoute
	{
		None,
		Multitrack,
		Single
	};
	MainRoute m_mainRoute = MainRoute::None;
	bool m_verticalInMainStream = false;
	std::unique_ptr<QSignalMapper> m_preparingSignal;
	std::unique_ptr<QSignalMapper> m_stoppedSignal;
	// The recording output stands in for OBS's output handler: only a rebuild replaces it.
	obs_weak_output_t *m_ebHandler = nullptr;
	bool m_ebWillAttempt = false;
	std::string m_lastOnAirUuid;
	// Private studio-mode copy UUID -> public scene UUID, so a renamed original still resolves.
	mutable std::unordered_map<std::string, std::string> m_privateScenePublicUuid;
	bool m_mainChannelHooked = false;
	std::mutex m_mainTransitionMutex;
	obs_weak_source_t *m_hookedMainTransition = nullptr;
};
