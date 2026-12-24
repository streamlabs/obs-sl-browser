#pragma once

#include <string>
#include <map>

class JavascriptApi
{
public:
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
		JS_OBS_SOURCE_CREATE_DETACHED,
		JS_OBS_SOURCE_RELEASE_DETACHED,
	};

public:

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
			{"qt_click_stream_button", JS_QT_INVOKE_CLICK_ON_STREAM_BUTTON},

			// .(@function(arg1), @str_qtClassName, @str_cookieName)
			//	Returns the value of a cookie stored in a QCefWidgetInternal object, found by className
			//		Example arg1 = { "value": "." }
			{"qt_getCookieValue", JS_QT_GET_COOKIE_VALUE},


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
			//	Downloads and unpacks the zip, returning a list of full file paths to the files that were in it. If sha256 is provided, the zip must match it.
			//		Example arg1 = [{ "path": "..." },]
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
			//	Returns the contents of a file as a string. If the filesize is over 1mb this will return an error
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
			//	Returns a string that is a combination of log files
			//		Example arg1 = { "content": "about 1-5mb of text" }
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
			//	Peforms literally obs_scene_add(sceneName, sourceName)
			{"obs_scene_add", JS_SCENE_ADD},

			// .(@function(arg1), @sceneName, @canvas)
			//		Example arg1 = { "source_names": [] }
			{"obs_scene_get_sources", JS_SCENE_GET_SOURCES},

			// .(@function(arg1))
			//	OBS_SOURCE_TYPE_INPUT = 0
			//	OBS_SOURCE_TYPE_FILTER = 1
			//		Example arg1 = [ { "name": ".", "type": 0, "id": "." }, ... ]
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

			// .(@function(arg1), @id, @sourceName)
			//	@id must be correct or application will crash, ie "swipe_transition" is one example
			{"obs_add_transition", JS_OBS_ADD_TRANSITION},

			// .(@function(arg1), @sourceName)
			{"obs_set_current_transition", JS_OBS_SET_CURRENT_TRANSITION},

			// .(@function(arg1), @sourceName)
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
			{"obs_source_filter_add", JS_SOURCE_FILTER_ADD},

			// .(@function(arg1), @sourceName_target, @sourceName_filter)
			//	Removes a filter from a source.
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
			*	{ "error": "Dual output unavailable" } during that window. Gate setup on dualoutput_getState().available.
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

	static JSFuncs getFunctionId(const std::string &funcName)
	{
		const auto &pluginNames = getPluginFunctionNames();
		if (const auto itr = pluginNames.find(funcName); itr != pluginNames.end())
			return itr->second;

		const auto &browserNames = getBrowserFunctionNames();
		if (const auto itr = browserNames.find(funcName); itr != browserNames.end())
			return itr->second;

		return JS_INVALID;
	}
};
