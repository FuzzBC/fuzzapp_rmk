#!/usr/bin/env python3
"""gen_protocol.py - generates the C++, Java, and JavaScript protocol codecs from
protocol_table.json, the single source of truth for the FuZzAPP _rmk_ wire
protocol (see 01_PROTOCOL.md, next to this table in _rmk_Shared).

Regenerate after any edit to protocol_table.json:
    python gen_protocol.py

Outputs (all marked GENERATED - do not hand-edit):
    _rmk_ArduinoSide/_rmk_Shared/protocol_opcodes.h/.cpp   (C++, shared by both boards)
    app/src/main/java/com/fuzz/colors/protocol/ProtocolOpcodes.java  (Java, app side)
    _rmk_ArduinoSide/_rmk_TestMode_HTA/.res/protocol_opcodes.js  (ES5 JS, HTA test console)

A CI/pre-commit check should re-run this and diff against the committed
generated files, failing the build if they're stale - see 01_PROTOCOL.md SS8.
This script itself does not enforce that; it only generates.

Fixed-layout opcodes (every field a plain u8/i8/u16/fixed-length byte array)
get a full generated pack/unpack pair per language. Opcodes with a "raw"
field (variable-length or conditionally-shaped payloads - color-sync records,
settings writes, diffuser turn-on, MQTT credentials, diffuser history) only
get their opcode constant generated; their codec is hand-written in each
language's transport layer, next to a comment referencing this table entry's
"note" field for the exact layout.

File: gen_protocol.py
Description: Reads protocol_table.json and emits one fixed-layout opcode
             codec per target language (C++ header+impl, Java, Python,
             ES5 JavaScript), plus the shared opcode/ack-result/ack-tier
             tables each codec needs. See the module docstring above for
             the generation contract and 01_PROTOCOL.md for the wire
             format itself.
Author: FuzzBC
Date: 2026-08-27
"""
import json                                                             # parses protocol_table.json
import os                                                               # path joining/creation for the generated output files
import struct                                                           # (imported for parity with the generated Python codec's own usage; unused directly here)

HERE = os.path.dirname(os.path.abspath(__file__))                      # directory this script lives in (.../_rmk_Shared/tools)
SHARED_DIR = os.path.dirname(HERE)                                      # .../_rmk_Shared, parent of tools/
TABLE_PATH = os.path.join(SHARED_DIR, "protocol_table.json")           # path to the single source-of-truth JSON table

CPP_OUT = os.path.join(SHARED_DIR, "protocol_opcodes.h")               # C++ header output path
REPO_ROOT = os.path.dirname(os.path.dirname(SHARED_DIR))  # .../_rmk_ArduinoSide/_rmk_Shared -> repo root
# Targets the real cloned app (com.fuzz.colors) directly under a new
# `protocol` subpackage now - the earlier standalone _rmk_app scaffold
# (com.fuzz.colors.rmk.core.transport) was removed when the project was
# reorganized; see 00_PLAN.md's protocol-adaptation notes.
JAVA_OUT = os.path.join(                                                # Java output path, inside the app's own source tree
    REPO_ROOT, "app", "src", "main", "java",
    "com", "fuzz", "colors", "protocol", "ProtocolOpcodes.java",
)
# ES5 JS for LEDsTools.hta (renamed from TestMode.hta - see 00_PLAN.md) -
# mshta.exe hosts JScript (Trident), not a modern browser: no let/const/
# arrow-fn/template-strings/String.repeat. Byte payloads are plain JS
# strings where charCodeAt(i) is wire byte i (matches net.js's
# Net.sendUdp() contract and udp_send.ps1's Latin-1 round trip).
JS_OUT = os.path.join(                                                  # JavaScript output path, inside the LEDsTools HTA's resources
    os.path.dirname(SHARED_DIR), "_rmk_LEDsTools_HTA", ".res", "protocol_opcodes.js",
)

TYPE_SIZES = {"u8": 1, "i8": 1, "u16": 2}                               # wire byte-width per fixed field type (bytes[] is sized by its own "len")

GENERATED_BANNER = (                                                    # shared "do not hand-edit" banner text, reused by every generated language
    "GENERATED FILE - DO NOT EDIT.\n"
    "Source of truth: _rmk_ArduinoSide/_rmk_Shared/protocol_table.json\n"
    "Regenerate with: python _rmk_ArduinoSide/_rmk_Shared/tools/gen_protocol.py\n"
    "See _rmk_ArduinoSide/_rmk_Shared/01_PROTOCOL.md for the full protocol specification."
)


def load_table():
    """Loads and parses protocol_table.json.

    Returns:
        dict: the parsed protocol table (frame/ack_results/ack_tiers/opcodes sections).
    """
    with open(TABLE_PATH, "r", encoding="utf-8") as f:                 # open the source-of-truth JSON file
        return json.load(f)                                             # parse and return its contents


def is_fixed(op):
    """Checks whether an opcode's payload is entirely fixed-width.

    Args:
        op (dict): one opcode entry from the protocol table.

    Returns:
        bool: True if every field's type is neither "raw" nor "str" (i.e. no
            variable-length/conditional fields), False otherwise.
    """
    return all(f["type"] not in ("raw", "str") for f in op["fields"]) # true only if no field needs hand-written variable-length codec


def pascal(name):
    """Converts a snake_case identifier to PascalCase.

    Args:
        name (str): the snake_case name to convert (e.g. "led_set_color").

    Returns:
        str: the PascalCase form (e.g. "LedSetColor").
    """
    return "".join(part.capitalize() for part in name.split("_"))     # capitalise each underscore-separated part and join


# ---------------------------------------------------------------------------
# C++
# ---------------------------------------------------------------------------

def gen_cpp(table):
    """Generates the C++ header (protocol_opcodes.h) source text.

    Args:
        table (dict): the parsed protocol table from load_table().

    Returns:
        str: the complete C++ header source text, ready to write to disk.
    """
    lines = []                                                          # accumulates the generated source, one line per entry
    lines.append("#pragma once")                                       # standard C++ include guard
    lines.append("/*")                                                 # open the generated-file banner comment
    for l in GENERATED_BANNER.splitlines():                            # walk each banner line
        lines.append(" * " + l)                                         # emit it as a comment-block line
    lines.append(" */")                                                # close the banner comment
    lines.append("#include <stdint.h>")                                # fixed-width integer types
    lines.append("#include <stddef.h>")                                # size_t
    lines.append("")                                                    # blank separator line
    lines.append("namespace Proto {")                                  # open the shared wire-protocol namespace
    lines.append("")                                                    # blank separator line
    f = table["frame"]                                                  # the table's frame-format section
    lines.append("constexpr uint8_t  FRAME_MAGIC          = %s;" % f["magic"]) # emit the magic-byte constant
    lines.append("constexpr uint8_t  FRAME_OVERHEAD_BYTES = %d;" % f["overhead_bytes"]) # emit the fixed-overhead-bytes constant
    lines.append("constexpr uint16_t FRAME_MAX_BYTES      = %d;" % f["max_frame_bytes"]) # emit the max-frame-size constant
    lines.append("")                                                    # blank separator line
    lines.append("enum class Flag : uint8_t {")                        # open the Flag bitmask enum
    for b in f["flags_bits"]:                                           # walk every declared flag bit
        lines.append("    %-14s = 1 << %d," % (b["name"], b["bit"]))   # emit this flag as a left-shifted bit value
    lines.append("};")                                                  # close the Flag enum
    lines.append("")                                                    # blank separator line
    lines.append("enum class AckResult : uint8_t {")                   # open the AckResult enum
    for r in table["ack_results"]:                                     # walk every declared ACK result code
        lines.append("    %-18s = %d," % (r["name"], r["code"]))       # emit this result as a named constant
    lines.append("};")                                                  # close the AckResult enum
    lines.append("const char* AckResultName(AckResult r);")            # declare the name-lookup function
    lines.append("")                                                    # blank separator line
    lines.append("enum class AckTier : uint8_t { FAST, RELAY, SLOW, NONE };") # the fixed 4-tier ACK timing classification
    lines.append("struct AckTierSpec { uint16_t timeoutMs; uint8_t maxRetries; };") # one tier's timeout/retry policy shape
    lines.append("const AckTierSpec& AckTierOf(AckTier t);")           # declare the tier-spec lookup function
    lines.append("")                                                    # blank separator line
    lines.append("enum class Opcode : uint8_t {")                      # open the Opcode enum
    for op in table["opcodes"]:                                        # walk every declared opcode
        lines.append("    %-26s = %s,  // link=%s dir=%s ack=%s" % (   # emit this opcode with its link/dir/ack metadata as a trailing comment
            op["name"], op["code"], op["link"], op["dir"], op["ack"]))
    lines.append("};")                                                  # close the Opcode enum
    lines.append("const char* OpcodeName(Opcode op);")                 # declare the name-lookup function
    lines.append("")                                                    # blank separator line
    lines.append("uint8_t Crc8(const uint8_t* data, size_t len);  // Dallas/Maxim, poly 0x31 - see .cpp") # declare the CRC8 checksum function
    lines.append("")                                                    # blank separator line
    lines.append("// --- Fixed-layout opcode payloads: generated struct + Pack()/Unpack() pair ---") # section banner comment
    lines.append("// Opcodes with a variable/conditional payload (\"raw\" fields in the table) are") # continuation of the banner comment
    lines.append("// NOT generated here - hand-write their codec next to AppLink/DifLink, using the") # continuation of the banner comment
    lines.append("// Opcode:: constant above and the matching table entry's \"note\" for the layout.") # continuation of the banner comment
    lines.append("")                                                    # blank separator line
    for op in table["opcodes"]:                                        # walk every opcode, emitting a struct+codec pair for fixed ones
        if not is_fixed(op) or not op["fields"]:                        # skip variable-layout opcodes and opcodes with no payload at all
            continue                                                    # nothing to generate for this opcode
        struct_name = pascal(op["name"]) + "Payload"                   # PascalCase struct name for this opcode's payload
        lines.append("struct %s {" % struct_name)                      # open the payload struct
        for fld in op["fields"]:                                       # walk every field in this opcode's payload
            ctype = {"u8": "uint8_t", "i8": "int8_t", "u16": "uint16_t", "bytes": "uint8_t"}[fld["type"]] # map the table's type name to a C++ type
            if fld["type"] == "bytes":                                  # fixed-length byte array field
                lines.append("    %s %s[%d];" % (ctype, fld["name"], fld["len"])) # emit it as a sized array member
            else:                                                       # scalar field
                lines.append("    %s %s;" % (ctype, fld["name"]))       # emit it as a plain member
        lines.append("};")                                              # close the payload struct
        size_expr = " + ".join(                                        # build the wire-size expression as a sum of each field's byte width
            str(fld["len"]) if fld["type"] == "bytes" else str(TYPE_SIZES[fld["type"]])
            for fld in op["fields"]
        )
        lines.append("constexpr size_t %s_SIZE = %s;" % (op["name"], size_expr)) # emit the SIZE constant
        lines.append("size_t Pack(const %s& p, uint8_t* out);" % struct_name)   # declare the Pack() overload for this payload
        lines.append("bool Unpack(const uint8_t* in, size_t len, %s& out);" % struct_name) # declare the Unpack() overload for this payload
        lines.append("")                                                # blank separator line between payload groups
    lines.append("} // namespace Proto")                               # close the shared wire-protocol namespace
    lines.append("")                                                    # trailing newline
    return "\n".join(lines)                                            # join every line into the final source text


def gen_cpp_impl(table):
    """Companion .cpp with the actual Pack/Unpack bodies + name tables + CRC8.

    Args:
        table (dict): the parsed protocol table from load_table().

    Returns:
        str: the complete C++ implementation source text, ready to write to disk.
    """
    lines = []                                                          # accumulates the generated source, one line per entry
    lines.append('#include "protocol_opcodes.h"')                      # pull in this file's own declarations
    lines.append("/*")                                                 # open the generated-file banner comment
    for l in GENERATED_BANNER.splitlines():                            # walk each banner line
        lines.append(" * " + l)                                         # emit it as a comment-block line
    lines.append(" */")                                                # close the banner comment
    lines.append("")                                                    # blank separator line
    lines.append("namespace Proto {")                                  # open the shared wire-protocol namespace
    lines.append("")                                                    # blank separator line
    lines.append("uint8_t Crc8(const uint8_t* data, size_t len) {")    # open Crc8()'s definition
    lines.append("    uint8_t crc = 0;")                                # running checksum, starts at zero
    lines.append("    for (size_t i = 0; i < len; i++) {")             # walk every input byte
    lines.append("        crc ^= data[i];")                             # fold this byte into the checksum
    lines.append("        for (uint8_t b = 0; b < 8; b++)")            # process each of the 8 bits
    lines.append("            crc = (crc & 0x01) ? (uint8_t)((crc >> 1) ^ 0x8C) : (uint8_t)(crc >> 1);") # shift right, XOR the polynomial if the low bit was set
    lines.append("    }")                                               # close the byte loop
    lines.append("    return crc;")                                    # report the final checksum
    lines.append("}")                                                  # close Crc8()'s definition
    lines.append("")                                                    # blank separator line
    lines.append("const AckTierSpec& AckTierOf(AckTier t) {")          # open AckTierOf()'s definition
    tiers = table["ack_tiers"]                                          # the table's tier-spec section
    order = ["FAST", "RELAY", "SLOW", "NONE"]                          # fixed emission order, must match the AckTier enum's declaration order
    lines.append("    static const AckTierSpec specs[4] = {")          # open the static lookup table
    for name in order:                                                  # walk each tier in enum order
        spec = tiers[name]                                              # this tier's timeout/retry spec
        lines.append("        {%d, %d},  // %s" % (spec["timeout_ms"], spec["max_retries"], name)) # emit this tier's row, named in a trailing comment
    lines.append("    };")                                              # close the static lookup table
    lines.append("    return specs[(uint8_t)t];")                      # index the table by the tier's underlying value
    lines.append("}")                                                  # close AckTierOf()'s definition
    lines.append("")                                                    # blank separator line
    lines.append("const char* AckResultName(AckResult r) {")           # open AckResultName()'s definition
    lines.append("    switch (r) {")                                    # dispatch on the result value
    for res in table["ack_results"]:                                   # walk every declared ACK result
        lines.append('        case AckResult::%s: return "%s";' % (res["name"], res["name"])) # emit this result's name-lookup case
    lines.append('        default: return "UNKNOWN";')                 # fallback for any unrecognised value
    lines.append("    }")                                               # close the switch
    lines.append("}")                                                  # close AckResultName()'s definition
    lines.append("")                                                    # blank separator line
    lines.append("const char* OpcodeName(Opcode op) {")                # open OpcodeName()'s definition
    lines.append("    switch (op) {")                                   # dispatch on the opcode value
    for op in table["opcodes"]:                                        # walk every declared opcode
        lines.append('        case Opcode::%s: return "%s";' % (op["name"], op["name"])) # emit this opcode's name-lookup case
    lines.append('        default: return "UNKNOWN";')                 # fallback for any unrecognised value
    lines.append("    }")                                               # close the switch
    lines.append("}")                                                  # close OpcodeName()'s definition
    lines.append("")                                                    # blank separator line
    for op in table["opcodes"]:                                        # walk every opcode, emitting a Pack/Unpack pair for fixed ones
        if not is_fixed(op) or not op["fields"]:                        # skip variable-layout opcodes and opcodes with no payload at all
            continue                                                    # nothing to generate for this opcode
        struct_name = pascal(op["name"]) + "Payload"                   # PascalCase struct name for this opcode's payload
        lines.append("size_t Pack(const %s& p, uint8_t* out) {" % struct_name) # open this payload's Pack() definition
        lines.append("    size_t i = 0;")                               # running write offset
        for fld in op["fields"]:                                       # walk every field, emitting its serialisation statement
            n = fld["name"]                                             # this field's name
            if fld["type"] in ("u8", "i8"):                             # single-byte field (signed or unsigned)
                lines.append("    out[i++] = (uint8_t)p.%s;" % n)      # emit a single-byte write
            elif fld["type"] == "u16":                                 # two-byte field
                lines.append("    out[i++] = (uint8_t)(p.%s >> 8); out[i++] = (uint8_t)(p.%s & 0xFF);" % (n, n)) # emit a big-endian two-byte write
            elif fld["type"] == "bytes":                                # fixed-length byte array field
                lines.append("    for (size_t k = 0; k < %d; k++) out[i++] = p.%s[k];" % (fld["len"], n)) # emit an element-by-element array copy
        lines.append("    return i;")                                  # report bytes written
        lines.append("}")                                               # close this payload's Pack() definition
        lines.append("bool Unpack(const uint8_t* in, size_t len, %s& out) {" % struct_name) # open this payload's Unpack() definition
        lines.append("    if (len < %s_SIZE) return false;" % op["name"]) # reject a buffer too short for this payload
        lines.append("    size_t i = 0;")                               # running read offset
        for fld in op["fields"]:                                       # walk every field, emitting its deserialisation statement
            n = fld["name"]                                             # this field's name
            if fld["type"] == "u8":                                     # unsigned single-byte field
                lines.append("    out.%s = in[i++];" % n)               # emit a single-byte read
            elif fld["type"] == "i8":                                   # signed single-byte field
                lines.append("    out.%s = (int8_t)in[i++];" % n)      # emit a single-byte read, reinterpreted as signed
            elif fld["type"] == "u16":                                 # two-byte field
                lines.append("    out.%s = (uint16_t)((in[i] << 8) | in[i+1]); i += 2;" % n) # emit a big-endian two-byte read
            elif fld["type"] == "bytes":                                # fixed-length byte array field
                lines.append("    for (size_t k = 0; k < %d; k++) out.%s[k] = in[i++];" % (fld["len"], n)) # emit an element-by-element array copy
        lines.append("    return true;")                               # decoded successfully
        lines.append("}")                                               # close this payload's Unpack() definition
        lines.append("")                                                # blank separator line between payload groups
    lines.append("} // namespace Proto")                               # close the shared wire-protocol namespace
    lines.append("")                                                    # trailing newline
    return "\n".join(lines)                                            # join every line into the final source text


# ---------------------------------------------------------------------------
# Java
# ---------------------------------------------------------------------------

def gen_java(table):
    """Generates the Java (ProtocolOpcodes.java) source text.

    Args:
        table (dict): the parsed protocol table from load_table().

    Returns:
        str: the complete Java source text, ready to write to disk.
    """
    lines = []                                                          # accumulates the generated source, one line per entry
    lines.append("package com.fuzz.colors.protocol;")                  # package declaration matching JAVA_OUT's directory
    lines.append("")                                                    # blank separator line
    lines.append("/*")                                                 # open the generated-file banner comment
    for l in GENERATED_BANNER.splitlines():                            # walk each banner line
        lines.append(" * " + l)                                         # emit it as a comment-block line
    lines.append(" */")                                                # close the banner comment
    lines.append("public final class ProtocolOpcodes {")               # open the container class (non-instantiable holder)
    lines.append("    private ProtocolOpcodes() {}")                   # private constructor - static-only utility class
    lines.append("")                                                    # blank separator line
    f = table["frame"]                                                  # the table's frame-format section
    lines.append("    public static final byte FRAME_MAGIC = (byte) %s;" % f["magic"]) # emit the magic-byte constant
    lines.append("    public static final int FRAME_OVERHEAD_BYTES = %d;" % f["overhead_bytes"]) # emit the fixed-overhead-bytes constant
    lines.append("    public static final int FRAME_MAX_BYTES = %d;" % f["max_frame_bytes"]) # emit the max-frame-size constant
    lines.append("")                                                    # blank separator line
    lines.append("    public static final class Flag {")               # open the Flag bitmask holder class
    lines.append("        private Flag() {}")                          # private constructor - static-only
    for b in f["flags_bits"]:                                           # walk every declared flag bit
        lines.append("        public static final int %s = 1 << %d;" % (b["name"], b["bit"])) # emit this flag as a left-shifted bit constant
    lines.append("    }")                                               # close the Flag holder class
    lines.append("")                                                    # blank separator line
    lines.append("    public static final class AckResult {")          # open the AckResult holder class
    lines.append("        private AckResult() {}")                     # private constructor - static-only
    for r in table["ack_results"]:                                     # walk every declared ACK result code
        lines.append("        public static final int %s = %d;" % (r["name"], r["code"])) # emit this result as a named constant
    lines.append("    }")                                               # close the AckResult holder class
    lines.append("")                                                    # blank separator line
    lines.append("    public enum AckTier { FAST(%d, %d), RELAY(%d, %d), SLOW(%d, %d), NONE(%d, %d);" % ( # open the AckTier enum, one constructor call per tier
        table["ack_tiers"]["FAST"]["timeout_ms"], table["ack_tiers"]["FAST"]["max_retries"],
        table["ack_tiers"]["RELAY"]["timeout_ms"], table["ack_tiers"]["RELAY"]["max_retries"],
        table["ack_tiers"]["SLOW"]["timeout_ms"], table["ack_tiers"]["SLOW"]["max_retries"],
        table["ack_tiers"]["NONE"]["timeout_ms"], table["ack_tiers"]["NONE"]["max_retries"],
    ))
    lines.append("        public final int timeoutMs; public final int maxRetries;") # per-tier fields
    lines.append("        AckTier(int t, int r) { timeoutMs = t; maxRetries = r; }") # enum constructor
    lines.append("    }")                                               # close the AckTier enum
    lines.append("")                                                    # blank separator line
    lines.append("    public static final class Opcode {")              # open the Opcode holder class
    lines.append("        private Opcode() {}")                        # private constructor - static-only
    for op in table["opcodes"]:                                        # walk every declared opcode
        lines.append("        public static final byte %s = (byte) %s;  // link=%s dir=%s ack=%s" % ( # emit this opcode with its link/dir/ack metadata as a trailing comment
            op["name"], op["code"], op["link"], op["dir"], op["ack"]))
    lines.append("    }")                                               # close the Opcode holder class
    lines.append("")                                                    # blank separator line
    lines.append("    public static String opcodeName(byte op) {")     # open the name-lookup method
    lines.append("        switch (op) {")                               # dispatch on the opcode value
    for op in table["opcodes"]:                                        # walk every declared opcode
        lines.append('            case Opcode.%s: return "%s";' % (op["name"], op["name"])) # emit this opcode's name-lookup case
    lines.append('            default: return "UNKNOWN";')             # fallback for any unrecognised value
    lines.append("        }")                                           # close the switch
    lines.append("    }")                                               # close the name-lookup method
    lines.append("")                                                    # blank separator line
    lines.append("    /** Dallas/Maxim CRC8, poly 0x31 - must match Proto::Crc8() in protocol_opcodes.cpp bit for bit. */") # Javadoc for crc8()
    lines.append("    public static byte crc8(byte[] data, int offset, int len) {") # open crc8()'s definition
    lines.append("        int crc = 0;")                                # running checksum, starts at zero
    lines.append("        for (int i = offset; i < offset + len; i++) {") # walk every input byte in the given range
    lines.append("            crc ^= (data[i] & 0xFF);")                # fold this byte into the checksum, masked to unsigned
    lines.append("            for (int b = 0; b < 8; b++)")            # process each of the 8 bits
    lines.append("                crc = ((crc & 0x01) != 0) ? ((crc >> 1) ^ 0x8C) : (crc >> 1);") # shift right, XOR the polynomial if the low bit was set
    lines.append("        }")                                           # close the byte loop
    lines.append("        return (byte) crc;")                         # report the final checksum
    lines.append("    }")                                               # close crc8()'s definition
    lines.append("")                                                    # blank separator line
    lines.append("    // --- Fixed-layout opcode payload codecs (see the C++ header's same comment) ---") # section banner comment
    for op in table["opcodes"]:                                        # walk every opcode, emitting a payload class for fixed ones
        if not is_fixed(op) or not op["fields"]:                        # skip variable-layout opcodes and opcodes with no payload at all
            continue                                                    # nothing to generate for this opcode
        cls = pascal(op["name"]) + "Payload"                           # PascalCase class name for this opcode's payload
        size_expr = " + ".join(                                        # build the wire-size expression as a sum of each field's byte width
            str(fld["len"]) if fld["type"] == "bytes" else str(TYPE_SIZES[fld["type"]])
            for fld in op["fields"]
        )
        lines.append("    public static final class %s {" % cls)      # open the payload class
        for fld in op["fields"]:                                       # walk every field in this opcode's payload
            jtype = {"u8": "int", "i8": "int", "u16": "int", "bytes": "byte[]"}[fld["type"]] # map the table's type name to a Java type
            lines.append("        public %s %s;" % (jtype, fld["name"])) # emit it as a public field
        lines.append("        public static final int SIZE = %s;" % size_expr) # emit the SIZE constant
        lines.append("        public byte[] pack() {")                 # open pack()'s definition
        lines.append("            byte[] out = new byte[SIZE];")       # allocate the output buffer
        lines.append("            int i = 0;")                          # running write offset
        for fld in op["fields"]:                                       # walk every field, emitting its serialisation statement
            n = fld["name"]                                             # this field's name
            if fld["type"] in ("u8", "i8"):                             # single-byte field (signed or unsigned)
                lines.append("            out[i++] = (byte) %s;" % n)  # emit a single-byte write
            elif fld["type"] == "u16":                                 # two-byte field
                lines.append("            out[i++] = (byte) ((%s >> 8) & 0xFF); out[i++] = (byte) (%s & 0xFF);" % (n, n)) # emit a big-endian two-byte write
            elif fld["type"] == "bytes":                                # fixed-length byte array field
                lines.append("            System.arraycopy(%s, 0, out, i, %d); i += %d;" % (n, fld["len"], fld["len"])) # emit a bulk array copy
        lines.append("            return out;")                        # report the packed bytes
        lines.append("        }")                                       # close pack()'s definition
        lines.append("        public static %s unpack(byte[] in, int offset) {" % cls) # open unpack()'s definition
        lines.append("            %s p = new %s();" % (cls, cls))      # allocate the result object
        lines.append("            int i = offset;")                    # running read offset, starting at the given offset
        for fld in op["fields"]:                                       # walk every field, emitting its deserialisation statement
            n = fld["name"]                                             # this field's name
            if fld["type"] in ("u8", "i8"):                             # single-byte field (both stored as int in Java)
                lines.append("            p.%s = in[i++] & 0xFF;" % n) # emit a single-byte read, masked to unsigned
            elif fld["type"] == "u16":                                 # two-byte field
                lines.append("            p.%s = ((in[i] & 0xFF) << 8) | (in[i+1] & 0xFF); i += 2;" % n) # emit a big-endian two-byte read
            elif fld["type"] == "bytes":                                # fixed-length byte array field
                lines.append("            p.%s = new byte[%d]; System.arraycopy(in, i, p.%s, 0, %d); i += %d;" % (n, fld["len"], n, fld["len"], fld["len"])) # emit an allocate-then-copy read
        lines.append("            return p;")                          # report the decoded payload
        lines.append("        }")                                       # close unpack()'s definition
        lines.append("    }")                                           # close the payload class
    lines.append("}")                                                  # close the container class
    lines.append("")                                                    # trailing newline
    return "\n".join(lines)                                            # join every line into the final source text


# ---------------------------------------------------------------------------
# Python
# ---------------------------------------------------------------------------

def gen_python(table):
    """Generates a Python protocol codec's source text.

    Not currently wired into main()'s write list (no consumer needs a
    standalone Python codec yet), but kept available/tested for a future
    Python-side client - see tools/test_protocol.py, which does exercise
    this codec's pack/unpack round-trip directly.

    Args:
        table (dict): the parsed protocol table from load_table().

    Returns:
        str: the complete Python source text.
    """
    lines = []                                                          # accumulates the generated source, one line per entry
    lines.append('"""')                                                # open the module docstring
    lines.append(GENERATED_BANNER)                                     # embed the shared generated-file banner text
    lines.append('"""')                                                # close the module docstring
    lines.append("import struct")                                      # struct.pack/unpack, used by every codec function below
    lines.append("")                                                    # blank separator line
    f = table["frame"]                                                  # the table's frame-format section
    lines.append("FRAME_MAGIC = %s" % f["magic"])                      # emit the magic-byte constant
    lines.append("FRAME_OVERHEAD_BYTES = %d" % f["overhead_bytes"])    # emit the fixed-overhead-bytes constant
    lines.append("FRAME_MAX_BYTES = %d" % f["max_frame_bytes"])        # emit the max-frame-size constant
    lines.append("")                                                    # blank separator line
    lines.append("class Flag:")                                        # open the Flag bitmask holder class
    for b in f["flags_bits"]:                                           # walk every declared flag bit
        lines.append("    %s = 1 << %d" % (b["name"], b["bit"]))       # emit this flag as a left-shifted bit constant
    lines.append("")                                                    # blank separator line
    lines.append("class AckResult:")                                   # open the AckResult holder class
    for r in table["ack_results"]:                                     # walk every declared ACK result code
        lines.append("    %s = %d" % (r["name"], r["code"]))           # emit this result as a named constant
    lines.append("")                                                    # blank separator line
    lines.append("ACK_RESULT_NAMES = {")                                # open the result-name lookup dict
    for r in table["ack_results"]:                                     # walk every declared ACK result
        lines.append('    %d: "%s",' % (r["code"], r["name"]))         # emit this result's code->name entry
    lines.append("}")                                                  # close the result-name lookup dict
    lines.append("")                                                    # blank separator line
    lines.append("ACK_TIERS = {")                                       # open the tier-spec lookup dict
    for name, spec in table["ack_tiers"].items():                      # walk every declared ACK tier
        lines.append('    "%s": {"timeout_ms": %d, "max_retries": %d},' % (name, spec["timeout_ms"], spec["max_retries"])) # emit this tier's spec entry
    lines.append("}")                                                  # close the tier-spec lookup dict
    lines.append("")                                                    # blank separator line
    lines.append("class Opcode:")                                      # open the Opcode holder class
    for op in table["opcodes"]:                                        # walk every declared opcode
        lines.append("    %s = %s  # link=%s dir=%s ack=%s" % (op["name"], op["code"], op["link"], op["dir"], op["ack"])) # emit this opcode with its link/dir/ack metadata as a trailing comment
    lines.append("")                                                    # blank separator line
    lines.append("OPCODE_NAMES = {")                                    # open the opcode-name lookup dict
    for op in table["opcodes"]:                                        # walk every declared opcode
        lines.append('    %s: "%s",' % (op["code"], op["name"]))       # emit this opcode's code->name entry
    lines.append("}")                                                  # close the opcode-name lookup dict
    lines.append("")                                                    # blank separator line
    lines.append("def crc8(data):")                                    # open crc8()'s definition
    lines.append('    """Dallas/Maxim CRC8, poly 0x31 - must match Proto::Crc8() in protocol_opcodes.cpp bit for bit."""') # crc8()'s docstring
    lines.append("    crc = 0")                                        # running checksum, starts at zero
    lines.append("    for byte in data:")                              # walk every input byte
    lines.append("        crc ^= byte")                                # fold this byte into the checksum
    lines.append("        for _ in range(8):")                        # process each of the 8 bits
    lines.append("            crc = ((crc >> 1) ^ 0x8C) if (crc & 0x01) else (crc >> 1)") # shift right, XOR the polynomial if the low bit was set
    lines.append("    return crc & 0xFF")                              # report the final checksum, masked to a byte
    lines.append("")                                                    # blank separator line
    lines.append("# --- Fixed-layout opcode payload codecs (see the C++ header's same comment) ---") # section banner comment
    for op in table["opcodes"]:                                        # walk every opcode, emitting a pack/unpack function pair for fixed ones
        if not is_fixed(op) or not op["fields"]:                        # skip variable-layout opcodes and opcodes with no payload at all
            continue                                                    # nothing to generate for this opcode
        fmt = ">"  # big-endian, no padding                            # struct format string, big-endian to match every other generated language
        names = []                                                      # this opcode's field names, in order
        for fld in op["fields"]:                                       # walk every field, extending the format string
            names.append(fld["name"])                                   # record this field's name
            if fld["type"] in ("u8",):                                  # unsigned single byte
                fmt += "B"                                               # struct code for unsigned char
            elif fld["type"] == "i8":                                  # signed single byte
                fmt += "b"                                               # struct code for signed char
            elif fld["type"] == "u16":                                 # unsigned two bytes
                fmt += "H"                                               # struct code for unsigned short
            elif fld["type"] == "bytes":                                # fixed-length byte array
                fmt += "%ds" % fld["len"]                               # struct code for a fixed-length byte string
        lines.append('def pack_%s(%s):' % (op["name"].lower(), ", ".join(names))) # open this payload's pack function
        lines.append('    return struct.pack("%s", %s)' % (fmt, ", ".join(names))) # pack every field per the built format string
        lines.append('def unpack_%s(data):' % op["name"].lower())      # open this payload's unpack function
        lines.append('    return dict(zip(%r, struct.unpack("%s", data[:struct.calcsize("%s")])))' % (names, fmt, fmt)) # unpack and zip back into a named dict
        lines.append("")                                                # blank separator line between payload groups
    return "\n".join(lines)                                            # join every line into the final source text


# ---------------------------------------------------------------------------
# JavaScript (ES5, for TestMode.hta / mshta.exe's JScript engine)
# ---------------------------------------------------------------------------

def gen_javascript(table):
    """Generates the ES5 JavaScript (protocol_opcodes.js) source text, for
    mshta.exe's JScript engine (no let/const/arrow-fn/template-strings).

    Args:
        table (dict): the parsed protocol table from load_table().

    Returns:
        str: the complete JavaScript source text, ready to write to disk.
    """
    lines = []                                                          # accumulates the generated source, one line per entry
    lines.append("/*")                                                 # open the generated-file banner comment
    for l in GENERATED_BANNER.splitlines():                            # walk each banner line
        lines.append(" * " + l)                                         # emit it as a comment-block line
    lines.append(" */")                                                # close the banner comment
    lines.append("var Proto = (function () {")                        # open the IIFE module wrapper
    lines.append("  'use strict';")                                    # opt into strict mode inside the IIFE
    lines.append("")                                                    # blank separator line
    f = table["frame"]                                                  # the table's frame-format section
    lines.append("  var FRAME_MAGIC = %s;" % f["magic"])                # emit the magic-byte constant
    lines.append("  var FRAME_OVERHEAD_BYTES = %d;" % f["overhead_bytes"]) # emit the fixed-overhead-bytes constant
    lines.append("  var FRAME_MAX_BYTES = %d;" % f["max_frame_bytes"]) # emit the max-frame-size constant
    lines.append("")                                                    # blank separator line
    # JScript (mshta.exe's engine) rejects a trailing comma before a
    # closing }/] - unlike every modern engine, so every object/array
    # literal below is built as entries joined with ",\n", never a
    # comma appended unconditionally to the last one.
    # entries are (code, trailing_comment_or_None) pairs - the comma goes
    # right after `code`, BEFORE any // comment, or it'd land inside the
    # comment text and silently stop being a real separator at all.
    def obj_literal(var_decl, entries, indent="    "):
        """Emits a JScript-safe object literal (no trailing comma).

        Args:
            var_decl (str): the leading `var X =` declaration text.
            entries (list): entry strings, or (code, comment) tuples for
                entries needing a trailing `//` comment.
            indent (str): indentation prefix for each entry line.

        Returns:
            None: appends the generated lines directly to the enclosing
                `lines` list (closure over gen_javascript's accumulator).
        """
        lines.append(var_decl + " {")                                   # open the object literal
        for i, item in enumerate(entries):                              # walk every entry, tracking its position
            code, comment = item if isinstance(item, tuple) else (item, None) # unpack a (code, comment) tuple, or default comment to None
            suffix = "," if i < len(entries) - 1 else ""                # comma after every entry except the last (JScript has no trailing-comma tolerance)
            lines.append(indent + code + suffix + (" " + comment if comment else "")) # emit the entry, comma first, comment last
        lines.append("  };")                                            # close the object literal

    obj_literal("  var Flag =", ["%s: 1 << %d" % (b["name"], b["bit"]) for b in f["flags_bits"]]) # emit the Flag object literal
    lines.append("")                                                    # blank separator line
    obj_literal("  var AckResult =", ["%s: %d" % (r["name"], r["code"]) for r in table["ack_results"]]) # emit the AckResult object literal
    obj_literal("  var ACK_RESULT_NAMES =", ['%d: "%s"' % (r["code"], r["name"]) for r in table["ack_results"]]) # emit the result-name lookup object literal
    lines.append("")                                                    # blank separator line
    obj_literal("  var ACK_TIERS =", ['"%s": { timeoutMs: %d, maxRetries: %d }' % (name, spec["timeout_ms"], spec["max_retries"]) # emit the tier-spec lookup object literal
                                       for name, spec in table["ack_tiers"].items()])
    lines.append("")                                                    # blank separator line
    obj_literal("  var Opcode =", [("%s: %s" % (op["name"], op["code"]), # emit the Opcode object literal, one entry per opcode
                                     "// link=%s dir=%s ack=%s" % (op["link"], op["dir"], op["ack"])) # each entry carries its link/dir/ack metadata as a trailing comment
                                    for op in table["opcodes"]])
    obj_literal("  var OPCODE_NAMES =", ['%s: "%s"' % (op["code"], op["name"]) for op in table["opcodes"]]) # emit the opcode-name lookup object literal
    lines.append("")                                                    # blank separator line
    lines.append("  // Dallas/Maxim CRC8, poly 0x31 - must match Proto::Crc8() bit for bit.") # explanatory comment for crc8()
    lines.append("  // `bytes` is a JS string where charCodeAt(i) is wire byte i (0-255).") # explanatory comment continued
    lines.append("  function crc8(bytes) {")                            # open crc8()'s definition
    lines.append("    var crc = 0;")                                    # running checksum, starts at zero
    lines.append("    for (var i = 0; i < bytes.length; i++) {")       # walk every character/byte in the input string
    lines.append("      crc ^= bytes.charCodeAt(i) & 0xFF;")           # fold this byte into the checksum
    lines.append("      for (var b = 0; b < 8; b++)")                  # process each of the 8 bits
    lines.append("        crc = (crc & 0x01) ? ((crc >> 1) ^ 0x8C) : (crc >> 1);") # shift right, XOR the polynomial if the low bit was set
    lines.append("    }")                                               # close the byte loop
    lines.append("    return crc & 0xFF;")                             # report the final checksum, masked to a byte
    lines.append("  }")                                                # close crc8()'s definition
    lines.append("")                                                    # blank separator line
    lines.append("  // --- Fixed-layout opcode payload codecs (see the C++ header's same comment) ---") # section banner comment
    lines.append("  // packX(...) returns a byte-string (String.fromCharCode per byte); unpackX(data,") # banner comment continued
    lines.append("  // offset) reads from a byte-string starting at offset (default 0) and returns a") # banner comment continued
    lines.append("  // plain object keyed by field name. u16/bytes fields are big-endian, matching") # banner comment continued
    lines.append("  // every other generated language.")               # banner comment continued
    for op in table["opcodes"]:                                        # walk every opcode, emitting a pack/unpack function pair for fixed ones
        if not is_fixed(op) or not op["fields"]:                        # skip variable-layout opcodes and opcodes with no payload at all
            continue                                                    # nothing to generate for this opcode
        fname = pascal(op["name"])                                     # PascalCase function-name suffix for this opcode
        names = [fld["name"] for fld in op["fields"]]                  # this opcode's field names, in order
        lines.append("  function pack%s(%s) {" % (fname, ", ".join(names))) # open this payload's pack function
        lines.append("    var s = '';")                                 # accumulator byte-string, starts empty
        for fld in op["fields"]:                                       # walk every field, emitting its serialisation statement
            n = fld["name"]                                             # this field's name
            if fld["type"] in ("u8", "i8"):                             # single-byte field (signed or unsigned)
                lines.append("    s += String.fromCharCode(%s & 0xFF);" % n) # append a single masked byte
            elif fld["type"] == "u16":                                 # two-byte field
                lines.append("    s += String.fromCharCode((%s >> 8) & 0xFF); s += String.fromCharCode(%s & 0xFF);" % (n, n)) # append a big-endian two-byte pair
            elif fld["type"] == "bytes":                                # fixed-length byte array field
                lines.append("    for (var i%s = 0; i%s < %d; i%s++) s += String.fromCharCode(%s.charCodeAt(i%s) & 0xFF);" % (n, n, fld["len"], n, n, n)) # append each source byte in turn
        lines.append("    return s;")                                  # report the packed byte-string
        lines.append("  }")                                            # close this payload's pack function
        lines.append("  function unpack%s(data, offset) {" % fname)    # open this payload's unpack function
        lines.append("    offset = offset || 0;")                      # default the offset argument to 0
        lines.append("    var out = {}, i = offset;")                  # result object and running read offset
        for fld in op["fields"]:                                       # walk every field, emitting its deserialisation statement
            n = fld["name"]                                             # this field's name
            if fld["type"] == "u8":                                     # unsigned single-byte field
                lines.append("    out.%s = data.charCodeAt(i) & 0xFF; i += 1;" % n) # read one masked byte
            elif fld["type"] == "i8":                                   # signed single-byte field
                lines.append("    out.%s = data.charCodeAt(i) & 0xFF; if (out.%s >= 128) out.%s -= 256; i += 1;" % (n, n, n)) # read one byte, then sign-extend it manually
            elif fld["type"] == "u16":                                 # two-byte field
                lines.append("    out.%s = ((data.charCodeAt(i) & 0xFF) << 8) | (data.charCodeAt(i + 1) & 0xFF); i += 2;" % n) # read a big-endian two-byte pair
            elif fld["type"] == "bytes":                                # fixed-length byte array field
                lines.append("    out.%s = data.substr(i, %d); i += %d;" % (n, fld["len"], fld["len"])) # read a fixed-length substring slice
        lines.append("    return out;")                                # report the decoded payload object
        lines.append("  }")                                            # close this payload's unpack function
        lines.append("")                                                # blank separator line between payload groups
    export_entries = ["FRAME_MAGIC: FRAME_MAGIC, FRAME_OVERHEAD_BYTES: FRAME_OVERHEAD_BYTES, FRAME_MAX_BYTES: FRAME_MAX_BYTES", # first export-object row: frame constants
                       "Flag: Flag, AckResult: AckResult, ACK_RESULT_NAMES: ACK_RESULT_NAMES, ACK_TIERS: ACK_TIERS", # second row: flag/ack lookup tables
                       "Opcode: Opcode, OPCODE_NAMES: OPCODE_NAMES, crc8: crc8"] # third row: opcode table and the checksum function
    for op in table["opcodes"]:                                        # walk every opcode, adding its pack/unpack export if it has one
        if not is_fixed(op) or not op["fields"]:                        # skip variable-layout opcodes and opcodes with no payload at all
            continue                                                    # nothing to export for this opcode
        fname = pascal(op["name"])                                     # PascalCase function-name suffix for this opcode
        export_entries.append("pack%s: pack%s, unpack%s: unpack%s" % (fname, fname, fname, fname)) # export this payload's pack/unpack pair
    obj_literal("  return", export_entries)                            # emit the module's public return object
    lines.append("})();")                                               # close and immediately invoke the IIFE
    lines.append("")                                                    # trailing newline
    return "\n".join(lines)                                            # join every line into the final source text


def write(path, content):
    """Writes generated content to disk, creating parent directories as needed.

    Args:
        path (str): destination file path.
        content (str): the full text content to write.

    Returns:
        None: writes the file and prints a confirmation line as its side effect.
    """
    os.makedirs(os.path.dirname(path), exist_ok=True)                  # ensure the destination directory exists
    with open(path, "w", encoding="utf-8", newline="\n") as f:         # open for writing, forcing LF line endings
        f.write(content)                                                # write the generated content
    print("wrote", path)                                               # confirm this output was written


def main():
    """Loads the protocol table and regenerates every target language's codec.

    Returns:
        None: writes the C++, Java, and JavaScript output files as a side effect.
    """
    table = load_table()                                                # load and parse protocol_table.json once
    write(CPP_OUT, gen_cpp(table))                                      # generate and write the C++ header
    write(os.path.join(SHARED_DIR, "protocol_opcodes.cpp"), gen_cpp_impl(table)) # generate and write the C++ implementation
    write(JAVA_OUT, gen_java(table))                                    # generate and write the Java codec
    write(JS_OUT, gen_javascript(table))                                # generate and write the JavaScript codec


if __name__ == "__main__":                                             # only run when invoked directly, not when imported
    main()                                                              # regenerate every target language's codec
