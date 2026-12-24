#pragma once

#include "SlDualConfig.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

class SlDualController;

struct SlDualResolvedSceneLink
{
	std::string mainName;
	std::string mainUuid;
	std::string verticalName;
	std::string verticalUuid;
};

enum class SlDualSceneLinkResult
{
	Ok,
	Unavailable,
	MainNotFound,
	VerticalNotFound,
};

// OBS's multitrack decision for the current profile and service. Works in the stub build too.
struct SlDualEbDecision
{
	// The raw EnableMultitrackVideo flag.
	bool profileEnabled = false;
	// Whether OBS would build its multitrack output now: the rule differs in 31.1.x, 32.0.0 and 32.0.1+.
	bool willBuild = false;
	// Whether a multitrack start could get a configuration for the current service.
	bool served = false;
};

SlDualEbDecision slDualEbDecision();

struct SlDualEbState
{
	// OBS's output handler was built to try multitrack, as of when it was built.
	bool willAttempt = false;
	// The profile or service changed since the handler was built, so a start would behave differently.
	bool needsRebuild = false;
	// Our canvas is the profile's multitrack extra canvas.
	bool canvasClaimed = false;
	// "idle" | "preparing" | "multitrack" | "single", or "unknown" in a stub build
	std::string mainStream = "idle";
	// The main stream's multitrack output is encoding our canvas.
	bool verticalInMainStream = false;
};

// Forward declared rather than pulled from obs.h: below the canvas API floor obs.h has no obs_canvas_t at all,
//	and this header still has to compile there for the stub build. Identical to obs_canvas_t where it does exist.
struct obs_canvas;

// Dual output subsystem.
// Compiled into sl-browser-plugin; this is the only header the rest of the plugin needs.
//
// Lifecycle is two calls:
//   SlDualOutput::instance().initialize();  // obs_module_post_load or later
//   SlDualOutput::instance().shutdown();    // obs_module_unload
//
// initialize() is idempotent, has no effect until called, may be called from any thread (marshals itself to the Qt main thread),
//	and may be called late in the session. shutdown() is safe to call whether or not initialize() ever ran.
//
// The rest is the control surface the JS API drives (PluginJsHandler). Every one of those is UI-thread only and
//	returns false / empty when available() is false, so callers never need to know whether the subsystem is up.
// Everything else lives in SlDualController, which stays module-internal.
class SlDualOutput
{
public:
	static SlDualOutput &instance();

	void initialize();
	void shutdown();

	// Called on the UI thread whenever available() changes, with the reason when an attach failed. Set it before initialize(), which attaches.
	void setAvailabilityCallback(std::function<void(bool available, const std::string &error)> callback);

public: // control surface, UI thread only
	// False in a stub build, before initialize(), and while the canvas is detached (scene collection loading/switching).
	bool available() const;

	// True while a scene collection change is known not to have completed, so OBS kept saving disabled.
	bool collectionClearFailed() const;

	// Borrowed, null when unavailable. Enough on its own to resolve scenes in the canvas's namespace.
	struct obs_canvas *canvas() const;

	bool sceneCreate(const std::string &name);
	bool sceneRemove(const std::string &name);
	bool sceneSetActive(const std::string &name);
	std::string activeSceneName() const;
	std::vector<std::string> sceneNames() const;

	// An empty vertical name removes the main scene's link. Linking the scene on program switches the vertical canvas at once.
	SlDualSceneLinkResult setSceneLink(const std::string &mainName, const std::string &verticalName);

	// Links whose two scenes both still exist.
	std::vector<SlDualResolvedSceneLink> sceneLinks() const;

	SlDualConfig config() const;
	bool applyConfig(const SlDualConfig &next);

	bool setEnabled(bool enabled);
	bool setOutputMode(SlDualOutputMode mode);

	// True while a resize would be refused: our output is in use, or the main stream is carrying the canvas.
	bool canvasSizeLocked() const;

	// The main OBS stream is preparing, starting or live. A stub build only sees it live.
	bool mainStreamBusy() const;

	SlDualEbState ebState();

	// Call before the service changes, so a handler OBS rebuilt meanwhile is judged by the service it was built with.
	void refreshEbMirror();

	bool startStream();
	bool stopStream();

	// "idle" | "starting" | "live" | "reconnecting" | "stopping"
	std::string streamState() const;

private:
	SlDualOutput();
	~SlDualOutput();
	SlDualOutput(const SlDualOutput &) = delete;
	SlDualOutput &operator=(const SlDualOutput &) = delete;

	// its output-state callback re-enters via instance()
	friend class SlDualController;

	void notifyAvailability(bool available, const std::string &error);

	std::function<void(bool, const std::string &)> m_availabilityCallback;
	std::unique_ptr<SlDualController> m_controller;
};
