/*
 * Dual Output API test suite.
 *
 * Runs inside the Streamlabs browser page, which is the only context where the
 * plugin injects window.slabsGlobal. Two things drive it:
 *   - page.html loads this with a <script> tag and renders the results
 *   - suite.mjs injects this over CDP and folds the results into a run
 *
 * Both call __slDualTests.run(). Keep this file free of module syntax and of
 * anything browser-only: CDP evaluates it as a classic script.
 */

(function () {
  "use strict";

  var V = "vertical";
  var PREFIX = "__slt_";

  /* The harness installs window.__slt (test/harness/inpage.js) before a suite runs, and it
     already wraps the callback-and-JSON-string convention every api function uses. Resolves
     to {__missing}, {__timeout} or {__raw} rather than rejecting; a setter answering with an
     empty string parses to {}. */
  function call() {
    return window.__slt.call.apply(null, arguments);
  }

  function names(arr) {
    if (!Array.isArray(arr)) return [];
    return arr.map(function (s) { return s && s.name; }).filter(Boolean);
  }

  function Fail(msg) { this.message = msg; this.__isFail = true; }

  function check(cond, msg) { if (!cond) throw new Fail(msg); }

  function checkOk(res, what) {
    if (res.__missing) throw new Fail(what + ": function not exposed (" + res.__missing + ")");
    if (res.__timeout) throw new Fail(what + ": callback never fired");
    if (res.__raw !== undefined) throw new Fail(what + ": callback returned non-JSON: " + res.__raw);
    if (res.error) throw new Fail(what + ": " + res.error);
    return res;
  }

  var tests = [];
  function test(name, fn) { tests.push({ name: name, fn: fn }); }

  /* ------------------------------------------------------------- tests --- */

  test("api surface is exposed", function () {
    var expected = [
      "dualoutput_getState", "dualoutput_setEnabled", "dualoutput_setCanvasSize",
      "dualoutput_setOutputMode", "dualoutput_setStreamSettings",
      "dualoutput_getStreamSettings", "dualoutput_startStream",
      "dualoutput_stopStream", "dualoutput_removeScene",
      "dualoutput_setSceneLink", "dualoutput_getSceneLinks"
    ];
    var missing = expected.filter(function (n) { return typeof window.slabsGlobal[n] !== "function"; });
    check(missing.length === 0, "not exposed: " + missing.join(", "));
    return Promise.resolve();
  });

  test("getState reports the documented shape", function (ctx) {
    return call("dualoutput_getState").then(function (s) {
      checkOk(s, "getState");
      ["available", "enabled", "canvas", "active_scene", "scenes", "stream_state", "output_mode", "eb_available"]
        .forEach(function (k) { check(k in s, "missing key: " + k); });
      check(typeof s.canvas.width === "number" && typeof s.canvas.height === "number", "canvas dimensions are not numbers");
      check(Array.isArray(s.scenes), "scenes is not an array");
      ctx.state = s;
      check(s.available === true,
        "canvas is not attached (available=false); the rest will fail. Wait for the scene collection to finish loading.");
    });
  });

  test("main canvas enumeration is unchanged without a canvas argument", function (ctx) {
    return call("obs_enum_scenes").then(function (before) {
      check(Array.isArray(before), "obs_enum_scenes did not return an array");
      check(before.length > 0, "no horizontal scenes found, cannot judge isolation");
      ctx.mainScenesBefore = names(before);
    });
  });

  test("creates a scene on the vertical canvas", function (ctx) {
    ctx.sceneA = PREFIX + "a";
    return call("obs_create_scene", ctx.sceneA, V).then(function (r) {
      checkOk(r, "create vertical scene");
      return call("obs_enum_scenes", V);
    }).then(function (listed) {
      check(names(listed).indexOf(ctx.sceneA) !== -1, "created scene is not in the vertical enumeration");
    });
  });

  test("vertical scenes stay invisible to the main canvas", function (ctx) {
    return call("obs_enum_scenes").then(function (after) {
      var n = names(after);
      check(n.indexOf(ctx.sceneA) === -1, "vertical scene leaked into the main scene list");
      check(n.length === ctx.mainScenesBefore.length,
        "main scene count changed: " + ctx.mainScenesBefore.length + " -> " + n.length);
    });
  });

  test("the same scene name may exist on both canvases", function (ctx) {
    /* Creates the name on both rather than borrowing an existing main scene: the vertical canvas
       seeds itself with a scene called "Scene" (SlDualCanvas kDefaultSceneName), which is also the
       usual first main scene, so borrowing would collide within the vertical canvas instead. */
    var shared = PREFIX + "shared";
    ctx.sceneSharedMain = shared;

    return call("obs_create_scene", shared).then(function (r) {
      checkOk(r, "create '" + shared + "' on main");
      return call("obs_create_scene", shared, V);
    }).then(function (r) {
      checkOk(r, "create '" + shared + "' on vertical");
      return call("obs_enum_scenes");
    }).then(function (m) {
      check(names(m).indexOf(shared) !== -1, "shared name missing from main");
      return call("obs_enum_scenes", V);
    }).then(function (v) {
      check(names(v).indexOf(shared) !== -1, "shared name missing from vertical");
    });
  });

  /* Deleting a background scene used to select it first, which put it on air through the transition
     and then left whichever scene sorted first on air after the delete. */
  test("removing a background vertical scene leaves the active one on air", function () {
    var doomed = PREFIX + "bg";
    var active;

    return call("obs_get_current_scene", V).then(function (r) {
      active = checkOk(r, "current vertical scene").name;
      return call("obs_create_scene", doomed, V);
    }).then(function (r) {
      checkOk(r, "create the background scene");

      // creation makes it active; put the original back so the removal is of a background scene
      return call("obs_set_current_scene", active, V);
    }).then(function (r) {
      checkOk(r, "restore the active scene");
      return call("dualoutput_removeScene", doomed);
    }).then(function (r) {
      checkOk(r, "removeScene");
      return call("obs_enum_scenes", V);
    }).then(function (listed) {
      check(names(listed).indexOf(doomed) === -1, "the background scene is still listed");
      return call("obs_get_current_scene", V);
    }).then(function (r) {
      checkOk(r, "current vertical scene after the removal");
      check(r.name === active, "the active scene changed from '" + active + "' to '" + r.name + "'");
    });
  });

  test("an unrecognised canvas name is refused, not redirected", function () {
    var bogus = PREFIX + "bogus";
    return call("obs_create_scene", bogus, "verticle").then(function (res) {
      check(!!res.error, "expected an error for canvas 'verticle', got: " + JSON.stringify(res));
      return call("obs_enum_scenes");
    }).then(function (main) {
      check(names(main).indexOf(bogus) === -1, "typo fell through and created the scene on the MAIN canvas");
      return call("obs_enum_scenes", V);
    }).then(function (vert) {
      check(names(vert).indexOf(bogus) === -1, "typo created the scene on the vertical canvas");
    });
  });

  /* The handlers above resolve a scene, so an unknown canvas is refused on the way. These three
     take a canvas and no scene, so nothing else would catch a typo: before they were guarded, each
     one skipped its vertical branch and answered for the main canvas instead. */
  test("a typo is refused by the handlers that take no scene name", function () {
    var bogus = "verticle";

    return call("obs_get_current_scene", bogus).then(function (res) {
      check(!!res.error, "obs_get_current_scene answered for a canvas named '" + bogus + "': " + JSON.stringify(res));
      return call("obs_canvas_get_dimensions", bogus);
    }).then(function (res) {
      check(!!res.error, "obs_canvas_get_dimensions answered for '" + bogus + "': " + JSON.stringify(res));
      return call("obs_enum_scenes", bogus);
    }).then(function (res) {
      // This one answers with an array when it works, so an error object is the only refusal shape.
      check(!Array.isArray(res) && !!res.error,
        "obs_enum_scenes enumerated a canvas named '" + bogus + "': " + JSON.stringify(res));
    });
  });

  test("adds a source to a vertical scene and round-trips its position", function (ctx) {
    ctx.sourceName = PREFIX + "src";
    var ids = ["color_source_v3", "color_source_v2", "color_source"];

    function tryId(i) {
      if (i >= ids.length) return Promise.resolve(null);
      return call("obs_source_create", ids[i], ctx.sourceName, "", "").then(function (r) {
        if (!r.error && !r.__missing && !r.__timeout) return ids[i];
        return tryId(i + 1);
      });
    }

    return tryId(0).then(function (made) {
      check(made, "could not create a color source of any known id");
      return call("obs_scene_add", ctx.sceneA, ctx.sourceName, V);
    }).then(function (r) {
      checkOk(r, "scene_add on vertical");
      check(r.item && typeof r.item.id === "number" && r.item.sourceName === ctx.sourceName && !!r.item.sourceUuid,
        "scene_add on vertical did not return the new item: " + JSON.stringify(r));
      return call("obs_sceneitem_set_pos", ctx.sceneA, ctx.sourceName, 111, 222, V);
    }).then(function (r) {
      checkOk(r, "set_pos on vertical");
      return call("obs_sceneitem_get_pos", ctx.sceneA, ctx.sourceName, V);
    }).then(function (pos) {
      checkOk(pos, "get_pos on vertical");
      check(Math.round(pos.x) === 111 && Math.round(pos.y) === 222,
        "position round-trip gave " + pos.x + "," + pos.y);
    });
  });

  test("scene_add on a main scene returns the item obs_scene_get_items lists", function (ctx) {
    var added;

    return call("obs_scene_add", ctx.sceneSharedMain, ctx.sourceName).then(function (r) {
      added = checkOk(r, "scene_add on main").item;
      check(added && typeof added.id === "number", "no item in the reply: " + JSON.stringify(r));
      return call("obs_scene_get_items", ctx.sceneSharedMain);
    }).then(function (listed) {
      checkOk(listed, "get_items on main");
      check(listed.items.length === 1 && listed.items[0].id === added.id,
        "returned id " + added.id + ", listed " + JSON.stringify(listed.items.map(function (i) { return i.id; })));
      check(listed.items[0].sourceName === added.sourceName && listed.items[0].sourceUuid === added.sourceUuid,
        "returned source " + added.sourceName + "/" + added.sourceUuid + " differs from the listed item");
    });
  });

  test("the same source is not added to the main canvas", function (ctx) {
    return call("obs_scene_get_sources", ctx.mainScenesBefore[0]).then(function (items) {
      var listed = Array.isArray(items)
        ? items.map(function (i) { return i && (i.name || i.sourceName); })
        : [];
      check(listed.indexOf(ctx.sourceName) === -1, "the vertical item also appeared in a main scene");
    });
  });

  /* Equal main and vertical sizes are a perfectly valid setup, so "they differ" proves nothing
     about which canvas was read. Set a size on the vertical canvas and require exactly it back. */
  test("reports vertical canvas dimensions, not the main ones", function (ctx) {
    var w = 540;
    var h = 960;

    return call("dualoutput_getState").then(function (s) {
      checkOk(s, "getState");
      if (!ctx.sizeBefore) ctx.sizeBefore = s.canvas;
      return call("dualoutput_setCanvasSize", w, h);
    }).then(function (applied) {
      checkOk(applied, "setCanvasSize");
      // The canvas aligns what it is given; compare against what it said it took.
      w = applied.width;
      h = applied.height;
      return call("obs_canvas_get_dimensions", V);
    }).then(function (v) {
      checkOk(v, "vertical dimensions");
      check(v.width === w && v.height === h,
        "vertical dimensions are " + v.width + "x" + v.height + ", expected the " + w + "x" + h + " just applied");
      return call("dualoutput_getState");
    }).then(function (s) {
      checkOk(s, "getState after resize");
      check(s.canvas.width === w && s.canvas.height === h,
        "getState reports " + s.canvas.width + "x" + s.canvas.height + ", expected " + w + "x" + h);
    });
  });

  /* ------------------------------------------------------ scene links --- */

  /* The fixture collection gives main a 2000 ms Fade, so a main switch is still running long after
     the vertical canvas (300 ms) could have finished. Anything that waits for vertical to follow
     main is therefore measuring the start of the main transition, not its end. */

  function sleep(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }

  function activeVertical() {
    return call("dualoutput_getState").then(function (s) { return checkOk(s, "getState").active_scene; });
  }

  /* Milliseconds until the vertical canvas reports `name` as its active scene, or -1. */
  function waitActive(name, budgetMs) {
    var t0 = Date.now();

    function poll() {
      return activeVertical().then(function (active) {
        if (active === name) return Date.now() - t0;
        if (Date.now() - t0 >= budgetMs) return -1;
        return sleep(50).then(poll);
      });
    }

    return poll();
  }

  function setMain(name) {
    return call("obs_set_current_scene", name).then(function (r) { checkOk(r, "set main scene " + name); });
  }

  function setVertical(name) {
    return call("obs_set_current_scene", name, V).then(function (r) { checkOk(r, "set vertical scene " + name); });
  }

  function link(main, vertical) {
    return call("dualoutput_setSceneLink", main, vertical).then(function (r) { return checkOk(r, "setSceneLink(" + main + ", " + vertical + ")"); });
  }

  function getLinks() {
    return call("dualoutput_getSceneLinks").then(function (r) { return checkOk(r, "getSceneLinks").links; });
  }

  function linkFor(links, main) {
    return links.filter(function (l) { return l.main_scene === main; })[0];
  }

  function unlinkAll(ctx) {
    return link(ctx.h1, "").then(function () { return link(ctx.h2, ""); });
  }

  /* Both canvases on a known scene with no links in play, so the next step starts from rest. */
  function prepare(ctx, main, vertical) {
    return unlinkAll(ctx).then(function () {
      return setMain(main);
    }).then(function () {
      return sleep(300);
    }).then(function () {
      return setVertical(vertical);
    }).then(function () {
      return waitActive(vertical, 2000);
    }).then(function (ms) {
      check(ms >= 0, "could not put the vertical canvas on " + vertical);
    });
  }

  test("scene links: setup", function (ctx) {
    check(ctx.mainScenesBefore.length >= 2, "the collection needs two main scenes, found " + ctx.mainScenesBefore.length);
    ctx.lv1 = PREFIX + "lv1";
    ctx.lv2 = PREFIX + "lv2";

    return call("obs_get_current_scene").then(function (r) {
      ctx.programBefore = checkOk(r, "current main scene").name;
      ctx.h1 = ctx.programBefore;
      ctx.h2 = ctx.mainScenesBefore.filter(function (n) { return n !== ctx.h1; })[0];
      check(!!ctx.h2, "no second main scene to link");
      return call("dualoutput_getState");
    }).then(function (s) {
      ctx.enabledBefore = checkOk(s, "getState").enabled;
      return getLinks();
    }).then(function (links) {
      ctx.linksBefore = {};
      ctx.linksBefore[ctx.h1] = (linkFor(links, ctx.h1) || {}).vertical_scene || "";
      ctx.linksBefore[ctx.h2] = (linkFor(links, ctx.h2) || {}).vertical_scene || "";
      return call("obs_create_scene", ctx.lv1, V);
    }).then(function (r) {
      checkOk(r, "create " + ctx.lv1);
      return call("obs_create_scene", ctx.lv2, V);
    }).then(function (r) {
      checkOk(r, "create " + ctx.lv2);
    });
  });

  // 1
  test("a link is stored and reported by getSceneLinks and getState", function (ctx) {
    return link(ctx.h2, ctx.lv1).then(function () {
      return getLinks();
    }).then(function (links) {
      var l = linkFor(links, ctx.h2);
      check(!!l, "the link is not listed: " + JSON.stringify(links));
      check(l.vertical_scene === ctx.lv1, "linked to " + l.vertical_scene + ", expected " + ctx.lv1);
      check(!!l.main_uuid && !!l.vertical_uuid && l.main_uuid !== l.vertical_uuid, "uuids missing: " + JSON.stringify(l));
      return call("dualoutput_getState");
    }).then(function (s) {
      checkOk(s, "getState");
      check(Array.isArray(s.scene_links), "getState has no scene_links array");
      check(!!linkFor(s.scene_links, ctx.h2), "getState.scene_links does not list the link");
    });
  });

  // 2
  test("linking the scene on program switches the vertical canvas at once", function (ctx) {
    return prepare(ctx, ctx.h1, ctx.lv2).then(function () {
      return link(ctx.h1, ctx.lv1);
    }).then(function () {
      return waitActive(ctx.lv1, 5000);
    }).then(function (ms) {
      check(ms >= 0, "the vertical canvas did not move to the link of the scene on program");
    });
  });

  // 3
  test("unlinking never switches the vertical canvas", function (ctx) {
    return prepare(ctx, ctx.h1, ctx.lv2).then(function () {
      return link(ctx.h1, ctx.lv1);
    }).then(function () {
      return waitActive(ctx.lv1, 5000);
    }).then(function () {
      return setVertical(ctx.lv2);
    }).then(function () {
      return link(ctx.h1, "");
    }).then(function () {
      return sleep(500);
    }).then(function () {
      return activeVertical();
    }).then(function (active) {
      check(active === ctx.lv2, "unlinking moved the vertical canvas to " + active);
      return getLinks();
    }).then(function (links) {
      check(!linkFor(links, ctx.h1), "the removed link is still listed");
    });
  });

  // 4
  test("setting a link replaces the previous one and an empty name removes only that one", function (ctx) {
    return unlinkAll(ctx).then(function () {
      return link(ctx.h2, ctx.lv1);
    }).then(function () {
      return link(ctx.h2, ctx.lv2);
    }).then(function () {
      return link(ctx.h1, ctx.lv1);
    }).then(function () {
      return getLinks();
    }).then(function (links) {
      var mine = links.filter(function (l) { return l.main_scene === ctx.h2; });
      check(mine.length === 1 && mine[0].vertical_scene === ctx.lv2, "expected one link " + ctx.h2 + " -> " + ctx.lv2 + ", got " + JSON.stringify(mine));
      return link(ctx.h2, "");
    }).then(function () {
      return getLinks();
    }).then(function (links) {
      check(!linkFor(links, ctx.h2), "the link was not removed");
      check(!!linkFor(links, ctx.h1), "removing one link removed another");
    });
  });

  // 5
  test("several main scenes may share one vertical scene", function (ctx) {
    return unlinkAll(ctx).then(function () {
      return link(ctx.h1, ctx.lv2);
    }).then(function () {
      return link(ctx.h2, ctx.lv2);
    }).then(function () {
      return getLinks();
    }).then(function (links) {
      var a = linkFor(links, ctx.h1);
      var b = linkFor(links, ctx.h2);
      check(a && b && a.vertical_scene === ctx.lv2 && b.vertical_scene === ctx.lv2, "both links should name " + ctx.lv2 + ": " + JSON.stringify(links));
    });
  });

  // 6
  test("a bad link request is refused and changes nothing", function (ctx) {
    var before;

    return unlinkAll(ctx).then(function () {
      return link(ctx.h1, ctx.lv1);
    }).then(function () {
      return getLinks();
    }).then(function (links) {
      before = JSON.stringify(links);
      return call("dualoutput_setSceneLink", PREFIX + "nope", ctx.lv1);
    }).then(function (r) {
      check(typeof r.error === "string" && r.error.indexOf("main-canvas scene") !== -1, "unknown main scene: " + JSON.stringify(r));
      return call("dualoutput_setSceneLink", ctx.h2, PREFIX + "nope");
    }).then(function (r) {
      check(typeof r.error === "string" && r.error.indexOf("vertical scene") !== -1, "unknown vertical scene: " + JSON.stringify(r));
      // exists only on the vertical canvas, so it is not a main scene
      return call("dualoutput_setSceneLink", ctx.lv1, ctx.lv2);
    }).then(function (r) {
      check(!!r.error, "a vertical-only scene was accepted as the main side: " + JSON.stringify(r));
      return call("dualoutput_setSceneLink", ctx.h2);
    }).then(function (r) {
      check(!!r.error, "a missing second scene name was accepted: " + JSON.stringify(r));
      return call("dualoutput_setSceneLink", "", ctx.lv1);
    }).then(function (r) {
      check(!!r.error, "an empty main scene name was accepted: " + JSON.stringify(r));
      return getLinks();
    }).then(function (links) {
      check(JSON.stringify(links) === before, "a refused request changed the links");
    });
  });

  // 7
  test("an unlinked main scene leaves the vertical canvas alone", function (ctx) {
    return prepare(ctx, ctx.h1, ctx.lv2).then(function () {
      return link(ctx.h1, ctx.lv1);
    }).then(function () {
      return setVertical(ctx.lv2);
    }).then(function () {
      return setMain(ctx.h2);
    }).then(function () {
      return sleep(1000);
    }).then(function () {
      return activeVertical();
    }).then(function (active) {
      check(active === ctx.lv2, "switching to an unlinked scene moved the vertical canvas to " + active);
    });
  });

  // 8
  test("switching main to a linked scene moves the vertical canvas", function (ctx) {
    return prepare(ctx, ctx.h2, ctx.lv2).then(function () {
      return link(ctx.h1, ctx.lv1);
    }).then(function () {
      return setMain(ctx.h1);
    }).then(function () {
      return waitActive(ctx.lv1, 5000);
    }).then(function (ms) {
      check(ms >= 0, "the vertical canvas did not follow the main switch");
    });
  });

  // 9
  test("deleting either scene drops the link", function (ctx) {
    var lm = PREFIX + "lm";
    var lv = PREFIX + "lv3";

    return call("obs_create_scene", lm).then(function (r) {
      checkOk(r, "create main scene");
      return call("obs_create_scene", lv, V);
    }).then(function (r) {
      checkOk(r, "create vertical scene");
      return link(lm, ctx.lv1);
    }).then(function () {
      return link(ctx.h2, lv);
    }).then(function () {
      return getLinks();
    }).then(function (links) {
      check(!!linkFor(links, lm) && !!linkFor(links, ctx.h2), "setup links missing: " + JSON.stringify(links));
      return call("obs_source_destroy", lm);
    }).then(function (r) {
      checkOk(r, "destroy main scene");
      return call("dualoutput_removeScene", lv);
    }).then(function (r) {
      checkOk(r, "remove vertical scene");
      return getLinks();
    }).then(function (links) {
      check(!linkFor(links, lm), "the link of the deleted main scene is still listed");
      check(!linkFor(links, ctx.h2), "the link to the deleted vertical scene is still listed");
    });
  });

  // 10
  test("disabling, switching and enabling keeps the vertical canvas in line", function (ctx) {
    return prepare(ctx, ctx.h1, ctx.lv1).then(function () {
      return link(ctx.h1, ctx.lv1);
    }).then(function () {
      return link(ctx.h2, ctx.lv2);
    }).then(function () {
      return call("dualoutput_setEnabled", false);
    }).then(function (r) {
      checkOk(r, "disable");
      return setMain(ctx.h2);
    }).then(function () {
      return waitActive(ctx.lv2, 5000);
    }).then(function (ms) {
      check(ms >= 0, "links stopped being followed while dual output was disabled");
      return setMain(ctx.h1);
    }).then(function () {
      return waitActive(ctx.lv1, 5000);
    }).then(function () {
      return setVertical(ctx.lv2);
    }).then(function () {
      return call("dualoutput_setEnabled", true);
    }).then(function (r) {
      checkOk(r, "enable");
      return waitActive(ctx.lv1, 5000);
    }).then(function (ms) {
      check(ms >= 0, "enabling did not bring the vertical canvas in line with the program scene's link");
    });
  });

  // 11
  test("a main scene that shares its name with a vertical scene links by canvas", function (ctx) {
    var shared = ctx.sceneSharedMain;

    return link(shared, ctx.lv1).then(function () {
      return getLinks();
    }).then(function (links) {
      var l = linkFor(links, shared);
      check(!!l && l.vertical_scene === ctx.lv1, "the shared-name main scene did not link: " + JSON.stringify(links));
      return link(shared, "");
    });
  });

  // 12
  test("a manual vertical change sticks until main changes scene", function (ctx) {
    return prepare(ctx, ctx.h1, ctx.lv2).then(function () {
      return link(ctx.h1, ctx.lv1);
    }).then(function () {
      return link(ctx.h2, ctx.lv2);
    }).then(function () {
      return waitActive(ctx.lv1, 5000);
    }).then(function (ms) {
      check(ms >= 0, "linking the program scene did not switch");
      return setVertical(ctx.lv2);
    }).then(function () {
      return sleep(800);
    }).then(function () {
      return activeVertical();
    }).then(function (active) {
      check(active === ctx.lv2, "the manual change was undone: " + active);
      return setMain(ctx.h2);
    }).then(function () {
      return sleep(300);
    }).then(function () {
      return setMain(ctx.h1);
    }).then(function () {
      return waitActive(ctx.lv1, 5000);
    }).then(function (ms) {
      check(ms >= 0, "main changing scene did not bring the link back");
    });
  });

  // 13
  test("the vertical canvas starts switching with the main transition", function (ctx) {
    var t0;

    return prepare(ctx, ctx.h2, ctx.lv2).then(function () {
      return link(ctx.h1, ctx.lv1);
    }).then(function () {
      return link(ctx.h2, ctx.lv2);
    }).then(function () {
      // main has to be idle, or this would retarget a running transition and be reconciled instead of started
      return sleep(2500);
    }).then(function () {
      t0 = Date.now();
      return setMain(ctx.h1);
    }).then(function () {
      return waitActive(ctx.lv1, 1000 - (Date.now() - t0));
    }).then(function (ms) {
      /* main fades for 2000 ms, so only a switch that begins with the transition can land inside
         the first second; following at the end of it (SCENE_CHANGED alone) could not */
      check(ms >= 0 && Date.now() - t0 < 1000, "the vertical canvas did not switch within 1000 ms of a 2000 ms main transition");
    });
  });

  // 14
  test("rapid main switches leave the vertical canvas on the last link", function (ctx) {
    return prepare(ctx, ctx.h2, ctx.lv2).then(function () {
      return link(ctx.h1, ctx.lv1);
    }).then(function () {
      return link(ctx.h2, ctx.lv2);
    }).then(function () {
      return sleep(2500);
    }).then(function () {
      return setMain(ctx.h1);
    }).then(function () {
      return sleep(200);
    }).then(function () {
      return setMain(ctx.h2);
    }).then(function () {
      return waitActive(ctx.lv2, 2000);
    }).then(function (ms) {
      check(ms >= 0, "the vertical canvas did not end on " + ctx.lv2 + " right after the second switch");
      return sleep(800);
    }).then(function () {
      return activeVertical();
    }).then(function (active) {
      check(active === ctx.lv2, "the vertical canvas drifted to " + active + " after settling");
    });
  });

  function currentMain() {
    return call("obs_get_current_scene").then(function (r) { return checkOk(r, "current main scene").name; });
  }

  // 15
  test("selecting a vertical scene through the API never switches main", function (ctx) {
    return prepare(ctx, ctx.h1, ctx.lv1).then(function () {
      return link(ctx.h1, ctx.lv1);
    }).then(function () {
      return link(ctx.h2, ctx.lv2);
    }).then(function () {
      return sleep(2500);
    }).then(function () {
      return setVertical(ctx.lv2);
    }).then(function () {
      // longer than main's 2000 ms fade, so a switch that started now would have shown
      return sleep(2500);
    }).then(function () {
      return currentMain();
    }).then(function (main) {
      check(main === ctx.h1, "main moved to " + main + " after a vertical selection");
      return activeVertical();
    }).then(function (active) {
      check(active === ctx.lv2, "the manual vertical selection did not stick: " + active);
    });
  });

  // 16
  test("a link follow does not bounce main to the first linked scene", function (ctx) {
    var lmA = PREFIX + "lmA";
    var lmB = PREFIX + "lmB";

    function followAndSettle(main) {
      return setVertical(ctx.lv1).then(function () {
        return setMain(main);
      }).then(function () {
        return waitActive(ctx.lv2, 5000);
      }).then(function (ms) {
        check(ms >= 0, "main on " + main + " did not bring the vertical canvas to " + ctx.lv2);
        return sleep(2500);
      }).then(function () {
        return currentMain();
      }).then(function (current) {
        check(current === main, "main bounced to " + current + " after following the link from " + main);
        return activeVertical();
      }).then(function (active) {
        check(active === ctx.lv2, "the vertical canvas ended on " + active);
      });
    }

    return call("obs_create_scene", lmA).then(function (r) {
      checkOk(r, "create " + lmA);
      return call("obs_create_scene", lmB);
    }).then(function (r) {
      checkOk(r, "create " + lmB);
      return link(lmA, ctx.lv2);
    }).then(function () {
      return link(lmB, ctx.lv2);
    }).then(function () {
      return prepare(ctx, ctx.h1, ctx.lv1);
    }).then(function () {
      // whichever of the two is second in the main dock is the one a misplaced reverse switch would move
      return followAndSettle(lmA);
    }).then(function () {
      return followAndSettle(lmB);
    }).then(function () {
      return link(lmA, "");
    }).then(function () {
      return link(lmB, "");
    });
  });

  test("stream settings round-trip", function (ctx) {
    return call("dualoutput_getStreamSettings").then(function (before) {
      ctx.settingsBefore = checkOk(before, "getStreamSettings");
      return call("dualoutput_setStreamSettings", JSON.stringify({
        server: "rtmp://127.0.0.1/slt", key: "slt-key", use_auth: true, username: "slt-user", password: "slt-pass",
        encoder_id: "obs_x264", video_bitrate: 3210, audio_bitrate: 96, audio_track: 1, auto_start: true
      }));
    }).then(function (r) {
      checkOk(r, "setStreamSettings");
      return call("dualoutput_getStreamSettings");
    }).then(function (got) {
      checkOk(got, "getStreamSettings after set");
      check(got.server === "rtmp://127.0.0.1/slt", "server not stored, got: " + got.server);
      check(got.key === "slt-key", "key not stored");
      check(got.username === "slt-user", "username not stored, got: " + got.username);
      check(got.password === "slt-pass", "password not stored");
      check(got.use_auth === true, "use_auth not stored");
      check(got.auto_start === true, "auto_start not stored");
      check(got.video_bitrate === 3210, "video_bitrate not stored, got: " + got.video_bitrate);
      check(got.audio_bitrate === 96, "audio_bitrate not stored");
    });
  });

  /* Every field, not just the one that happened to be guarded. The previous version passed a
     non-empty server and key, so it never exercised the case where an empty string was assigned
     straight over a stored credential. */
  test("a partial update keeps the values it omits", function () {
    // Only the video bitrate is supplied. Everything else is left out entirely - an empty string
    // is now a request to clear, which is the next test.
    return call("dualoutput_setStreamSettings", JSON.stringify({ video_bitrate: 4200 })).then(function (r) {
      checkOk(r, "partial setStreamSettings");
      return call("dualoutput_getStreamSettings");
    }).then(function (got) {
      checkOk(got, "getStreamSettings after partial");
      check(got.video_bitrate === 4200, "video_bitrate did not update, got: " + got.video_bitrate);
      check(got.server === "rtmp://127.0.0.1/slt", "server was cleared by an empty string, got: " + got.server);
      check(got.key === "slt-key", "key was cleared by an empty string");
      check(got.username === "slt-user", "username was cleared by an empty string");
      check(got.password === "slt-pass", "password was cleared by an empty string");
      check(got.use_auth === true, "use_auth was switched off by an omitted boolean");
      check(got.auto_start === true, "auto_start was switched off by an omitted boolean");
      check(got.audio_bitrate === 96, "audio_bitrate was clobbered by 0");
      check(got.encoder_id && got.encoder_id.length > 0, "encoder_id was cleared by an empty string");
    });
  });

  /* The other half of presence-means-intent, and the reason it exists: with an empty string
     indistinguishable from an omitted argument there was no way to remove a stored stream key. */
  test("an empty string clears a stored value", function () {
    return call("dualoutput_setStreamSettings", JSON.stringify({ key: "" })).then(function (r) {
      checkOk(r, "setStreamSettings clearing the key");
      return call("dualoutput_getStreamSettings");
    }).then(function (got) {
      checkOk(got, "getStreamSettings after clearing");
      check(got.key === "", "key was not cleared, got: " + JSON.stringify(got.key));
      check(got.server === "rtmp://127.0.0.1/slt", "clearing the key also disturbed the server");
      return call("dualoutput_setStreamSettings", JSON.stringify({ key: "slt-key" }));
    }).then(function (r) {
      checkOk(r, "restoring the key");
    });
  });

  test("an explicit null keeps the stored value", function () {
    return call("dualoutput_setStreamSettings", JSON.stringify({ key: null, server: null, video_bitrate: null }))
      .then(function (r) {
        checkOk(r, "setStreamSettings with nulls");
        return call("dualoutput_getStreamSettings");
      }).then(function (got) {
        checkOk(got, "getStreamSettings after nulls");
        check(got.key === "slt-key", "null cleared the key, got: " + JSON.stringify(got.key));
        check(got.server === "rtmp://127.0.0.1/slt", "null changed the server, got: " + got.server);
        check(got.video_bitrate === 4200, "null changed the bitrate, got: " + got.video_bitrate);
      });
  });

  /* Each of these is refused before anything is applied, so the stored settings must be exactly what
     the earlier tests left - including the valid key sent alongside the bad one. */
  function rejects(name, args, expected) {
    test("a bad settings argument is refused: " + name, function (ctx) {
      return call("dualoutput_getStreamSettings").then(function (before) {
        ctx.before = checkOk(before, "getStreamSettings before");
        return call.apply(null, ["dualoutput_setStreamSettings"].concat(args));
      }).then(function (r) {
        check(typeof r.error === "string" && r.error.indexOf(expected) !== -1,
          "expected an error containing '" + expected + "', got: " + JSON.stringify(r));
        return call("dualoutput_getStreamSettings");
      }).then(function (after) {
        checkOk(after, "getStreamSettings after a refused update");
        check(JSON.stringify(after) === JSON.stringify(ctx.before), "a refused update changed the stored settings");
      });
    });
  }

  rejects("an object instead of a string", [{ video_bitrate: 5000 }], "must be a JSON string");
  rejects("malformed json", ['{"key": "x"'], "is not valid JSON");
  rejects("a json array", ['[{"key": "x"}]'], "must be a JSON object");
  rejects("an unknown key", [JSON.stringify({ key: "other", videoBitrate: 5000 })], "Unknown stream setting: videoBitrate");
  rejects("a wrongly typed value", [JSON.stringify({ key: "other", video_bitrate: "3000" })], "video_bitrate must be a number");

  rejects("a video bitrate below the minimum", [JSON.stringify({ video_bitrate: 499 })], "video_bitrate must be between 500 and 100000");
  rejects("a video bitrate above the maximum", [JSON.stringify({ video_bitrate: 100001 })], "video_bitrate must be between 500 and 100000");
  rejects("an audio bitrate below the minimum", [JSON.stringify({ audio_bitrate: 63 })], "audio_bitrate must be between 64 and 320");
  rejects("an audio bitrate above the maximum", [JSON.stringify({ audio_bitrate: 321 })], "audio_bitrate must be between 64 and 320");

  test("a bitrate of zero is refused, not ignored", function () {
    return call("dualoutput_setStreamSettings", JSON.stringify({ video_bitrate: 0 }))
      .then(function (r) {
        check(!!r.error, "expected an error for video_bitrate 0, got: " + JSON.stringify(r));
        return call("dualoutput_getStreamSettings");
      }).then(function (got) {
        checkOk(got, "getStreamSettings after a refused bitrate");
        check(got.video_bitrate === 4200, "a refused bitrate still changed the stored one, got: " + got.video_bitrate);
      });
  });

  test("an out of range audio track is refused, not clamped", function () {
    return call("dualoutput_setStreamSettings", JSON.stringify({ audio_track: 99 }))
      .then(function (r) {
        check(!!r.error, "expected an error for audio track 99, got: " + JSON.stringify(r));
        return call("dualoutput_getStreamSettings");
      }).then(function (got) {
        checkOk(got, "getStreamSettings after a refused track");
        // The refusal has to leave the stored track alone, or it is a clamp with extra steps.
        check(got.audio_track === 1, "a refused track still changed the stored one, got: " + got.audio_track);
      });
  });

  test("enhanced_broadcasting mode refuses to start our own output", function (ctx) {
    return call("dualoutput_getState").then(function (s0) {
      checkOk(s0, "getState");
      ctx.modeBefore = s0.output_mode;
      return call("dualoutput_setOutputMode", "enhanced_broadcasting");
    }).then(function (r) {
      checkOk(r, "setOutputMode(eb)");
      return call("dualoutput_getState");
    }).then(function (s1) {
      check(s1.output_mode === "enhanced_broadcasting", "mode did not change, got: " + s1.output_mode);
      return call("dualoutput_startStream");
    }).then(function (started) {
      check(!!started.error, "startStream was allowed in enhanced_broadcasting mode");
      return call("dualoutput_setOutputMode", "rtmp");
    }).then(function (r) {
      checkOk(r, "setOutputMode(rtmp)");
      return call("dualoutput_getState");
    }).then(function (s2) {
      check(s2.output_mode === "rtmp", "mode did not revert to rtmp");
    });
  });

  test("an invalid output mode is rejected", function () {
    return call("dualoutput_setOutputMode", "sideways").then(function (res) {
      check(!!res.error, "expected an error for an unknown mode");
      return call("dualoutput_getState");
    }).then(function (s) {
      check(s.output_mode === "rtmp", "an invalid mode changed the stored mode");
    });
  });

  test("canvas size reports what was actually applied", function (ctx) {
    return call("dualoutput_getState").then(function (s) {
      checkOk(s, "getState");
      if (!ctx.sizeBefore) ctx.sizeBefore = s.canvas;
      // 1079 is not 4-aligned; width should come back aligned to a multiple of 4.
      return call("dualoutput_setCanvasSize", 1079, 1920);
    }).then(function (applied) {
      checkOk(applied, "setCanvasSize");
      check(typeof applied.width === "number", "no width returned");
      check(applied.width % 4 === 0, "returned width is not 4-aligned: " + applied.width);
      check(applied.height % 2 === 0, "returned height is not 2-aligned: " + applied.height);
    });
  });

  /* Last, because it briefly starts an output. The size guard has no other coverage: every other
     test runs with the stream idle, which is the branch that was already correct. */
  test("a resize is refused while the stream is live", function (ctx) {
    return call("dualoutput_getState").then(function (s) {
      checkOk(s, "getState");
      if (!ctx.sizeBefore) ctx.sizeBefore = s.canvas;
      if (!ctx.modeBefore) ctx.modeBefore = s.output_mode;
      // Nothing is listening there. startStream returns once the output is accepted, not once it
      // connects, and "starting" is already not "idle" - which is all the guard looks at.
      // Server and key only - everything else keeps whatever the earlier tests left.
      return call("dualoutput_setStreamSettings", JSON.stringify({ server: "rtmp://127.0.0.1:1/none", key: "k" }));
    }).then(function (r) {
      checkOk(r, "setStreamSettings for the live check");
      return call("dualoutput_startStream");
    }).then(function (started) {
      checkOk(started, "startStream");
      check(started.stream_state !== "idle", "the output never left idle, nothing to guard against");
      return call("dualoutput_setCanvasSize", 720, 1280);
    }).then(function (res) {
      check(!!res.error, "a resize was accepted while the stream was live: " + JSON.stringify(res));
      return call("dualoutput_getState");
    }).then(function (s) {
      // The refusal has to leave the stored size alone: reporting a size the canvas never took is
      // the actual defect, and it outlives the stream.
      check(!(s.canvas.width === 720 && s.canvas.height === 1280),
        "the refused size was stored anyway, getState reports " + s.canvas.width + "x" + s.canvas.height);
      return call("dualoutput_stopStream");
    });
  });

  /* The main stream service. The snapshot is taken by the first test that changes it, and the
     cleanup puts it back. */
  function serviceBefore(ctx) {
    if (ctx.serviceBefore) return Promise.resolve();
    return call("obs_get_stream_settings").then(function (r) { ctx.serviceBefore = checkOk(r, "obs_get_stream_settings"); });
  }

  test("obs_set_stream_settings with a service name creates a real rtmp_common service with an Enhanced Broadcasting config", function (ctx) {
    return serviceBefore(ctx).then(function () {
      return call("obs_set_stream_settings", "rtmp_common", "", "auto", false, "", "", "slt-key", "Twitch");
    }).then(function (r) {
      checkOk(r, "obs_set_stream_settings Twitch");
      check(r.type === "rtmp_common", "type was " + r.type);
      check(r.service === "Twitch", "service was " + r.service);
      check(r.server === "auto", "server was " + r.server);
      check(r.eb_config_url_present === true, "Twitch did not advertise a multitrack config url");
      return call("obs_get_stream_settings");
    }).then(function (got) {
      checkOk(got, "obs_get_stream_settings after Twitch");
      check(got.service === "Twitch" && got.server === "auto" && got.key === "slt-key", "not stored: " + JSON.stringify(got));
    });
  });

  test("an unknown rtmp_common service name is refused and the previous service stays", function () {
    return call("obs_set_stream_settings", "rtmp_common", "", "auto", false, "", "", "other-key", "__slt_no_such_service").then(function (r) {
      check(typeof r.error === "string" && r.error.length > 0, "no error for an unknown service: " + JSON.stringify(r));
      return call("obs_get_stream_settings");
    }).then(function (got) {
      checkOk(got, "obs_get_stream_settings after the refusal");
      check(got.service === "Twitch" && got.key === "slt-key", "the previous service was replaced: " + JSON.stringify(got));
    });
  });

  test("the legacy seven argument obs_set_stream_settings still round-trips rtmp_custom", function () {
    return call("obs_set_stream_settings", "rtmp_custom", "RTMP", "rtmp://127.0.0.1/slt-svc", true, "slt-user", "slt-pass", "custom-key").then(function (r) {
      checkOk(r, "obs_set_stream_settings rtmp_custom");
      check(r.type === "rtmp_custom", "type was " + r.type);
      check(r.server === "rtmp://127.0.0.1/slt-svc", "server was " + r.server);
      check(r.eb_config_url_present === false, "a custom service reported a config url");
      return call("obs_get_stream_settings");
    }).then(function (got) {
      checkOk(got, "obs_get_stream_settings after custom");
      check(got.server === "rtmp://127.0.0.1/slt-svc" && got.key === "custom-key", "not stored: " + JSON.stringify(got));
      check(got.use_auth === true && got.username === "slt-user" && got.password === "slt-pass", "auth not stored: " + JSON.stringify(got));
    });
  });

  test("getState reports eb_profile_enabled", function () {
    return call("dualoutput_getState").then(function (s) {
      checkOk(s, "getState");
      check(typeof s.eb_profile_enabled === "boolean", "eb_profile_enabled is " + typeof s.eb_profile_enabled);
    });
  });

  test("getState reports the multitrack mirror and the main stream attempt", function () {
    return call("dualoutput_getState").then(function (s) {
      checkOk(s, "getState");
      ["eb_will_attempt", "eb_needs_rebuild", "eb_canvas_claimed", "vertical_in_main_stream"].forEach(function (k) {
        check(typeof s[k] === "boolean", k + " is " + typeof s[k]);
      });
      check(s.main_stream === "idle", "main_stream was " + s.main_stream + " with nothing streaming");
      check(s.vertical_in_main_stream === false, "vertical_in_main_stream was set with nothing streaming");
    });
  });

  test("obs_set_stream_settings reports the multitrack mirror", function () {
    return call("obs_set_stream_settings", "rtmp_custom", "RTMP", "rtmp://127.0.0.1/slt-svc", false, "", "", "mirror-key").then(function (r) {
      checkOk(r, "obs_set_stream_settings rtmp_custom");
      check(typeof r.eb_will_attempt === "boolean", "eb_will_attempt is " + typeof r.eb_will_attempt);
      check(typeof r.eb_needs_rebuild === "boolean", "eb_needs_rebuild is " + typeof r.eb_needs_rebuild);
    });
  });

  /* The claim is the profile's MultitrackExtraCanvas, which only the mode and the enabled flag move. */
  test("eb_canvas_claimed follows the output mode and the enabled flag", function (ctx) {
    function claimed() {
      return call("dualoutput_getState").then(function (s) {
        checkOk(s, "getState");
        return s.eb_canvas_claimed;
      });
    }

    return call("dualoutput_getState").then(function (s0) {
      checkOk(s0, "getState");
      if (typeof ctx.enabledBefore !== "boolean") ctx.enabledBefore = s0.enabled;
      if (!ctx.modeBefore) ctx.modeBefore = s0.output_mode;
      return call("dualoutput_setOutputMode", "rtmp");
    }).then(function (r) {
      checkOk(r, "setOutputMode(rtmp)");
      return claimed();
    }).then(function (c) {
      check(c === false, "claimed in rtmp mode");
      return call("dualoutput_setOutputMode", "enhanced_broadcasting");
    }).then(function (r) {
      checkOk(r, "setOutputMode(eb)");
      return claimed();
    }).then(function (c) {
      check(c === true, "not claimed in enhanced_broadcasting mode");
      return call("dualoutput_setOutputMode", "rtmp");
    }).then(function (r) {
      checkOk(r, "setOutputMode(rtmp) again");
      return claimed();
    }).then(function (c) {
      check(c === false, "still claimed after going back to rtmp");
      return call("dualoutput_setOutputMode", "enhanced_broadcasting");
    }).then(function (r) {
      checkOk(r, "setOutputMode(eb) again");
      return call("dualoutput_setEnabled", false);
    }).then(function (r) {
      checkOk(r, "setEnabled(false)");
      return claimed();
    }).then(function (c) {
      check(c === false, "still claimed while disabled");
      return call("dualoutput_setEnabled", true);
    }).then(function (r) {
      checkOk(r, "setEnabled(true)");
      return claimed();
    }).then(function (c) {
      check(c === true, "not re-claimed when re-enabled in enhanced_broadcasting mode");
      return call("dualoutput_setOutputMode", "rtmp");
    }).then(function (r) {
      checkOk(r, "setOutputMode(rtmp) at the end");
    });
  });

  /* ----------------------------------------------------------- cleanup --- */

  /* Resolves true once the output reports idle, false if the budget runs out. Cleanup carries on
     either way - a stuck output is not a reason to abandon tidying - but the caller has to know,
     because everything after this depends on the output being down and would otherwise fail
     silently while the run still reported green. */
  function waitForIdle(budgetMs) {
    var deadline = Date.now() + budgetMs;

    function poll() {
      return call("dualoutput_getState").then(function (s) {
        if (s.error) return false;
        if (s.stream_state === "idle") return true;
        if (Date.now() >= deadline) return false;
        return new Promise(function (r) { setTimeout(r, 100); }).then(poll);
      });
    }

    return poll();
  }

  // A service name means rtmp_common, none means rtmp_custom. Legacy obs_set_stream_settings stored
  // the type id in "service", so those values are types, not names.
  function restoreService(restore, b) {
    if (b.service === "rtmp_custom") return restore("stream service", call("obs_set_stream_settings", "rtmp_custom", b.protocol, b.server, b.use_auth, b.username, b.password, b.key));
    if (b.service === "rtmp_common") return restore("stream service", call("obs_set_stream_settings", "rtmp_common", b.protocol, b.server, b.use_auth, b.username, b.password, b.key));
    if (b.service) return restore("stream service", call("obs_set_stream_settings", "rtmp_common", b.protocol, b.server, b.use_auth, b.username, b.password, b.key, b.service));
    return restore("stream service", call("obs_set_stream_settings", b.server ? "rtmp_custom" : "rtmp_common", b.protocol, b.server, b.use_auth, b.username, b.password, b.key));
  }

  function cleanup(ctx) {
    var removed = [];
    var problems = [];
    ctx = ctx || {};

    // A restore that answered with an error left the setting where the tests put it, which is
    // exactly the thing cleanup claims not to do. Recorded rather than thrown, so the rest still runs.
    function restore(what, promise) {
      return promise.then(function (r) {
        if (r && r.error) problems.push(what + ": " + r.error);
        return r;
      });
    }

    // Before anything else: a live output would make the setCanvasSize restore below fail, and a
    // test that threw part way through its live section may have left one running. stopStream
    // returns when stopping is *requested*, so the wait matters - without it the restore races the
    // teardown and its error is swallowed.
    return call("dualoutput_stopStream").then(function () {
      return waitForIdle(8000);
    }).then(function (idle) {
      if (!idle) problems.push("the output never reached idle, so the restores below were made against a live one");

      // Links first, so putting main back below cannot move the vertical canvas.
      if (!ctx.h1) return null;
      return restore("scene links", call("dualoutput_setSceneLink", ctx.h1, ctx.linksBefore ? ctx.linksBefore[ctx.h1] : "")).then(function () {
        return restore("scene links", call("dualoutput_setSceneLink", ctx.h2, ctx.linksBefore ? ctx.linksBefore[ctx.h2] : ""));
      }).then(function () {
        return restore("main scene", call("obs_set_current_scene", ctx.programBefore));
      });
    }).then(function () {
      return typeof ctx.enabledBefore === "boolean" ? restore("enabled", call("dualoutput_setEnabled", ctx.enabledBefore)) : null;
    }).then(function () {
      return call("obs_enum_scenes", V);
    }).then(function (list) {
      var doomed = names(list).filter(function (n) { return n.indexOf(PREFIX) === 0; });

      return doomed.reduce(function (chain, n) {
        return chain.then(function () {
          return call("dualoutput_removeScene", n).then(function (r) {
            if (!r.error) removed.push("vertical:" + n);
          });
        });
      }, Promise.resolve());
    }).then(function () {
      return call("obs_enum_scenes");
    }).then(function (list) {
      // Main-canvas scenes go through obs_source_destroy; scenes are sources.
      var doomed = names(list).filter(function (n) { return n.indexOf(PREFIX) === 0; });

      return doomed.reduce(function (chain, n) {
        return chain.then(function () {
          return call("obs_source_destroy", n).then(function (r) {
            if (!r.error) removed.push("main:" + n);
          });
        });
      }, Promise.resolve());
    }).then(function () {
      return ctx.sourceName ? call("obs_source_destroy", ctx.sourceName) : null;
    }).then(function () {
      return ctx.sizeBefore
        ? restore("canvas size", call("dualoutput_setCanvasSize", ctx.sizeBefore.width, ctx.sizeBefore.height))
        : null;
    }).then(function () {
      return ctx.modeBefore ? restore("output mode", call("dualoutput_setOutputMode", ctx.modeBefore)) : null;
    }).then(function () {
      return ctx.serviceBefore ? restoreService(restore, ctx.serviceBefore) : null;
    }).then(function () {
      if (!ctx.settingsBefore) return null;
      var b = JSON.parse(JSON.stringify(ctx.settingsBefore));
      // Exact, including fields that started empty: "" clears, so the originals go back whatever
      // they were. Bitrates and the track are only sent if they were in range, since anything else
      // is refused and would abort the whole restore.
      if (!(b.video_bitrate >= 500 && b.video_bitrate <= 100000)) delete b.video_bitrate;
      if (!(b.audio_bitrate >= 64 && b.audio_bitrate <= 320)) delete b.audio_bitrate;
      if (!(b.audio_track > 0)) delete b.audio_track;
      return restore("stream settings", call("dualoutput_setStreamSettings", JSON.stringify(b)));
    }).then(function () { return { removed: removed, problems: problems }; });
  }

  /* ------------------------------------------------------------ runner --- */

  function run(onProgress) {
    var ctx = {};
    var results = [];

    function record(status, name, why) {
      var r = { status: status, name: name, why: why || "" };
      results.push(r);
      if (typeof onProgress === "function") { try { onProgress(r); } catch (e) { /* reporting must not fail a run */ } }
    }

    var chain = tests.reduce(function (prev, t) {
      return prev.then(function () {
        return Promise.resolve()
          .then(function () { return t.fn(ctx); })
          .then(function () { record("pass", t.name); })
          .catch(function (e) {
            record("fail", t.name, e && e.__isFail ? e.message : String((e && e.stack) || e).split("\n")[0]);
          });
      });
    }, Promise.resolve());

    return chain.then(function () {
      return cleanup(ctx).then(function (r) {
        var what = r.removed.length ? "removed: " + r.removed.join(", ") : "nothing to remove";

        // A cleanup that could not restore is a failure, not a footnote: the next run starts from
        // whatever this one left behind.
        if (r.problems.length) record("fail", "cleanup", r.problems.join("; ") + " (" + what + ")");
        else record("info", "cleanup", what);
      }).catch(function (e) {
        record("fail", "cleanup", String(e));
      });
    }).then(function () {
      var pass = results.filter(function (r) { return r.status === "pass"; }).length;
      var fail = results.filter(function (r) { return r.status === "fail"; }).length;
      return { pass: pass, fail: fail, total: tests.length, results: results };
    });
  }

  globalThis.__slDualTests = {
    run: run,
    cleanup: function () { return cleanup(null); },
    count: tests.length,
    available: function () { return !!window.slabsGlobal; }
  };
})();
