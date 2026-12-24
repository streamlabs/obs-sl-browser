#pragma once

#include <string>
#include <map>

class JavascriptApi
{
public:
	// The largest json reply the plugin sends the browser; the browser server accepts this plus framing.
	static constexpr size_t kMaxReplyBytes = 32 * 1024 * 1024;

	enum JSFuncs
	{
		JS_INVALID = 0,
		JS_DOCK_EXECUTEJAVASCRIPT,
		JS_DOCK_SETURL,
		JS_QUERY_DOCKS,
		JS_DOWNLOAD_ZIP,
		JS_DOWNLOAD_FILE,
		JS_INSTALL_FONT,
		JS_READ_FILE,
		JS_DELETE_FILES,
		JS_DROP_FOLDER,
		JS_QUERY_DOWNLOADS_FOLDER,
		JS_GET_LOGS_REPORT_STRING,
		JS_OBS_SOURCE_CREATE,
		JS_OBS_SOURCE_DESTROY,
		JS_DOCK_SETAREA,
		JS_DOCK_RESIZE,
		JS_DOCK_SWAP,
		JS_DOCK_NEW_BROWSER_DOCK,
		JS_GET_MAIN_WINDOW_GEOMETRY,
		JS_TOGGLE_USER_INPUT,
		JS_TOGGLE_DOCK_VISIBILITY,
		JS_DESTROY_DOCK,
		JS_DOCK_RENAME,
		JS_DOCK_SETTITLE,
		JS_SET_STREAMSETTINGS,
		JS_GET_STREAMSETTINGS,
		JS_START_WEBSERVER,
		JS_STOP_WEBSERVER,
		JS_LAUNCH_OS_BROWSER_URL,
		JS_GET_AUTH_TOKEN,
		JS_SOURCE_FILTER_ADD,
		JS_SOURCE_FILTER_REMOVE,
		JS_CLEAR_AUTH_TOKEN,
		JS_SET_CURRENT_SCENE,
		JS_GET_CURRENT_SCENE,
		JS_CREATE_SCENE,
		JS_SCENE_ADD,
		JS_SCENE_GET_SOURCES,
		JS_QUERY_ALL_SOURCES,
		JS_QUERY_SCENES,
		JS_SOURCE_GET_PROPERTIES,
		JS_SOURCE_GET_SETTINGS,
		JS_SOURCE_SET_SETTINGS,
		JS_GET_SCENE_COLLECTIONS,
		JS_GET_CURRENT_SCENE_COLLECTION,
		JS_SET_CURRENT_SCENE_COLLECTION,
		JS_ADD_SCENE_COLLECTION,		
		JS_SET_SCENEITEM_POS,
		JS_SET_SCENEITEM_ROT,
		JS_SET_SCENEITEM_VISIBILITY,
		JS_SET_SCENEITEM_CROP,
		JS_SET_SCENEITEM_SCALE_FILTER,
		JS_SET_SCENEITEM_BLENDING_MODE,
		JS_SET_SCENEITEM_BLENDING_METHOD,
		JS_SET_SCALE,				
		JS_GET_SCENEITEM_POS,
		JS_GET_SCENEITEM_ROT,
		JS_GET_SCENEITEM_CROP,
		JS_GET_SCENEITEM_SCALE_FILTER,
		JS_GET_SCENEITEM_BLENDING_MODE,
		JS_GET_SCENEITEM_BLENDING_METHOD,
		JS_GET_SCALE,
		JS_GET_SOURCE_DIMENSIONS,
		JS_GET_CANVAS_DIMENSIONS,
		JS_BROWSER_RESIZE_BROWSER,
		JS_OBS_BRING_FRONT,
		JS_BROWSER_BRING_FRONT,
		JS_BROWSER_SET_WINDOW_POSITION,
		JS_OBS_TOGGLE_HIDE_SELF,
		JS_BROWSER_SET_ALLOW_HIDE_BROWSER,
		JS_OBS_ADD_TRANSITION,
		JS_OBS_SET_CURRENT_TRANSITION,
		JS_OBS_REMOVE_TRANSITION,
		JS_GET_IS_OBS_STREAMING,
		JS_TRANSITION_GET_SETTINGS,
		JS_TRANSITION_SET_SETTINGS,
		JS_ENUM_SCENES,
		JS_RESTART_OBS,
		JS_SL_VERSION_INFO,
		JS_SAVE_SL_BROWSER_DOCKS,
		JS_QT_SET_JS_ON_CLICK_STREAM,
		JS_QT_INVOKE_CLICK_ON_STREAM_BUTTON,
		JS_QT_GET_COOKIE_VALUE,
		JS_BROWSER_SET_HIDDEN_STATE,
		JS_RUN_STREAMLABS_EXE,
		JS_DUALOUTPUT_GET_STATE,
		JS_DUALOUTPUT_SET_ENABLED,
		JS_DUALOUTPUT_SET_CANVAS_SIZE,
		JS_DUALOUTPUT_SET_OUTPUT_MODE,
		JS_DUALOUTPUT_SET_STREAM_SETTINGS,
		JS_DUALOUTPUT_GET_STREAM_SETTINGS,
		JS_DUALOUTPUT_START_STREAM,
		JS_DUALOUTPUT_STOP_STREAM,
		JS_DUALOUTPUT_REMOVE_SCENE,
		JS_DUALOUTPUT_SET_SCENE_LINK,
		JS_DUALOUTPUT_GET_SCENE_LINKS,
		JS_BROWSERSOURCE_SEND_MESSAGE,
		JS_PATH_JOIN,
		JS_GET_ENV_VAR,
		JS_MKDIR,
		JS_PATH_EXISTS,
		JS_REMOVE_PATH,
		JS_MOVE_PATH,
		JS_SHA256_FILE,
		JS_WRITE_FILE,
		JS_IS_PROCESS_RUNNING,
		JS_STOP_PROCESS,
		JS_TABS_CREATE_WINDOW,
		JS_TABS_DESTROY_WINDOW,
		JS_TABS_RESIZE_WINDOW,
		JS_TABS_LOAD_URL,
		JS_TABS_EXECUTE_JS,
		JS_TABS_HIDE_WINDOW,
		JS_TABS_SHOW_WINDOW,
		JS_TABS_IS_WINDOW_HIDDEN,
		JS_TAB_SEND_STRING_TO_MAIN,
		JS_MAIN_REGISTER_MSG_RECEIVER_FROM_TABS,
		JS_MAIN_SEND_STRING_TO_TAB,
		JS_TABS_REGISTER_MSG_RECEIVER,
		JS_TABS_GET_WINDOW_CEF_IDENTIFIER,
		JS_TABS_QUERY_ALL,
		JS_TABS_SET_ICON,
		JS_TABS_SET_TITLE,
		JS_EVENTS_REGISTER_RECEIVER,
		JS_OBS_SCENE_GET_ITEMS,
		JS_OBS_SCENEITEM_REMOVE,
		JS_OBS_SCENEITEM_UPDATE,
		JS_OBS_GET_OUTPUT_STATE,
		JS_OBS_REPLAY_BUFFER_START,
		JS_OBS_REPLAY_BUFFER_STOP,
		JS_OBS_REPLAY_BUFFER_SAVE,
		JS_OBS_HOTKEY_REGISTER_FOR_APP,
		JS_OBS_HOTKEY_UNREGISTER_FOR_APP,
		JS_QT_GET_THEME,
		JS_OBS_SOURCE_UPDATE,
		JS_OBS_SOURCE_GET_INFO,
		JS_OBS_GET_AVAILABLE_SOURCE_TYPES,
		JS_OBS_STREAMING_START,
		JS_OBS_STREAMING_STOP,
		JS_OBS_RECORDING_START,
		JS_OBS_RECORDING_STOP,
		JS_OBS_RECORDING_PAUSE,
		JS_OBS_RECORDING_UNPAUSE,
		JS_OBS_GET_TRANSITIONS,
		JS_OBS_REPLAY_BUFFER_GET_SETTINGS,
		JS_OBS_REPLAY_BUFFER_SET_DURATION,
		JS_OBS_IS_LOADED,
		JS_OBS_SOURCE_CREATE_DETACHED,
		JS_OBS_SOURCE_RELEASE_DETACHED,
	};

public:
	// Sent to the main window's tabs_registerMsgReceiver function when the user closes a tab window
	static constexpr const char *kTabClosedMessage = "{\"event\":\"tabClosed\"}";

	// The only origins a tab window may load, for tabs_createWindow, tabs_loadUrl and main-frame navigation inside the tab
	static constexpr const char *kTabAllowedOrigins[] = {"https://platform-cdn.streamlabs.com"};

	// Test only: when set in the environment of the browser process, this one extra origin (scheme://host[:port]) is also allowed
	static constexpr const char *kTestTabOriginEnvVar = "SL_PLUGIN_TEST_TAB_ORIGIN";

	// Longest contextKey tabs_createWindow takes
	static constexpr size_t kMaxTabContextKeyBytes = 64;

	// How long a tab waits for its profile before tabs_createWindow answers with an error
	static constexpr int kTabProfileTimeoutMs = 10000;

	// Test only, read once by the browser process: the first replaces kTabProfileTimeoutMs, the second holds back by that many ms the profiles whose directory starts with kTestTabProfileDelayDirPrefix
	static constexpr const char *kTestTabProfileTimeoutEnvVar = "SL_PLUGIN_TEST_TAB_PROFILE_TIMEOUT_MS";
	static constexpr const char *kTestTabProfileDelayEnvVar = "SL_PLUGIN_TEST_TAB_PROFILE_DELAY_MS";
	static constexpr const char *kTestTabProfileDelayDirPrefix = "app-slt-delay-";

	// Control over the plugin/OBS side
	static const std::map<std::string, JSFuncs> &getPluginFunctionNames()
	{
		// None of the api function belows are blocking, they return immediatelly, but can accept a function as arg1 thats invoked when work is complete, which should allow await/promise structure
		static const std::map<std::string, JSFuncs> names =
		{
			/***
			* Docks
			*/

			// .(@function(arg1))
			//	Example arg1 = [{ "objectName": ".", "x": 0, "y": 0, "width": 0, "height": 0, "isSlabs": bool, "floating": bool, "url": ".", "visible": ".", "title": "." }]
			{"dock_queryAll", JS_QUERY_DOCKS},

			// .(@function(arg1), @objectName, @url)
			//	Only works on docks we've created
			{"dock_setURL", JS_DOCK_SETURL},

			// .(@function(arg1), @objectName, @jsString)
			//	Only works on docks we've created
			{"dock_executeJavascript", JS_DOCK_EXECUTEJAVASCRIPT},

			// .(@function(arg1), @objectName, @bool_visible)
			{"dock_toggleDockVisibility", JS_TOGGLE_DOCK_VISIBILITY},

			// Current release, OBS 29.1, does not have api support for destroying docks. Futurue releases will.
			// .(@objectName)
			//	Only works on docks we've created
			{"dock_destroyBrowserDock", JS_DESTROY_DOCK},

			// .(@function(arg1), @title, @url, @objectName)
			//	Creates a new browser dock, its guid is the 'objectName', title is what the user sees. Will appear in their list of docks but not as a "Browser Dock", even though it works identically as one
			//		objectName is the unique identifer of the dock
			{"dock_newBrowserDock", JS_DOCK_NEW_BROWSER_DOCK},

			// .(@function(arg1), @objectName, @int_areaMask)
			//	areaMask can be a combination of Left Right Top Bottom, ie (LeftDockWidgetArea | RightDockWidgetArea) or (TopDockWidgetArea | BottomDockWidgetArea)
			//	These are the current values from Qt
			//		LeftDockWidgetArea = 0x1,
			//		RightDockWidgetArea = 0x2,
			//		TopDockWidgetArea = 0x4,
			//		BottomDockWidgetArea = 0x8,
			//	If the dock is floating then this will set that to false and place it somewhere
			{"dock_setArea", JS_DOCK_SETAREA},

			// .(@function(arg1), @objectName, @int_width, @int_height)
			//	Calls Qt 'resize' on the dock in question with w/h
			{"dock_resize", JS_DOCK_RESIZE},

			// .(@function(arg1), @objectName1, @objectName2)
			//	Swaps the the positions of dock1 with dock2
			{"dock_swap", JS_DOCK_SWAP},

			// .(@function(arg1), @objectName, @newName)
			//	Sets a dock's objectName
			//	!! DEPRECATED !!
			//		Not functional after OBS30, deprecated on all of our versions as of Feb 2024.
			{"dock_rename", JS_DOCK_RENAME},

			// .(@function(arg1), @objectName, @newTitle)
			//	Sets a dock's windowTitle
			{"dock_setTitle", JS_DOCK_SETTITLE},

			// .(@function(arg1)
			//	This is automatically done when the user gracefully closes the program
			//	However, the program might not gracefully close, so this can be used to save to their OBS config the existence of the docks
			{"dock_saveSlabsBrowserDocks", JS_SAVE_SL_BROWSER_DOCKS},

			/***
			* Qt
			*/

			// .(@function(arg1))
			//	Returns the screen x,y and width/height of the main window
			//		Example arg1 = { "x": ".", "y": ".", "width": ".", "height": "." }
			{"qt_getMainWindowGeometry", JS_GET_MAIN_WINDOW_GEOMETRY},

			// .(@function(arg1), @str_javascriptCode)
			//	Assigns the code that will get excuted on the Browser Page whenever the Start Stream button is pressed.
			//		NOTE: You receive this message when the button is literally pressed, during a stream the button changes to "Stop Stream"
			//			Which means you are informed of clicks, not the meaning of the click
			//		NOTE: When this value is assigned to a non-null value, the Start Stream button will only execute your javascript. To actually go through with starting the stream, you msut do that.
			//			You have the ability to invoke "clicks" on that button. Therefore, if the button is ready for "Start Stream", invoking a click does that. If ready for a "Stop Stream" press, it does just that.
			//			You should be able to infer the state of button by obs functions for checking if a stream is active, etc
			//
			//	This specific function, which just assigns a value, always returns back a 'success' json, its return value not important
			{"qt_set_js_on_click_stream", JS_QT_SET_JS_ON_CLICK_STREAM},

			// .(@function(arg1))
			//	Performs a literal ->click() on that Gui object
			//		Example arg1 = {"error", "activeModalWidget"}
			//			arg1 = {"status", "success"}
			//			(the button cannot be pressed if popups are locking up the GUI)
			// 
			//	Note that the "Start Stream" button is always the same button regardless of the stream running, the GUI text changes but it's always the same object even when it swaps to "Stop Streaming"
			//
			//	NOTE: the "Start Stream" button in OBS sometimes throws a popup, and this function wont call back that popup is done
			//	obs_streaming_start and obs_streaming_stop do the same without the button's confirmations
			{"qt_click_stream_button", JS_QT_INVOKE_CLICK_ON_STREAM_BUTTON},

			// .(@function(arg1), @str_qtClassName, @str_cookieName)
			//	Returns the value of a cookie stored in a QCefWidgetInternal object, found by className
			//		Example arg1 = { "value": "." }
			{"qt_getCookieValue", JS_QT_GET_COOKIE_VALUE},

			// .(@function(arg1))
			//	Whether the main window is dark, read from its palette, and the id of the theme obs is set to ("" when it was never chosen)
			//		Example arg1 = { "isDark": true, "id": "com.obsproject.Yami.Dark" }
			//	A change is the themeChanged event of events_registerReceiver
			{"qt_getTheme", JS_QT_GET_THEME},

			/***
			* Windows
			*/

			// .(@function(arg1), @bool_enable)
			//	Disable/Enable user input to the window
			{"win_toggleUserInput", JS_TOGGLE_USER_INPUT},

			// .(@function(arg1))
			//	Launches a new OBS and terminates existing one at same time.
			{"win_restartOBS", JS_RESTART_OBS},

			/***
			* Filesystem
			*/

			// .(@function(arg1), @url, @sha256_optional)
			//	Downloads and unpacks the zip into a new folder of its own inside the streamlabs folder, returning
			//	the full paths of the files in it, in archive order. If sha256 is provided, the zip must match it.
			//	Every entry must stay inside that folder: an absolute path, a drive, '..', a ':' or a reserved
			//	device name refuses the whole archive before anything is written.
			//		Example arg1 = [{ "path": "..." },]
			//		On failure arg1 = { "error": "..." }
			{"fs_downloadZip", JS_DOWNLOAD_ZIP},

			// .(@function(arg1), @filename, @bool_hideWindow)
			//	Runs an exe that exists in the streamlabs downloads folder. The path must resolve inside
			//	that folder - either relative to it, or the absolute path fs_downloadZip returned.
			//		hideWindow (default false): the process is started with no visible window and no console.
			//		Example arg1 = { "success": true, "pid": 1234 }
			//	The pid it returns is what sys_isProcessRunning and sys_stopProcess take.
			{"fs_runSlExe", JS_RUN_STREAMLABS_EXE},
			
			// .(@function(arg1), @url, @filename)
			//	Downloads file into a folder of its own inside the streamlabs folder, returning the full path to it.
			//		filename must be a plain file name - no directories, no drive, no '..'
			//		Example arg1 = { "path": "..." }
			{"fs_downloadFile", JS_DOWNLOAD_FILE},

			// .(@function(arg1), @filepath)
			//	Performs 'AddFontResourceA' from the WinApi to the filepath in question
			{"fs_installFont", JS_INSTALL_FONT},
			
			// .(@function(arg1), @filepath)
			//	Returns the contents of a file as a string. Contents must be UTF-8 text; a file that is not, or is 1mb or larger, returns an error
			//		Example arg1 = { "contents": "..." }
			{"fs_readFile", JS_READ_FILE},

			// .(@function(arg1), @filepaths_jsonStr)
			//	Json string, array, [{ path: "..." },] paths must be relative to the streamlabs download folder, ie "/download1234/file.png"
			{"fs_deleteFiles", JS_DELETE_FILES},

			// .(@function(arg1), @path)
			//	Path must be relative to the streamlabs download folder, ie "/download1234/"
			{"fs_dropFolder", JS_DROP_FOLDER},

			// .(@function(arg1))
			//	Returns comprehensive list of everything in our downloads folder
			//		Example arg1 = [{ "path": "..." },]
			{"fs_queryDownloadsFolder", JS_QUERY_DOWNLOADS_FOLDER},

			// .(@function(arg1))
			//	Returns a string that is a combination of log files. Bytes that are not valid UTF-8 are replaced with U+FFFD
			//		Example arg1 = { "content": "up to ~8mb of text", "warning": "set when a log could not be read; content is partial" }
			{"fs_getLogsReportString", JS_GET_LOGS_REPORT_STRING},

			// .(@function(arg1), @pathA, @pathB)
			//	Joins two path segments using the OS path separator. Pure string helper, touches no files.
			//	(No containment check here by design; the operations below re-validate before touching disk.)
			//		Example arg1 = { "path": "A\\B" }
			{"fs_pathJoin", JS_PATH_JOIN},

			// .(@function(arg1), @path)
			//	Creates a directory, including any missing parent directories (like 'mkdir -p').
			//	An already-existing directory is treated as success.
			//		Example arg1 = { "success": true }
			{"fs_mkdir", JS_MKDIR},

			// .(@function(arg1), @path)
			//	Reports whether a path exists, and whether it is a directory.
			//		Example arg1 = { "exists": true, "isDirectory": false }
			{"fs_exists", JS_PATH_EXISTS},

			// .(@function(arg1), @path, @bool_recursive, @bool_force)
			//	Removes a file or directory.
			//		recursive (default false) allows removing a non-empty directory   ('rm -r')
			//		force     (default false) treats a missing path as success         ('rm -f')
			//		both true == 'rm -rf'
			//		Example arg1 = { "success": true }
			{"fs_remove", JS_REMOVE_PATH},

			// .(@function(arg1), @srcPath, @dstPath)
			//	Moves/renames a file or directory. BOTH paths must resolve inside the Streamlabs folder.
			//	Will NOT overwrite an existing destination (remove it first) so an atomic swap stays predictable.
			//	Falls back to copy+delete automatically if the move would cross volumes.
			//		Example arg1 = { "success": true }
			{"fs_move", JS_MOVE_PATH},

			// .(@function(arg1), @filepath)
			//	Returns the lowercase hex SHA-256 of a file's contents (streamed, so large files are fine).
			//		Example arg1 = { "sha256": "e3b0c442..." }
			{"fs_sha256", JS_SHA256_FILE},

			// .(@function(arg1), @filepath, @contents, @bool_append)
			//	Writes 'contents' to a file as raw bytes (exact, no newline translation) - intended for the manifest.
			//		append (default false): when false the file is created/overwritten, when true contents are appended.
			//	The parent directory must already exist (call fs_mkdir first).
			//		Example arg1 = { "success": true, "bytesWritten": 123 }
			{"fs_writeFile", JS_WRITE_FILE},

			/***
			* System
			*/

			// .(@function(arg1), @varName)
			//	Returns the value of a single environment variable, or an error if it is not set.
			//		Example arg1 = { "value": "C:\\Users\\me\\AppData\\Roaming" }
			{"sys_getEnvVar", JS_GET_ENV_VAR},

			// .(@function(arg1), @pid)
			//	Whether a process WE started (via fs_runSlExe) is still running, looked up by the pid it returned.
			{"sys_isProcessRunning", JS_IS_PROCESS_RUNNING},

			// .(@function(arg1), @pid)
			//	Stops (terminates) a process WE started via fs_runSlExe, identified by the pid it returned.
			{"sys_stopProcess", JS_STOP_PROCESS},


			/***
			* obs
			*/

			// .(@function(arg1), @id, @name, @settings_jsonStr, @hotkey_data_jsonStr)
			//	Creates an obs source, also returns back some information about the source you just created if you want it
			//	Note that 'name' is also the guid of it, duplicates can't exist
			//		Example arg1 = { "settings_jsonStr": "obs_data_get_full_json()", "audio_mixers": "obs_source_get_audio_mixers()", "deinterlace_mode": "obs_source_get_deinterlace_mode()", "deinterlace_field_order": "obs_source_get_deinterlace_field_order()" }
			{"obs_source_create", JS_OBS_SOURCE_CREATE},

			// .(@function(arg1), @id, @name, @settings_jsonStr, @appKey)
			//	Creates the input without adding it to any scene. 'id' must be one of obs_get_available_source_types, 'appKey' is required
			//	The plugin keeps it alive until its first obs_scene_add through this api (OBS's own Add Existing does not end the hold), obs_source_destroy, obs_source_release_detached for its appKey, or the end of the scene collection (a switch, or obs closing)
			//	An unplaced source is listed by obs_query_all_sources and can be written to the scene collection file by obs; after a restart it is an ordinary unused source that nothing keeps alive
			//	Error "OBS is not ready" until OBS has finished loading and while a scene collection switches
			//		Example arg1 = { "uuid": "...", "settings": "obs_data_get_json()", "audio_mixers": "obs_source_get_audio_mixers()", "deinterlace_mode": "obs_source_get_deinterlace_mode()", "deinterlace_field_order": "obs_source_get_deinterlace_field_order()" } or { "error" }
			{"obs_source_create_detached", JS_OBS_SOURCE_CREATE_DETACHED},

			// .(@function(arg1), @appKey)
			//	Stops keeping alive that app's sources made by obs_source_create_detached and not yet added to a scene. "" releases every app's
			//	Each one that is in no scene is destroyed
			//		Example arg1 = { "released": 1 }
			{"obs_source_release_detached", JS_OBS_SOURCE_RELEASE_DETACHED},

			// .(@function(arg1), name)
			//	Destroys an obs source with the name provided if it exists via obs_source_remove(name)
			//	NOTE: Can be used to destroy scenes/transition/colletions, as they are types of sources. In the case of scenes or scene colletions, obs_sceneitem_remove/obs_sceneitem_release on sources belonging to it akin to OSN scene remove
			{"obs_source_destroy", JS_OBS_SOURCE_DESTROY},

			// .(@function(arg1), @service, @protocol, @server, @bool_use_auth, @username, @password, @key, @serviceName)
			//	Revises stream settings with the provided params
			//		'service' can be "rtmp_custom" : "rtmp_common"
			//	Optional 'serviceName' is a services.json name ("Twitch"), used only with "rtmp_common"; 'server' may be "auto". An unrecognised name errors and keeps the previous service.
			//		Example arg1 = { "type": "rtmp_common", "service": "Twitch", "server": "auto", "eb_config_url_present": true, "eb_will_attempt": bool, "eb_needs_rebuild": bool }
			//		'eb_config_url_present' is true when the service advertises an Enhanced Broadcasting configuration url. 'eb_will_attempt' and 'eb_needs_rebuild' are as in dualoutput_getState, for the new service. Failure is { "error": "." }
			//	Refused with { "error": "." } while the main stream is live, starting or preparing.
			{"obs_set_stream_settings", JS_SET_STREAMSETTINGS},

			// .(@function(arg1))
			//	Returns json of service, protocol, server, bool_use_auth, username, password, key
			{"obs_get_stream_settings", JS_GET_STREAMSETTINGS},

			// .(@function(arg1), @sceneName, @canvas)
			//	Sets the program scene on the main canvas, or the rendered scene on the vertical one.
			{"obs_set_current_scene", JS_SET_CURRENT_SCENE},

			// .(@function(arg1), @canvas)
			//		Example arg1 = { "name": "." }
			{"obs_get_current_scene", JS_GET_CURRENT_SCENE},

			// .(@function(arg1), @sceneName, @canvas)
			//	Creates the scene in the target canvas's namespace, so the same name may exist on both canvases.
			{"obs_create_scene", JS_CREATE_SCENE},

			// .(@function(arg1), @sceneName, @sourceName, @canvas)
			//	Peforms literally obs_scene_add(sceneName, sourceName). A source already in the scene is refused
			//		Example arg1 = { "item": { "id": 1, "sourceName": ".", "sourceUuid": ".", ... } }, the new item as obs_scene_get_items lists it
			{"obs_scene_add", JS_SCENE_ADD},

			// .(@function(arg1), @sceneName, @canvas)
			//		Example arg1 = { "source_names": [] }
			{"obs_scene_get_sources", JS_SCENE_GET_SOURCES},

			// .(@function(arg1), @sceneName)
			//	This, obs_sceneitem_remove and obs_sceneitem_update address main-canvas scenes and groups only
			//	Every item of the scene, with the id obs_sceneitem_remove and obs_sceneitem_update take. A group's items are in its 'children'
			//	Item ids are local to their containing scene or group. For a child, pass its group's sourceName to remove or update, not the scene name used for this listing
			//		Example arg1 = { "items": [{ "id": 1, "sourceName": ".", "sourceUuid": ".", "sourceId": ".", "visible": true, "locked": false, "pos": { "x": 0.0, "y": 0.0 }, "scale": { "x": 1.0, "y": 1.0 }, "rot": 0.0, "crop": { "left": 0, "top": 0, "right": 0, "bottom": 0 }, "isGroup": false, "children": [] }] }
			{"obs_scene_get_items", JS_OBS_SCENE_GET_ITEMS},

			// .(@function(arg1), @sceneName, @int_itemId)
			//	Removes one item from the scene or group named by sceneName. For a child, sceneName is the containing group's sourceName
			//	The source stays, in any other scene using it and in obs_query_all_sources
			{"obs_sceneitem_remove", JS_OBS_SCENEITEM_REMOVE},

			// .(@function(arg1), @sceneName, @int_itemId, @patch_jsonStr)
			//	Applies the keys present in the patch together, as Streamlabs Desktop's updateSceneItem does. For a child, sceneName is the containing group's sourceName
			//		Example patch = { "visible": true, "locked": false, "transform": { "position": { "x": 0.0, "y": 0.0 }, "scale": { "x": 1.0, "y": 1.0 }, "rotation": 0.0, "crop": { "left": 0, "top": 0, "right": 0, "bottom": 0 } } }
			//		Every key is optional, as is every key of transform. The flat keys 'pos', 'scale', 'rot' and 'crop' are read when 'transform' is absent
			{"obs_sceneitem_update", JS_OBS_SCENEITEM_UPDATE},

			// .(@function(arg1), @sourceName, @patch_jsonStr)
			//	Applies the keys present in the patch. Everything is checked first, so an error means nothing was changed
			//		Example patch = { "name": ".", "muted": false, "volume": 1.0, "monitoringEnabled": true }
			//		volume is obs's multiplier, not a deflection. OBS 33 monitoring is enabled/disabled; on OBS 32 true maps to MONITOR_AND_OUTPUT and false to NONE
			//		A name already in use is an error. A rename is the sourceRenamed event, with no sourceCreated or sourceRemoved
			//		Example arg1 = {} or { "error": "." }
			{"obs_source_update", JS_OBS_SOURCE_UPDATE},

			// .(@function(arg1), @sourceName)
			//		Example arg1 = { "uuid": ".", "flags": { "audio": true, "video": false, "async": false }, "width": 0, "height": 0, "muted": false, "volume": 1.0, "monitoringEnabled": false }
			{"obs_source_get_info", JS_OBS_SOURCE_GET_INFO},

			// .(@function(arg1))
			//	The kinds of input that obs_source_create takes
			//		Example arg1 = [ { "id": "color_source_v3", "name": "Color Source" }, ... ]
			{"obs_get_available_source_types", JS_OBS_GET_AVAILABLE_SOURCE_TYPES},

			// .(@function(arg1))
			//	The state of the outputs, as of the last change obs reported. Before the first one an output is "started" or "stopped" with a "time" of ""
			//		reconnecting is true from the first retry of a lost stream until it is back or has ended, as streamingReconnect reports
			//		Example arg1 = { "streaming": { "state": ".", "time": ".", "reconnecting": false }, "recording": { "state": ".", "time": ".", "paused": false }, "replayBuffer": { "state": ".", "time": "." }, "virtualcam": { "active": false } }
			{"obs_get_output_state", JS_OBS_GET_OUTPUT_STATE},

			// .(@function(arg1))
			//	Whether obs has finished loading, which is when the obsLoaded event is sent. Answers at once, also while obs loads, when other functions wait for it
			//		Example arg1 = { "loaded": false }
			{"obs_isLoaded", JS_OBS_IS_LOADED},

			// .(@function(arg1))
			//	Starts the replay buffer. The result is an outputStateChanged event for "replayBuffer"
			//		Example arg1 = {} or { "error": "." }. An error when it is running, or is not enabled in the output settings
			{"obs_replay_buffer_start", JS_OBS_REPLAY_BUFFER_START},

			// .(@function(arg1))
			//		Example arg1 = {} or { "error": "." }. An error when it is not running
			{"obs_replay_buffer_stop", JS_OBS_REPLAY_BUFFER_STOP},

			// .(@function(arg1))
			//	Saves what the running replay buffer holds. The result is a replayBufferSaving event, then a replayBufferSaved event
			//		Example arg1 = {} or { "error": "." }. An error when it is not running
			{"obs_replay_buffer_save", JS_OBS_REPLAY_BUFFER_SAVE},

			// .(@function(arg1))
			//	The replay buffer settings of obs's current profile, in the section of its output mode
			//	enabled is the setting, available is whether this session has a replay buffer to start, which only follows enabled after obs restarts or the user saves output settings
			//		Example arg1 = { "enabled": true, "available": true, "duration": 20 }
			{"obs_replay_buffer_getSettings", JS_OBS_REPLAY_BUFFER_GET_SETTINGS},

			// .(@function(arg1), @int_seconds)
			//	Sets how many seconds the replay buffer keeps, 5 to 21600. Takes effect the next time it starts, so a running buffer keeps its length until restarted
			//		Example arg1 = {} or { "error": "." }
			{"obs_replay_buffer_setDuration", JS_OBS_REPLAY_BUFFER_SET_DURATION},

			// .(@function(arg1))
			//	Starts streaming with the stream settings obs has, without the confirmations the Start Streaming button asks. The result is an outputStateChanged event for "streaming"
			//	With RecordWhenStreaming / ReplayBufferWhileStreaming set in obs, recording / the replay buffer start too, each with its own events
			//	A start obs refuses before it begins (a setup error, a YouTube broadcast not set up) shows obs's own message box and makes no event
			//		Example arg1 = {} or { "error": "." }. An error when it is running or starting
			{"obs_streaming_start", JS_OBS_STREAMING_START},

			// .(@function(arg1))
			//	Stops streaming, without the confirmation the button asks. Calling it again while it is stopping forces the stop, as obs does
			//		Example arg1 = {} or { "error": "." }. An error when it is not running, which includes a stream still connecting
			{"obs_streaming_stop", JS_OBS_STREAMING_STOP},

			// .(@function(arg1))
			//	Starts recording to the output path in obs's settings. The result is an outputStateChanged event for "recording"
			//	An invalid output path or a full disk shows obs's own message box and makes no event
			//		Example arg1 = {} or { "error": "." }. An error when it is running or starting
			{"obs_recording_start", JS_OBS_RECORDING_START},

			// .(@function(arg1))
			//		Example arg1 = {} or { "error": "." }. An error when it is not running. Calling it again while it is stopping forces the stop
			{"obs_recording_stop", JS_OBS_RECORDING_STOP},

			// .(@function(arg1))
			//	Pauses the running recording. The result is an outputStateChanged event with state "paused"
			//		Example arg1 = {} or { "error": "." }. An error when it is not running, is already paused, or cannot be paused (it shares the stream's encoder)
			{"obs_recording_pause", JS_OBS_RECORDING_PAUSE},

			// .(@function(arg1))
			//	The result is an outputStateChanged event with state "started"
			//		Example arg1 = {} or { "error": "." }. An error when it is not paused
			{"obs_recording_unpause", JS_OBS_RECORDING_UNPAUSE},

			// .(@function(arg1), @appKey, @name, @description, @bindings_jsonStr)
			//	Makes an obs hotkey, listed under Settings > Hotkeys as description, that the user can rebind there. Pressing it is the hotkey event of events_registerReceiver
			//		Example bindings = [{ "key": "OBS_KEY_A", "shift": false, "control": false, "alt": false, "command": false }]
			//		Bindings are the defaults, [] for none. A key obs does not know is an error and nothing is made
			//		The same appKey and name again replaces the earlier one. A rebind made in Settings is not kept across obs restarts, so register on every start
			//		Example arg1 = { "id": 1 } or { "error": "." }
			{"obs_hotkey_registerForApp", JS_OBS_HOTKEY_REGISTER_FOR_APP},

			// .(@function(arg1), @appKey, @name)
			//	Removes that hotkey of the app. Without a name, removes all of the app's hotkeys, which an app should do when it is reloaded or closed
			//		Hotkeys are not removed when the app's window is destroyed. The page that registered them has to
			//		Example arg1 = { "removed": 1 }, 0 when there was none
			{"obs_hotkey_unregisterForApp", JS_OBS_HOTKEY_UNREGISTER_FOR_APP},

			// .(@function(arg1))
			//	OBS_SOURCE_TYPE_INPUT = 0
			//	OBS_SOURCE_TYPE_FILTER = 1
			//		Example arg1 = [ { "name": ".", "type": 0, "id": ".", "uuid": "." }, ... ]
			//
			//	Tansition/scene are sources yet may not be a part of obs_enum_sources
			//		OBS_SOURCE_TYPE_TRANSITION = 2
			//		OBS_SOURCE_TYPE_SCENE = 3
			{"obs_query_all_sources", JS_QUERY_ALL_SOURCES},

			// .(@function(arg1), @canvas)
			//		Example arg1 = [ { "name": ".", "type": 0, "id": "." }, ... ]
			{"obs_enum_scenes", JS_ENUM_SCENES},

			// .(@function(arg1)
			//	Not yet implemented
			{"obs_source_get_properties_json", JS_SOURCE_GET_PROPERTIES},

			// .(@function(arg1), @sourceName)
			//	Iterates the settings of a source and returns them as a json strong
			//		Example arg1 = <settings>
			{"obs_source_get_settings_json", JS_SOURCE_GET_SETTINGS},

			// .(@function(arg1), @json_settings, @sourceName)
			//	Applies the json data into the source settings
			{"obs_source_set_settings_json", JS_SOURCE_SET_SETTINGS},
			
			// .(@function(arg1))
			//		Example arg1 = [{ "name": "..." },]
			{"obs_get_scene_collections", JS_GET_SCENE_COLLECTIONS},

			// .(@function(arg1))
			//		Example arg1 = [{ "name": "..." }
			{"obs_get_current_scene_collection", JS_GET_CURRENT_SCENE_COLLECTION},

			// .(@function(arg1), @sceneName)
			{"obs_set_current_scene_collection", JS_SET_CURRENT_SCENE_COLLECTION},

			// .(@function(arg1), @sceneName)
			{"obs_add_scene_collection", JS_ADD_SCENE_COLLECTION},

			// .(@function(arg1), @sceneName, @sourceName, @x, @y, @canvas)
			{"obs_sceneitem_set_pos", JS_SET_SCENEITEM_POS},

			// .(@function(arg1), @sceneName, @sourceName, @rotation, @canvas)
			{"obs_sceneitem_set_rot", JS_SET_SCENEITEM_ROT},

			// .(@function(arg1), @sceneName, @sourceName, @left, @top, @right, @bottom, @canvas)
			{"obs_sceneitem_set_crop", JS_SET_SCENEITEM_CROP},

			// .(@function(arg1), @sceneName, @sourceName, @x_scale, @y_scale, @canvas)
			{"obs_sceneitem_set_scale", JS_SET_SCALE},

			// .(@function(arg1), @sceneName, @sourceName, @scale_type, @canvas)
			//	OBS_SCALE_DISABLE = 1
			//	OBS_SCALE_POINT = 2
			//	OBS_SCALE_BICUBIC = 3
			//	OBS_SCALE_BILINEAR = 4
			//	OBS_SCALE_LANCZOS = 5
			//	OBS_SCALE_AREA = 6
			{"obs_sceneitem_set_scale_filter", JS_SET_SCENEITEM_SCALE_FILTER},

			// .(@function(arg1), @sceneName, @sourceName, @blending_type, @canvas)
			//	OBS_BLEND_NORMAL = 1
			//	OBS_BLEND_ADDITIVE = 2
			//	OBS_BLEND_SUBTRACT = 3
			//	OBS_BLEND_SCREEN = 4
			//	OBS_BLEND_MULTIPLY = 5
			//	OBS_BLEND_LIGHTEN = 6
			//	OBS_BLEND_DARKEN = 7
			{"obs_sceneitem_set_blending_mode", JS_SET_SCENEITEM_BLENDING_MODE},

			// .(@function(arg1), @sceneName, @sourceName, @blending_method, @canvas)
			//	OBS_BLEND_METHOD_DEFAULT = 1
			//	OBS_BLEND_METHOD_SRGB_OFF = 2
			{"obs_sceneitem_set_blending_method", JS_SET_SCENEITEM_BLENDING_METHOD},

			// .(@function(arg1), @sceneName, @sourceName, @canvas)
			//		Example arg1 = { "x": 0.0, "y": 0.0 }
			{"obs_sceneitem_get_pos", JS_GET_SCENEITEM_POS},

			// .(@function(arg1), @sceneName, @sourceName, @canvas)
			//		Example arg1 = { "rotation": 0.0 }
			{"obs_sceneitem_get_rot", JS_GET_SCENEITEM_ROT},

			// .(@function(arg1), @sceneName, @sourceName, @canvas)
			//		Example arg1 = { "left": 0.0, "right": 0.0, "top": 0.0, "bottom": 0.0 }
			{"obs_sceneitem_get_crop", JS_GET_SCENEITEM_CROP},

			// .(@function(arg1), @sceneName, @sourceName, @canvas)
			//		Example arg1 = { "x": 0.0, "y": 0.0 }
			{"obs_sceneitem_get_scale", JS_GET_SCALE},

			// .(@function(arg1), @sceneName, @sourceName, @canvas)
			//		Example arg1 = { "scale_filter": 0 }
			{"obs_sceneitem_get_scale_filter", JS_GET_SCENEITEM_SCALE_FILTER},

			// .(@function(arg1), @sceneName, @sourceName, @canvas)
			//		Example arg1 = { "blending_mode": 0 }
			{"obs_sceneitem_get_blending_mode", JS_GET_SCENEITEM_BLENDING_MODE},

			// .(@function(arg1), @sceneName, @sourceName, @canvas)
			//		Example arg1 = { "blending_method": 0 }
			{"obs_sceneitem_get_blending_method", JS_GET_SCENEITEM_BLENDING_METHOD},

			// .(@function(arg1), @sceneName, @sourceName, @bool_visible, @canvas)
			{"obs_sceneitem_set_visibility", JS_SET_SCENEITEM_VISIBILITY},				

			// .(@function(arg1), @sourceName)
			//		Example arg1 = { "width": 0, "height": 0 }
			{"obs_source_get_dimensions", JS_GET_SOURCE_DIMENSIONS},

			// .(@function(arg1), @canvas)
			//		Example arg1 = { "width": 0, "height": 0 }
			{"obs_canvas_get_dimensions", JS_GET_CANVAS_DIMENSIONS},

			// .(@function(arg1))
			{"obs_bring_front", JS_OBS_BRING_FRONT},

			// .(@function(arg1), @bool_hide)
			{"obs_toggle_hide_self", JS_OBS_TOGGLE_HIDE_SELF},

			// .(@function(arg1))
			//	The transitions in obs's Scene Transitions dock. duration is the dock's, in ms, shared by every transition that is not fixed
			//		Example arg1 = { "transitions": [ { "name": "Fade", "uuid": ".", "id": "fade_transition", "current": true, "configurable": false, "fixed": false } ], "duration": 300 }
			{"obs_get_transitions", JS_OBS_GET_TRANSITIONS},

			// .(@function(arg1), @id, @sourceName)
			//	An @id that is not a registered transition type, ie "swipe_transition" is one example, is an error
			//	Not supported on obs 32 and newer, where it is always an error: obs has no api to add a transition. See obs_get_transitions
			{"obs_add_transition", JS_OBS_ADD_TRANSITION},

			// .(@function(arg1), @sourceName)
			//		Example arg1 = { "success": true }
			//	A name that is not one of obs_get_transitions is an error
			{"obs_set_current_transition", JS_OBS_SET_CURRENT_TRANSITION},

			// .(@function(arg1), @sourceName)
			//	Not supported on obs 32 and newer, where it is always an error: obs has no api to remove a transition
			{"obs_remove_transition", JS_OBS_REMOVE_TRANSITION},

			// .(@function(arg1), @sourceName)
			//	Iterates the settings of a source and returns them as a json strong
			//		Example arg1 = <settings>
			{"obs_transition_get_settings_json", JS_TRANSITION_GET_SETTINGS},

			// .(@function(arg1), @json_settings, @sourceName)
			//	Applies the json data into the source settings
			{"obs_transition_set_settings_json", JS_TRANSITION_SET_SETTINGS},

			// .(@function(arg1))
			//	Returns the boolean value of the named obs function
			//		Example arg1 = { "value": true }
			{"obs_frontend_streaming_active", JS_GET_IS_OBS_STREAMING},

			// .(@function(arg1), @sourceName_target, @sourceName_filter)
			//	Attaches the filter to a source.
			//		Example arg1 = { "success": true }
			//	An error if either name is unknown, the filter is not a filter source, is already attached to a source, or is not compatible with the target
			{"obs_source_filter_add", JS_SOURCE_FILTER_ADD},

			// .(@function(arg1), @sourceName_target, @sourceName_filter)
			//	Removes a filter from a source.
			//		Example arg1 = { "success": true }
			//	An error if either name is unknown, or the filter is not attached to that source
			{"obs_source_filter_remove", JS_SOURCE_FILTER_REMOVE},

			/***
			* Web
			*/

			// .(@function(arg1), port, expectedReferer, redirectUrl)
			//	Only one can exist at a time (do we need multiple? lmk)
			//	'port', ie http://localhost:port, if you assign port 0 then the OS will choose one (value is returned in function arg1)
			//	'expectedReferer' is the prefix you want chopped off leading to the token. If the you set this to "/?" and the incoming HTTP request is "GET /?success=true HTTP/1.1", you get back "success=true" - you get everything up to " HTTP/1.1" in that example. 
			//	'redirectUrl' is where you want them to be redirected to whenever accessing 'http://localhost:port'
			//		Example arg1 = { "port": 12345 }
			//
			//	NOTE: Calling this while it's running will simply update new 'expectedReferer' and 'redirectUrl' values and return the port again.
			{"web_startServer", JS_START_WEBSERVER},

			// .(@function(arg1))
			//	Stops the webserver
			{"web_stopServer", JS_STOP_WEBSERVER},

			// .(@function(arg1), @url)
			//	Launches their default browser with the URL supplied using ShellExecuteA, any errors returned are according to ShellExecuteA winapi doc
			{"web_launchOSBrowserUrl", JS_LAUNCH_OS_BROWSER_URL},

			// .(@function(arg1))
			//		Example arg1 = { "token": "." }
			{"web_getAuthToken", JS_GET_AUTH_TOKEN},

			// .(@function(arg1))
			{"web_clearAuthToken", JS_CLEAR_AUTH_TOKEN},

			/***
			* Streamlabs
			*/

			// .(@function(arg1))
			//		Example arg1 = { "branch": '29.1.0', "git_sha": 'abcdefg...', "rev": '10' }
			//	DEV NOTE: THIS FUNCTION CAN NEVER BE RENAMED !!
			{"sl_getVersionInfo", JS_SL_VERSION_INFO},

			/***
			* Dual Output (vertical canvas)
			*
			* The vertical canvas is a second, independently composed canvas with its own scenes.
			*
			* Sources are global, so obs_source_* / obs_source_filter_* calls reach anything on it with no change.
			* Scenes are not: they live in the canvas namespace, so every scene-addressing call above takes a
			*	trailing, optional @canvas argument - "" or omitted means the main canvas, "vertical" means this one.
			*	An unrecognised value resolves nothing rather than falling back to main, so a typo cannot silently
			*	edit the wrong canvas. Scene names may repeat across canvases without colliding.
			*	Vertical scenes are composed independently. A main scene may be linked to one vertical scene
			*	(dualoutput_setSceneLink): whenever OBS's program scene becomes a linked main scene - scenes dock,
			*	hotkey, studio mode take, or this api - the vertical canvas starts its own transition to the linked
			*	scene as the main transition starts. Its own transition type and duration apply, so the two can land
			*	at different times. A T-bar drag switches it when the drag completes. An unlinked main scene leaves
			*	it where it is. This holds while dual output is disabled too, and the vertical canvas is brought in
			*	line with the program scene's link whenever it attaches (load, collection switch) or is enabled.
			*
			* The canvas is detached while a scene collection loads or switches, and dual output calls answer
			*	{ "error": "Dual output unavailable" } during that window. Listen for dualOutputAvailabilityChanged (events_registerReceiver), and read dualoutput_getState().available when registering.
			*/

			// .(@function(arg1))
			//		Example arg1 = { "available": bool, "enabled": bool, "canvas": { "width": 1080, "height": 1920 },
			//			"active_scene": ".", "scenes": [ "." ], "scene_links": [ ... as dualoutput_getSceneLinks ], "stream_state": "idle|starting|live|reconnecting|stopping",
			//			"output_mode": "rtmp|enhanced_broadcasting", "eb_available": bool, "eb_profile_enabled": bool, "eb_will_attempt": bool, "eb_needs_rebuild": bool,
			//			"eb_canvas_claimed": bool, "main_stream": "idle|preparing|multitrack|single|unknown", "vertical_in_main_stream": bool, "collection_clear_failed": bool }
			//	'available' is false until the canvas is attached; everything else is still readable before then.
			//	'collection_clear_failed' is a state, not an event: true while a scene collection change is known not to have completed and OBS kept saving disabled. The frontend should show a restart-OBS message while it is true and hide it when it is false.
			//	'eb_available' is 'eb_will_attempt' and the current service can get a multitrack config, without which
			//		"enhanced_broadcasting" mode has nothing to attach to. The rule follows the running OBS version (32.0.1+: the profile flag and
			//		either a service advertising a configuration url or an rtmp_custom service with a non-empty enabled config override;
			//		false after obs_set_stream_settings flips whether OBS builds multitrack, until the profile reloads (OBS builds it once per profile load);
			//		32.0.0 and 31.1.x: rtmp_custom never counts; 31.1.x: a never-touched flag counts as on for a service with a configuration url).
			//	'eb_profile_enabled' is the raw profile flag. It is read when OBS builds its outputs, so changing it takes effect after a restart or settings Apply.
			//	'eb_will_attempt' is whether OBS built its multitrack output, which it does once per output rebuild (startup, profile switch, settings Apply).
			//	'eb_needs_rebuild' is true when the flag or service changed since, so the next start behaves differently. Restart OBS or switch profiles.
			//	'eb_canvas_claimed' is true when the profile hands the vertical canvas to OBS as its Additional Canvas.
			//	'main_stream' describes the current main stream attempt: "preparing" until OBS has its config, then "multitrack" or "single" (OBS
			//		fell back to one track, so in "enhanced_broadcasting" mode the vertical canvas goes nowhere). "unknown" in a build without dual output.
			//	'vertical_in_main_stream' is true when the main stream's multitrack output is encoding the vertical canvas.
			{"dualoutput_getState", JS_DUALOUTPUT_GET_STATE},

			// .(@function(arg1), @bool_enabled)
			//	Shows/hides the vertical docks and gates streaming. The canvas stays registered either way,
			//		so its scenes survive a round trip through disabled.
			//	Disabling is refused while the main stream is live or starting in "enhanced_broadcasting" mode: OBS
			//		picked the canvas up when it prepared that stream and will not let go mid-stream, so
			//		reporting it disabled would be a lie. Stop the main stream first.
			{"dualoutput_setEnabled", JS_DUALOUTPUT_SET_ENABLED},

			// .(@function(arg1), @int_width, @int_height)
			//	Width is aligned to 4 and height to 2, so the applied size can differ from what was asked for.
			//	Refused while streaming, including while the main stream carries the canvas in "enhanced_broadcasting" mode.
			//		Example arg1 = { "width": 1080, "height": 1920 }
			{"dualoutput_setCanvasSize", JS_DUALOUTPUT_SET_CANVAS_SIZE},

			// .(@function(arg1), @str_mode)
			//	"rtmp" - our own RTMP output sends the canvas, configured by dualoutput_setStreamSettings.
			//	"enhanced_broadcasting" - the canvas is handed to OBS as its Additional Canvas and the main
			//		stream carries it; our own output is stopped and dualoutput_startStream is refused.
			//	Only one of the two ever runs: both at once would encode and send the canvas twice.
			//	Refused while the main stream is preparing, starting or live - OBS reads the canvas claim once when it
			//		prepares the stream, so a switch after that point cannot take effect and would let both outputs
			//		send at once. Stop the main stream first.
			{"dualoutput_setOutputMode", JS_DUALOUTPUT_SET_OUTPUT_MODE},

			// .(@function(arg1), @settings_jsonStr)
			//	'settings' is a JSON object string with any of the keys dualoutput_getStreamSettings returns:
			//		server, key, use_auth, username, password, encoder_id, video_bitrate, audio_bitrate, audio_track, auto_start.
			//	'server' is any RTMP url, so a platform ingest or the Streamlabs multistream endpoint both work.
			//	'encoder_id' is an obs encoder id ("obs_x264", "jim_nvenc", ...); it falls back to obs_x264 if unavailable.
			//	'audio_track' is 1-based and selects which of the main audio mixes to encode - there is no separate vertical audio.
			//		Out of range is an error rather than a clamp, so the reported track is always the one encoded.
			//	Every key is optional: omitted or null keeps the stored value, so a partial update is safe.
			//		"" clears a stored string.
			//		'encoder_id' is the exception, having no meaningful empty value; "" leaves it alone.
			//	'video_bitrate' must be 500..100000 kbps and 'audio_bitrate' 64..320 kbps; anything else is an error, not a clamp.
			//	Unknown keys and wrong value types are errors, and nothing is applied when any key is rejected.
			//	'auto_start' starts and stops this output with the main OBS stream.
			//	Note: these settings live in the scene collection, so that each collection can stream
			//		somewhere different - which means 'key' and 'password' are written into the
			//		collection json in clear text. Exporting or sharing a scene collection therefore
			//		discloses them. OBS's own stream key lives in the profile and is not affected.
			{"dualoutput_setStreamSettings", JS_DUALOUTPUT_SET_STREAM_SETTINGS},

			// .(@function(arg1))
			//	Returns json of server, key, use_auth, username, password, encoder_id, video_bitrate, audio_bitrate, audio_track, auto_start
			{"dualoutput_getStreamSettings", JS_DUALOUTPUT_GET_STREAM_SETTINGS},

			// .(@function(arg1))
			//	Only meaningful in "rtmp" mode. Returns as soon as the output is accepted, not once connected -
			//		poll dualoutput_getState for the outcome. Refused while the main stream is preparing.
			//		Example arg1 = { "stream_state": "starting" }
			{"dualoutput_startStream", JS_DUALOUTPUT_START_STREAM},

			// .(@function(arg1))
			//		Example arg1 = { "stream_state": "stopping" }
			{"dualoutput_stopStream", JS_DUALOUTPUT_STOP_STREAM},

			// .(@function(arg1), @sceneName)
			//	Removes a scene from the vertical canvas. Fails on the last remaining scene.
			{"dualoutput_removeScene", JS_DUALOUTPUT_REMOVE_SCENE},

			// .(@function(arg1), @mainSceneName, @verticalSceneName)
			//	Links a main-canvas scene to a vertical scene; several main scenes may share one vertical scene.
			//	Setting a link replaces the main scene's previous one, and "" as verticalSceneName removes it.
			//	Linking the scene that is on program switches the vertical canvas at once; unlinking never switches.
			//	Links are saved per scene collection by scene uuid, so they survive renames, and are dropped when either scene is deleted.
			{"dualoutput_setSceneLink", JS_DUALOUTPUT_SET_SCENE_LINK},

			// .(@function(arg1))
			//		Example arg1 = { "links": [ { "main_scene": ".", "main_uuid": ".", "vertical_scene": ".", "vertical_uuid": "." } ] }
			//	dualoutput_getState().scene_links holds the same list. A change to the links sends no event.
			{"dualoutput_getSceneLinks", JS_DUALOUTPUT_GET_SCENE_LINKS},

			/***
			* Browser sources
			*/

			// .(@function(arg1), @sourceName, @messageStr)
			//	Sends messageStr one way to a page in an OBS browser source, arriving as a
			//	messageFromApp CustomEvent with detail {"message": messageStr}, the same shape
			//	Streamlabs Desktop sends. No reply path, dropped if the source has no live page.
			//		Example arg1 = { "success": true } or { "success": true, "warning": "." } or { "error": "." }
			{"browsersource_sendMessage", JS_BROWSERSOURCE_SEND_MESSAGE},

		};

		return names;
	}

	// Control over our the browser
	static const std::map<std::string, JSFuncs> &getBrowserFunctionNames()
	{
		// None of the api function belows are blocking, they return immediatelly, but can accept a function as arg1 thats invoked when work is complete, which should allow await/promise structure
		static const std::map<std::string, JSFuncs> names =
		{
			/**
			* Browser Window
			*/
			
			// .(@function(arg1), x, y)`
			{"browser_resizeBrowser", JS_BROWSER_RESIZE_BROWSER},

			// .(@function(arg1))`
			//	DEV NOTE: THIS FUNCTION CAN NEVER BE RENAMED !!
			{"browser_bringToFront", JS_BROWSER_BRING_FRONT},

			// .(@function(arg1), x, y)`
			{"browser_setWindowPosition", JS_BROWSER_SET_WINDOW_POSITION},

			// .(@function(arg1), bool)`
			{"browser_setAllowHideBrowser", JS_BROWSER_SET_ALLOW_HIDE_BROWSER},

			// .(@function(arg1), bool)`
			//	DEV NOTE: THIS FUNCTION MUST NEVER BE RENAMED !!
			{"browser_setHiddenState", JS_BROWSER_SET_HIDDEN_STATE},

			// .(@function(arg1), uidINT, url, titleStr (optional), iconpathStr (optional), initScriptStr (optional), hideOnCloseBOOL (optional), contextKeyStr (optional), startHiddenBOOL (optional))
			//		arg1 is called once the window and its browser exist, so every other tabs_* function can be used from then on. Example arg1 = {} or { "error": "." }
			//		Until then, hide/show/resize/isHidden/executeJs/loadUrl/getWindowCefId on the uid answer { "error": "not ready" }
			//		iconpathStr must be an existing .png, .ico, .jpg or .jpeg file inside %APPDATA%\StreamlabsOBS\. Anything else, such as UNC or \\?\ paths, is an error. Empty means the default icon
			//		contextKeyStr names the tab's cookie and storage profile, kept on disk across restarts and shared by every tab using the same key (at most kMaxTabContextKeyBytes bytes, any characters). Different keys, and main, share nothing
			//		When omitted or empty the tab gets its own in-memory profile, which is not shared with any other tab or with main and is lost when the tab is destroyed. It never uses main's profile
			//		url must be https on one of kTabAllowedOrigins (everything else, such as http, file:, data:, javascript: and http://absolute/, is an error), and the tab's main frame can only navigate to those origins. Subframes are not restricted
			//		initScriptStr is run in the tab's main frame at the start of every document load (including reloads and navigations), after slabsTab is defined and before the page's own scripts. Empty means none
			//		hideOnCloseBOOL false (default): when the user closes the window it is destroyed and main is sent kTabClosedMessage. true: it is only hidden, and main is not told
			//		startHiddenBOOL true: the window is never shown, not even on the taskbar, until tabs_showWindow; its page loads and runs as usual. false (default): it opens shown
			//		A window destroyed before its browser was made is answered { "error": "the window was closed before it was created" }. An error reply never comes with kTabClosedMessage
			//		A tab whose profile is not initialized within kTabProfileTimeoutMs is destroyed and answered { "error": "the tab's profile did not initialize in time" }
			{"tabs_createWindow", JS_TABS_CREATE_WINDOW},

			// .(@function(arg1), uidINT)
			{"tabs_destroyWindow", JS_TABS_DESTROY_WINDOW},

			// .(@function(arg1), uidINT, width, height)
			{"tabs_resizeWindow", JS_TABS_RESIZE_WINDOW},

			// .(@function(arg1), uidINT, url)
			//		url is restricted as for tabs_createWindow
			{"tabs_loadUrl", JS_TABS_LOAD_URL},

			// .(@function(arg1), uidINT, codeStr)
			{"tabs_executeJs", JS_TABS_EXECUTE_JS},

			// .(@function(arg1), uidINT)
			{"tabs_hideWindow", JS_TABS_HIDE_WINDOW},

			// .(@function(arg1), uidINT)
			{"tabs_showWindow", JS_TABS_SHOW_WINDOW},

			// .(@function(arg1), uidINT)
			//		Example arg1 = { "result": boolean }
			{"tabs_getIsWindowHidden", JS_TABS_IS_WINDOW_HIDDEN},

			// .(@function(arg1), uid)
			//		Example arg1 = { "result": int32 }
			{"tabs_getWindowCefId", JS_TABS_GET_WINDOW_CEF_IDENTIFIER},

			// .(@function(arg1), uidINT, str)
			//		Example arg1 = { "error": "." } if the uid is unknown or the tab has not registered a receiver
			{"tabs_sendStringToTab", JS_MAIN_SEND_STRING_TO_TAB},

			// .(@function(arg1, arg2))
			//		function is remembered internally and is not called on registration, only when a tab sends a message. It is given args 'string, uid' (The message, and the uid it came from)
			//		When a tab window is closed by the user, it is destroyed and the function is called with the message kTabClosedMessage and the uid of the closed tab, unless the tab was created with hideOnClose
			//		Only the main frame of a page can use this and the other tabs_* and tab_* functions; they are not defined in iframes, and calls that reach the browser process from an iframe, or from a browser of the wrong kind, are refused
			{"tabs_registerMsgReceiver", JS_MAIN_REGISTER_MSG_RECEIVER_FROM_TABS},

			// .(@function(arg1))
			//		Example arg1 = [{ "uid": int32, "url": str }, ..], the main window (uid 0) is not listed
			{"tabs_queryAll", JS_TABS_QUERY_ALL},

			// .(@function(arg1), uidINT, pathStr)
			//		pathStr is restricted as iconpathStr is for tabs_createWindow
			{"tabs_setIcon", JS_TABS_SET_ICON},

			// .(@function(arg1), uidINT, titleStr)
			{"tabs_setTitle", JS_TABS_SET_TITLE},

			/**
			* Obs events
			*/

			// .(@function(arg1))
			//		function is remembered internally and is not called on registration, only when something happens in obs. It is given arg 'string', a json object with an 'event' key
			//		Registering again replaces the previous function. Only the main frame of a page can register
			//		Nothing is sent before obs has finished loading, which is announced by one obsLoaded event per obs session; obs_isLoaded answers for a page that registers late. Nor while a scene collection is switching. A switch ends with one sceneCollectionChanged, after which the page should re-read what it needs
			//		Nothing is sent once obs starts shutting down
			//		Events arrive in order, and one that cannot be delivered is dropped
			//		Scene and sceneItem events cover the main canvas only, none arrive for the vertical canvas
			//		Sources and scenes carry a name, which changes on rename, and a uuid, which does not. Private sources (transitions, audio monitors, ...) produce no events
			//			sourceCreated { "event", "name", "uuid", "id", "isGroup" }
			//			sourceRemoved { "event", "name", "uuid", "id", "isGroup" }, also when an input dies because nothing uses it any more. That can follow a load for a saved input in no scene, which had no sourceCreated
			//			sourceRenamed { "event", "uuid", "prevName", "newName", "id", "isGroup" }, scenes included
			//			sourceUpdated { "event", "name", "uuid" }, at most 4 per second per source, the last change always reported
			//			sceneCreated, sceneRemoved, sceneSwitched { "event", "name", "uuid" }
			//			sceneItemAdded, sceneItemRemoved { "event", "scene", "sceneUuid", "itemId", "source", "sourceUuid" }
			//				Removing a scene or group reports a sceneItemRemoved for each of its items: before sceneRemoved for a scene. For a group deleted from its scene they follow the folder's own sceneItemRemoved
			//			sceneItemUpdated { "event", "scene", "sceneUuid", "itemId", "source", "sourceUuid", "reason": "visible" | "locked" | "transform" }
			//				transform is at most 10 per second per item, the last change always reported, and carries "pos", "scale", "rot" and "crop" { "left", "top", "right", "bottom" } as of that change
			//			sceneCollectionChanged { "event", "name" }
			//			obsLoaded { "event" }
			//		The events below are not held back while obs loads or a scene collection switches
			//			dualOutputAvailabilityChanged { "event", "available", "error"? }, when the vertical canvas becomes unusable or usable. A switch sends false, then true, or false with "error" when the canvas could not be attached. Nothing is replayed on registration and the order against sceneCollectionChanged is not defined
			//			outputStateChanged { "event", "output": "streaming" | "recording" | "replayBuffer" | "virtualcam", "state", "time", "reconnecting" }
			//				reconnecting is sent for "streaming" only, as in obs_get_output_state
			//				state is "starting" | "started" | "stopping" | "stopped", and a recording also "paused". time is ISO 8601 UTC
			//				Desktop's live / ending / offline, recording / wrote, and running / offline are these, mapped by the page
			//			streamingReconnect { "event", "reconnecting", "time", "retrySeconds" }, when a stream that started loses its connection and obs retries. retrySeconds is the wait before the retry, sent with reconnecting true only, and left out for a retry that began before the stream was reported started
			//				Sent on a change, not on every retry. A true is always followed by a false, before any stopping or stopped of the stream
			//			replayBufferSaving { "event", "time" }, obs 33 and later, for every save whoever asked for it. No event follows a save that fails to write; the next replayBufferSaved or the replayBuffer stopping or stopped ends it
			//			replayBufferSaved { "event", "path", "time" }
			//			themeChanged { "event", "isDark", "id" }, as qt_getTheme
			//			hotkey { "event", "appKey", "name", "pressed" }, for a key made with obs_hotkey_registerForApp. One with pressed true, one with pressed false
			{"events_registerReceiver", JS_EVENTS_REGISTER_RECEIVER},
		};

		return names;
	}

	static const std::map<std::string, JSFuncs> &getBrowserTabsFunctionNames()
	{
		// None of the api function belows are blocking, they return immediatelly, but can accept a function as arg1 thats invoked when work is complete, which should allow await/promise structure
		static const std::map<std::string, JSFuncs> names =
		{
			/**
			* Browser Tabs
			*/

			// .(@function(arg1), str)
			//		Example arg1 = { "error": "." } if main has not registered a receiver
			{"tab_sendStringToMain", JS_TAB_SEND_STRING_TO_MAIN},

			// .(@function(arg1))
			//		function is remembered internally and is not called on registration, only when main sends a message. It is given arg 'string'
			{"tab_registerMsgReceiver", JS_TABS_REGISTER_MSG_RECEIVER},

		};

		return names;
	}

	static bool isValidFunctionName(const std::string &str)
	{
		return isPluginFunctionName(str) || isBrowserFunctionName(str); 
	}

	static bool isPluginFunctionName(const std::string &str)
	{
		const auto &names = getPluginFunctionNames();
		return names.find(str) != names.end();
	}

	static bool isBrowserFunctionName(const std::string &str)
	{
		const auto &names = getBrowserFunctionNames();
		return names.find(str) != names.end();
	}

	static bool isBrowserTabFunctionName(const std::string &str)
	{
		const auto &names = getBrowserTabsFunctionNames();
		return names.find(str) != names.end();
	}

	// tabs_*, tab_* and events_* drive windows, the app channel and the obs event stream, so only a page's own main frame may call them
	static bool isMainFrameOnlyFunctionName(const std::string &str) { return str.rfind("tabs_", 0) == 0 || str.rfind("tab_", 0) == 0 || str.rfind("events_", 0) == 0; }

	static JSFuncs getFunctionId(const std::string &funcName)
	{
		const auto &pluginNames = getPluginFunctionNames();
		if (const auto itr = pluginNames.find(funcName); itr != pluginNames.end())
			return itr->second;

		const auto &browserNames = getBrowserFunctionNames();
		if (const auto itr = browserNames.find(funcName); itr != browserNames.end())
			return itr->second;

		const auto &tabNames = getBrowserTabsFunctionNames();
		if (const auto itr = tabNames.find(funcName); itr != tabNames.end())
			return itr->second;

		return JS_INVALID;
	}
};
