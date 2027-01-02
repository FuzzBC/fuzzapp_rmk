/* data.js - command tables for LEDsTools.hta (00_PLAN.md Phase 6 follow-up).
 * Rewritten against the binary v1 opcode table (protocol_table.json) instead
 * of the frozen app's ASCII command set - every entry's `build(v)` returns a
 * byte-string payload (String.fromCharCode per byte) instead of an ASCII
 * command string, using the GENERATED Proto.packXxx()/unpackXxx() codec
 * (protocol_opcodes.js) for every fixed-layout opcode, so this table can
 * never silently drift from the real wire format the way a hand-rolled byte
 * layout could - same reasoning as rmk_testmode.py's own header comment.
 * Opcodes with a "raw" field (protocol_table.json's own term for
 * variable/conditional payloads: colour-sync, settings write, diffuser
 * turn-on, MQTT credentials) get a small hand-written builder next to their
 * entry, same as every other language's transport layer does for those.
 *
 * Diffuser opcodes are "link":"both" in the table - they work identically
 * framed whether sent directly to the Diffuser (192.168.1.203:8439) or
 * relayed through the SmartTV (192.168.1.202:8472), so they appear in BOTH
 * command tables below, same structure the frozen ASCII tool used.
 *
 * File: data.js
 * Description: Declares every diffuser/SmartTV command spec (id, opcode,
 *              transport, section, params, build()) plus the lookup
 *              tables (category metadata/colors, LED zones, diffuser
 *              mode/effect names, EE_SETTINGS_TABLE, debug-flag modules)
 *              that drive the UI's tile grid, forms, and result
 *              rendering. Below the 8 real helper functions, each
 *              command/table entry is already self-documenting via its
 *              own `desc`/`name` fields, so this pass adds full JSDoc to
 *              the functions and section-level comments rather than a
 *              redundant per-entry restatement of text already in the
 *              data itself.
 * Author: FuzzBC
 * Date: 2026-08-27
 */

/* ---------------------------------------------------------- core helpers */

/**
 * Formats a number as a zero-padded hex string.
 * @param {number|string} n - the value to format (coerced via parseInt).
 * @param {number} width - minimum output width, zero-padded on the left.
 * @returns {string} the uppercase, zero-padded hex string.
 */
function hexb(n, width) {
  n = parseInt(n, 10);                                                  // coerce to an integer, tolerating string input
  if (isNaN(n) || n < 0) n = 0;                                         // clamp anything invalid/negative to 0
  var s = n.toString(16).toUpperCase();                                // base-16 digits, uppercase
  while (s.length < width) s = '0' + s;                                // left-pad to the requested width
  return s;                                                             // hand back the formatted string
}
/**
 * Repeats a character n times.
 * @param {string} ch - the character (or string) to repeat.
 * @param {number} n - how many times to repeat it.
 * @returns {string} the repeated string.
 */
function repeatChar(ch, n) { var s = ''; for (var i = 0; i < n; i++) s += ch; return s; } // build up the string one repetition at a time
/**
 * Converts a byte array to a JS byte-string (one char per byte).
 * @param {number[]} bytes - the byte values, each masked to [0,255].
 * @returns {string} a string where charCodeAt(i) is bytes[i] & 0xFF.
 */
function byteStr(bytes) { var s = ''; for (var i = 0; i < bytes.length; i++) s += String.fromCharCode(bytes[i] & 0xFF); return s; } // build the byte-string one masked byte at a time
/**
 * Parses a hex color string to an RGB array.
 * @param {string} hex - 6-character hex string (no leading '#'); defaults to black if falsy.
 * @returns {number[]} [r, g, b] each in [0,255].
 */
function hexColorToRgb(hex) {
  hex = (hex || '000000').toUpperCase();                               // default to black if nothing was given
  return [parseInt(hex.substr(0, 2), 16) || 0, parseInt(hex.substr(2, 2), 16) || 0, parseInt(hex.substr(4, 2), 16) || 0]; // parse each 2-char channel independently
}
// UI's 61-char '1'/'0' selection string -> the 8-byte bitmask
// LedSetSelectionPayload.mask expects (bit i of byte i/8 = LED i selected) -
// same packing MainActivity.pushSelection() uses on the Android side.
/**
 * Packs a 61-char '1'/'0' selection string into an 8-byte bitmask byte-string.
 * @param {string} maskStr - the 61-character selection string (index i corresponds to LED i).
 * @returns {string} an 8-byte byte-string suitable for LedSetSelectionPayload.mask.
 */
function ledMaskToBytes(maskStr) {
  var bytes = [0, 0, 0, 0, 0, 0, 0, 0];                                // 8 bytes = 64 bits, enough for 61 LEDs
  for (var i = 0; i < 61 && i < maskStr.length; i++) {                 // walk every selectable LED index
    if (maskStr.charAt(i) === '1') bytes[Math.floor(i / 8)] |= (1 << (i % 8)); // set this LED's bit within its containing byte
  }
  return byteStr(bytes);                                               // pack the byte array into a byte-string
}

/* ------------------------------------------------------- category lookup */
var CATEGORY_META = {                                                   // section-key -> display title/color/badge/icon, for the tile grid
  'UDP :8439':                     { title: 'Session & diagnostics',    color: 'blue',   badge: 'SES',  icon: '●' },
  'Console (Telnet :23)':          { title: 'Telnet console',           color: 'purple', badge: 'TTY',  icon: '▥' },
  'UDP :8472 - session':           { title: 'Session',                  color: 'blue',   badge: 'SES',  icon: '●' },
  'UDP :8472 - LED':               { title: 'LED (Link B)',             color: 'blue',   badge: 'LED',  icon: '■' },
  'UDP :8472 - settings':          { title: 'Settings',                 color: 'green',  badge: 'SET',  icon: '▣' },
  'UDP :8472 - test mode':         { title: 'Test mode',                color: 'amber',  badge: 'TST',  icon: '▶' },
  'UDP :8472 - TV banners':        { title: 'TV banners',               color: 'purple', badge: 'TVB',  icon: '▭' },
  'UDP :8472 - ambient/telnet':    { title: 'Ambient / remote telnet',  color: 'purple', badge: 'AMB',  icon: '◐' },
  'UDP :8472 - diffuser relay':    { title: 'Diffuser relay',           color: 'amber',  badge: 'REL',  icon: '◆' },
  // Runtime debug/verbose flags (DebugConfig.h) - ONE tile like the Android
  // app's single "LOG FLAGS" popup (was 4 separate tiles, one per group -
  // see git history). openDebugFlagsSheet() in ui.js renders the NETWORK/
  // VISUAL/SENSOR/SYSTEM grouping and per-group colors (teal/purple/green/
  // amber, matching the app's SET_DebugFlagGroup colors) inside the one
  // sheet instead, same as the app does inside its one popup.
  'UDP :8472 - debug flags': { title: 'Log flags', color: 'teal', badge: 'DBG', icon: '◉' }
};

/* Group id -> {label, color} for the Log flags sheet's section headers and
 * per-row segmented-control accent - same 4 groups/colors as the Android
 * app's DEBUG_FLAG_GROUP_NAME/DEBUG_FLAG_GROUP_COLOR (MainActivity.java). */
var DBG_FLAG_GROUP_META = {                                              // group id -> {label, color} for the Log flags sheet
  network: { label: 'NETWORK', color: 'teal' },
  visual:  { label: 'VISUAL',  color: 'purple' },
  sensor:  { label: 'SENSOR',  color: 'green' },
  system:  { label: 'SYSTEM',  color: 'amber' }
};
/**
 * Looks up a category's display title/color/badge/icon.
 * @param {string} section - the section key (a command's `section` field).
 * @returns {{title:string,color:string,badge:string,icon:string}} the metadata, or a synthesized fallback if unknown.
 */
function categoryMeta(section) {
  return CATEGORY_META[section] || { title: section, color: 'muted', badge: section.slice(0, 3).toUpperCase(), icon: '▪' }; // fall back to a generic muted tile for any unmapped section
}

/* Named color -> hex, used by ui.js's renderTileGrid()/openSheet() to
 * actually paint each category's accent (border/icon/badge) instead of
 * `color` sitting unused as metadata. teal/purple/green/amber match the
 * Android app's SET_DebugFlagGroup colors 1:1 (see colors.xml's
 * dbgflag_group_* entries) so a module's group reads the same in both
 * UIs; blue/muted cover the tool's other pre-existing categories. */
var CATEGORY_COLOR_HEX = {                                               // named color -> hex value, used to paint category accents
  blue:   '#4A90D9',
  purple: '#A66FD9',
  green:  '#6FAE4A',
  amber:  '#D9883C',
  teal:   '#5FA8AE',
  muted:  '#7c7972'
};
/**
 * Maps a named color to its hex value.
 * @param {string} name - the named color (e.g. 'blue', 'amber').
 * @returns {string} the hex color string, or the muted fallback for an unknown name.
 */
function categoryColorHex(name) {
  return CATEGORY_COLOR_HEX[name] || CATEGORY_COLOR_HEX.muted;         // fall back to muted for any unrecognised name
}

/* --------------------------------------------------------- LED zone map */
var LED_ZONES = [                                                        // [name, startIndex, count, accentColor] per zone, in wire index order
  ['TV', 0, 30, 'blue'], ['COM', 30, 10, 'green'], ['UCOM', 40, 2, 'purple'],
  ['BED', 42, 8, 'amber2'], ['LAMP', 50, 10, 'amber'], ['HB', 60, 1, 'pink']
];

/* ------------------------------------------------------- diffuser table */
var DIF_MODE_NAMES = ['OFF', 'CONT', '10 SEC', '2H AFTER SLEEP', '4H AFTER SLEEP']; // EE_DIF_MODE_* names, index-parallel to the firmware's enum
var DIF_EFFECT_NAMES = ['STATIC', 'FADE', 'PULSE', 'RANDOM', 'RAINBOW', 'SPARKLE', 'FIRE', 'BOUNCE', 'CONFETTI']; // diffuser strip effect names, index-parallel to the firmware's enum
// TELEM_DIFFUSER_STATUS.strip - matches the firmware's Strip.cpp::stripStatusName()
// exactly: 0=off, 1=static, 2=dual, 3+ = effectName(code-2) (DIF_EFFECT_NAMES[0]
// "STATIC" is skipped there since code 1 already covers plain static).
var DIF_STRIP_NAMES = ['OFF', 'STATIC', 'DUAL'].concat(DIF_EFFECT_NAMES.slice(1)); // full strip-status name table, matching the firmware's own numbering
var DIF_EFFECT_OPTIONS = DIF_EFFECT_NAMES.map(function (n, i) { return [String(i), (i < 10 ? '0' + i : '' + i) + ' ' + n]; }); // [value, label] pairs for an effect <select>
var DIF_MODE_OPTIONS = [['1', '1 CONT'], ['2', '2 10 SEC'], ['3', '3 2H after sleep'], ['4', '4 4H after sleep']]; // [value, label] pairs for a mode <select> (0/off intentionally excluded here)

/* ---------------------------------------------------- SmartTV status table */
// TELEM_STATUS's fields - shared by ui.js's hero card and result-view.js's
// generic entry cards, so a status reply reads the same way everywhere it
// shows up. Matches AppLink.cpp::updStatus() exactly - see its comments for
// the u8 -> meaning mapping (motion mirrors MOTION::Status's Globals.h enum
// directly; ambient/diffuser_summary are each a small hand-built code, not
// a raw firmware enum).
var MOTION_LABEL = ['auto-off', 'off', 'idle (armed)', 'triggered, front', 'triggered, bed']; // TELEM_STATUS.motion labels, index-parallel to MOTION::Status's enum
var AMBIENT_LABEL = { 0: 'off', 1: 'on', 2: 'ready' };                  // TELEM_STATUS.ambient labels
var DIF_SUMMARY_LABEL = { 0: 'off', 1: 'on', 2: 'out of water', 3: 'no response', 4: 'parfum running' }; // TELEM_STATUS.diffuser_summary labels
// TELEM_LINK.wifi_state - matches Globals.h's NET_WiFiStatus enum exactly.
var WIFI_STATE_LABEL = ['connected', 'lost', 'retrying'];               // TELEM_LINK.wifi_state labels
// TELEM_TEST_MODE.mode - matches Globals.h's __testmode enum exactly (the
// SET_TEST_MODE dropdown only lists 0-5, missing 6/7 - this covers all 8).
var TEST_MODE_LABEL = ['NONE', 'TV ON', 'TV OFF', 'UDPRAW SIM', 'MOTION COM SIM', 'MOTION BED SIM', 'DIFFUSER SIM', 'LUX SIM']; // TELEM_TEST_MODE.mode labels, all 8 values

/* ---------------------------------------------------- shared builders */
/**
 * Returns an empty payload string, for opcodes with no payload fields.
 * @returns {string} always ''.
 */
function buildNoPayload() { return ''; }

// Every command spec below is self-documenting via its own `desc`/`name`
// fields (shown directly in the UI), so entries are left uncommented
// individually - see the file header for why a per-entry restatement of
// that same text would be redundant. Section banners and any non-obvious
// wire-format note are commented as they already were in the original.
var DIFFUSER_COMMANDS = [
  { id: 'Hello', opcode: 'HELLO', transport: 'udp', section: 'UDP :8439', name: 'Connect / handshake', label: 'HELLO',
    desc: 'Send first - proto_version=1. Firmware answers with an ACK', params: [], build: function () { return Proto.packHello(1); } },
  { id: 'Keepalive', opcode: 'KEEPALIVE', transport: 'udp', section: 'UDP :8439', ack: false, name: 'Keep-alive ping', label: 'KEEPALIVE',
    desc: 'No ack expected - board suspends TX if it hears nothing for a while', params: [], build: buildNoPayload },
  { id: 'DiagHealth', opcode: 'DIAG_HEALTH', transport: 'udp', section: 'UDP :8439', name: 'Diagnostic - health summary', label: 'DIAG_HEALTH',
    desc: 'Read-only health check - never changes device state', params: [], build: buildNoPayload },
  { id: 'DiagParfum', opcode: 'DIAG_PARFUM_TRACE', transport: 'udp', section: 'UDP :8439', name: 'Diagnostic - parfum trace', label: 'DIAG_PARFUM_TRACE',
    desc: 'Every parfum-related field in one shot - read-only, Diffuser-only opcode (link=A)', params: [], build: buildNoPayload },

  { id: 'DifStatus', opcode: 'DIFFUSER_STATUS_QUERY', transport: 'udp', section: 'UDP :8439', name: 'Check status', label: 'DIFFUSER_STATUS_QUERY',
    desc: 'Status query -> TELEM_DIFFUSER_STATUS push',
    params: [{ key: 'verbose', type: 'checkbox', label: 'Verbose', 'default': false }],
    build: function (v) { return Proto.packDiffuserStatusQuery(v.verbose ? 1 : 0); }, render: { type: 'diffuser_status' } },
  { id: 'DifHistory', opcode: 'DIFFUSER_HISTORY_QUERY', transport: 'udp', section: 'UDP :8439', name: 'Get refill history', label: 'DIFFUSER_HISTORY_QUERY',
    desc: 'Full refill-cycle history on demand -> TELEM_DIFFUSER_HISTORY', params: [], build: buildNoPayload, render: { type: 'diffuser_history' }, custom_panel: 'diffuser_history' },
  { id: 'DifHistoryRemove', opcode: 'DIFFUSER_HISTORY_REMOVE', transport: 'udp', section: 'UDP :8439', name: 'Remove one history entry', label: 'DIFFUSER_HISTORY_REMOVE',
    desc: 'Removes one stored refill cycle by 1-based index (matches Usage.cpp::removeHistoryEntryAt()); everything after it shifts down',
    params: [{ key: 'index', type: 'number', label: 'Index (1-based)', min: 1, max: 10, 'default': 1 }],
    build: function (v) { return Proto.packDiffuserHistoryRemove(v.index); } },
  { id: 'DifManualRefill', opcode: 'DIFFUSER_MANUAL_REFILL', transport: 'udp', section: 'UDP :8439', name: 'Log a manual refill', label: 'DIFFUSER_MANUAL_REFILL',
    desc: 'Records a refill cycle manually (no physical mode change)', params: [], build: buildNoPayload },
  { id: 'DifShutdown', opcode: 'DIFFUSER_SHUTDOWN', transport: 'udp', section: 'UDP :8439', name: 'Shut down', label: 'DIFFUSER_SHUTDOWN',
    desc: 'Shutdown (same as long-press MODE). Refused (LOCKED) while a Parfum window is active', params: [], build: buildNoPayload,
    confirm: 'Shut down the diffuser now?' },
  { id: 'DifTurnOn', opcode: 'DIFFUSER_TURN_ON', transport: 'udp', section: 'UDP :8439', name: 'Turn on with color', label: 'DIFFUSER_TURN_ON',
    desc: 'mode(u8)+dual(u8)+rgb1[+rgb2]+brightness(u8)+effect(u8)+speed_ms(u8) - conditional length, hand-built (raw field in protocol_table.json)',
    params: [
      { key: 'mode', type: 'enum', label: 'Mode', options: DIF_MODE_OPTIONS, 'default': '1' },
      { key: 'rgb1', type: 'hexcolor', label: 'Colour 1', 'default': 'FFFFFF' },
      { key: 'dual', type: 'checkbox', label: 'Dual', 'default': false },
      { key: 'rgb2', type: 'hexcolor', label: 'Colour 2', 'default': '000000', enable_when: 'dual' },
      { key: 'br', type: 'range', label: 'Brightness', min: 0, max: 255, 'default': 200 },
      { key: 'effect', type: 'enum', label: 'Effect', options: DIF_EFFECT_OPTIONS, 'default': '0' },
      { key: 'sp', type: 'range', label: 'Speed ms', min: 5, max: 255, 'default': 50 }
    ],
    build: function (v) {
      var c1 = hexColorToRgb(v.rgb1);                                    // decode the first colour field
      var bytes = [parseInt(v.mode, 10), v.dual ? 1 : 0, c1[0], c1[1], c1[2]]; // fixed leading fields: mode, dual flag, colour 1
      if (v.dual) { var c2 = hexColorToRgb(v.rgb2); bytes = bytes.concat([c2[0], c2[1], c2[2]]); } // colour 2 only present when dual mode is on
      bytes = bytes.concat([v.br, parseInt(v.effect, 10), v.sp]);       // trailing fixed fields: brightness, effect, speed
      return byteStr(bytes);                                             // pack into a byte-string
    },
    render: { type: 'color_params', always: ['rgb1'], conditional: ['dual', 'rgb2'] } },
  { id: 'DifParfumStart', opcode: 'DIFFUSER_PARFUM_START', transport: 'udp', section: 'UDP :8439', name: 'Start parfum timer', label: 'DIFFUSER_PARFUM_START',
    desc: 'minutes(u16) + mode(u8), 1-360 min',
    params: [
      { key: 'min', type: 'number', label: 'Minutes', min: 1, max: 360, 'default': 30 },
      { key: 'mode', type: 'enum', label: 'Mode', options: [['1', '1 CONT'], ['2', '2 10 SEC']], 'default': '1' }
    ], build: function (v) { return Proto.packDiffuserParfumStart(v.min, parseInt(v.mode, 10)); } },
  { id: 'DifParfumCancel', opcode: 'DIFFUSER_PARFUM_CANCEL', transport: 'udp', section: 'UDP :8439', name: 'Cancel parfum timer', label: 'DIFFUSER_PARFUM_CANCEL',
    desc: 'Cancel an active parfum window', params: [], build: buildNoPayload },
  { id: 'DifMaxBrightness', opcode: 'DIFFUSER_SET_MAX_BRIGHTNESS', transport: 'udp', section: 'UDP :8439', name: 'Set max brightness', label: 'DIFFUSER_SET_MAX_BRIGHTNESS',
    desc: 'Strip maximum 20-255 (255 = the full strip), kept in the diffuser\'s own EEPROM',
    params: [{ key: 'level', type: 'number', label: 'Level', min: 20, max: 255, 'default': 255 }],
    build: function (v) { return Proto.packDiffuserSetMaxBrightness(v.level); }, render: { type: 'diffuser_status' } },
  { id: 'DifForceShutdown', opcode: 'DIFFUSER_FORCE_SHUTDOWN', transport: 'udp', section: 'UDP :8439', name: 'Force shutdown (lock)', label: 'DIFFUSER_FORCE_SHUTDOWN',
    desc: 'Shuts down and locks the diffuser: DIFFUSER_TURN_ON/PARFUM_START get BLOCKED until a plain DIFFUSER_SHUTDOWN is received. Refused (LOCKED) while a Parfum window is active',
    params: [], build: buildNoPayload,
    confirm: 'Shut down AND lock the diffuser against further mode changes until a plain shutdown is sent?' },

  { id: 'Mode', transport: 'console', section: 'Console (Telnet :23)', name: 'Force mode directly', label: 'M0-M4',
    desc: 'Drive to mode directly. Confirmation is async (real buzzer beep) - re-check with S shortly after',
    direct_buttons: [['M0', 'M0 OFF'], ['M1', 'M1'], ['M2', 'M2'], ['M3', 'M3'], ['M4', 'M4']] },
  { id: 'Parfum', transport: 'console', section: 'Console (Telnet :23)', name: 'Set parfum timer (console)', label: 'P<min>',
    desc: 'Parfum: decimal minutes 1-360, 0 = cancel + off',
    params: [{ key: 'min', type: 'number', label: 'Minutes', min: 0, max: 360, 'default': 30 }],
    build: function (v) { return 'P' + v.min; } },
  { id: 'EffectNext', transport: 'console', section: 'Console (Telnet :23)', name: 'Next strip effect', label: 'E',
    desc: 'Cycle to next animated strip effect', params: [], build: function () { return 'E'; } },
  { id: 'ColorTest', transport: 'console', section: 'Console (Telnet :23)', name: 'Test solid color', label: 'Crrggbb',
    desc: 'Manual solid strip colour test (full brightness, default speed)',
    params: [{ key: 'rgb', type: 'hexcolor', label: 'Colour', 'default': 'FFFFFF' }],
    build: function (v) { return 'C' + v.rgb; }, render: { type: 'color_params', always: ['rgb'] } },
  { id: 'Status', transport: 'console', section: 'Console (Telnet :23)', name: 'Quick status (console)', label: 'S',
    desc: 'Quick status (mode / strip)', params: [], build: function () { return 'S'; } },
  { id: 'Debug', transport: 'console', section: 'Console (Telnet :23)', name: 'Full debug dump (console)', label: 'D',
    desc: 'Full debug dump: mode, strip, buzzer, WiFi, usage/refill history, EEPROM checkpoint',
    params: [], build: function () { return 'D'; } },
  { id: 'Help', transport: 'console', section: 'Console (Telnet :23)', name: 'List console commands', label: '?/H',
    desc: 'List console commands', params: [], build: function () { return '?'; } },
  { id: 'Quit', transport: 'console', section: 'Console (Telnet :23)', name: 'Close telnet session', label: 'Q',
    desc: 'Close this telnet session', params: [], build: function () { return 'Q'; } }
];

/* ------------------------------------------------------------ TV tables */
// Same 50-slot semantics as the frozen app (EE_SETTINGS_TABLE) - the
// rebuild didn't change what any setting id means, only how it's shipped
// on the wire, so this table is unchanged in content from the ASCII tool.
var DIF_MODE_CHOICES = ['off', 'continuous', '10 sec', '2h after sleep', '4h after sleep']; // shared <select> options for every DIFFUSER MODE_* setting row below
var EE_SETTINGS_TABLE = [                                                // [id, group, kind, default, min, max, label, options] per EEPROM setting, in id order
  [0, 'TV', 'select', 10, 0, 0, 'ON EFFECT', ['default', 'random + static', 'mid to out (sep)', 'mid to out (all)', 'half run', 'half run random', '4-anchor expand', '2-anchor expand', 'COM scanner', 'TV center sweep', 'liquid fill', 'pixel boot']],
  [1, 'TV', 'select', 6, 0, 0, 'OFF EFFECT', ['default', 'delay (w tv off)', 'delay (all)', 'Slow TV ~ C ~ UC ~ B ~ L', 'countdown', 'bomb countdown', 'random half', 'TV center sweep']],
  [2, 'TV', 'bar', 0, 0, 180, 'OFF EFFECT TIME (s)', null],
  [47, 'TV', 'bar', 100, 20, 255, 'MAX BRIGHTNESS', null],
  [17, 'TV', 'bar', 7, 0, 100, 'BRIGHTNESS TV', null],
  [3, 'TV', 'bar', 7, 0, 100, 'BRIGHTNESS COM', null],
  [4, 'TV', 'bar', 40, 0, 100, 'BRIGHTNESS uCOM', null],
  [5, 'TV', 'bar', 40, 0, 100, 'BRIGHTNESS BED', null],
  [6, 'TV', 'bar', 5, 0, 100, 'BRIGHTNESS LAMP', null],
  [15, 'TV', 'select', 2, 0, 0, 'RANDOM COLOR START', ['off', 'random colors', 'random dual']],
  // ids 23-26 (ON/OFF BR/CL DELAY + INCREMENT) removed from this dropdown -
  // the firmware no longer reads any of them (Led.cpp's dynamicInc() +
  // SMOOTH_CHANGE_TICK_MS replaced what they used to configure). The raw
  // ids still exist as EEPROM byte slots (unused placeholders in the
  // firmware's own table) but aren't worth surfacing here since writing
  // to them has no effect.
  [20, 'MOTION', 'select', 3, 0, 0, 'ON EFFECT', ['default', 'from middle', 'line moving', 'random', 'cascade', 'the collision', 'right slide']],
  [7, 'MOTION', 'bar', 40, 0, 100, 'BRIGHTNESS', null],
  [8, 'MOTION', 'bar', 120, 0, 180, 'ON TIME (s)', null],
  [10, 'MOTION', 'switch', 1, 0, 1, 'RANDOM COLOR', null],
  [16, 'MOTION', 'switch', 1, 0, 1, 'DIVIDE BRIGHTNESS', null],
  [18, 'MOTION', 'bar', 60, 1, 180, 'RENEW COLOR TIME (s)', null],
  [19, 'MOTION', 'bar', 60, 1, 180, 'AUTO OFF TIME (min)', null],
  // ids 27/28 (BR/CL DELAY + INCREMENT) removed - same reasoning as ids
  // 23-26 above.
  [31, 'HB', 'switch', 1, 0, 1, 'DUAL COLOR', null],
  [32, 'HB', 'select', 0, 0, 0, 'EFFECT', ['static', 'white move', 'heartbeat', 'random fade', 'traveling shadow', 'expanding raindrops', 'colors', 'shooting star random', 'random sparkling pop', 'gliding aurora', 'the glitch matrix', 'stochastic plasma', 'digital rain', 'dual pulse sinusoidal', 'rainbow wave pulse']],
  [33, 'HB', 'bar', 8, 1, 150, 'EFFECT SPEED (ms)', null],
  [46, 'HB', 'bar', 80, 20, 255, 'MAX BRIGHTNESS (above 80 the 5 V supply may drop)', null],
  [34, 'HB', 'select', 3, 0, 0, 'TV ON HB EFFECT', ['fade on', 'center bloom', 'linear sweep', 'quad point']],
  [9, 'AMBILIGHT', 'bar', 60, 0, 100, 'BRIGHTNESS', null],
  // ids 29/30 (BR/CL DELAY + INCREMENT) removed - same reasoning as ids
  // 23-26 above.
  [35, 'DIFFUSER', 'select', 0, 0, 0, 'EFFECT', ['Static', 'Fade', 'Pulse', 'Random', 'Rainbow', 'Sparkle', 'Fire', 'Bounce', 'Confetti']],
  [43, 'DIFFUSER', 'bar', 40, 0, 100, 'BRIGHTNESS', null],
  [48, 'DIFFUSER', 'bar', 255, 20, 255, 'MAX BRIGHTNESS', null],
  [44, 'DIFFUSER', 'bar', 30, 1, 150, 'EFFECT SPEED (ms)', null],
  [36, 'DIFFUSER', 'select', 2, 0, 0, 'MODE TV', DIF_MODE_CHOICES],
  [37, 'DIFFUSER', 'select', 1, 0, 0, 'MODE MOTION', DIF_MODE_CHOICES],
  [38, 'DIFFUSER', 'select', 3, 0, 0, 'MODE UDPRAW', DIF_MODE_CHOICES],
  [39, 'DIFFUSER', 'select', 2, 0, 0, 'MODE AMBIENT', DIF_MODE_CHOICES],
  [40, 'DIFFUSER', 'bar', 60, 1, 180, 'IDLE WAIT (min)', null],
  [41, 'DIFFUSER', 'bar', 10, 1, 180, 'IDLE ON (min)', null],
  [42, 'DIFFUSER', 'select', 2, 0, 0, 'MODE IDLE', DIF_MODE_CHOICES],
  // ids 11/12 (BR/CL DELAY + INCREMENT, drove T_AMBIENT_MODE_ON's fade)
  // removed - same reasoning as ids 23-26 above.
  [13, 'OTHER', 'bar', 150, 1, 150, 'BRIGHTNESS LUX INCREASE', null],
  [14, 'OTHER', 'bar', 30, 0, 180, 'TO OFF TIME (s)', null],
  [21, 'OTHER', 'bar', 45, 1, 180, 'AMBIENT MODE TIME (min)', null],
  [22, 'OTHER', 'select', 4, 0, 0, 'LED FPS', ['15', '25', '30', '60', '90', '120', '150', '200', '240']]
];
var EE_SETTINGS_OPTIONS = EE_SETTINGS_TABLE.map(function (r) { return [String(r[0]), hexb(r[0], 2) + ' ' + r[1] + ' (' + r[6] + ')']; }); // [id, "0xNN GROUP (Label)"] pairs for a settings <select>

var SMARTTV_COMMANDS = [
  { id: 'Hello', opcode: 'HELLO', transport: 'udp', section: 'UDP :8472 - session', name: 'Connect / handshake', label: 'HELLO',
    desc: 'Send first - triggers a full telemetry push (status/climate/lux/link/settings/colours/...)', params: [], build: function () { return Proto.packHello(1); } },
  { id: 'Keepalive', opcode: 'KEEPALIVE', transport: 'udp', section: 'UDP :8472 - session', ack: false, name: 'Keep-alive ping', label: 'KEEPALIVE',
    desc: 'No ack expected - board suspends TX if it hears nothing for a while', params: [], build: buildNoPayload },
  { id: 'DiagHealth', opcode: 'DIAG_HEALTH', transport: 'udp', section: 'UDP :8472 - session', name: 'Diagnostic - category dump', label: 'DIAG_HEALTH',
    desc: 'Read-only diagnostic dump, one of 16 categories (Health + one real dump per firmware module) - see Diag.h\'s DIAG::Category enum. This file\'s DIAG_CATEGORIES (below), the Android app\'s SettingsManager.SET_Debug, and the firmware enum must all stay index-parallel.',
    custom_panel: 'diag_categories' },

  { id: 'LedSetColor', opcode: 'LED_SET_COLOR', transport: 'udp', section: 'UDP :8472 - LED', name: 'Set LED color', label: 'LED_SET_COLOR',
    desc: 'Set solid colour on the selected LEDs',
    params: [{ key: 'rgb', type: 'hexcolor', label: 'Colour', 'default': 'FFFFFF' }],
    build: function (v) { var c = hexColorToRgb(v.rgb); return Proto.packLedSetColor(c[0], c[1], c[2]); },
    render: { type: 'color_params', always: ['rgb'] } },
  { id: 'LedGetColor', opcode: 'LED_GET_COLOR', transport: 'udp', section: 'UDP :8472 - LED', ack: false, name: 'Get current LED color', label: 'LED_GET_COLOR',
    desc: 'Request current colour info -> TELEM_COLOR_SYNC (FILL/SETN records)', params: [], build: buildNoPayload, render: { type: 'color_sync' } },
  { id: 'LedSetDual', opcode: 'LED_SET_DUAL_COLOR', transport: 'udp', section: 'UDP :8472 - LED', name: 'Set dual color', label: 'LED_SET_DUAL_COLOR',
    desc: 'Set dual colour (optionally the "shake" variant)',
    params: [
      { key: 'rgb1', type: 'hexcolor', label: 'Colour 1', 'default': 'FFFFFF' },
      { key: 'rgb2', type: 'hexcolor', label: 'Colour 2', 'default': '000000' },
      { key: 'shake', type: 'checkbox', label: 'Shake', 'default': false }
    ], build: function (v) { var c1 = hexColorToRgb(v.rgb1), c2 = hexColorToRgb(v.rgb2); return Proto.packLedSetDualColor(v.shake ? 1 : 0, c1[0], c1[1], c1[2], c2[0], c2[1], c2[2]); },
    render: { type: 'color_params', always: ['rgb1', 'rgb2'] } },
  { id: 'LedGetDual', opcode: 'LED_GET_DUAL_COLOR', transport: 'udp', section: 'UDP :8472 - LED', ack: false, name: 'Get dual color', label: 'LED_GET_DUAL_COLOR',
    desc: 'Request current dual-colour info -> TELEM_DUAL_COLOR', params: [], build: buildNoPayload },
  { id: 'LedSetSelection', opcode: 'LED_SET_SELECTION', transport: 'udp', section: 'UDP :8472 - LED', name: 'Select LEDs', label: 'LED_SET_SELECTION',
    desc: '61-LED zone selection, packed into an 8-byte bitmask. Layout: 0-29 TV strip, 30-39 COM, 40-41 UCOM, 42-49 BED, 50-59 LAMP, 60 HB (aggregate slot)',
    params: [{ key: 'mask', type: 'ledmask', label: 'LED selection', 'default': repeatChar('0', 61) }],
    build: function (v) { return Proto.packLedSetSelection(ledMaskToBytes(v.mask || repeatChar('0', 61))); } },
  { id: 'LedSetBrightness', opcode: 'LED_SET_BRIGHTNESS', transport: 'udp', section: 'UDP :8472 - LED', name: 'Set LED brightness', label: 'LED_SET_BRIGHTNESS',
    desc: 'Brightness 0-255 (clamped by TELEM_MAX_BRIGHTNESS on the firmware side)',
    params: [{ key: 'value', type: 'range', label: 'Brightness', min: 0, max: 255, 'default': 100 }],
    build: function (v) { return Proto.packLedSetBrightness(v.value); } },
  { id: 'LedSetEnable', opcode: 'LED_SET_ENABLE', transport: 'udp', section: 'UDP :8472 - LED', name: 'Toggle LEDs on/off', label: 'LED_SET_ENABLE',
    desc: 'Toggle LED enable/disable (pure toggle - check TELEM_ENABLE for the new state)', params: [], build: buildNoPayload,
    confirm: 'This flips every LED on the physical strip on or off. Send it?' },

  { id: 'SettingsReadAll', opcode: 'SETTINGS_READ_ALL', transport: 'udp', section: 'UDP :8472 - settings', ack: false, name: 'Read all settings', label: 'SETTINGS_READ_ALL',
    desc: 'Board replies with TELEM_SETTINGS_FULL (all 50 values)', params: [], build: buildNoPayload, render: { type: 'settings_table' } },
  { id: 'SettingsReadOne', opcode: 'SETTINGS_READ_ONE', transport: 'udp', section: 'UDP :8472 - settings', ack: false, name: 'Read one setting', label: 'SETTINGS_READ_ONE',
    desc: '-> TELEM_SETTINGS_ONE',
    params: [{ key: 'id', type: 'enum', label: 'Setting', options: EE_SETTINGS_OPTIONS, 'default': '0' }],
    build: function (v) { return Proto.packSettingsReadOne(parseInt(v.id, 10)); } },
  { id: 'SettingsWrite', opcode: 'SETTINGS_WRITE', transport: 'udp', section: 'UDP :8472 - settings', name: 'Write one setting', label: 'SETTINGS_WRITE',
    desc: 'id(u8)+val(u8) pair - raw field in protocol_table.json (variable count; this tool always sends exactly one pair)',
    params: [
      { key: 'id', type: 'enum', label: 'Setting', options: EE_SETTINGS_OPTIONS, 'default': '0' },
      { key: 'val', type: 'number', label: 'Value', min: 0, max: 255, 'default': 0 }
    ], build: function (v) { return byteStr([parseInt(v.id, 10), v.val]); }, custom_panel: 'settings_write' },

  { id: 'SetTestMode', opcode: 'SET_TEST_MODE', transport: 'udp', section: 'UDP :8472 - test mode', name: 'Force a test mode', label: 'SET_TEST_MODE',
    desc: '0 none/cancel, 1 force TV on, 2 force TV off, 3 UDPRAW stream sim, 4 motion common sim, 5 motion bed sim',
    params: [{ key: 'mode', type: 'enum', label: 'Mode', options: [['0', '0 none (cancel)'], ['1', '1 force TV on'], ['2', '2 force TV off'], ['3', '3 UDPRAW stream sim'], ['4', '4 motion common sim'], ['5', '5 motion bed sim']], 'default': '0' }],
    build: function (v) { return Proto.packSetTestMode(parseInt(v.mode, 10)); } },
  { id: 'SetTestFaults', opcode: 'SET_TEST_FAULTS', transport: 'udp', section: 'UDP :8472 - session', name: 'Force fault popups', label: 'SET_TEST_FAULTS',
    desc: 'Pick any combination to force those TELEM_FAULTS bits (tests the app\'s startup-issues popup without reproducing each real condition). Not persisted - RAM-only override, resets to real detection on reboot. Uncheck everything and Send to return to real detection immediately (mask=0 clears the override).',
    params: [
      { key: 'wifi',        type: 'checkbox', label: 'WiFi disconnected',      'default': false },
      { key: 'ntp',         type: 'checkbox', label: 'Clock not synced',       'default': false },
      { key: 'eeprom',      type: 'checkbox', label: 'Settings save failed',   'default': false },
      { key: 'bme',         type: 'checkbox', label: 'Climate sensor error',   'default': false },
      { key: 'dif_noresp',  type: 'checkbox', label: 'Diffuser not responding','default': false },
      { key: 'dif_nowater', type: 'checkbox', label: 'Diffuser out of water',  'default': false },
      { key: 'eeprom_boot', type: 'checkbox', label: 'Settings reset on boot', 'default': false },
      { key: 'mqtt',        type: 'checkbox', label: 'Cloud unreachable',      'default': false }
    ],
    build: function (v) {
      var mask = 0;                                                      // running fault bitmask, one bit per checkbox
      if (v.wifi)        mask |= 0x0001;                                // bit 0: WiFi disconnected
      if (v.ntp)         mask |= 0x0002;                                // bit 1: clock not synced
      if (v.eeprom)      mask |= 0x0004;                                // bit 2: settings save failed
      if (v.bme)         mask |= 0x0008;                                // bit 3: climate sensor error
      if (v.dif_noresp)  mask |= 0x0010;                                // bit 4: diffuser not responding
      if (v.dif_nowater) mask |= 0x0020;                                // bit 5: diffuser out of water
      if (v.eeprom_boot) mask |= 0x0040;                                // bit 6: settings reset on boot
      if (v.mqtt)        mask |= 0x0080;                                // bit 7: cloud unreachable
      return Proto.packSetTestFaults(mask);                             // encode the assembled mask
    } },
  { id: 'SetTestDiffuser', opcode: 'SET_TEST_DIFFUSER', transport: 'udp', section: 'UDP :8472 - test mode', name: 'Simulate diffuser action', label: 'SET_TEST_DIFFUSER',
    desc: '0 off, 1-4 mode CONT/10SEC/2H/4H, 255 = re-push current mode with a fresh random colour',
    params: [{ key: 'value', type: 'enum', label: 'Action', options: [['0', '0 off'], ['1', '1 mode CONT'], ['2', '2 mode 10 SEC'], ['3', '3 mode 2H after sleep'], ['4', '4 mode 4H after sleep'], ['255', '255 random colour refresh']], 'default': '0' }],
    build: function (v) { return Proto.packSetTestDiffuser(parseInt(v.value, 10)); } },
  { id: 'SetTestLux', opcode: 'SET_TEST_LUX', transport: 'udp', section: 'UDP :8472 - test mode', name: 'Force ambient light level', label: 'SET_TEST_LUX',
    desc: 'Force a lux level, 1-4',
    params: [{ key: 'level', type: 'enum', label: 'Level', options: [['1', '1'], ['2', '2'], ['3', '3'], ['4', '4']], 'default': '1' }],
    build: function (v) { return Proto.packSetTestLux(parseInt(v.level, 10)); } },

  // One button per TV banner of the board (TvNotify.cpp). start_open: the
  // tile holds only this command, so its panel opens without a second click.
  // `banners` = groups of [SET_TEST_NOTIFY kind, button text], and how
  // many seconds the board shows them if not 10.
  { id: 'SetTestNotify', opcode: 'SET_TEST_NOTIFY', transport: 'udp', section: 'UDP :8472 - TV banners', name: 'Test a TV banner', label: 'SET_TEST_NOTIFY',
    desc: 'The board sends the banner to the TV the same way as the real one, without waiting for the real problem. "(test)" is added to the title. The welcome shows the real temperature and humidity, the others show example values.',
    custom_panel: 'tv_banners', start_open: true,
    banners: [
      ['Welcome', [[1, 'Welcome']]],
      ['Diffuser', [[2, 'Water is low (15 %)'], [3, 'Out of water'], [4, 'Offline'], [5, 'Back online'], [6, 'Perfume finished']]],
      ['Humidity', [[7, 'Too dry'], [8, 'Too humid'], [9, 'OK again']]],
      ['Room temperature', [[10, 'Too cold'], [11, 'Too warm'], [12, 'OK again']]],
      ['Power supply', [[13, 'Voltage too low'], [14, 'Voltage too high'], [15, 'Voltage OK again'], [16, 'Current too high'], [17, 'Current OK again']]],
      ['Ambilight', [[18, 'On'], [19, 'Off']], 5],
      ['Room Light', [[20, 'Level 1'], [21, 'Level 2'], [22, 'Level 3'], [23, 'Level 4']], 5]
    ] },

  { id: 'SetAmbientMode', opcode: 'SET_AMBIENT_MODE', transport: 'udp', section: 'UDP :8472 - ambient/telnet', name: 'Toggle ambient mode', label: 'SET_AMBIENT_MODE',
    desc: 'On returns ack BLOCKED (not OK) if UDPRAW is active, motion (bed) is active, or the TV is on',
    // direct_buttons bypasses build() entirely (ui.js sends opt[0] as the
    // raw payload directly) - so these must already be byte-strings, not
    // ASCII digits like the old ASCII-era table used.
    direct_buttons: [[Proto.packSetAmbientMode(0), 'Off'], [Proto.packSetAmbientMode(1), 'On']] },
  { id: 'SetTelnetEnable', opcode: 'SET_TELNET_ENABLE', transport: 'udp', section: 'UDP :8472 - ambient/telnet', name: 'Enable/disable remote Telnet', label: 'SET_TELNET_ENABLE',
    desc: 'Flashed OFF, no EEPROM persistence - only ever armed by this command, never survives a reboot unattended',
    direct_buttons: [[Proto.packSetTelnetEnable(0), 'Disable'], [Proto.packSetTelnetEnable(1), 'Enable']] },
  { id: 'SetTelnetVerbosity', opcode: 'SET_TELNET_VERBOSITY', transport: 'udp', section: 'UDP :8472 - ambient/telnet', name: 'Set Telnet verbosity', label: 'SET_TELNET_VERBOSITY',
    desc: 'Filters termMsgLog()\'s Telnet mirror only (not the UDP/MQTT LOG frame). Not persisted - resets to normal on reboot.',
    direct_buttons: [[Proto.packSetTelnetVerbosity(0), 'Normal'], [Proto.packSetTelnetVerbosity(1), 'Debug'], [Proto.packSetTelnetVerbosity(2), 'Verbose']] },

  /* Runtime debug/verbose flags (DebugConfig.h) - one row per SmartTV
   * module, split into 4 sections by DBG_FLAG_MODULES' `group` so the
   * tile grid colorizes/separates them exactly like the Android app's
   * "LOG FLAGS" popup groups them (NETWORK/VISUAL/SENSOR/SYSTEM - same
   * module->group mapping as SettingsManager.SET_DebugFlagGroup). Each
   * row is a 3-way direct_buttons cell (Off/Normal/Verbose), same
   * structure as the app's segmented Off/Normal/Verbose control - verbose
   * is normal PLUS the extra DBG/SEC/GAP tiers (see termMsgLog()'s
   * VERBOSITY_CEILING on the firmware side), not an independent tier, so
   * there's no separate "Verbose without Normal" state to expose. */
  // section left as its own unique string (not 'UDP :8472 - debug flags',
  // the merged tile's section, and not in CATEGORY_META either) so
  // renderTileGrid()'s id-based skip (see the 'DebugFlagsQuery' check
  // there) is what keeps this off the tile grid, not a section-name
  // collision - openDebugFlagsSheet() fires it directly via findSpec()
  // every time the Log flags sheet opens, same as the app auto-queries
  // on popup open, so it no longer needs to be its own clickable tile.
  { id: 'DebugFlagsQuery', opcode: 'DEBUG_FLAGS_QUERY', transport: 'udp', section: 'UDP :8472 - debug flags query (internal)', name: 'Query current debug flags', label: 'DEBUG_FLAGS_QUERY',
    desc: 'Requests a fresh TELEM_DEBUG_FLAGS push - use to see which modules/tiers are currently live',
    params: [], build: buildNoPayload },

  // DBG > REALTIME popup's live-monitor stream. Picking a preset segment
  // (OFF, or one of the ms values) doesn't just send one arm request -
  // it also starts/re-times a JS-side re-arm loop (see
  // buildLiveMonitorPanel() in ui.js) that resends SET_LIVE_MONITOR(on=1)
  // at that cadence for as long as it stays selected, since the board
  // auto-disarms on its own ~5s after the last arm/re-arm if nothing
  // re-arms it. Picking a different preset takes effect immediately, no
  // separate stop-first step; OFF disarms immediately. Watch
  // TELEM_LIVE_MONITOR arrive in the activity log below (or the auto-log
  // file) while armed - one frame every ~200ms, decoded generically like
  // every other opcode (see protocol.js's decodePayload()).
  { id: 'SetLiveMonitor', opcode: 'SET_LIVE_MONITOR', transport: 'udp', section: 'UDP :8472 - session', name: 'Start/stop live-monitor stream', label: 'SET_LIVE_MONITOR',
    desc: 'Pick an interval to arm/re-arm SET_LIVE_MONITOR(on=1) at that cadence (keeping the board\'s ~5s lease alive) - switching presets takes effect immediately, live. OFF sends on=0 once. Payload: TV sense pin (raw+debounced), motion COM/BED, light sensor (raw+bracket), WiFi RSSI + free RAM.',
    custom_panel: 'live_monitor',
    // preset choices for the interval segmented control (buildLiveMonitorPanel(),
    // ui.js), all comfortably under the board's ~5s lease (see the note above).
    interval_presets_ms: [300, 500, 1000, 1500, 2000, 3000, 4000] },

  { id: 'SetMqttCreds', opcode: 'SET_MQTT_CREDENTIALS', transport: 'udp', section: 'UDP :8472 - session', name: 'Set MQTT cloud credentials', label: 'SET_MQTT_CREDENTIALS',
    desc: 'userLen(u8)+user+passLen(u8)+pass, raw bytes - hand-built (raw field in protocol_table.json)',
    params: [
      { key: 'user', type: 'text', label: 'Username', 'default': '' },
      { key: 'pass', type: 'text', label: 'Password', 'default': '' }
    ], build: function (v) {
      var u = v.user || '', p = v.pass || '';                          // default to empty strings if unset
      return String.fromCharCode(u.length & 0xFF) + u + String.fromCharCode(p.length & 0xFF) + p; // length-prefix each string, then concatenate
    } },

  { id: 'DifStatus_relay', opcode: 'DIFFUSER_STATUS_QUERY', transport: 'udp', section: 'UDP :8472 - diffuser relay', name: 'Check diffuser status (relay)', label: 'DIFFUSER_STATUS_QUERY',
    desc: 'Request diffuser status via the relay -> TELEM_DIFFUSER_STATUS',
    params: [{ key: 'verbose', type: 'checkbox', label: 'Verbose', 'default': false }],
    build: function (v) { return Proto.packDiffuserStatusQuery(v.verbose ? 1 : 0); }, timeout_ms: 4500, render: { type: 'diffuser_status' } },
  { id: 'DifHistory_relay', opcode: 'DIFFUSER_HISTORY_QUERY', transport: 'udp', section: 'UDP :8472 - diffuser relay', name: 'Get diffuser refill history (relay)', label: 'DIFFUSER_HISTORY_QUERY',
    desc: 'Request full diffuser refill history via the relay', params: [], build: buildNoPayload, timeout_ms: 4500, render: { type: 'diffuser_history' }, custom_panel: 'diffuser_history' },
  { id: 'DifShutdown_relay', opcode: 'DIFFUSER_SHUTDOWN', transport: 'udp', section: 'UDP :8472 - diffuser relay', name: 'Shut down diffuser (relay)', label: 'DIFFUSER_SHUTDOWN',
    desc: 'Shutdown diffuser via the relay. Ack is deferred until the diffuser itself answers - allow extra time',
    params: [], build: buildNoPayload, timeout_ms: 4500, confirm: 'Shut down the diffuser now?' },
  { id: 'DifTurnOn_relay', opcode: 'DIFFUSER_TURN_ON', transport: 'udp', section: 'UDP :8472 - diffuser relay', name: 'Turn on diffuser (relay)', label: 'DIFFUSER_TURN_ON',
    desc: 'Turn diffuser on via the relay: mode + colour + effect. BLOCKED unless a source is currently active (fire SET_TEST_MODE=1 or SET_AMBIENT_MODE=1 first)',
    params: [
      { key: 'mode', type: 'enum', label: 'Mode', options: DIF_MODE_OPTIONS, 'default': '1' },
      { key: 'rgb1', type: 'hexcolor', label: 'Colour 1', 'default': 'FFFFFF' },
      { key: 'br', type: 'range', label: 'Brightness', min: 0, max: 255, 'default': 200 },
      { key: 'effect', type: 'enum', label: 'Effect', options: DIF_EFFECT_OPTIONS, 'default': '0' },
      { key: 'sp', type: 'range', label: 'Speed ms', min: 5, max: 255, 'default': 50 }
    ], build: function (v) {
      var c1 = hexColorToRgb(v.rgb1);                                    // decode the colour field
      return byteStr([parseInt(v.mode, 10), 0, c1[0], c1[1], c1[2], v.br, parseInt(v.effect, 10), v.sp]); // mode, dual=0 (relay turn-on is always single-colour), colour, brightness, effect, speed
    }, timeout_ms: 4500, render: { type: 'color_params', always: ['rgb1'] } },
  { id: 'DifParfumStart_relay', opcode: 'DIFFUSER_PARFUM_START', transport: 'udp', section: 'UDP :8472 - diffuser relay', name: 'Start diffuser parfum timer (relay)', label: 'DIFFUSER_PARFUM_START',
    desc: 'Parfum via the relay - not gated by an active source (unlike Turn On)',
    params: [
      { key: 'min', type: 'number', label: 'Minutes', min: 1, max: 360, 'default': 30 },
      { key: 'mode', type: 'enum', label: 'Mode', options: [['1', '1 CONT'], ['2', '2 10 SEC']], 'default': '1' }
    ], build: function (v) { return Proto.packDiffuserParfumStart(v.min, parseInt(v.mode, 10)); }, timeout_ms: 4500 },
  { id: 'DifParfumCancel_relay', opcode: 'DIFFUSER_PARFUM_CANCEL', transport: 'udp', section: 'UDP :8472 - diffuser relay', name: 'Cancel diffuser parfum timer (relay)', label: 'DIFFUSER_PARFUM_CANCEL',
    desc: 'Cancel active parfum via the relay. Ack is REJECTED, not OK, if parfum was not actually running',
    params: [], build: buildNoPayload, timeout_ms: 4500 },
  { id: 'DifForceShutdown_relay', opcode: 'DIFFUSER_FORCE_SHUTDOWN', transport: 'udp', section: 'UDP :8472 - diffuser relay', name: 'Force shutdown diffuser (relay, lock)', label: 'DIFFUSER_FORCE_SHUTDOWN',
    desc: 'Shuts down and locks the diffuser via the relay: TURN_ON/PARFUM_START get BLOCKED until a plain DIFFUSER_SHUTDOWN is received. Ack is deferred until the diffuser itself answers - allow extra time',
    params: [], build: buildNoPayload, timeout_ms: 4500,
    confirm: 'Shut down AND lock the diffuser against further mode changes until a plain shutdown is sent?' }
];

/* Runtime debug/verbose flags (DebugConfig.h) - one row per SmartTV
 * module. idx/group MUST match the firmware's DBG::Module enum
 * (DebugConfig.h) and the Android app's SettingsManager.SET_DebugFlagModule/
 * SET_DebugFlagGroup exactly - idx is the wire index (SET_DEBUG_FLAGS'
 * `module` field / TELEM_DEBUG_FLAGS' bit position), group is purely a
 * display grouping so the ONE Log flags tile's sheet splits into 4
 * colorized sections (NETWORK/VISUAL/SENSOR/SYSTEM) instead of one flat
 * wall of rows - same 4 groups/colors as the app's "LOG FLAGS" popup (see
 * DBG_FLAG_GROUP_META above for the color/label each group gets, consumed
 * by ui.js's openDebugFlagsSheet()). */
var DBG_FLAG_MODULES = [                                                 // {idx, name, group} per SmartTV debug module, in wire index order
  { idx: 0,  name: 'NET',      group: 'network' },
  { idx: 1,  name: 'LED',      group: 'visual' },
  { idx: 2,  name: 'TV',       group: 'system' },
  { idx: 3,  name: 'MOTION',   group: 'sensor' },
  { idx: 4,  name: 'HB',       group: 'visual' },
  { idx: 5,  name: 'EE',       group: 'system' },
  { idx: 6,  name: 'UDPRAW',   group: 'visual' },
  { idx: 7,  name: 'BME',      group: 'sensor' },
  { idx: 8,  name: 'LISENS',   group: 'sensor' },
  { idx: 9,  name: 'APP',      group: 'system' },
  { idx: 10, name: 'DIF',      group: 'system' },
  { idx: 11, name: 'MQTT',     group: 'network' },
  { idx: 12, name: 'MQTTCRED', group: 'network' },
  { idx: 13, name: 'TELNET',   group: 'network' },
  { idx: 14, name: 'TASK',     group: 'system' }
];
var DEBUG_FLAG_ENTRIES = DBG_FLAG_MODULES.map(function (m) {           // synthesize one SET_DEBUG_FLAGS command spec per module
  return { id: 'SetDebugFlags_' + m.name, opcode: 'SET_DEBUG_FLAGS', transport: 'udp',
    section: 'UDP :8472 - debug flags', name: 'Debug flags - ' + m.name, label: 'SET_DEBUG_FLAGS',
    desc: 'module=' + m.idx + ' (' + m.name + '). Not persisted - resets to Off on reboot, same as SET_TELNET_ENABLE.',
    // module_idx/module_name/module_group: read directly by
    // ui.js's openDebugFlagsSheet() to build its grouped rows -
    // direct_buttons below is unused by that custom renderer, kept only
    // so this spec still behaves like any other command if ever sent
    // through the generic sheet/search path.
    module_idx: m.idx, module_name: m.name, module_group: m.group,
    direct_buttons: [
      [Proto.packSetDebugFlags(m.idx, 0, 0), 'Off'],
      [Proto.packSetDebugFlags(m.idx, 1, 0), 'Normal'],
      [Proto.packSetDebugFlags(m.idx, 1, 1), 'Verbose']
    ] };
});
SMARTTV_COMMANDS = SMARTTV_COMMANDS.concat(DEBUG_FLAG_ENTRIES);         // append the synthesized per-module debug-flag commands

/* DiagHealth's 16 categories (HEALTH + one per DBG::Module), derived
 * straight from DBG_FLAG_MODULES above so the two lists' group ids can
 * never drift apart - only the display name differs from the raw module
 * name for a few entries (matches the Android app's SettingsManager.
 * SET_Debug labels, both index-parallel with Diag.h's DIAG::Category
 * enum). Consumed by ui.js's buildDiagCategories() - the pinned-HEALTH +
 * grouped-drill-down panel behind the DiagHealth command's cmd-item. */
var DIAG_CATEGORY_DISPLAY_NAME = {                                       // module name -> friendlier display name, only where they differ
  NET: 'NETWORK', HB: 'HEARTBEAT', EE: 'EEPROM', UDPRAW: 'AMBILIGHT',
  BME: 'CLIMATE', LISENS: 'LIGHT SENSOR', APP: 'APP LINK', DIF: 'DIFFUSER',
  MQTTCRED: 'MQTT CREDS', TASK: 'SCHEDULER'
};
var DIAG_CATEGORIES = [{ idx: 0, name: 'HEALTH', group: null }].concat(  // category 0 = HEALTH, pinned - no group
  DBG_FLAG_MODULES.map(function (m) {
    return { idx: m.idx + 1, name: DIAG_CATEGORY_DISPLAY_NAME[m.name] || m.name, group: m.group };
  })
);

var COMMAND_TABLES = { diffuser: DIFFUSER_COMMANDS, smarttv: SMARTTV_COMMANDS }; // device key -> that device's full command list, consumed by ui.js
