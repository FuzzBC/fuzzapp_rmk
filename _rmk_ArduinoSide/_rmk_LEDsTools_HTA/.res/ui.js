/* ui.js - Dashboard + Bottom Sheet UI for LEDsTools.hta (00_PLAN.md Phase 6
 * follow-up work). Layout/navigation code ported unchanged from the frozen
 * TestMode_APP_HTA; everything that touched the old ASCII protocol is
 * rewritten: `lastKnown` is filled from decoded TELEM_* frames instead of
 * ASCII status strings, hero actions send real opcodes (HELLO/
 * LED_SET_ENABLE/DIFFUSER_STATUS_QUERY/...) instead of 'Z'/'X'/'Ds' text
 * commands, and both custom panels (refill-history manager, write-one-
 * setting) now build binary frames (DIFFUSER_HISTORY_QUERY/_REMOVE,
 * SETTINGS_READ_ONE/_WRITE) instead of ASCII 'Dh'/'Dy'/'S' commands.
 *
 * File: ui.js
 * Description: Wires every element in LEDsTools.hta together - device
 *              switching, the hero status/compiler card, the category
 *              tile grid and command-list bottom sheet, the grouped Log
 *              flags sheet, the refill-history and write-one-setting
 *              custom panels, the live Serial/Telnet monitor and
 *              compile/flash job polling (both file-based, since a
 *              timer-driven XHR never completes in this mshta/JScript
 *              hosting - see the relevant functions' own comments), the
 *              activity panel/badge. boot() is the single entry point,
 *              run on DOMContentLoaded.
 * Author: FuzzBC
 * Date: 2026-08-27
 */
(function () {                                                          // IIFE - everything here is private to this file
  'use strict';
  /**
   * getElementById shorthand.
   * @param {string} id - the element's id.
   * @returns {HTMLElement} the matching element.
   */
  function $(id) { return document.getElementById(id); }               // shorthand for the single most common DOM lookup in this file
  /**
   * Creates a DOM element with an optional class and text content.
   * @param {string} tag - element tag name.
   * @param {string} [cls] - CSS class name to assign.
   * @param {string} [text] - text content to set.
   * @returns {HTMLElement} the created element.
   */
  function el(tag, cls, text) { var e = document.createElement(tag); if (cls) e.className = cls; if (text != null) e.textContent = text; return e; } // create, class, text, return
  /**
   * Removes all children of a node.
   * @param {Node} n - the node to clear.
   * @returns {void}
   */
  function clear(n) { while (n.firstChild) n.removeChild(n.firstChild); } // repeatedly remove the first child until none remain
  /**
   * Adds a CSS class (IE11-safe).
   * @param {HTMLElement} e - the element to modify.
   * @param {string} c - the class name to add.
   * @returns {void}
   */
  function addClass(e, c) { if ((' ' + e.className + ' ').indexOf(' ' + c + ' ') === -1) e.className = (e.className + ' ' + c).replace(/^\s+/, ''); } // only add if not already present, avoiding duplicate classes
  /**
   * Removes a CSS class (IE11-safe).
   * @param {HTMLElement} e - the element to modify.
   * @param {string} c - the class name to remove.
   * @returns {void}
   */
  function removeClass(e, c) { e.className = (' ' + e.className + ' ').replace(' ' + c + ' ', ' ').replace(/^\s+|\s+$/g, ''); } // remove the space-padded token, then trim
  /**
   * Checks for a CSS class.
   * @param {HTMLElement} e - the element to check.
   * @param {string} c - the class name to look for.
   * @returns {boolean} true if the class is present.
   */
  function hasClass(e, c) { return (' ' + e.className + ' ').indexOf(' ' + c + ' ') !== -1; } // pad both sides so a substring match can't false-positive on partial names
  /**
   * Converts a hex color to an rgba() string.
   * @param {string} hex - 6-character hex string (with or without leading '#').
   * @param {number} alpha - alpha value, [0,1].
   * @returns {string} the "rgba(r,g,b,a)" CSS string.
   */
  function hexToRgba(hex, alpha) {
    var h = (hex || '').replace('#', '');                              // strip any leading '#'
    var r = parseInt(h.substr(0, 2), 16) || 0, g = parseInt(h.substr(2, 2), 16) || 0, b = parseInt(h.substr(4, 2), 16) || 0; // parse each channel, defaulting to 0 on a bad value
    return 'rgba(' + r + ',' + g + ',' + b + ',' + alpha + ')';        // assemble the CSS rgba() string
  }

  var state = { activeDevice: 'diffuser', keepAliveOn: false, unread: 0 }; // top-level UI state: which device tab is active, keep-alive toggle, unread activity count
  var activityLines = [];                                               // every logged activity line, for the Activity panel/SaveLog

  // Global, not per-device - a real compile/flash job (like arduino-cli
  // itself, see compiler.py's ArduinoCompiler.running) can only ever be
  // doing one thing at a time regardless of which device it's building
  // for, so switching devices mid-run leaves this as-is rather than
  // resetting it.
  // running: null | 'compile' | 'flash' - which button/action was pressed.
  // phase: null | 'core_install' | 'compile' | 'flash' | 'flash_ota' -
  // what's ACTUALLY executing on the relay right now, since "flash" always
  // compiles first (see ledstools_console.py's _compile_then_flash_serial/
  // _ota()) - phase is what buildHeroCompilerColumn() uses to decide
  // whether Stop applies, matching FuZzAPP_FlashConsole.pyw's own
  // compiler.current_operation check (Stop only ever interrupts the
  // compile phase, never mid-flash/upload - can't safely interrupt a
  // write to the board without risking a bricked device).
  // stopping: true while a Stop click is waiting on the relay to actually
  // confirm the job is gone - visual-only (see buildHeroCompilerColumn's
  // "Stopping…" button), does NOT stop polling; see pollCompiler()'s own
  // comment on why the poll loop staying alive is what actually matters.
  // progress: -1 (no percentage known - compile/serial-flash never report
  // one) or 0-100 (WiFi OTA). sinceSeq: the relay's /op/output cursor -
  // see pollCompiler().
  var compilerState = { running: null, phase: null, stopping: false, device: null, progress: -1, sinceSeq: 0 }; // the single global compile/flash job state

  // Per-device, unlike compilerState above - "Last build" on each device's
  // own hero should keep showing THAT device's own last result even while
  // (or after) a job runs for the other one. Filled in by pollCompiler()
  // once a job's final result comes back.
  var lastBuildText = { smarttv: 'Not run yet', diffuser: 'Not run yet' }; // per-device "Last build" summary text

  // Live Serial (SmartTV)/Telnet (Diffuser) console monitor toggle buttons,
  // left of the dashboard console's Clear button - matches
  // FuZzAPP_FlashConsole.pyw's own Serial/Telnet Connect/Disconnect
  // controls, including its disconnect-before-flash/reconnect-after-flash
  // behaviour (ledstools_console.py's MonitorManager.suspend_for_flash()/
  // resume_after_flash(), driven entirely from the relay side - this client
  // just reflects whatever connected state the status file reports, the
  // same "poll decides, click only requests" split compilerState uses).
  // connecting: true only while THIS client's own Connect/Disconnect click
  // is in flight - an automatic suspend/resume around a flash never touches
  // it, so the button free-runs (Connect <-> Disconnect) as the relay's own
  // state changes without looking "stuck" mid-flash.
  var monitorState = {                                                  // per-transport live-monitor connection state
    serial: { connected: false, connecting: false, sinceSeq: 0 },
    telnet: { connected: false, connecting: false, sinceSeq: 0 }
  };

  /* Set while the Log flags sheet is open (openDebugFlagsSheet()) - re-renders
   * every row's segmented control from the latest lastKnown.smarttv masks.
   * Called by absorbEntries() whenever a fresh TELEM_DEBUG_FLAGS lands,
   * same "optimistic tap, then correct on the real reply" pattern as the
   * Android app's applyDebugFlags(). Null while the sheet is closed. */
  var debugFlagsRefresh = null;                                         // set to a refresh function while the Log flags sheet is open, else null

  // What we actually know about each device right now, filled in only by
  // decoded TELEM_* frames as they arrive (nothing here is invented) - null
  // fields render as "—" until something tells us otherwise.
  var lastKnown = {                                                      // per-device cache of the most recently observed telemetry fields
    diffuser: { mode: null, strip: null, parfumMin: null, usageMin: null, avgMin: null, refillCount: null, totalRefills: null },
    smarttv: { tvOn: null, motion: null, ledsOn: null, udpraw: null, ambient: null, dif: null, debugNormalMask: null, debugVerboseMask: null, supply: null }
  };
  // Supply reading {mv, ma, status} in lastKnown.smarttv.supply. Same rule as
  // the app's TERM pill: zeros when the board answers but has no sensor,
  // dashes (never the last value) when the board does not answer.
  var SUPPLY_FRESH_MS = 31000;                                          // board silent this long = no answer (its own link timeout is 30 s)
  var supplySeen = 0;                                                    // when the board last spoke, epoch ms

  // Compile/flash targets shown in the hero's right column - not part of
  // Engine.devices (that's the live UDP/Telnet device model) since these
  // describe the *build*, not the running firmware: sketch path, FQBN and
  // upload transport. Matches the same two Device entries
  // _rmk_Compiler/FuZzAPP_FlashConsole.pyw already hardcodes, and the same
  // BUILD_TARGETS the relay's own ledstools_console.py keeps for actually
  // running arduino-cli - this copy is display-only (label/FQBN/target
  // text in the hero), the relay is what does the real work.
  var COMPILER_INFO = {                                                  // device key -> {sketch, fqbn, target} for the hero's compiler column
    smarttv: { sketch: '_rmk_SmartTV_R4/_rmk_SmartTV_R4.ino', fqbn: 'arduino:renesas_uno:unor4wifi', target: 'COM3 (serial)' },
    diffuser: { sketch: '_rmk_Diffuser/_rmk_Diffuser.ino', fqbn: 'esp8266:esp8266:d1_mini', target: '192.168.1.203:8266 (WiFi OTA)' }
  };

  /**
   * Wires all event listeners and starts polling/initial state.
   * @returns {void}
   */
  function boot() {
    $('dev-diffuser').addEventListener('click', function () { switchDevice('diffuser'); }); // Diffuser tab click
    $('dev-smarttv').addEventListener('click', function () { switchDevice('smarttv'); }); // SmartTV tab click
    $('keepalive-btn').addEventListener('click', toggleKeepAlive);     // keep-alive toggle button
    $('sheet-close').addEventListener('click', closeSheet);            // command-sheet close button
    $('sheet-scrim').addEventListener('click', closeSheet);            // clicking the dimmed backdrop also closes the sheet
    $('quicktest-fab').addEventListener('click', openQuickCommands);   // floating quick-test button
    $('quicktest-close').addEventListener('click', closeQuickCommands); // quick-test panel close button
    $('activity-fab').addEventListener('click', openActivity);         // floating activity-log button
    $('activity-close').addEventListener('click', closeActivity);      // activity panel close button
    $('activity-savelog').addEventListener('click', function () { Engine.saveLog(); }); // SaveLog button
    $('console-clear-btn').addEventListener('click', renderDashboardConsole); // Clear button just re-renders the empty console state
    $('monitor-telnet-btn').addEventListener('click', function () { toggleMonitor('telnet'); }); // Telnet monitor toggle
    $('monitor-serial-btn').addEventListener('click', function () { toggleMonitor('serial'); }); // Serial monitor toggle

    Engine.subscribeLog(recordActivityLine);                           // mirror every protocol log line into the Activity panel/badge

    // window's 'resize' event covers a drag-border resize, but NOT clicking
    // the window's own Maximize button - confirmed live: mshta's HTA host
    // window doesn't dispatch it for that case, so this alone silently
    // missed the single most common way to resize the window. Polling
    // (below) is the actual fix; the listener stays as a same-tick response
    // for the cases that do fire it, so there's no visible lag then.
    window.addEventListener('resize', resizeDashboardConsole);         // immediate response for the resize events that do fire
    window.setInterval(resizeDashboardConsole, 400);                   // polling fallback for the ones that don't (e.g. Maximize)

    // ONE interval, set up once here at load time, same as
    // resizeDashboardConsole's above - not a fresh window.setTimeout
    // dynamically (re)created from inside pollCompiler()'s own XHR
    // callback each tick, which was the actual bug: confirmed live (see
    // pollCompiler()'s own comment) that a setTimeout registered from deep
    // inside a synchronous XHR completion handler - itself inside a click
    // handler - never fires in this specific mshta hosting, silently
    // killing the poll chain after exactly one hop every time. A no-op
    // most ticks (see compilerPollTick()), same "always running, cheap
    // when idle" shape as the resize-polling fix right above it.
    window.setInterval(compilerPollTick, 300);                         // single always-on poll tick for both compiler and monitor status

    adoptStaleFileState();                                              // adopt cursors from an already-running relay's status files, if any
    renderDashboardConsole();                                           // start the console in its empty state
    renderMonitorButtons();                                             // paint the initial Serial/Telnet monitor button states
    switchDevice('diffuser');                                           // select the default device tab and render everything for it
    Engine.logSys('LEDs Tools (rmk) started - binary v1 protocol.');   // startup banner line
    Engine.logSys('Diffuser -> ' + Engine.devices.diffuser.ip + ':' + Engine.devices.diffuser.udpPort + // connection-defaults banner line
      '   SmartTV -> ' + Engine.devices.smarttv.ip + ':' + Engine.devices.smarttv.udpPort);
  }

  // A relay process that outlived a previous LEDsTools session (crashed,
  // force-killed, or the closing window's beforeunload -> POST /shutdown
  // just didn't land in time - see net.js's shutdownRelay() comment) keeps
  // its whole job/connection history in its status files.
  // ledstools_console.py's run_relay() deletes both at a FRESH process's
  // own startup, but nothing stops this client from reusing an OLDER,
  // still-alive relay it never launched (probeRelay() finds it already
  // responding and just uses it as-is) - in that case the files are real,
  // current, and full of everything that ever happened in the old session.
  // Silently adopting whatever's already there as the starting point
  // (instead of 0) is what stops that from replaying as a wall of "new"
  // console lines the instant this page loads - only activity from THIS
  // point forward counts as new, same idea as the "since" cursor
  // everywhere else in this file. No render call needed here: boot() calls
  // renderMonitorButtons() right after this, and pollCompiler() only ever
  // runs once compilerState.running is set by an actual click.
  /**
   * Adopts an already-running relay's file cursors on startup.
   * @returns {void}
   */
  function adoptStaleFileState() {
    var op = Net.opStatusFromFile();                                    // whatever compiler-status the relay already has on disk
    if (op && op.lines.length) compilerState.sinceSeq = op.lines[op.lines.length - 1].seq; // start from the latest existing line, not 0
    var mon = Net.monitorStatusFromFile();                              // whatever monitor-status the relay already has on disk
    if (mon) {                                                          // a status file exists
      if (mon.serial.lines.length) monitorState.serial.sinceSeq = mon.serial.lines[mon.serial.lines.length - 1].seq; // adopt the serial cursor
      if (mon.telnet.lines.length) monitorState.telnet.sinceSeq = mon.telnet.lines[mon.telnet.lines.length - 1].seq; // adopt the telnet cursor
      monitorState.serial.connected = mon.serial.connected;            // adopt the current serial connection state
      monitorState.telnet.connected = mon.telnet.connected;            // adopt the current telnet connection state
    }
  }

  // Shared by Engine.subscribeLog (device UDP/TCP traffic), appendCompilerLine
  // (compiler/flash output, see its own comment) and appendMonitorLine (the
  // live Telnet/Serial console monitor) - all three land here, exactly once
  // each, so a build's events and a console line are part of the session
  // record exactly like a device command's are, not a separate silo. This is
  // therefore also the one correct place to hook durable auto-logging -
  // every in/out command, every reply, every console line, everything -
  // hooking it in more than one of these three sources would double-log.
  /**
   * Records a line into activity history/badge, and durably auto-logs it.
   * @param {Object} line - the log line ({ts, tag, cls, text}).
   * @returns {void}
   */
  function recordActivityLine(line) {
    activityLines.push(line);                                          // always keep it in the full history, for SaveLog
    Net.appendAutoLog('[' + line.ts + '] [' + line.tag + '] ' + line.text); // ALSO persist immediately - survives even if nobody clicks Save Log
    if (hasClass($('activity-panel'), 'open')) appendActivityLine(line); // panel is open - show it immediately
    else { state.unread++; updateBadge(); }                            // panel is closed - just bump the unread badge
  }

  // Fills whatever vertical space is actually left below the console down
  // to a small gap above the window's bottom edge, instead of a guessed
  // fixed height - recomputed from real layout so it stays correct however
  // tall the hero/tile-grid above it happen to be (they vary by device) and
  // however big the HTA window actually is (border="thick" lets it resize
  // or maximize, even though the app opens at a fixed 1180x860 - see
  // LEDsTools.hta). Skips the style write when the height hasn't actually
  // changed, since this also runs on a timer (see boot()) - no point
  // forcing a reflow every 400ms when nothing moved.
  var lastConsoleHeight = null;                                         // last applied height, to skip redundant style writes
  /**
   * Recomputes console box height to fill window.
   * @returns {void}
   */
  function resizeDashboardConsole() {
    var host = $('dashboard-console');                                  // the console element being resized
    var bottomGap = 24;                                                 // small gap kept above the window's bottom edge
    var minHeight = 120;                                                // never shrink smaller than this
    var h = document.documentElement.clientHeight - host.getBoundingClientRect().top - bottomGap; // remaining space below the console's current top
    if (h < minHeight) h = minHeight;                                   // clamp to the floor
    if (h === lastConsoleHeight) return;                                // nothing changed - skip the redundant style write
    lastConsoleHeight = h;                                              // remember the newly-applied height
    host.style.height = h + 'px';                                       // apply it
  }

  /**
   * Updates unread activity badge display.
   * @returns {void}
   */
  function updateBadge() {
    var b = $('activity-badge');                                        // the badge element
    if (state.unread > 0) { b.textContent = String(state.unread); removeClass(b, 'hidden'); } else addClass(b, 'hidden'); // show the count, or hide entirely when zero
  }

  /**
   * Switches active device and re-renders UI.
   * @param {string} key - 'diffuser' or 'smarttv'.
   * @returns {void}
   */
  function switchDevice(key) {
    if (key !== 'smarttv') PowerTest.close();                           // the Supply graph belongs to the SmartTV
    state.activeDevice = key;                                          // record the new active device
    if (key === 'diffuser') { addClass($('dev-diffuser'), 'on'); removeClass($('dev-smarttv'), 'on'); } // highlight the Diffuser tab
    else { addClass($('dev-smarttv'), 'on'); removeClass($('dev-diffuser'), 'on'); } // highlight the SmartTV tab
    $('conn-ip').textContent = Engine.devices[key].ip;                 // show this device's IP in the topbar
    renderHero();                                                       // rebuild the status/compiler hero card
    renderQuickTestRow();                                               // rebuild the quick-test-mode button row
    renderTileGrid();                                                   // rebuild the category tile grid
    closeSheet();                                                       // close any open command sheet from the previous device
    closeQuickCommands();                                               // close the quick-commands panel too
    resizeDashboardConsole();                                           // the hero/tile-grid height may have changed
    autoConnect(key);                                                   // eagerly refresh this device's status
  }

  // Eagerly refreshes the hero on every tab switch instead of waiting for a
  // manual "Connect"/"Check status" press - SmartTV's HELLO happens to
  // trigger a full telemetry burst so this looked automatic there already,
  // but Diffuser's HELLO only ACKs (no telemetry), so its hero silently sat
  // on "no data yet" until you noticed the differently-labelled "Check
  // status" button was the equivalent action. Firing the real status query
  // here removes that asymmetry instead of just documenting it.
  /**
   * Auto-fires a status query on device switch.
   * @param {string} key - 'diffuser' or 'smarttv'.
   * @returns {void}
   */
  function autoConnect(key) {
    if (key === 'diffuser') {                                          // diffuser's HELLO doesn't push telemetry - use a real status query
      fire(findSpec('DifStatus'), Proto.packDiffuserStatusQuery(0), {});
    } else {                                                            // SmartTV's HELLO does trigger a full telemetry burst
      fire(findSpec('Hello'), Proto.packHello(1), {});
    }
  }

  /**
   * Toggles keep-alive ping on/off.
   * @returns {void}
   */
  function toggleKeepAlive() {
    state.keepAliveOn = !state.keepAliveOn;                            // flip the toggle state
    if (state.keepAliveOn) addClass($('keepalive-btn'), 'on'); else removeClass($('keepalive-btn'), 'on'); // reflect it visually
    $('keepalive-btn').textContent = 'Keep-alive: ' + (state.keepAliveOn ? 'on' : 'off'); // update the button label
    if (state.keepAliveOn) Engine.startKeepAlive(function () { return state.activeDevice; }); // start pinging whichever device is currently active
    else Engine.stopKeepAlive();                                       // stop the recurring keep-alive timer
  }

  /* ------------------------------------------------- absorb real state */
  // Scans whatever frames a send actually drew back and folds any
  // status-shaped TELEM_* ones into lastKnown, regardless of which command
  // triggered them - a HELLO handshake, a direct status query, or an async
  // push riding along with something else all update the same cache.
  /**
   * Folds decoded TELEM frames into lastKnown state.
   * @param {string} deviceKey - 'diffuser' or 'smarttv'.
   * @param {Array} entries - every reply entry from a send.
   * @returns {void}
   */
  function absorbEntries(deviceKey, entries) {
    var k = lastKnown[deviceKey];                                      // this device's cached telemetry state
    for (var i = 0; i < entries.length; i++) {                          // walk every reply entry
      var p = entries[i].parsed;                                        // this entry's parsed frame
      if (!p || !p.ok) continue;                                        // skip malformed frames
      var name = p.opcodeName;                                          // this frame's opcode name
      if (deviceKey === 'diffuser' && name === 'TELEM_DIFFUSER_STATUS') { // diffuser status telemetry
        var ds = Proto.unpackTelemDiffuserStatus(p.payload);            // decode the status fields
        k.mode = ds.mode; k.strip = ds.strip; k.parfumMin = ds.parfum_min; k.usageMin = ds.usage_min; // adopt the decoded fields
        k.avgMin = ds.avg_min; k.refillCount = ds.refill_count; k.totalRefills = ds.lifetime_refills;
      } else if (deviceKey === 'smarttv' && name === 'TELEM_STATUS') {  // SmartTV overall status telemetry
        var st = Proto.unpackTelemStatus(p.payload);                    // decode the status fields
        k.tvOn = !!st.tv; k.motion = st.motion; k.udpraw = !!st.udpraw; k.ambient = st.ambient; k.dif = st.diffuser_summary; // adopt the decoded fields
      } else if (deviceKey === 'smarttv' && name === 'TELEM_ENABLE') {  // LED enable-state telemetry
        var en = Proto.unpackTelemEnable(p.payload);                    // decode the enable field
        k.ledsOn = !!en.value;                                          // adopt it
      } else if (deviceKey === 'smarttv' && name === 'TELEM_DEBUG_FLAGS') { // debug-flag mask telemetry
        var df = Proto.unpackTelemDebugFlags(p.payload);                // decode the mask fields
        k.debugNormalMask = df.normal_mask; k.debugVerboseMask = df.verbose_mask; // adopt them
        if (debugFlagsRefresh) debugFlagsRefresh();                    // repaint the Log flags sheet, if it's currently open
      } else if (deviceKey === 'smarttv' && name === 'TELEM_POWER') {   // supply voltage/current telemetry
        var pw = Proto.unpackTelemPower(p.payload);                     // decode the reading
        k.supply = { mv: pw.millivolts, ma: pw.milliamps, status: pw.status }; // adopt it
        supplySeen = new Date().getTime();                              // the board has just answered
      }
    }
  }

  /* ------------------------------------------------------------- hero */
  // MOTION_LABEL/AMBIENT_LABEL/DIF_SUMMARY_LABEL now live in data.js,
  // shared with result-view.js's generic entry cards.
  var DIF_MODE_LABEL = ['OFF', 'CONT', '10 SEC', '2H AFTER SLEEP', '4H AFTER SLEEP']; // diffuser mode id -> display label
  // Not a 6th real mode - ProtoLink.cpp's cmdStatusQuery() substitutes this
  // sentinel for the real mode byte whenever g_outOfWater is set
  // (_rmk_Diffuser_DEF.h's STATUS_MODE_OUT_OF_WATER, "synthetic mode value
  // for status replies") - the real running mode isn't recoverable from
  // this particular reply once that's happened, only "out of water" is.
  // DIF_MODE_LABEL[5] was silently falling through to modeText's own '?'
  // fallback since the array only ever had indices 0-4.
  var DIF_STATUS_MODE_OUT_OF_WATER = 5;                                 // sentinel mode value meaning "out of water", not a real mode
  /**
   * Returns an em-dash for null values.
   * @param {*} v - the value to check.
   * @returns {*} '—' if v is null/undefined, otherwise v unchanged.
   */
  function dash(v) { return v == null ? '—' : v; }                    // simple null-coalescing display helper

  /**
   * Formats one supply value the way the app's pill does.
   * @param {number} milli - the value in mV or mA.
   * @param {number} pad - digits before the decimal point.
   * @returns {string} e.g. 12080, 2 -> '12.08'.
   */
  function fmtMilli(milli, pad) {
    var s = (milli / 1000).toFixed(2);                                  // two decimals
    while (s.length < pad + 3) s = '0' + s;                             // left-pad with zeros
    return s;
  }
  /**
   * Builds the Supply tile's text.
   * @returns {string} volts and amps, or dashes while the board does not answer.
   */
  function supplyText() {
    var s = lastKnown.smarttv.supply;                                   // the latest reading, if any
    if (!s) return '--.-- V · -.-- A';                                  // no answer from the board
    return fmtMilli(s.mv, 2) + ' V · ' + (s.status === 2 ? '>' : '') + fmtMilli(s.ma, 1) + ' A'; // '>' = above what the sensor can measure
  }
  /**
   * Repaints just the Supply tile, if it is on screen.
   * @returns {void}
   */
  function paintSupply() {
    var box = $('hero-supply');                                         // only exists on the SmartTV tab
    if (!box) return;
    var s = lastKnown.smarttv.supply, txt = supplyText();               // what it should show now
    if (box.textContent !== txt) box.textContent = txt;                 // touch the DOM only on a real change
    box.style.color = s && s.status === 2 ? '#ff6b6b' : '';             // red above the sensor's range
    box.style.opacity = s && s.status !== 0 ? '1' : '.6';               // dimmed without a real reading
  }
  /**
   * Picks up the relay's latest supply reading; drops it once the board goes silent.
   * @returns {void}
   */
  function pollSupply() {
    var f = Net.powerStatusFromFile();                                  // what the relay last heard
    if (f && f.seen > supplySeen) {                                     // newer than what we have
      supplySeen = f.seen;
      if (f.mv != null) lastKnown.smarttv.supply = { mv: f.mv, ma: f.ma, status: f.status }; // adopt the reading
    }
    if (new Date().getTime() - supplySeen > SUPPLY_FRESH_MS) lastKnown.smarttv.supply = null; // silent for too long
    paintSupply();
  }

  /**
   * Renders the hero status/action panel.
   * @returns {void}
   */
  function renderHero() {
    var host = $('hero'); clear(host);                                 // start from an empty hero
    var columns = el('div', 'hero-columns');                            // holds the left (status) and right (compiler) columns

    var leftCol = el('div', 'hero-left');                               // status column
    var top = el('div', 'hero-top');                                    // title/subtitle row
    var topLeft = el('div', '');                                        // holds the device label + title + subtitle
    topLeft.appendChild(el('div', 'hero-label', state.activeDevice.toUpperCase())); // device name label
    var stats = el('div', 'hero-stats');                                // holds the stat tiles
    var actions = el('div', 'hero-actions');                            // holds the action buttons

    if (state.activeDevice === 'diffuser') {                            // Diffuser-specific hero content
      var d = lastKnown.diffuser;                                       // diffuser's cached telemetry
      var modeText = d.mode == null ? 'no data yet'                    // no data read yet
        : d.mode === DIF_STATUS_MODE_OUT_OF_WATER ? 'OUT OF WATER'     // out-of-water sentinel
        : ('M' + d.mode + ' · ' + (DIF_MODE_LABEL[d.mode] || '?'));    // normal mode display
      topLeft.appendChild(el('div', 'hero-title', modeText));          // main title
      topLeft.appendChild(el('div', 'hero-sub', d.mode == null ? 'Press "Check status" to read the device' : (d.parfumMin ? ('Parfum running — ' + d.parfumMin + ' min left') : 'Parfum idle'))); // subtitle
      [['Usage', d.usageMin != null ? d.usageMin + 'm' : '—'], ['Avg cycle', d.avgMin != null ? d.avgMin + 'm' : '—'], // stat tiles: usage, avg cycle
       ['Refills', d.refillCount != null ? d.refillCount + '/10' : '—'], ['Total', dash(d.totalRefills)]].forEach(function (s) { // stat tiles: refills, total
        var st = el('div', 'hero-stat'); st.appendChild(el('div', 'lab', s[0])); st.appendChild(el('div', 'val', String(s[1]))); stats.appendChild(st); // build and append this stat tile
      });
      addAction(actions, 'Check status', function () { fire(findSpec('DifStatus'), Proto.packDiffuserStatusQuery(0), {}); }); // status refresh action
      addAction(actions, 'Cancel parfum', function () { fire(findSpec('DifParfumCancel'), '', {}); }); // cancel-parfum action
      addAction(actions, 'Shut down', function () { fire(findSpec('DifShutdown'), '', {}); }); // shutdown action
    } else {                                                            // SmartTV-specific hero content
      var t = lastKnown.smarttv;                                        // smarttv's cached telemetry
      topLeft.appendChild(el('div', 'hero-title', t.tvOn == null ? 'no data yet' : (t.tvOn ? 'TV is on' : 'TV is off'))); // main title
      topLeft.appendChild(el('div', 'hero-sub', t.tvOn == null ? 'Press "Connect" to read the device' :          // subtitle
        ('Motion: ' + (MOTION_LABEL[t.motion] || t.motion) + ' · LEDs ' + (t.ledsOn == null ? '—' : (t.ledsOn ? 'on' : 'off')))));
      [['Ambilight', t.udpraw == null ? '—' : (t.udpraw ? 'on' : 'off')],                                         // stat tiles: ambilight, ambient mode
       ['Ambient mode', t.ambient == null ? '—' : (AMBIENT_LABEL[t.ambient] || t.ambient)],
       ['Diffuser', t.dif == null ? '—' : (DIF_SUMMARY_LABEL[t.dif] || t.dif)],                                    // stat tiles: diffuser, LEDs
       ['LEDs', t.ledsOn == null ? '—' : (t.ledsOn ? 'on' : 'off')]].forEach(function (s) {
        var st = el('div', 'hero-stat'); st.appendChild(el('div', 'lab', s[0])); st.appendChild(el('div', 'val', String(s[1]))); stats.appendChild(st); // build and append this stat tile
      });
      var sup = el('div', 'hero-stat click'); sup.title = 'Open the supply graph'; sup.addEventListener('click', PowerTest.open); sup.appendChild(el('div', 'lab', 'Supply')); // supply voltage/current tile
      var supVal = el('div', 'val', ''); supVal.id = 'hero-supply'; sup.appendChild(supVal); stats.appendChild(sup); // filled by paintSupply()
      addAction(actions, 'Connect (HELLO)', function () { fire(findSpec('Hello'), Proto.packHello(1), {}); }); // handshake action
      addAction(actions, 'Toggle LEDs', function () { fire(findSpec('LedSetEnable'), '', {}); }); // LED toggle action
    }
    top.appendChild(topLeft);
    leftCol.appendChild(top); leftCol.appendChild(stats); leftCol.appendChild(actions); // assemble the left column

    columns.appendChild(leftCol);                                       // add the status column
    columns.appendChild(buildHeroCompilerColumn(state.activeDevice));  // add the compiler column
    host.appendChild(columns);
    paintSupply();                                                      // fill the Supply tile now that it is on the page
  }

  // Right half of the hero - same COMPILER_INFO table for both devices, so
  // this doesn't branch per-device the way the left half does above; only
  // the values differ. "Last build" reflects THIS device's own last result
  // (lastBuildText), not whichever device a job happens to be running for
  // right now - see lastBuildText's own comment.
  /**
   * Builds hero's compiler status/controls column.
   * @param {string} deviceKey - 'diffuser' or 'smarttv'.
   * @returns {HTMLElement} the fully-built compiler column element.
   */
  function buildHeroCompilerColumn(deviceKey) {
    var info = COMPILER_INFO[deviceKey];                                // this device's sketch/fqbn/target info
    var col = el('div', 'hero-right');                                  // the compiler column itself
    col.appendChild(el('div', 'hero-label', 'COMPILER'));               // section label
    col.appendChild(el('div', 'hero-title', info.sketch.split('/').pop())); // sketch filename (basename only)
    col.appendChild(el('div', 'hero-sub', info.fqbn + ' · ' + info.target)); // board + upload target
    var stats = el('div', 'hero-stats');                                // holds the "Last build" stat tile
    var st = el('div', 'hero-stat'); st.appendChild(el('div', 'lab', 'Last build')); st.appendChild(el('div', 'val', lastBuildText[deviceKey])); stats.appendChild(st); // build and append the tile
    col.appendChild(stats);

    // Compile/Stop is one toggling slot; Flash is a second, separate one -
    // matches FuZzAPP_FlashConsole.pyw's own compile_btn/flash_btn split
    // exactly: Stop only ever replaces Compile, and only while the
    // stoppable phase (compile/core_install) is what's actually running
    // right now, regardless of whether a bare Compile or a Flash's own
    // compile-first sub-phase put it there. Flash is simply disabled for
    // the whole operation once anything is running, matching
    // _begin_operation()'s single flash_btn.state(['disabled']) that
    // doesn't get lifted until the whole thing (compile AND, for Flash,
    // the upload after it) is over.
    var actions = el('div', 'hero-actions');                            // holds Compile/Stop and Flash
    var canStopNow = compilerState.phase === 'compile' || compilerState.phase === 'core_install'; // Stop only applies during these phases
    if (compilerState.running && canStopNow) {                          // a stoppable phase is currently running
      if (compilerState.stopping) {                                     // a Stop click is already in flight
        var stoppingBtn = el('button', 'stop', 'Stopping…');           // disabled placeholder button
        stoppingBtn.disabled = true;
        actions.appendChild(stoppingBtn);
      } else {                                                          // not yet stopping - offer the real Stop button
        addAction(actions, 'Stop', stopCompiler, 'stop');
      }
    } else {                                                            // no stoppable phase running - show Compile instead
      var compileBtn = addAction(actions, 'Compile', function () { startCompiler('compile'); });
      // Busy but not in a stoppable phase - e.g. a Flash's own upload
      // sub-phase, where interrupting isn't offered at all (see this
      // block's own comment on why). Disabled rather than a silent no-op.
      if (compilerState.running) compileBtn.disabled = true;           // disable rather than silently no-op while busy elsewhere
    }
    var flashBtn = addAction(actions, 'Flash', function () { startCompiler('flash'); }); // Flash is always its own separate button
    if (compilerState.running) flashBtn.disabled = true;                // disabled for the whole duration of any running job
    col.appendChild(actions);

    var progress = el('div', 'hero-progress' + (compilerState.running ? ' on' : '')); // progress bar, only "on" while a job is running
    var fill = el('div', 'hero-progress-fill');                         // the actual fill element
    fill.id = 'hero-progress-fill';   // pollCompiler() updates this element directly - see its own comment on why
    // WiFi OTA reports a real percentage (espota.py -r); compile/serial
    // flash get a continuously-updating elapsed-time ESTIMATE instead (see
    // CompileJob's own comment in ledstools_console.py) - either way, once
    // the relay has sent one at all, show it as a real width instead of
    // the indeterminate CSS sweep (.hero-progress-fill's own default
    // animation), which is only still used for the brief gap before the
    // first heartbeat lands.
    if (compilerState.progress !== -1) { addClass(fill, 'determinate'); fill.style.width = compilerState.progress + '%'; } // show a real width once a percentage is known
    progress.appendChild(fill);
    col.appendChild(progress);

    return col;                                                         // hand back the fully-built compiler column
  }

  // op-endpoint driven now (see net.js's opCompile/opFlash/opStop/opOutput)
  // - compilerState.running flips to a real value only once the relay
  // confirms the job actually started, and back to null ONLY once polling
  // confirms the relay genuinely isn't running it anymore. An earlier
  // version had Stop revert this optimistically, client-side, the instant
  // Stop was clicked - that turned out to be actively wrong, not just
  // premature: confirmed live, CompileJob.stop() on the relay has its own
  // race (see its docstring in ledstools_console.py) where a job that was
  // JUST accepted can still be a moment away from actually spawning
  // arduino-cli, so a Stop landing in that gap correctly finds nothing to
  // kill YET but the compile then keeps running for real regardless. The
  // optimistic client revert told the UI that job was over while it
  // genuinely wasn't - which is why a *second* Compile click then got "a
  // compile/flash job is already running" (true! the first one, still
  // going), and why no further output ever appeared (polling had already
  // stopped watching a job that was still actively producing it). Stop
  // now only ever gives immediate VISUAL feedback (compilerState.stopping
  // -> the disabled "Stopping…" button) - the poll loop keeps running
  // exactly as if Stop had never been pressed, and finishCompilerJob() is
  // still the one place that actually reverts to idle, driven only by the
  // relay's own /op/output confirming running:false.
  //
  // pollCompiler() also deliberately does NOT call renderHero() for mid-run
  // updates (progress %, new lines) - rebuilding the whole hero from
  // scratch several times a second was tearing down and recreating the
  // Compile/Flash/Stop button constantly, which is suspect enough on its
  // own for a legacy engine like this; direct-by-id updates (the progress
  // fill's width; appended console lines) avoid that entirely. renderHero()
  // is reserved for the real state transitions (job starts, stop requested,
  // job ends).
  //
  // Polling itself is driven by the ONE always-on window.setInterval set
  // up in boot() (compilerPollTick(), same shape as resizeDashboardConsole's
  // own fix). Two things had to change to get here, both confirmed live:
  // (1) a fresh window.setTimeout dynamically (re)created from inside a
  // poll's own callback each tick never fired a second time in this
  // specific mshta hosting - only a timer registered once, up front, at
  // page load (not from inside another callback) turned out to be
  // reliable, hence the always-on interval instead of a self-rescheduling
  // chain. (2) even with that fixed, polling via XHR (Net.opOutput())
  // still silently failed to progress when called from the interval - the
  // identical XHR call made directly from a button's click handler worked
  // fine, so the request itself wasn't the problem, calling it from
  // *inside a timer callback* specifically was. pollCompiler() now reads
  // ledstools_console.py's on-disk status dump via FileSystemObject
  // instead (Net.opStatusFromFile(), see its own comment) - the same COM
  // mechanism the old pre-relay udp_send.ps1/tcp_send.ps1 path already
  // proved reliable from inside a timer, for as long as this tool existed.
  /**
   * Interval tick driving compiler/monitor polling.
   * @returns {void}
   */
  function compilerPollTick() {
    if (compilerState.running) pollCompiler();                          // only poll the compiler status while a job is actually running
    pollMonitor();                                                       // always poll monitor status - a flash can drop/restore it silently
    PowerTest.tick();                                                    // Supply graph, does nothing while it is closed
    pollSupply();                                                        // keep the Supply tile live
  }
  /**
   * Starts a compile or flash job via relay.
   * @param {string} kind - 'compile' or 'flash'.
   * @returns {void}
   */
  function startCompiler(kind) {
    if (compilerState.running) return;   // guard a double-click while the start request is in flight
    var device = state.activeDevice;                                    // which device to build for
    Net.debugLog('startCompiler: kind=' + kind + ' device=' + device); // trace the attempt
    var startFn = kind === 'compile' ? Net.opCompile : Net.opFlash;    // pick the right relay endpoint
    startFn(device, function (result) {
      if (!result || !result.ok) {                                      // the start request itself failed
        var msg = (result && result.message) || ('Could not start ' + kind + ' - relay unavailable.'); // best available failure message
        if (result && /already running/i.test(result.message) && !compilerState.running) { // the relay thinks a job is active that we don't know about
          // The relay thinks a job is active that this client doesn't know
          // about - most likely a Stop's race (see this section's own
          // comment) left an earlier job genuinely still running after
          // this client had already moved on. Resume watching it (kind is
          // a guess - the relay doesn't say which - but /op/output's own
          // lines make clear soon enough what's actually happening)
          // instead of just erroring and leaving Compile/Flash both dead.
          appendCompilerLine('info', 'A job is already running on the relay - resuming...'); // tell the user what's happening
          compilerState.running = kind;                                  // adopt the (guessed) kind as running
          compilerState.phase = null;   // unknown until the next poll - corrects itself within 300ms
          compilerState.device = device;                                 // adopt the device
          compilerState.progress = -1;                                   // no percentage known yet
          renderHero();   // compilerPollTick() (already running, see boot()) picks up polling on its next tick
          return;                                                        // done - polling takes over from here
        }
        appendCompilerLine('err', msg);                                  // a genuine failure - report it
        return;                                                          // nothing more to do
      }
      compilerState.running = kind;                                     // the job genuinely started
      // Both Compile and Flash start with a compile phase (see
      // ledstools_console.py's _compile_then_flash_serial/_ota()) - set
      // optimistically so Stop is offered immediately rather than waiting
      // ~300ms for the first poll to confirm what's already certain.
      compilerState.phase = 'compile';                                   // optimistic initial phase
      compilerState.device = device;                                     // record which device this job targets
      compilerState.progress = -1;                                       // no percentage known yet
      compilerState.sinceSeq = 0;                                        // fresh job - restart the output-line cursor
      appendCompilerLine('info', (kind === 'compile' ? 'Compile' : 'Flash') + ' started for ' + Engine.devices[device].name + '...'); // announce the start
      renderHero();   // compilerPollTick() (already running, see boot()) picks up polling on its next tick
    });
  }
  /**
   * Requests stop of the running compiler job.
   * @returns {void}
   */
  function stopCompiler() {
    if (compilerState.stopping) return;                                 // already stopping - ignore a repeat click
    compilerState.stopping = true;                                      // mark the stop as in flight
    Net.debugLog('stopCompiler: requesting stop');                     // trace the attempt
    renderHero();   // button becomes the disabled "Stopping…" state
    Net.opStop(function (result) {
      appendCompilerLine('info', (result && result.message) || 'Stop requested.'); // report whatever the relay said
      // Deliberately not reverting anything else here - see this
      // section's own comment on why only /op/output's running:false is
      // trusted to mean the job is actually over. The poll loop (already
      // running, untouched by this) is what will call finishCompilerJob()
      // once that's true; if the relay's retry can't kill it at all
      // within its own timeout, this stays "Stopping…" until it does,
      // which is an honest reflection of what's actually happening rather
      // than a UI that moved on without it.
    });
  }
  // File-based now (Net.opStatusFromFile(), synchronous, no callback) -
  // not the XHR-based Net.opOutput() net.js still keeps around for direct,
  // click-triggered use. See net.js's own comment on opStatusFromFile()
  // for why: this is the fix for the actual bug, confirmed live.
  /**
   * Polls compiler status file and updates UI.
   * @returns {void}
   */
  function pollCompiler() {
    var result = Net.opStatusFromFile();                                // read the relay's current on-disk compiler status
    if (!result) return;   // relay hasn't written a status yet, or compilerPollTick()'s next tick just tries again
    // The file has every line ever produced (it has nowhere to take a
    // "since" request parameter the way GET /op/output's query string
    // does) - filter locally against sinceSeq instead, same idea.
    var newLines = result.lines.filter(function (l) { return l.seq > compilerState.sinceSeq; }); // only lines newer than our cursor
    if (newLines.length) compilerState.sinceSeq = newLines[newLines.length - 1].seq; // advance the cursor past whatever we just saw
    // Only re-render on an ACTUAL phase change (e.g. compile -> flash,
    // once a Flash's compile sub-phase hands off to the real upload) -
    // that's the one thing about mid-run polling that needs a real
    // renderHero() (Stop's availability depends on it, see
    // buildHeroCompilerColumn()), unlike progress/lines which update
    // directly by id/append without touching the button at all.
    //
    // A null/"-" reading is ignored rather than treated as a change -
    // confirmed live: ArduinoCompiler.current_operation genuinely IS
    // unset for a brief window before compile()/flash() get around to
    // setting it (still inside _ensure_core_installed()'s own core-list
    // check), and a fast compile (cached core, small sketch) can finish
    // within that same window on some polls - a null reading there isn't
    // "now unstoppable", it's "no new information yet", and blindly
    // overwriting the optimistic 'compile' startCompiler() already set
    // was hiding the Stop button for the entire run on exactly this kind
    // of fast job. Keep the last KNOWN phase until a real one replaces
    // it; finishCompilerJob() is still what clears it for good once the
    // job is confirmed over.
    var phaseChanged = false;                                           // whether a real phase transition happened this poll
    if (result.phase && result.phase !== compilerState.phase) {        // a genuine, non-null phase reading that actually differs
      phaseChanged = true;
      compilerState.phase = result.phase;                               // adopt the new phase
    }
    if (result.progress !== -1) {                                       // a real percentage is now known
      compilerState.progress = result.progress;                         // adopt it
      var fill = $('hero-progress-fill');                                // the progress bar's fill element, if the hero is currently showing one
      if (fill) { addClass(fill, 'determinate'); fill.style.width = result.progress + '%'; } // update it directly, without a full re-render
    }
    newLines.forEach(function (line) { appendCompilerLine(line.kind, line.message); }); // append every new output line

    if (!result.running && compilerState.running) {                    // the relay confirms the job is genuinely over
      finishCompilerJob(result.device || compilerState.device, result.final ? (result.final.ok ? 'OK' : 'Failed') : 'Stopped'); // revert to idle with the final label
      return;                                                           // nothing more to do this tick
    }
    if (phaseChanged) renderHero();                                     // only re-render for a real phase transition
  }
  // The one place compilerState actually reverts to idle - see this
  // section's own comment on why pollCompiler() (the only caller that
  // matters) and nothing else drives this. Setting running back to null
  // is what stops compilerPollTick()'s always-on interval from calling
  // pollCompiler() again - no timer of its own to tear down here.
  /**
   * Reverts compiler state to idle.
   * @param {string} deviceKey - which device the finished job was for.
   * @param {string} label - the final status label ('OK'/'Failed'/'Stopped').
   * @returns {void}
   */
  function finishCompilerJob(deviceKey, label) {
    Net.debugLog('finishCompilerJob: device=' + deviceKey + ' label=' + label); // trace the completion
    if (deviceKey) lastBuildText[deviceKey] = label + ' · ' + hhmmss(); // record this device's "Last build" summary
    compilerState.running = null;                                       // no job running anymore
    compilerState.phase = null;                                         // no phase either
    compilerState.stopping = false;                                     // clear any pending stop flag
    compilerState.device = null;                                        // clear the target device
    compilerState.progress = -1;                                        // no percentage known
    renderHero();                                                        // rebuild the hero to reflect idle state
  }
  /**
   * Zero-pads a number to 2 digits.
   * @param {number} n - the value to pad.
   * @returns {string} the zero-padded 2-character string.
   */
  function pad2(n) { return n < 10 ? '0' + n : String(n); }             // left-pad a single digit with a zero
  /**
   * Formats current time as HH:MM:SS.
   * @returns {string} the current local time, formatted.
   */
  function hhmmss() {
    var d = new Date();                                                 // current local time
    return pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds()); // zero-padded HH:MM:SS
  }
  // Dual home: the dashboard console (see renderDashboardConsole()'s own
  // comment on why that one's scoped to compiler/serial-telnet, not the
  // general command log) AND the Activity panel/SaveLog history via
  // recordActivityLine() - a build's events are part of the session
  // record the same way a device command's are, not a separate silo.
  // 'ok'/'err' (a job's own final outcome, not a value within one line) stay
  // a whole-line green/red the way they always have - that's a different,
  // more important signal than any single token in the line. 'info' (the
  // bulk of build/flash chatter - core-install/compile/upload progress,
  // arduino-cli's memory-usage summary, elapsed-time heartbeats) gets the
  // same [TAG] + highlightTokens() treatment as appendMonitorLine(), so a
  // percentage/byte count/error word reads as itself instead of one flat
  // gray line.
  /**
   * Appends a compiler output line to console.
   * @param {string} kind - 'info', 'ok', or 'err'.
   * @param {string} message - the line's text.
   * @returns {void}
   */
  function appendCompilerLine(kind, message) {
    var host = $('dashboard-console');                                  // the live console element
    if (host.firstChild && hasClass(host.firstChild, 'result-empty')) clear(host); // clear the placeholder empty-state on first real line
    var ts = hhmmss();                                                  // timestamp for this line
    if (kind === 'info') {                                               // ordinary build/flash chatter - gets token highlighting
      var stick = isNearBottom(host);                                   // was the view already scrolled to the bottom?
      var row = el('div', 'log-line');                                  // this line's row
      row.appendChild(el('span', 'log-ts', ts));                       // timestamp span
      row.appendChild(el('span', 'mon-tag build', '[BUILD] '));        // source tag
      appendHighlighted(row, message);                                  // token-highlighted message text
      host.appendChild(row);
      if (stick) host.scrollTop = host.scrollHeight;                   // keep pinned to the bottom if it already was
      recordActivityLine({ ts: ts, tag: 'BUILD', cls: 'recv', text: message }); // mirror into the Activity panel/badge
    } else {                                                             // 'ok'/'err' - a job's own final outcome, whole-line coloured
      var cls = kind === 'ok' ? 'send' : 'err';                        // green for success, red for failure
      var line = { ts: ts, tag: 'BUILD', cls: cls, text: message };    // structured line object
      appendLogLineTo(host, line);                                      // append via the shared plain-line renderer
      recordActivityLine(line);                                         // mirror into the Activity panel/badge
    }
  }
  /**
   * Returns serial/telnet monitor button element.
   * @param {string} kind - 'serial' or 'telnet'.
   * @returns {HTMLElement} the corresponding button.
   */
  function monitorButtonEl(kind) { return kind === 'telnet' ? $('monitor-telnet-btn') : $('monitor-serial-btn'); } // pick the right button by kind
  /**
   * Renders monitor connect/disconnect button states.
   * @returns {void}
   */
  function renderMonitorButtons() {
    ['serial', 'telnet'].forEach(function (kind) {                      // update both buttons the same way
      var btn = monitorButtonEl(kind);                                  // this kind's button
      var st = monitorState[kind];                                       // this kind's connection state
      var label = kind === 'telnet' ? 'Telnet' : 'Serial';             // human-readable label
      removeClass(btn, 'on');                                           // start from the neutral state, then re-apply below if needed
      if (st.connecting) {                                               // a click is currently in flight
        btn.textContent = label + '…';                                 // show a pending ellipsis
        btn.disabled = true;                                             // prevent a double-click while in flight
      } else if (st.connected) {                                         // currently connected
        btn.textContent = 'Disconnect ' + label;                        // offer to disconnect
        btn.disabled = false;
        addClass(btn, 'on');                                             // highlight as active
      } else {                                                           // currently disconnected
        btn.textContent = 'Connect ' + label;                           // offer to connect
        btn.disabled = false;
      }
    });
  }
  // Manual toggle - the actual connected/disconnected truth still only ever
  // comes from pollMonitor() reading the relay's own status file (same
  // "click requests, poll decides" split as startCompiler()/stopCompiler()
  // vs pollCompiler(), see that section's own comment on why: a click's
  // result here just reports whether the REQUEST succeeded, not that the
  // state settled - pollMonitor() picks up the real state within one 300ms
  // tick either way, including the case where suspend_for_flash() drops
  // this same connection again moments later.
  /**
   * Connects/disconnects a live monitor.
   * @param {string} kind - 'serial' or 'telnet'.
   * @returns {void}
   */
  function toggleMonitor(kind) {
    var st = monitorState[kind];                                        // this kind's connection state
    if (st.connecting) return;                                          // ignore a click while one is already in flight
    st.connecting = true;                                               // mark the request as in flight
    renderMonitorButtons();                                              // reflect the pending state immediately
    if (st.connected) {                                                  // currently connected - request a disconnect
      Net.monitorDisconnect(kind, function (result) {
        st.connecting = false;                                           // request has resolved either way
        appendMonitorLine(kind, (result && result.message) || 'Disconnect failed.'); // report the outcome
        renderMonitorButtons();                                          // reflect the resolved state (pollMonitor() confirms the real one)
      });
    } else {                                                              // currently disconnected - request a connect
      Net.monitorConnect(kind, function (result) {
        st.connecting = false;                                           // request has resolved either way
        if (result && result.ok) { st.connected = true; st.sinceSeq = 0; } // optimistically adopt success, resetting the line cursor
        appendMonitorLine(kind, (result && result.message) || 'Connect failed.'); // report the outcome
        renderMonitorButtons();                                          // reflect the resolved state (pollMonitor() confirms the real one)
      });
    }
  }
  // Always polled (not gated on monitorState.*.connected the way
  // compilerPollTick gates pollCompiler on compilerState.running) - a flash
  // silently drops and later restores a connection entirely on the relay
  // side (see MonitorManager.suspend_for_flash()/resume_after_flash()), so
  // this is what notices either half of that without the user having
  // touched a button at all.
  /**
   * Polls monitor status file and updates UI.
   * @returns {void}
   */
  function pollMonitor() {
    var result = Net.monitorStatusFromFile();                           // read the relay's current on-disk monitor status
    if (!result) return;                                                 // nothing written yet - try again next tick
    ['serial', 'telnet'].forEach(function (kind) {                       // process both transports the same way
      var data = result[kind];                                          // this kind's decoded status block
      var st = monitorState[kind];                                       // this kind's local state
      if (data.connected && !st.connected) st.sinceSeq = 0;   // fresh connection - relay's own seq restarts from 1 too
      var newLines = data.lines.filter(function (l) { return l.seq > st.sinceSeq; }); // only lines newer than our cursor
      if (newLines.length) st.sinceSeq = newLines[newLines.length - 1].seq; // advance the cursor past whatever we just saw
      newLines.forEach(function (line) { appendMonitorLine(kind, line.message); }); // append every new line
      if (data.connected !== st.connected && !st.connecting) {          // the relay's connection state changed, and we're not mid-click ourselves
        st.connected = data.connected;                                  // adopt the real state
        renderMonitorButtons();                                          // reflect it
      }
    });
  }
  // Splits `text` into an array of {text, cls?, color?} runs by repeatedly
  // slicing whatever's left over after each pattern below claims its
  // matches (see splitHighlight()) - a segment already claimed by an
  // earlier, more specific pattern (color: an IP, a hex/RGB triplet) is
  // never re-scanned by a later, broader one (a plain number), which is
  // why order matters here: most specific first. Patterns/formats are the
  // ones the firmware actually prints (see AppLink.cpp's termMsgLog()/Diag*
  // dumps, Led.cpp, Globals.cpp's EFFECT_NAMES/MODE_NAMES, and
  // _rmk_Diffuser's Log.cpp/Strip.cpp/_rmk_Diffuser_DEF.h - both boards'
  // on/off wording is inconsistent case (some "ON", some "on"), hence the
  // case-insensitive 'i' flag on those).
  var HIGHLIGHT_PATTERNS = [                                             // ordered list of {re, flags, style} token patterns, most specific first
    // IPv4 address, e.g. "192.168.1.202"
    { re: '\\b\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\b', flags: 'g', style: function (m) { return { cls: 'tok-ip' }; } },
    // "#RRGGBB" hex color (Diffuser's Log.cpp/Strip.cpp dumps, e.g. "dual ->
    // #AABBCC / #DDEEFF" - 'g' catches both in one line)
    { re: '#[0-9A-Fa-f]{6}\\b', flags: 'g', style: function (m) { return { color: m[0] }; } },
    // "[r,g,b]" bracketed triplet (AppLink.cpp's DiagLed dump / MOTION_SetColor)
    { re: '\\[\\s*(\\d{1,3})\\s*,\\s*(\\d{1,3})\\s*,\\s*(\\d{1,3})\\s*\\]', flags: 'g',
      style: function (m) {
        var r = parseInt(m[1], 10), g = parseInt(m[2], 10), b = parseInt(m[3], 10); // parse each channel
        if (r > 255 || g > 255 || b > 255) return null;                 // implausible values - not actually a colour triplet, don't style it
        return { color: 'rgb(' + r + ',' + g + ',' + b + ')' };        // style with the parsed colour
      } },
    // "r=[N(N)] g=[N(N)] b=[N(N)]" per-channel trace (Led.cpp) - commanded value first
    { re: 'r=\\[(\\d{1,3})(?:\\(\\d{1,3}\\))?\\]\\s*g=\\[(\\d{1,3})(?:\\(\\d{1,3}\\))?\\]\\s*b=\\[(\\d{1,3})(?:\\(\\d{1,3}\\))?\\]', flags: 'gi',
      style: function (m) { return { color: 'rgb(' + m[1] + ',' + m[2] + ',' + m[3] + ')' }; } },
    // "[ERR]"/"[WRN]" severity tag (SmartTV termMsgLog()'s LEVEL_NAMES,
    // Diffuser LOG::logMsg()'s "[ERR|INF] [TAG] message" wrapper) - the one
    // thing worth flagging on sight regardless of which device printed it.
    // INF/DBG/SEC/GAP left unstyled on purpose: everything is INF-ish most
    // of the time, coloring the common case would just be noise.
    { re: '\\[(ERR|WRN)\\]', flags: 'g', style: function (m) { return { cls: m[1] === 'ERR' ? 'tok-off' : 'tok-num' }; } },
    // Plain-English error/warning words - arduino-cli/gcc/linker output
    // (compiler.py's own quiet-mode passthrough only shows a raw build line
    // at all if it contains one of these) doesn't use bracketed tags.
    { re: '\\b(error|errors|failed|fail)\\b', flags: 'gi', style: function () { return { cls: 'tok-off' }; } },
    { re: '\\b(warning|warnings|warn)\\b', flags: 'gi', style: function () { return { cls: 'tok-num' }; } },
    // Strip effect/power-mode names (Globals.cpp EFFECT_NAMES/MODE_NAMES,
    // _rmk_Diffuser_DEF.h DIF_EFFECT_NAMES/MODE_NAMES), motion/test-mode
    // sources (MOTION_NAME, TestModeName), RTC state, + telnet verbosity
    { re: '\\b(STATIC|FADE|PULSE|RANDOM|RAINBOW|SPARKLE|FIRE|BOUNCE|CONFETTI|DUAL|CONT|AUTOOFF|DYNAMIC|SOLID|NORMAL|DEBUG|VERBOSE|COM|BED|UDPRAW|DIFFUSER|LUX|RETRY|RETRYING)\\b', flags: 'gi',
      style: function () { return { cls: 'tok-mode' }; } },
    { re: '\\b(ON|ENABLED|OK|UP)\\b', flags: 'gi', style: function () { return { cls: 'tok-on' }; } },
    { re: '\\b(OFF|DISABLED|DOWN)\\b', flags: 'gi', style: function () { return { cls: 'tok-off' }; } },
    // Plain numeric value (uptime figures, dBm, byte counts, brightness,
    // percentages, elapsed seconds, ...) - no trailing \b: a digit run
    // directly followed by a unit letter (uptime's "12d 03h 45m 06s",
    // "48s left", ...) has no word-boundary between the digit and the
    // letter (both count as \w), so requiring one there missed exactly the
    // most common case - confirmed live via a cscript test harness against
    // real firmware log lines before this shipped.
    { re: '\\b\\d+(\\.\\d+)?', flags: 'g', style: function () { return { cls: 'tok-num' }; } }
  ];
  /**
   * Splits text segments by a highlight pattern.
   * @param {Array} segments - current {text, cls?, color?} segments.
   * @param {Object} pattern - one entry from HIGHLIGHT_PATTERNS.
   * @returns {Array} the updated segment list, with this pattern's matches split out and styled.
   */
  function splitHighlight(segments, pattern) {
    var out = [];                                                       // the updated segment list being built
    segments.forEach(function (seg) {
      if (seg.cls || seg.color) { out.push(seg); return; }   // already claimed by an earlier, more specific pattern
      var text = seg.text;                                              // this (still-unclaimed) segment's raw text
      var rx = new RegExp(pattern.re, pattern.flags);                  // fresh regex instance (regexes with 'g' carry state, so build one per call)
      var last = 0, m;                                                   // position after the last match, and the current match
      while ((m = rx.exec(text))) {                                      // walk every match of this pattern in the segment
        var styled = pattern.style(m);                                   // let the pattern decide how (or whether) to style this match
        if (styled) {                                                     // the pattern accepted this match
          if (m.index > last) out.push({ text: text.slice(last, m.index) }); // unclaimed text before this match
          styled.text = m[0];                                             // attach the matched text to the styled segment
          out.push(styled);                                               // record the styled segment
          last = m.index + m[0].length;                                  // advance past this match
        }
        if (m[0].length === 0) rx.lastIndex++;   // defensive - none of the patterns above can actually zero-match
      }
      if (last < text.length) out.push({ text: text.slice(last) });     // trailing unclaimed text after the last match
      else if (last === 0 && text.length === 0) out.push({ text: '' }); // preserve a genuinely empty segment
    });
    return out;                                                         // hand back the updated segment list
  }
  /**
   * Applies all highlight patterns to text.
   * @param {string} text - the raw line text.
   * @returns {Array} the final list of {text, cls?, color?} segments.
   */
  function highlightTokens(text) {
    var segments = [{ text: text }];                                    // start as one unclaimed segment covering the whole text
    HIGHLIGHT_PATTERNS.forEach(function (p) { segments = splitHighlight(segments, p); }); // apply each pattern in order, most specific first
    return segments;                                                    // hand back the fully-split, styled segment list
  }
  /**
   * Appends syntax-highlighted text spans.
   * @param {HTMLElement} host - where to append the spans.
   * @param {string} text - the raw line text to highlight.
   * @returns {void}
   */
  function appendHighlighted(host, text) {
    highlightTokens(text).forEach(function (seg) {                      // walk every highlighted segment
      if (!seg.text) return;                                             // skip genuinely empty segments
      if (seg.cls) { host.appendChild(el('span', seg.cls, seg.text)); } // a class-styled token
      else if (seg.color) { var span = el('span', 'tok-color', seg.text); span.style.color = seg.color; host.appendChild(span); } // a colour-styled token
      else { host.appendChild(document.createTextNode(seg.text)); }    // plain, unstyled text
    });
  }
  // Only the [TAG] itself carries the source color (orange/cyan, same as
  // FuZzAPP_FlashConsole.pyw's own tag_config()) - the message runs through
  // highlightTokens() instead of being tinted as one flat color, so a
  // status/value/color the firmware actually printed reads as itself.
  // Activity panel/SaveLog (recordActivityLine) stay plain text with the
  // old whole-line tint (.log-line.serial/.telnet in app.css) - that view
  // is a compact history, not meant to be read token-by-token the way the
  // live console is.
  /**
   * Appends a live monitor line to console.
   * @param {string} kind - 'serial' or 'telnet'.
   * @param {string} message - the line's text.
   * @returns {void}
   */
  function appendMonitorLine(kind, message) {
    var host = $('dashboard-console');                                  // the live console element
    if (host.firstChild && hasClass(host.firstChild, 'result-empty')) clear(host); // clear the placeholder empty-state on first real line
    var stick = isNearBottom(host);                                     // was the view already scrolled to the bottom?
    var ts = hhmmss();                                                  // timestamp for this line
    var row = el('div', 'log-line');                                    // this line's row
    row.appendChild(el('span', 'log-ts', ts));                         // timestamp span
    row.appendChild(el('span', 'mon-tag ' + kind, '[' + (kind === 'telnet' ? 'TELNET' : 'SERIAL') + '] ')); // source tag, coloured by kind
    appendHighlighted(row, message);                                    // token-highlighted message text
    host.appendChild(row);
    if (stick) host.scrollTop = host.scrollHeight;                     // keep pinned to the bottom if it already was
    recordActivityLine({ ts: ts, tag: kind === 'telnet' ? 'TELNET' : 'SERIAL', cls: kind, text: message }); // mirror into the Activity panel/badge
  }
  /**
   * Creates and appends an action button.
   * @param {HTMLElement} container - where to append the button.
   * @param {string} label - the button's text.
   * @param {Function} fn - the click handler.
   * @param {string} [cls] - optional extra CSS class.
   * @returns {HTMLElement} the created button.
   */
  function addAction(container, label, fn, cls) { var b = el('button', cls || '', label); b.addEventListener('click', fn); container.appendChild(b); return b; } // build, wire, append, return
  /**
   * Looks up a command spec by id in active device's table.
   * @param {string} id - the spec's id.
   * @returns {Object|null} the matching spec, or null if not found.
   */
  function findSpec(id) { var t = COMMAND_TABLES[state.activeDevice]; for (var i = 0; i < t.length; i++) if (t[i].id === id) return t[i]; return null; } // linear search by id
  /**
   * Sends a command spec and absorbs the result.
   * @param {Object} spec - the command spec to send.
   * @param {string} payload - the payload byte-string to send.
   * @param {Object} vals - the raw form values used to build the payload.
   * @returns {void}
   */
  function fire(spec, payload, vals) {
    if (!spec) return;
    if (spec.confirm && !window.confirm(spec.confirm)) return;         // confirm destructive/impactful commands before sending
    var dk = state.activeDevice;                                        // which device to send to
    Engine.send(dk, spec, payload, vals, function (result) {
      absorbEntries(dk, result.entries || []);                          // fold any status telemetry into lastKnown
      if (dk === 'smarttv' && !(result.entries || []).length && /^(unknown|timeout|error)$/.test(result.ackKind)) { // not one reply came back
        lastKnown.smarttv.supply = null; supplySeen = new Date().getTime(); // no answer from the board - dashes, until it speaks again
      }
      renderHero();                                                      // reflect the (possibly) updated state
    });
  }

  /* -------------------------------------------------------- quick test row */
  /**
   * Renders quick-test-mode button row.
   * @returns {void}
   */
  function renderQuickTestRow() {
    var host = $('quicktest-row'); clear(host);                        // start from an empty row
    var specs = COMMAND_TABLES[state.activeDevice].filter(function (s) { return s.section.toLowerCase().indexOf('test mode') !== -1; }); // only test-mode commands
    var any = false;                                                    // whether any button was actually rendered
    specs.forEach(function (spec) {
      var options = spec.direct_buttons ? spec.direct_buttons :        // pre-built direct-button options, if any
        (spec.params && spec.params.length === 1 && spec.params[0].type === 'enum' ? // or synthesize one button per enum option for a single-enum-param spec
          spec.params[0].options.map(function (opt) { var v = {}; v[spec.params[0].key] = opt[0]; return [spec.build(v), opt[1]]; }) : null);
      if (!options) return;                                             // this spec doesn't fit the quick-button shape - skip it
      options.forEach(function (opt) {
        any = true;                                                      // at least one button was rendered
        var b = el('button', '', spec.label.replace(/[^A-Za-z0-9_]/g, '').slice(0, 18) + ' ' + opt[1]); // compact label: sanitised opcode name + option label
        b.addEventListener('click', function () { fire(spec, opt[0], {}); }); // fire this option's payload directly
        host.appendChild(b);
      });
    });
    if (any) removeClass($('quicktest-fab'), 'hidden'); else { addClass($('quicktest-fab'), 'hidden'); closeQuickCommands(); } // hide the FAB entirely if this device has no test-mode commands
  }

  /* -------------------------------------------------------------- tiles */
  /**
   * Renders category tile grid.
   * @returns {void}
   */
  function renderTileGrid() {
    var host = $('tile-grid'); clear(host);                            // start from an empty grid
    var list = COMMAND_TABLES[state.activeDevice];                     // this device's full command list
    var bySection = {}, order = [];                                     // group specs by section, preserving first-seen order
    list.forEach(function (spec) {
      if (spec.section.toLowerCase().indexOf('test mode') !== -1) return; // test-mode commands live in the quick-test row instead
      if (spec.id === 'DebugFlagsQuery') return;   // internal-only - fired directly by openDebugFlagsSheet(), not its own tile
      if (!bySection[spec.section]) { bySection[spec.section] = []; order.push(spec.section); } // first time seeing this section - start its bucket
      bySection[spec.section].push(spec);
    });
    order.forEach(function (sec) {
      var meta = categoryMeta(sec);                                     // this section's display title/color/badge/icon
      var hex = categoryColorHex(meta.color);                          // resolved hex accent colour
      var tile = el('button', 'tile');                                  // the category tile button
      tile.type = 'button';                                             // prevent accidental form submission semantics
      var badgeEl = el('div', 'tile-badge', meta.badge);               // short badge text (e.g. "LED", "SET")
      badgeEl.style.color = hex;
      badgeEl.style.background = hexToRgba(hex, 0.18);
      tile.appendChild(badgeEl);
      var iconEl = el('div', 'icon', meta.icon);                        // category icon glyph
      iconEl.style.color = hex;
      tile.appendChild(iconEl);
      tile.appendChild(el('div', 'name', meta.title));                 // category title
      var isDebugFlags = sec === 'UDP :8472 - debug flags';            // the Log flags tile gets the special grouped sheet
      tile.addEventListener('click', function () {
        if (isDebugFlags) openDebugFlagsSheet(bySection[sec]);         // grouped Off/Normal/Verbose sheet
        else openSheet(meta.title, bySection[sec], hex, meta.icon);    // generic command-list sheet
      });
      host.appendChild(tile);
    });
  }

  /* --------------------------------------------------------------- sheet */
  /**
   * Opens the command-list bottom sheet.
   * @param {string} title - the sheet's title text.
   * @param {Array} specs - the command specs to list.
   * @param {string} [colorHex] - accent colour for the sheet title and item icons.
   * @param {string} [icon] - icon glyph for each item's icon chip.
   * @returns {void}
   */
  function openSheet(title, specs, colorHex, icon) {
    $('sheet-title').textContent = title;                               // sheet header text
    $('sheet-title').style.borderLeft = colorHex ? ('4px solid ' + colorHex) : ''; // accent-coloured left border, if given
    $('sheet-title').style.paddingLeft = colorHex ? '10px' : '';       // matching padding so text doesn't touch the border
    var body = $('sheet-body'); clear(body);                           // start from an empty sheet body
    var allItems = [];                                                  // every rendered command-item element, for the accordion behaviour
    specs.forEach(function (spec) {
      var item = el('div', 'cmd-item');                                 // one command's collapsible item
      if (colorHex) item.style.borderLeft = '3px solid ' + colorHex;  // accent-coloured left border on each item too
      var head = el('div', 'cmd-item-head');                            // the always-visible clickable header
      if (icon) {                                                        // an icon was given - show it on each item
        var iconChip = el('div', 'cmd-item-icon', icon);                // icon chip
        if (colorHex) { iconChip.style.color = colorHex; iconChip.style.background = hexToRgba(colorHex, 0.14); } // tint it to match
        head.appendChild(iconChip);
      }
      var textWrap = el('div', 'cmd-item-text');                        // holds the name + opcode label
      textWrap.appendChild(el('span', 'name', spec.name || spec.label)); // human-readable name, falling back to the opcode label
      textWrap.appendChild(el('span', 'label', spec.label));           // opcode/command label
      head.appendChild(textWrap);
      var body2 = el('div', 'cmd-item-body');                           // the expandable body, built lazily below
      var built = false;                                                // whether buildCommandBody() has run yet for this item
      head.addEventListener('click', function () {
        var willOpen = !hasClass(item, 'open');                        // toggling: currently closed means this click opens it
        allItems.forEach(function (other) { if (other !== item) removeClass(other, 'open'); }); // close every other item (accordion behaviour)
        if (willOpen) addClass(item, 'open'); else removeClass(item, 'open'); // apply the new open/closed state
        if (willOpen && !built) { built = true; buildCommandBody(body2, spec); } // build the body lazily, only the first time it's opened
      });
      item.appendChild(head); item.appendChild(body2);
      body.appendChild(item);
      allItems.push(item);
      if (spec.start_open) head.click();                               // the only command of its tile, no need to unfold it
    });
    addClass($('sheet'), 'open');                                       // slide the sheet into view
    removeClass($('sheet-scrim'), 'hidden');                            // show the dimming backdrop
  }
  /**
   * Closes the bottom sheet.
   * @returns {void}
   */
  function closeSheet() { removeClass($('sheet'), 'open'); addClass($('sheet-scrim'), 'hidden'); debugFlagsRefresh = null; } // hide the sheet+backdrop, clear any active debug-flags refresh hook

  /* ------------------------------------------------------ log flags sheet */
  // Mirrors the Android app's single "LOG FLAGS" popup: one row per module,
  // grouped under NETWORK/VISUAL/SENSOR/SYSTEM headers, each with a 3-way
  // Off/Normal/Verbose segmented control instead of the generic collapsible
  // command-list openSheet() uses for every other category - a module's
  // state is one tap, not "expand this row, then pick a button".
  /**
   * Opens the grouped Log flags sheet.
   * @param {Array} specs - the per-module SET_DEBUG_FLAGS specs (from data.js's DEBUG_FLAG_ENTRIES).
   * @returns {void}
   */
  function openDebugFlagsSheet(specs) {
    $('sheet-title').textContent = 'Log flags';                        // sheet header text
    $('sheet-title').style.borderLeft = '';                            // no per-category accent for this special sheet
    $('sheet-title').style.paddingLeft = '';
    var body = $('sheet-body'); clear(body);                           // start from an empty sheet body

    // Banner pinned above the rows - shows what's in flight / what just
    // happened. locked disables every segment (pointer-events + JS guard,
    // belt-and-suspenders since this engine's pointer-events support is
    // one of the less battle-tested bits here) from the moment the sheet
    // opens (loading current state) and from the moment any single tap
    // fires a command, until that specific request's outcome is known -
    // one change confirmed before the next one can start, same as asked.
    var banner = el('div', 'dbgflag-banner');                           // status banner above every row
    body.appendChild(banner);
    var locked = false;                                                 // true while a request is in flight (initial load or any single tap)
    /**
     * Locks/unlocks segmented controls.
     * @param {boolean} v - true to lock (disable interaction), false to unlock.
     * @returns {void}
     */
    function setLocked(v) {
      locked = v;                                                        // update the JS-level guard
      rows.forEach(function (r) {                                        // also disable/dim every rendered row's segments visually
        r.segs.forEach(function (s) { s.style.pointerEvents = v ? 'none' : ''; s.style.opacity = v ? '0.4' : ''; });
      });
    }
    /**
     * Updates status banner.
     * @param {string} kind - CSS state class (e.g. 'wait', 'ok', 'fail').
     * @param {string} text - the banner's message text.
     * @returns {void}
     */
    function showBanner(kind, text) { banner.className = 'dbgflag-banner ' + kind; banner.textContent = text; } // recolour and relabel the banner

    var byGroup = {}, order = ['network', 'visual', 'sensor', 'system']; // fixed display order for the 4 groups
    specs.forEach(function (spec) {
      if (!byGroup[spec.module_group]) byGroup[spec.module_group] = []; // first time seeing this group - start its bucket
      byGroup[spec.module_group].push(spec);
    });

    var rows = [];   // {spec, segs: [offEl, normEl, verbEl], hex}
    var SEG_LABEL = ['Off', 'Normal', 'Verbose'];                       // segment index -> display label, for the "what" log message
    order.forEach(function (g) {
      if (!byGroup[g]) return;                                          // no modules in this group for this device - skip it
      var meta = DBG_FLAG_GROUP_META[g];                                // this group's label/colour metadata
      var hex = categoryColorHex(meta.color);                          // resolved hex accent colour
      var header = el('div', 'dbgflag-group-header', meta.label);      // group section header
      header.style.color = hex;
      body.appendChild(header);

      byGroup[g].forEach(function (spec) {
        var row = el('div', 'dbgflag-row');                             // one module's row
        row.appendChild(el('span', 'dbgflag-name', spec.module_name)); // module name label
        var segWrap = el('span', 'dbgflag-segs');                       // holds the 3-way segmented control
        var segs = ['off', 'norm', 'verb'].map(function (label) { return el('span', 'dbgflag-seg', label); }); // one segment element per level
        segs.forEach(function (segEl, segState) {
          segEl.addEventListener('click', function () {
            if (locked) return;                                          // ignore taps while another request is still in flight
            var normal = segState >= 1 ? 1 : 0, verbose = segState >= 2 ? 1 : 0; // derive the wire normal/verbose bits from the segment index
            var what = spec.module_name + ' -> ' + SEG_LABEL[segState]; // human-readable description, for the banner
            renderSegState(segs, segState, hex);   // optimistic - confirmed/corrected below
            setLocked(true);                                             // block further taps until this one resolves
            showBanner('wait', what + '...');                           // show the pending state
            var payload = Proto.packSetDebugFlags(spec.module_idx, normal, verbose); // build the SET_DEBUG_FLAGS payload
            Engine.send('smarttv', spec, payload, {}, function (result) {
              absorbEntries('smarttv', result.entries || []);           // fold any telemetry into lastKnown
              renderHero();                                              // reflect the (possibly) updated state
              if (result.ackKind === 'ok') showBanner('ok', what + ' - accepted'); // success
              else showBanner('fail', what + ' - ' + (result.ackKind || 'no reply').toUpperCase()); // failure, with the ack kind
              setLocked(false);                                          // allow further taps again
            });
          });
          segWrap.appendChild(segEl);
        });
        row.appendChild(segWrap);
        body.appendChild(row);
        rows.push({ spec: spec, segs: segs, hex: hex });                // remember this row for setLocked()/refreshAll()
      });
    });

    /**
     * Re-renders rows from lastKnown masks.
     * @returns {void}
     */
    function refreshAll() {
      var nMask = lastKnown.smarttv.debugNormalMask, vMask = lastKnown.smarttv.debugVerboseMask; // the latest known masks
      if (nMask == null || vMask == null) return;                       // nothing known yet - nothing to refresh
      rows.forEach(function (r) {
        var bit = r.spec.module_idx;                                     // this row's bit position
        var st = ((vMask >> bit) & 1) ? 2 : (((nMask >> bit) & 1) ? 1 : 0); // derive the segment state from the two masks
        renderSegState(r.segs, st, r.hex);                              // repaint this row
      });
    }
    debugFlagsRefresh = refreshAll;                                     // let absorbEntries() call this whenever a fresh mask arrives

    addClass($('sheet'), 'open');                                       // slide the sheet into view
    removeClass($('sheet-scrim'), 'hidden');                            // show the dimming backdrop

    // Initial load is locked exactly like a per-row change - DEBUG_FLAGS_QUERY
    // is ack=NONE (see protocol_table.json), so success here means "a
    // TELEM_DEBUG_FLAGS reply actually came back", not a formal ACK -
    // same entries.length check buildDiffuserHistory() uses for its own
    // no-formal-ack query.
    setLocked(true);                                                    // block taps until the initial load resolves
    showBanner('wait', 'Loading current flags...');                    // show the pending state
    Engine.send('smarttv', findSpec('DebugFlagsQuery'), '', {}, function (result) {
      absorbEntries('smarttv', result.entries || []);                  // fold any telemetry into lastKnown (this is how refreshAll() gets real data)
      renderHero();                                                      // reflect the (possibly) updated state
      if ((result.entries || []).length) showBanner('ok', 'Flags loaded'); // at least one reply arrived - treat as success
      else showBanner('fail', 'Could not load flags - ' + (result.ackKind || 'no reply').toUpperCase()); // nothing came back
      setLocked(false);                                                  // allow taps again
    });
  }

  /* Highlights segs[state] (0=off, 1=normal, 2=verbose), dims the other two -
   * same intensity ramp as the app's _renderSegmentState() (MainActivity.java):
   * off = neutral grey, normal = group color at low alpha, verbose = group
   * color at higher alpha with near-white text. */
  /**
   * Highlights active Off/Normal/Verbose segment.
   * @param {Array} segs - the 3 segment elements [off, normal, verbose].
   * @param {number} segState - which one is active (0/1/2).
   * @param {string} hex - the group's accent colour.
   * @returns {void}
   */
  function renderSegState(segs, segState, hex) {
    segs.forEach(function (segEl, i) {
      if (i !== segState) { segEl.style.background = 'transparent'; segEl.style.color = '#8a8880'; return; } // every inactive segment dims to neutral grey
      if (segState === 0) { segEl.style.background = '#33312c'; segEl.style.color = '#b7b4ac'; return; } // active Off - neutral grey, slightly lighter
      if (segState === 1) { segEl.style.background = hexToRgba(hex, 0.27); segEl.style.color = hex; return; } // active Normal - group colour at low alpha
      segEl.style.background = hexToRgba(hex, 0.75); segEl.style.color = '#f2f2ee'; // active Verbose - group colour at high alpha, near-white text
    });
  }

  /**
   * Opens quick-commands panel.
   * @returns {void}
   */
  function openQuickCommands() { addClass($('quicktest-panel'), 'open'); } // slide the panel into view
  /**
   * Closes quick-commands panel.
   * @returns {void}
   */
  function closeQuickCommands() { removeClass($('quicktest-panel'), 'open'); } // slide the panel out of view

  /**
   * Builds a command's expanded form/send UI.
   * @param {HTMLElement} host - where to build the command body.
   * @param {Object} spec - the command spec.
   * @returns {void}
   */
  function buildCommandBody(host, spec) {
    var deviceKey = state.activeDevice;                                 // which device this command targets
    host.appendChild(el('div', 'cmd-item-desc', spec.desc || ''));     // command description text

    if (spec.custom_panel === 'diffuser_history') { buildDiffuserHistory(host, spec, deviceKey); return; } // delegate to the refill-history manager
    if (spec.custom_panel === 'settings_write') { buildSettingsWrite(host, spec, deviceKey); return; } // delegate to the write-one-setting panel
    if (spec.custom_panel === 'diag_categories') { buildDiagCategories(host, spec, deviceKey); return; } // delegate to the DiagHealth category picker
    if (spec.custom_panel === 'tv_banners') { buildTvBanners(host, spec, deviceKey); return; } // delegate to the TV banner test buttons
    if (spec.custom_panel === 'live_monitor') { buildLiveMonitorPanel(host, spec, deviceKey); return; } // delegate to the live-monitor Start/Stop + re-arm loop panel

    var controls = {}, previewEl;                                       // built form controls, and the hex-preview element
    var resultBox = el('div', 'result-box'); resultBox.appendChild(el('div', 'result-empty', '—')); // where the reply gets rendered

    /**
     * Updates hex payload preview.
     * @returns {void}
     */
    function updatePreview() {
      if (!previewEl || spec.direct_buttons) return;                    // direct-button specs have no preview field to update
      try { previewEl.textContent = Engine.toHex(spec.build(Controls.collect(spec, controls))) || '(empty payload)'; } catch (e) { previewEl.textContent = '(invalid)'; } // build+hex-encode the current form values
    }

    if (spec.params && spec.params.length) controls = Controls.buildForm(host, spec, updatePreview); // build the param form, if this spec has params

    var chip = el('span', 'chip-status', '—');                        // ack/status chip, updated after every send
    if (spec.direct_buttons) {                                          // one-click preset buttons instead of a build+send flow
      var row = el('div', 'direct-row');                                // holds every preset button
      spec.direct_buttons.forEach(function (opt) {
        var b = el('button', '', opt[1]);                               // one button per preset option
        b.addEventListener('click', function () {
          if (spec.confirm && !window.confirm(spec.confirm)) return;   // confirm destructive/impactful commands before sending
          doSend(spec, deviceKey, opt[0], {}, chip, resultBox);        // send the preset's exact payload
        });
        row.appendChild(b);
      });
      host.appendChild(row);
      host.appendChild(chip);
    } else {                                                             // normal build-from-form-then-send flow
      var pv = el('div', 'preview-box');                                // hex-preview box
      previewEl = el('span', '', ''); pv.appendChild(previewEl);
      host.appendChild(pv);
      updatePreview();                                                  // seed the preview with the initial form values
      var sendRow = el('div', 'send-row');                              // holds the Send button + status chip
      var sendBtn = el('button', 'send-btn', 'Send');
      sendBtn.addEventListener('click', function () {
        if (spec.confirm && !window.confirm(spec.confirm)) return;     // confirm destructive/impactful commands before sending
        var vals = Controls.collect(spec, controls);                   // current form values
        doSend(spec, deviceKey, spec.build(vals), vals, chip, resultBox); // build the payload from them and send
      });
      sendRow.appendChild(sendBtn); sendRow.appendChild(chip);
      host.appendChild(sendRow);
    }
    host.appendChild(resultBox);
  }

  /**
   * Sends a command and renders its result.
   * @param {Object} spec - the command spec being sent.
   * @param {string} deviceKey - 'diffuser' or 'smarttv'.
   * @param {string} payload - the payload byte-string to send.
   * @param {Object} vals - the raw form values used to build the payload.
   * @param {HTMLElement} chip - the status chip to update.
   * @param {HTMLElement} resultBox - where to render the decoded result.
   * @returns {void}
   */
  function doSend(spec, deviceKey, payload, vals, chip, resultBox) {
    chip.textContent = 'sending…';                                     // immediate pending feedback
    Engine.send(deviceKey, spec, payload, vals, function (result) {
      chip.textContent = result.ackKind || (result.text ? 'replied' : 'no reply'); // resolve the chip to the actual outcome
      ResultView.render(resultBox, spec, result, vals);                // render the decoded reply
      absorbEntries(deviceKey, result.entries || []);                  // fold any status telemetry into lastKnown
      renderHero();                                                      // reflect the (possibly) updated state
    });
  }

  /* --------------------------------------------------- TV banner tests */
  /**
   * Builds the TV banner test panel: one button per banner and one line that
   * tells what became of it. The board answers at once and sends the banner
   * afterwards, so the panel asks for the result (kind 0) once per second.
   * @param {HTMLElement} host - where to build the panel.
   * @param {Object} spec - the SET_TEST_NOTIFY command spec.
   * @param {string} deviceKey - which device to target.
   * @returns {void}
   */
  function buildTvBanners(host, spec, deviceKey) {
    var buttons = [], POLL_MS = 1000, GIVE_UP_MS = 100000;             // every button; time between two questions; the board drops a banner earlier than this
    var PAUSE_S = 5, ALL_TEXT = 'Test all, 5 s between banners';       // free time on the screen between two banners of "Test all"
    var all = [], run = null, allBtn = el('button', '', ALL_TEXT);     // every banner; counters while "Test all" runs; its button
    var status = el('div', 'tvb-status', 'Choose a banner.');          // the result line
    /**
     * Shows a result.
     * @param {string} kind - '', 'ok', 'warn' or 'bad'.
     * @param {string} text - the text.
     * @returns {void}
     */
    function say(kind, text) { status.className = 'tvb-status ' + kind; status.textContent = text; } // colour and text of the result line
    /**
     * Shows a final result and keeps it in the activity log. Then frees the
     * buttons, or plans the next banner of "Test all".
     * @param {string} kind - 'ok', 'warn' or 'bad'.
     * @param {string} text - the text.
     * @param {boolean} [fatal] - true if the next banner would fail as well.
     * @returns {void}
     */
    function done(kind, text, fatal) {
      say(kind, text);                                                 // show it
      Engine.logAppend('TV', kind === 'ok' ? 'recv' : 'err', 'TV banner test: ' + text); // the questions themselves are not logged
      if (run && !fatal) {                                             // "Test all" goes on
        if (kind === 'ok') run.shown++; else run.failed++;             // count it
        if (run.halt || run.next >= all.length) { stop(); return; }    // that was the last one
        run.timer = window.setTimeout(step, kind === 'ok' ? (all[run.next - 1].show + PAUSE_S) * 1000 : 1000); // when it has left the screen, and the pause is over
        return;                                                        // the buttons stay locked
      }
      if (run) { run = null; allBtn.textContent = ALL_TEXT; }          // it makes no sense to go on
      buttons.forEach(function (b) { b.disabled = false; });           // ready for the next one
    }
    /**
     * Asks the board how the test ended, until it knows.
     * @param {string} name - the banner's name.
     * @param {number} from - time the test was sent, ms.
     * @param {number} missed - questions without an answer, in a row.
     * @returns {void}
     */
    function ask(name, from, missed) {
      var d = Engine.devices[deviceKey], seq = Engine.nextSeq(), ack = null, why = ''; // target, this question's number, its answer and the reason
      Net.sendUdp(d.ip, d.udpPort, Engine.buildFrame(Proto.Opcode[spec.opcode], seq, Proto.Flag.ACK_REQ, Proto.packSetTestNotify(0)), 600, function (r) { // kind 0 = the result
        (r.replies || []).forEach(function (raw) {                     // every frame that came back
          var p = Engine.parseFrame(raw), m;                           // one of them
          if (!p.ok) return;                                           // damaged
          if ((p.flags & Proto.Flag.IS_ACK) && p.seq === seq) ack = Proto.ACK_RESULT_NAMES[Engine.decodePayload(p.opcode, p.payload).resultCode]; // the answer
          else if (p.opcode === Proto.Opcode.LOG && (m = /\[TVNOTIFY::Test\] (.*)/.exec(p.payload))) why = m[1].replace(' [0]', ''); // the reason in words, without an empty status
        });
        missed = ack ? 0 : missed + 1;                                 // one lost answer is not a problem yet
        if (ack === 'OK') done('ok', name + ': the TV accepted it.');  // on the screen
        else if (ack === 'REJECTED') done('bad', name + ': ' + (why || 'banner NOT shown') + '.'); // with the board's reason
        else if (missed >= 5) done('bad', 'No answer from the board.', true); // it is gone
        else if (new Date().getTime() - from > GIVE_UP_MS) done('warn', name + ': no result.'); // should not happen
        else {
          if (new Date().getTime() - from > 3000) say('warn', name + ': waiting. The banner before it is still on the screen, or the TV app is being started.'); // explain the delay
          window.setTimeout(function () { ask(name, from, missed); }, POLL_MS); // ask again
        }
      });
    }
    /**
     * Sends one test banner.
     * @param {number} kind - SET_TEST_NOTIFY kind.
     * @param {string} name - the banner's name.
     * @returns {void}
     */
    function test(kind, name) {                                        // sends one test banner
      buttons.forEach(function (x) { x.disabled = true; });            // one test at a time
      say('', name + ': sending…');                                    // immediate feedback
      window.setTimeout(function () {                                  // let the line appear first, sending blocks the window
        Engine.send(deviceKey, spec, Proto.packSetTestNotify(kind), {}, function (result) { // logged like every command
          absorbEntries(deviceKey, result.entries || []);              // telemetry that came along
          if (result.ackKind === 'ok') window.setTimeout(function () { ask(name, new Date().getTime(), 0); }, POLL_MS); // stored, now wait for the result
          else if (result.ackKind === 'blocked') done('warn', 'Two banners are already waiting. Try again in a few seconds.'); // no room
          else if (result.ackKind === 'unsupported' || result.ackKind === 'rejected') done('bad', 'The board does not know this test. Flash the new SmartTV sketch.', true); // old firmware
          else if (result.ackKind === 'error') done('bad', 'The relay of this tool does not run. Close the tool and open it again.', true); // nothing was sent
          else done('bad', 'No answer from the board.', true);         // timeout or no ACK
        });
      }, 30);
    }
    /**
     * Sends the next banner of "Test all".
     * @returns {void}
     */
    function step() {                                                  // next banner of the run
      if (!run) return;                                                // stopped
      if (!document.body.contains(host)) { run = null; return; }       // the panel was closed
      run.timer = 0;                                                   // not in the pause any more
      var b = all[run.next++];                                         // this one
      test(b.kind, run.next + ' of ' + all.length + ' - ' + b.name);   // send it
    }
    /**
     * Ends "Test all" and shows how many banners the TV accepted.
     * @returns {void}
     */
    function stop() {                                                  // ends the run
      var r = run, end = r.next >= all.length ? 'Finished' : 'Stopped'; // the counters
      run = null; window.clearTimeout(r.timer);                        // no next one
      allBtn.textContent = ALL_TEXT;                                   // the button starts again
      done(r.failed ? 'warn' : 'ok', end + ': the TV accepted ' + r.shown + ' of ' + (r.shown + r.failed) + ' banners.'); // the sum
    }
    host.appendChild(status);                                          // above the buttons, so it is always in view
    allBtn.addEventListener('click', function () {                     // start or stop
      if (run && run.timer) { stop(); return; }                        // in the pause, end at once
      if (run) { run.halt = true; allBtn.textContent = 'Stopping…'; return; } // a banner is on its way, wait for its result
      run = { next: 0, shown: 0, failed: 0, timer: 0, halt: false };   // counters of the run
      allBtn.textContent = 'Stop';                                     // the same button ends it
      step();                                                          // first one
    });
    host.appendChild(el('div', 'direct-row')).appendChild(allBtn);     // above the single ones
    spec.banners.forEach(function (group) {                            // one block per group
      host.appendChild(el('div', 'dbg-section', group[0]));            // its name
      var row = el('div', 'direct-row');                               // its buttons
      group[1].forEach(function (b) {                                  // [kind, text]
        var btn = el('button', '', b[1]), name = group[1].length > 1 ? group[0] + ', ' + b[1] : b[1]; // the button, and the name used in the result
        btn.addEventListener('click', function () { test(b[0], name); }); // send this one
        all.push({ kind: b[0], name: name, show: group[2] || 10 });    // for "Test all"
        buttons.push(btn); row.appendChild(btn);                       // remember and show it
      });
      host.appendChild(row);
    });
  }

  /* ------------------------------------------------- diag category picker */
  // Pinned HEALTH row + 4 group rows (NETWORK/VISUAL/SENSOR/SYSTEM); tapping
  // a group swaps the SAME panel to that group's own category buttons, with
  // a "‹ Categories" row back to the top. A real two-level "category, then
  // popup subcategory" flow, same DIAG_CATEGORIES/DBG_FLAG_GROUP_META
  // groups/colors as the Android app's tabbed debug dialog and this tool's
  // own Log flags sheet (openDebugFlagsSheet() above) - reused, not
  // reinvented, so the three pickers can't drift into different groupings.
  // Lives inside DiagHealth's own cmd-item body (custom_panel:
  // 'diag_categories'), one view-swap in place - not a second stacked
  // #sheet - simplest thing that gives the same drill-down feel without
  // juggling two overlapping fixed-position panels on Trident.
  /**
   * Builds the DiagHealth category picker.
   * @param {HTMLElement} host - where to build the panel.
   * @param {Object} spec - the DiagHealth command spec.
   * @param {string} deviceKey - 'diffuser' or 'smarttv' (always 'smarttv' in practice - DiagHealth's 16-category picker is SmartTV-only).
   * @returns {void}
   */
  function buildDiagCategories(host, spec, deviceKey) {
    var chip = el('span', 'chip-status', '—');                        // ack/status chip, shared across every fired category
    var resultBox = el('div', 'result-box'); resultBox.appendChild(el('div', 'result-empty', '—')); // where the reply gets rendered

    var view = el('div', 'diag-cats');                                 // the swappable groups<->categories view
    host.appendChild(view);
    host.appendChild(chip);
    host.appendChild(resultBox);

    var byGroup = {};                                                    // group id -> its DIAG_CATEGORIES entries
    DIAG_CATEGORIES.forEach(function (c) {
      if (!c.group) return;                                              // HEALTH has no group - pinned separately, not listed here
      if (!byGroup[c.group]) byGroup[c.group] = [];
      byGroup[c.group].push(c);
    });
    var GROUP_ORDER = ['network', 'visual', 'sensor', 'system'];        // fixed display order, same as openDebugFlagsSheet()

    /**
     * Fires one category's DIAG_HEALTH request - same doSend() path every
     * other direct-fire button in this tool uses.
     * @param {number} idx - category index (0 = HEALTH).
     * @returns {void}
     */
    function fireCategory(idx) {
      if (spec.confirm && !window.confirm(spec.confirm)) return;      // DiagHealth sets no confirm today - kept for parity with the generic direct_buttons path
      doSend(spec, deviceKey, Proto.packDiagHealth(idx), {}, chip, resultBox); // send this category's exact payload
    }

    /**
     * Renders the top-level view: pinned HEALTH row + 4 group rows.
     * @returns {void}
     */
    function renderGroups() {
      clear(view);
      var health = el('div', 'diag-cat-row');                          // pinned HEALTH - not part of any group
      health.style.borderLeft = '3px solid ' + categoryColorHex('muted'); // muted, not borrowed from any one group's colour
      health.appendChild(el('span', 'diag-cat-name', 'HEALTH'));
      health.appendChild(el('span', 'diag-cat-sub', 'one line per module'));
      health.addEventListener('click', function () { fireCategory(0); });
      view.appendChild(health);

      GROUP_ORDER.forEach(function (g) {
        if (!byGroup[g]) return;                                        // no categories in this group - skip it
        var meta = DBG_FLAG_GROUP_META[g];                              // this group's label/colour metadata
        var hex = categoryColorHex(meta.color);
        var row = el('div', 'diag-group-row');
        row.style.borderLeft = '3px solid ' + hex;
        row.style.color = hex;
        row.appendChild(el('span', 'diag-group-name', meta.label));
        row.appendChild(el('span', 'diag-group-count', byGroup[g].length + ''));
        row.appendChild(el('span', 'diag-group-chevron', '›'));  // '›'
        row.addEventListener('click', function () { renderCategories(g, meta, hex); });
        view.appendChild(row);
      });
    }

    /**
     * Renders the drilled-in view: a Back row + one group's category buttons.
     * @param {string} g - group id.
     * @param {Object} meta - DBG_FLAG_GROUP_META[g].
     * @param {string} hex - resolved accent colour for this group.
     * @returns {void}
     */
    function renderCategories(g, meta, hex) {
      clear(view);
      var back = el('div', 'diag-back', '‹ Categories');          // '‹ Categories'
      back.addEventListener('click', renderGroups);
      view.appendChild(back);
      var header = el('div', 'dbgflag-group-header', meta.label);      // reuse the Log flags sheet's exact header style
      header.style.color = hex;
      view.appendChild(header);
      byGroup[g].forEach(function (c) {
        var row = el('div', 'diag-cat-row');
        row.style.borderLeft = '3px solid ' + hex;
        row.appendChild(el('span', 'diag-cat-name', c.name));
        row.addEventListener('click', function () { fireCategory(c.idx); });
        view.appendChild(row);
      });
    }

    renderGroups();                                                      // start on the group list
  }

  /* ------------------------------------------------------ live monitor */
  // Green/gray dot colors - the exact same hex as .res-entry-on/-off
  // (app.css) so this reads as the same "on/off" language the rest of
  // the tool already uses, just condensed to a dot instead of a chip.
  var LIVE_DOT_GREEN = '#4ecf8a';
  var LIVE_DOT_GRAY  = '#8b8a91';

  /**
   * Builds the live-monitor panel: an interval field + a Start/Stop
   * toggle + a status dot (green = last send got a real reply back,
   * gray = it didn't) + the most recently received TELEM_LIVE_MONITOR
   * frame, rendered as mini bar meters (TV pin/light/RSSI/free RAM) and
   * lit/dim toggle dots (the two motion pins) - see meterRow()/
   * motionToggle() below. Start sends SET_LIVE_MONITOR(on=1) once
   * immediately, then keeps resending it every intervalMs via
   * setInterval (the board's own lease is short-lived - see
   * SET_LIVE_MONITOR's protocol note - so nothing keeps the stream
   * alive without this). Stop clears the interval and sends on=0 once.
   *
   * The display only updates when a send's reply window actually
   * contains a fresh TELEM_LIVE_MONITOR entry - deliberately NOT cleared
   * on every tick (a tick that catches nothing, or only catches its own
   * ACK, is common and shouldn't blank the last real reading). The
   * activity log below still gets every frame via the normal generic
   * decode path (protocol.js's decodePayload()), same as every other
   * opcode - this display is just a "what's the latest" convenience on
   * top of that.
   *
   * @param {HTMLElement} host - where to build the panel.
   * @param {Object} spec - the SetLiveMonitor command spec.
   * @param {string} deviceKey - 'diffuser' or 'smarttv' (always 'smarttv' in practice - SET_LIVE_MONITOR is link B only).
   * @returns {void}
   */
  function buildLiveMonitorPanel(host, spec, deviceKey) {
    var row = el('div', 'direct-row');                                  // preset segments + dot, same row style as a direct_buttons panel

    var presets = spec.interval_presets_ms || [300, 500, 1000, 1500, 2000, 3000, 4000]; // preset choices, ms - starts OFF (nothing armed) until one is clicked

    var segWrap = el('span', 'live-mon-presets');                       // OFF + one segment per preset, same look as .dbgflag-segs
    var offSeg = el('span', 'live-mon-preset', 'OFF');
    segWrap.appendChild(offSeg);
    var msSegs = presets.map(function (ms) {                            // one clickable segment per preset, remembers its own ms via a data attribute
      var seg = el('span', 'live-mon-preset', ms + 'ms');
      seg.setAttribute('data-ms', String(ms));
      segWrap.appendChild(seg);
      return seg;
    });
    row.appendChild(segWrap);

    var dot = el('span', '');                                           // status dot - green/gray only, no ack-outcome text
    dot.style.display = 'inline-block'; dot.style.width = '9px'; dot.style.height = '9px';
    dot.style.borderRadius = '50%'; dot.style.verticalAlign = 'middle';
    dot.style.background = LIVE_DOT_GRAY;                                // idle until the first send resolves
    row.appendChild(dot);

    var resultBox = el('div', 'result-box'); resultBox.appendChild(el('div', 'result-empty', '—')); // most recent TELEM_LIVE_MONITOR frame, kept until a newer one arrives

    host.appendChild(row);
    host.appendChild(resultBox);

    var timerId = null;                                                 // active setInterval id, or null while stopped
    var currentMs = 0;                                                   // 0 = OFF (matches offSeg), otherwise the currently-armed interval

    /**
     * Repaints the segmented control so exactly one segment (OFF or one
     * preset) shows as active, matching currentMs.
     * @returns {void}
     */
    function renderActiveSeg() {
      offSeg.className = 'live-mon-preset' + (currentMs === 0 ? ' active-off' : '');
      msSegs.forEach(function (seg) {
        var ms = parseInt(seg.getAttribute('data-ms'), 10);
        seg.className = 'live-mon-preset' + (ms === currentMs ? ' active' : '');
      });
    }

    /**
     * Builds one bar-meter row: a short label, a proportional fill bar,
     * and a value on the right.
     * @param {string} label - short row label (e.g. "tv pin").
     * @param {number} barValue - value used ONLY to compute the bar's fill percentage (e.g. RSSI shifted to a 0..100 range - see the rssi row below).
     * @param {number} max - the barValue that fills the bar 100% (approximate - this is a diagnostic glance, not a calibrated gauge).
     * @param {string} color - bar/value color, hex.
     * @param {number} displayValue - the real value to print as text (may differ from barValue, e.g. RSSI's actual dBm).
     * @returns {HTMLElement} the built row.
     */
    function meterRow(label, barValue, max, color, displayValue) {
      var row = el('div', 'live-mon-row');
      row.appendChild(el('span', 'live-mon-row-lbl', label));
      var bar = el('div', 'live-mon-bar');
      var pct = Math.max(0, Math.min(100, (barValue / max) * 100));     // clamp - a value outside [0,max] shouldn't overflow/invert the bar
      var fill = el('div', 'live-mon-bar-fill');
      fill.style.width = pct + '%';
      fill.style.background = color;
      bar.appendChild(fill);
      row.appendChild(bar);
      var val = el('span', 'live-mon-row-val', String(displayValue));
      val.style.color = color;
      row.appendChild(val);
      return row;
    }

    /**
     * Builds one motion-pin toggle indicator: a small dot (lit green when
     * triggered, dim otherwise) plus its short name.
     * @param {string} name - pin name ("com"/"bed").
     * @param {number} triggered - the raw 0/1 field value.
     * @returns {HTMLElement} the built toggle.
     */
    function motionToggle(name, triggered) {
      var t = el('span', 'live-mon-toggle');
      var d = el('span', 'live-mon-toggle-dot' + (triggered ? ' on' : ''));
      t.appendChild(d);
      t.appendChild(document.createTextNode(name));
      return t;
    }

    // Approximate full-scale value for each meter's bar - this is a
    // diagnostic glance, not a calibrated gauge, so these don't need to
    // be exact: TV pin and light sensor both read a 12-bit ADC
    // (LISENS::Setup() calls analogReadResolution(12), which is a
    // global setting on this core - see Lisens.cpp), free RAM is this
    // board's ~32KB SRAM budget, RSSI is shifted from -100..0 dBm to a
    // 0..100 scale below rather than given a "max" as such.
    var TV_PIN_MAX = 4095, LIGHT_MAX = 4095, FREE_RAM_MAX = 32768;

    /**
     * Renders one decoded TELEM_LIVE_MONITOR field set as the mini
     * bar-meter display (.live-mon-meters), replacing whatever was there
     * before - only called when a fresh frame actually arrived, so old
     * values are never blanked in between.
     * @param {Object} fields - decoded TELEM_LIVE_MONITOR fields (Engine.decodePayload()'s output).
     * @returns {void}
     */
    function renderFields(fields) {
      clear(resultBox);
      var box = el('div', 'live-mon-meters');
      box.appendChild(meterRow('tv pin', fields.tv_pin_raw, TV_PIN_MAX, '#4ecf8a', fields.tv_pin_raw));
      var motionRow = el('div', 'live-mon-row');
      motionRow.appendChild(el('span', 'live-mon-row-lbl', 'motion'));
      motionRow.appendChild(motionToggle('com', fields.motion_com));
      motionRow.appendChild(motionToggle('bed', fields.motion_bed));
      box.appendChild(motionRow);
      box.appendChild(meterRow('light', fields.light_raw, LIGHT_MAX, '#4ecf8a', fields.light_raw));
      box.appendChild(meterRow('rssi', fields.rssi_dbm + 100, 100, '#d9883c', fields.rssi_dbm)); // bar filled from the shifted -100..0->0..100 value; text shows the real dBm
      box.appendChild(meterRow('ram', fields.free_ram, FREE_RAM_MAX, '#4A90D9', fields.free_ram));
      resultBox.appendChild(box);
    }

    /**
     * Sends one SET_LIVE_MONITOR(on) frame directly via Engine.send()
     * (not the shared doSend() helper - that always clear()s resultBox
     * and always shows an ack banner, neither of which this panel wants).
     * Updates the dot from whether anything came back at all, and
     * replaces resultBox's content only if this round's replies actually
     * include a TELEM_LIVE_MONITOR entry - otherwise leaves it untouched.
     * @param {boolean} on - true to arm/re-arm, false to disarm.
     * @returns {void}
     */
    function sendOn(on) {
      var payload = Proto.packSetLiveMonitor(on ? 1 : 0);                // build the arm/disarm payload
      Engine.send(deviceKey, spec, payload, {}, function (result) {
        var gotReply = (result.ackKind !== 'timeout' && result.ackKind !== 'error' && result.ackKind !== 'unknown')
            || (result.entries && result.entries.length > 0);            // a real ACK, or at least one telemetry frame, counts as "alive"
        dot.style.background = gotReply ? LIVE_DOT_GREEN : LIVE_DOT_GRAY; // update the status dot only

        var entries = result.entries || [];                              // every non-ACK reply this round
        for (var i = entries.length - 1; i >= 0; i--) {                  // walk newest-first
          var e = entries[i];
          if (e.parsed && e.parsed.ok && e.parsed.opcodeName === 'TELEM_LIVE_MONITOR') { // found this round's freshest live-monitor frame
            var d = Engine.decodePayload(e.parsed.opcode, e.parsed.payload); // decode its fields
            if (d.fields) renderFields(d.fields);                        // render the compact strip
            break;                                                        // newest one wins - older ones this round are already stale
          }
          // no TELEM_LIVE_MONITOR entry this round (just an ACK, or
          // nothing) - resultBox is deliberately left as-is, keeping
          // whatever was last shown.
        }
      });
    }

    /**
     * Switches the live interval immediately, live, no separate Start/
     * Stop step: picking a different preset while already streaming just
     * re-times the loop from this moment (clears the old interval timer
     * and starts a new one), same as the very first arm. Picking OFF (or
     * re-picking the currently active preset, a no-op) is the only way
     * this stops. Always repaints the segmented control to match.
     * @param {number} ms - the interval to switch to, or 0 for OFF.
     * @returns {void}
     */
    function activate(ms) {
      if (ms === currentMs) return;                                      // already exactly this state - nothing to do
      if (timerId != null) { clearInterval(timerId); timerId = null; }   // always clear any running timer first, switching or stopping either way
      currentMs = ms;
      renderActiveSeg();
      if (ms === 0) { sendOn(false); return; }                           // OFF - disarm immediately rather than waiting out the lease
      sendOn(true);                                                      // arm (or re-arm at the new cadence) immediately
      timerId = setInterval(function () { sendOn(true); }, ms);         // keep re-arming at this cadence until switched again or turned OFF
    }

    offSeg.addEventListener('click', function () { activate(0); });
    msSegs.forEach(function (seg) {
      seg.addEventListener('click', function () { activate(parseInt(seg.getAttribute('data-ms'), 10)); });
    });

    renderActiveSeg();                                                    // initial paint - OFF active, nothing armed yet
  }

  /* ------------------------------------------------ refill history (real) */
  /**
   * Builds refill-history manager panel.
   * @param {HTMLElement} host - where to build the panel.
   * @param {Object} spec - the DifHistory/DifHistory_relay command spec (unused directly, kept for signature parity).
   * @param {string} deviceKey - 'diffuser' or 'smarttv' (relay target).
   * @returns {void}
   */
  function buildDiffuserHistory(host, spec, deviceKey) {
    var status = el('div', 'cmd-item-desc', 'Loading…');               // status line above the list
    host.appendChild(status);
    var list = el('div', '');                                           // holds every history row
    host.appendChild(list);

    var readSpec = { id: '__dh_read', opcode: 'DIFFUSER_HISTORY_QUERY', transport: 'udp', timeout_ms: 4500 }; // ad-hoc spec for the read query
    var delSpec = { id: '__dh_del', opcode: 'DIFFUSER_HISTORY_REMOVE', transport: 'udp', timeout_ms: 4500 }; // ad-hoc spec for entry removal

    /**
     * Fetches and renders history rows.
     * @returns {void}
     */
    function fetchAndRender() {
      status.textContent = 'Loading…';                                 // show the pending state
      Engine.send(deviceKey, readSpec, '', {}, function (result) {
        if (result.ackKind === 'timeout' || result.ackKind === 'error' || !(result.entries || []).length) { // no usable reply arrived
          status.textContent = 'Could not read history (' + result.ackKind + ')'; // report the failure
          clear(list);                                                   // clear any stale rows
          return;
        }
        var minutes = ResultView.parseDiffuserHistory(result.entries[0].parsed.payload); // decode the history payload
        status.textContent = minutes.length + ' of 10 cycles';         // summary line
        renderRows(minutes);                                            // render the decoded rows
      });
    }
    /**
     * Renders history row list.
     * @param {number[]} minutes - decoded minutes-per-cycle values.
     * @returns {void}
     */
    function renderRows(minutes) {
      clear(list);                                                      // start from an empty list
      if (!minutes.length) { list.appendChild(el('div', 'result-empty', 'No refill cycles recorded yet.')); return; } // nothing recorded yet
      minutes.forEach(function (mins, i) {
        var row = el('div', 'dh-row');                                  // one history entry's row
        row.appendChild(el('div', 'dh-index', '#' + (i + 1)));         // 1-based entry index
        row.appendChild(el('div', 'dh-value', Engine.fmtDurationMin(mins))); // formatted duration
        var del = el('button', 'dh-remove', 'Remove ✕');               // per-row remove button
        del.addEventListener('click', function () {
          if (!window.confirm("Remove entry #" + (i + 1) + ' (' + Engine.fmtDurationMin(mins) + ")? Everything after it shifts down to fill the gap. This can't be undone.")) return; // confirm before an irreversible removal
          status.textContent = 'Removing #' + (i + 1) + '…';           // show the pending state
          Engine.send(deviceKey, delSpec, Proto.packDiffuserHistoryRemove(i + 1), {}, function () { fetchAndRender(); }); // remove (1-based - see Usage.cpp::removeHistoryEntryAt()), then refresh the whole list
        });
        row.appendChild(del);
        list.appendChild(row);
      });
    }
    fetchAndRender();                                                    // initial load
  }

  /* ------------------------------------------------- write setting (real) */
  /**
   * Builds write-one-setting panel.
   * @param {HTMLElement} host - where to build the panel.
   * @param {Object} spec - the SettingsWrite command spec (unused directly, kept for signature parity).
   * @param {string} deviceKey - 'diffuser' or 'smarttv'.
   * @returns {void}
   */
  function buildSettingsWrite(host, spec, deviceKey) {
    var byIdx = {}; EE_SETTINGS_TABLE.forEach(function (row) { byIdx[row[0]] = row; }); // setting id -> its table row, for quick lookup
    var select = document.createElement('select'); select.className = 'ctl-select'; // the setting picker
    EE_SETTINGS_TABLE.forEach(function (row) { select.appendChild(new Option(hexb(row[0], 2) + '  ' + row[6], String(row[0]))); }); // one option per setting
    var selRow = el('div', 'ctl-row'); selRow.appendChild(el('div', 'ctl-label', 'Setting')); // labeled row for the picker
    var sw = el('div', 'ctl-widget'); sw.appendChild(select); selRow.appendChild(sw);
    host.appendChild(selRow);

    var curRow = el('div', 'ctl-row'); curRow.appendChild(el('div', 'ctl-label', 'Current on device')); // labeled row for the read-back value
    var curWidget = el('div', 'ctl-widget');
    var curVal = el('span', 'chip-status', 'reading…');                // current-value chip
    var refreshBtn = el('button', 'chip-status', 'Refresh ⟳');         // manual re-read button
    curWidget.appendChild(curVal); curWidget.appendChild(document.createTextNode(' ')); curWidget.appendChild(refreshBtn);
    curRow.appendChild(curWidget);
    host.appendChild(curRow);

    var valueHost = el('div', ''); host.appendChild(valueHost);         // holds the dynamically-rebuilt value control
    var pv = el('div', 'preview-box'); var previewEl = el('span', ''); pv.appendChild(previewEl); host.appendChild(pv); // payload preview
    var chip = el('span', 'chip-status', '—');                        // ack/status chip
    var sendRow = el('div', 'send-row'); var sendBtn = el('button', 'send-btn', 'Send'); // Send button row
    sendRow.appendChild(sendBtn); sendRow.appendChild(chip); host.appendChild(sendRow);
    var resultBox = el('div', 'result-box'); resultBox.appendChild(el('div', 'result-empty', '—')); host.appendChild(resultBox); // reply render target

    /**
     * Returns selected setting index.
     * @returns {number} the currently-selected setting id.
     */
    function currentIdx() { return parseInt(select.value, 10); }       // parse the picker's current selection
    /**
     * Formats current on-device value.
     * @param {number} idx - the setting id.
     * @param {number} val - the raw current value.
     * @returns {string} a human-readable representation (ON/OFF, option label, or the raw number).
     */
    function formatCur(idx, val) {
      var row = byIdx[idx];                                             // this setting's metadata row
      if (row[2] === 'switch') return val ? 'ON' : 'OFF';              // boolean switch setting
      if (row[2] === 'select') return val + '  ' + (row[7][val] != null ? row[7][val] : val); // enum setting - show value + option label
      return String(val);                                               // bar/number setting - plain value
    }

    var valueCtrl = null;                                               // the currently-built value control's {get, setFromDevice}
    /**
     * Rebuilds value input control.
     * @param {number|null} initial - initial value to seed the control with, or null to use the setting's default.
     * @returns {void}
     */
    function rebuildValueControl(initial) {
      clear(valueHost);                                                 // discard the previous control
      var idx = currentIdx(), row = byIdx[idx];                        // the newly-selected setting and its metadata
      var cur = initial != null ? initial : row[3];                    // seed value: explicit initial, or the setting's own default
      var wrap = el('div', 'ctl-row'); wrap.appendChild(el('div', 'ctl-label', row[6])); // labeled row for this setting's control
      var widget = el('div', 'ctl-widget'); wrap.appendChild(widget);
      if (row[2] === 'switch') {                                        // boolean switch control
        var btn = el('button', 'ctl-toggle', cur ? 'ON' : 'OFF'); var checked = !!cur; // toggle button, seeded from the current value
        if (checked) addClass(btn, 'on');
        btn.addEventListener('click', function () { checked = !checked; if (checked) addClass(btn, 'on'); else removeClass(btn, 'on'); btn.textContent = checked ? 'ON' : 'OFF'; updatePv(); }); // flip, repaint, relabel, update preview
        widget.appendChild(btn);
        valueCtrl = { get: function () { return checked ? 1 : 0; }, setFromDevice: function (v) { checked = !!v; if (checked) addClass(btn, 'on'); else removeClass(btn, 'on'); btn.textContent = checked ? 'ON' : 'OFF'; } }; // getter + device-sync setter
      } else if (row[2] === 'select') {                                 // enum dropdown control
        var sel = document.createElement('select'); sel.className = 'ctl-select'; // the enum picker
        row[7].forEach(function (name, i) { sel.appendChild(new Option(i + '  ' + name, String(i))); }); // one option per enum value
        sel.value = String(cur); sel.addEventListener('change', updatePv); // seed the current value, update preview on change
        widget.appendChild(sel);
        valueCtrl = { get: function () { return parseInt(sel.value, 10); }, setFromDevice: function (v) { sel.value = String(v); } }; // getter + device-sync setter
      } else {                                                           // bar/range control (the default for anything else)
        var rw = el('div', 'ctl-range');                                // holds the slider + its live value label
        var input = document.createElement('input'); input.type = 'range'; input.min = row[4]; input.max = row[5]; input.value = cur; // bounds and initial value
        var vl = el('span', 'ctl-range-value', String(cur));           // live current-value label
        // Both 'input' and 'change' - Trident (IE11, which mshta hosts) can
        // fire 'input' on a range slider inconsistently while dragging; see
        // controls.js's buildField() for the same fix and full reasoning.
        var onRangeInput = function () { vl.textContent = input.value; updatePv(); }; // shared handler for both events
        input.addEventListener('input', onRangeInput);
        input.addEventListener('change', onRangeInput);
        rw.appendChild(input); rw.appendChild(vl); widget.appendChild(rw);
        valueCtrl = { get: function () { return parseInt(input.value, 10); }, setFromDevice: function (v) { input.value = v; vl.textContent = String(v); } }; // getter + device-sync setter
      }
      valueHost.appendChild(wrap);
      updatePv();                                                        // seed the preview with the initial control value
    }
    /**
     * Updates payload preview text.
     * @returns {void}
     */
    function updatePv() { previewEl.textContent = 'SETTINGS_WRITE  id=' + currentIdx() + ' val=' + valueCtrl.get(); } // human-readable preview of the pending write

    var readSpec = { id: '__setread', opcode: 'SETTINGS_READ_ONE', transport: 'udp', ack: false }; // ad-hoc spec for reading the current value
    /**
     * Reads current value from device.
     * @returns {void}
     */
    function fetchCurrent() {
      var idx = currentIdx();                                           // the setting being read, captured before the async call resolves
      curVal.textContent = 'reading…';                                 // show the pending state
      Engine.send(deviceKey, readSpec, Proto.packSettingsReadOne(idx), {}, function (result) {
        if (idx !== currentIdx()) return; // setting changed while this read was in flight
        var entry = (result.entries || []).filter(function (e) { return e.parsed.ok && e.parsed.opcodeName === 'TELEM_SETTINGS_ONE'; })[0]; // find the matching reply, if any
        if (!entry) { curVal.textContent = 'read failed (' + result.ackKind + ')'; return; } // nothing usable came back
        var d = Proto.unpackTelemSettingsOne(entry.parsed.payload);    // decode the reply
        if (d.id !== idx) { curVal.textContent = 'read failed (index mismatch)'; return; } // defensive - reply doesn't match what we asked for
        curVal.textContent = formatCur(idx, d.value);                  // show the human-readable current value
        if (valueCtrl) { valueCtrl.setFromDevice(d.value); updatePv(); } // seed the value control from the real device value
      });
    }
    refreshBtn.addEventListener('click', fetchCurrent);                // manual re-read
    select.addEventListener('change', function () { rebuildValueControl(null); fetchCurrent(); }); // switching settings rebuilds the control and re-reads
    rebuildValueControl(null);                                          // build the initial value control
    fetchCurrent();                                                     // initial read

    var writeSpec = { id: '__setwrite', opcode: 'SETTINGS_WRITE', transport: 'udp' }; // ad-hoc spec for the actual write
    sendBtn.addEventListener('click', function () {
      var idx = currentIdx(), val = valueCtrl.get();                   // the setting id and value to write
      chip.textContent = 'sending…';                                   // immediate pending feedback
      Engine.send(deviceKey, writeSpec, byteStr([idx, val]), {}, function (result) {
        chip.textContent = result.ackKind;                             // resolve the chip to the actual outcome
        ResultView.render(resultBox, {}, result, {});                  // render the decoded reply
        window.setTimeout(fetchCurrent, 800);                          // re-read shortly after, to confirm the write actually landed
      });
    });
  }

  /* --------------------------------------------------------- activity panel */
  /**
   * Opens the activity panel.
   * @returns {void}
   */
  function openActivity() {
    addClass($('activity-panel'), 'open');                              // slide the panel into view
    state.unread = 0; updateBadge();                                    // opening the panel clears the unread count
    renderActivityLog();                                                 // render the full history now that it's visible
  }
  /**
   * Closes the activity panel.
   * @returns {void}
   */
  function closeActivity() { removeClass($('activity-panel'), 'open'); } // slide the panel out of view
  /**
   * Renders full activity line history.
   * @returns {void}
   */
  function renderActivityLog() {
    var host = $('activity-log'); clear(host);                         // start from an empty log
    activityLines.forEach(appendActivityLine);                         // replay every recorded line in order
  }
  // Only re-pins to the bottom if the view was already there right before
  // this line landed - if the user's scrolled up reading something, a new
  // line arriving shouldn't yank them back down out from under them. Same
  // "was_at_bottom" check FuZzAPP_FlashConsole.pyw's own _log() uses
  // (text_widget.yview()[1] >= 0.999) before every insert; a few px of
  // slack here instead of an exact 0 since scrollHeight/clientHeight can be
  // off by a rounding pixel or two even while visually flush.
  /**
   * Checks if scroll position is near bottom.
   * @param {HTMLElement} host - the scrollable element to check.
   * @returns {boolean} true if within 4px of the bottom.
   */
  function isNearBottom(host) { return host.scrollHeight - host.scrollTop - host.clientHeight < 4; } // small slack tolerance for rounding
  /**
   * Appends one log line element, auto-scrolls.
   * @param {HTMLElement} host - the log container to append to.
   * @param {Object} line - {ts, tag, cls, text}.
   * @returns {void}
   */
  function appendLogLineTo(host, line) {
    var stick = isNearBottom(host);                                     // was the view already scrolled to the bottom?
    var row = el('div', 'log-line ' + (line.cls || 'sys'));           // this line's row, coloured by class
    row.appendChild(el('span', 'log-ts', line.ts));                   // timestamp span
    row.appendChild(document.createTextNode('[' + line.tag + '] ' + line.text)); // "[TAG] message" text
    host.appendChild(row);
    if (stick) host.scrollTop = host.scrollHeight;                     // keep pinned to the bottom if it already was
  }
  /**
   * Appends a line to the activity panel.
   * @param {Object} line - {ts, tag, cls, text}.
   * @returns {void}
   */
  function appendActivityLine(line) { appendLogLineTo($('activity-log'), line); } // delegate to the shared line renderer

  /* ------------------------------------------------------ dashboard console */
  // Always-visible mirror of the same Engine.subscribeLog() feed the
  // Activity panel uses (see boot()) - not filtered by state.activeDevice,
  // so it shows Diffuser and SmartTV traffic interleaved regardless of
  // which one's selected up top, without needing the Activity panel open.
  // Deliberately separate from activityLines/the Activity panel (☰) - that
  // one is the full UDP/TCP command log; this one is reserved for compiler
  // output and live Serial/Telnet console text (matching the "Console"
  // section _rmk_Compiler/FuZzAPP_FlashConsole.pyw already has), neither of
  // which exists yet on the HTA side - so it's an honest empty state for
  // now rather than showing traffic it isn't actually meant to carry.
  // Also serves as the Clear button's handler (see boot()) - just wipes
  // back to this same empty state.
  /**
   * Resets dashboard console to empty state.
   * @returns {void}
   */
  function renderDashboardConsole() {
    var host = $('dashboard-console'); clear(host);                    // start from an empty console
    host.appendChild(el('div', 'result-empty', 'No compiler or console output yet.')); // placeholder empty-state text
  }

  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', boot); else boot(); // run boot() once the DOM is ready (or immediately if it already is)
})();
