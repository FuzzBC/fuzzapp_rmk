#!/usr/bin/env python3
"""test_protocol.py - round-trip check for every fixed-layout opcode in
protocol_table.json, using the generated Python codec (protocol_opcodes.py).
Not a substitute for cross-language fixture testing (see gen_protocol.py's
docstring - a CI step should also diff freshly-generated files against the
committed ones), but catches table/generator mistakes cheaply, without
hardware or a C++/Java toolchain.

Run: python test_protocol.py

File: test_protocol.py
Description: Round-trips pack()/unpack() for every fixed-layout opcode
             payload using randomised field values, then checks the
             protocol table's opcode codes are all unique. Exits non-zero
             if anything fails, so it can be wired into CI.
Author: FuzzBC
Date: 2026-08-27
"""
import json                                                             # parses protocol_table.json
import os                                                               # path joining
import random                                                           # deterministic seeded RNG for reproducible test values
import sys                                                              # sys.path manipulation and process exit code
import types                                                            # builds a throwaway module object to exec the generated codec into

HERE = os.path.dirname(os.path.abspath(__file__))                      # directory this script lives in (.../_rmk_Shared/tools)
SHARED_DIR = os.path.dirname(HERE)                                      # .../_rmk_Shared, parent of tools/

# No standalone protocol_opcodes.py is ever written to disk (gen_python()
# is "kept available/tested" per its own docstring, not wired into
# gen_protocol.py's main() write list - no deployed consumer needs a
# Python codec, only this test does) - so generate it fresh, in-memory,
# every run instead of importing a committed file. This also sidesteps
# the two prior stale-path attempts here: importing from a since-renamed
# _rmk_TestMode folder (now _rmk_LEDsTools_HTA) that never held this file
# in the first place, and there is nothing to keep in sync with an
# on-disk copy - the source of truth is protocol_table.json either way.
sys.path.insert(0, HERE)                                                # gen_protocol itself lives right next to this script
import gen_protocol  # noqa: E402                                       # the generator module - only its gen_python() is used here

proto = types.ModuleType("protocol_opcodes")                            # throwaway module to exec the generated codec into
exec(compile(gen_protocol.gen_python(gen_protocol.load_table()), "<generated protocol_opcodes>", "exec"), proto.__dict__) # generate + load the Python codec under test

TABLE_PATH = os.path.join(SHARED_DIR, "protocol_table.json")           # path to the single source-of-truth JSON table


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
        bool: True if every field's type is neither "raw" nor "str", False otherwise.
    """
    return all(f["type"] not in ("raw", "str") for f in op["fields"]) # true only if no field needs hand-written variable-length codec


def random_value(fld, rng):
    """Generates a random value matching one field's declared type.

    Args:
        fld (dict): the field's table entry (must have a "type" key, and
            "len" for the "bytes" type).
        rng (random.Random): the seeded RNG to draw from.

    Returns:
        int or bytes: a random value in-range for the field's type.

    Raises:
        ValueError: if the field's type is not one of u8/i8/u16/bytes.
    """
    if fld["type"] == "u8":                                             # unsigned single byte
        return rng.randint(0, 255)                                      # full unsigned-byte range
    if fld["type"] == "i8":                                             # signed single byte
        return rng.randint(-128, 127)                                   # full signed-byte range
    if fld["type"] == "u16":                                            # unsigned two bytes
        return rng.randint(0, 65535)                                    # full unsigned-16-bit range
    if fld["type"] == "bytes":                                          # fixed-length byte array
        return bytes(rng.randint(0, 255) for _ in range(fld["len"]))   # random byte string of the declared length
    raise ValueError(fld["type"])                                       # unrecognised field type - fail loudly rather than silently mis-testing


def main():
    """Round-trips pack/unpack for every fixed opcode and checks opcode uniqueness.

    Returns:
        None: prints a summary and calls sys.exit(1) if anything failed, sys.exit(0) otherwise.
    """
    table = load_table()                                                # load and parse protocol_table.json once
    rng = random.Random(1234)                                          # fixed seed for reproducible test runs
    tested = 0                                                          # count of opcodes successfully round-tripped
    failed = 0                                                          # count of failures across every check

    for op in table["opcodes"]:                                        # walk every declared opcode
        if not is_fixed(op) or not op["fields"]:                        # skip variable-layout opcodes and opcodes with no payload at all
            continue                                                    # nothing to round-trip for this opcode
        name = op["name"].lower()                                       # lowercase opcode name, matching the generated function-name suffix
        pack_fn = getattr(proto, "pack_%s" % name, None)               # look up the generated pack function by name
        unpack_fn = getattr(proto, "unpack_%s" % name, None)           # look up the generated unpack function by name
        if pack_fn is None or unpack_fn is None:                       # the generated codec is missing this opcode's functions
            print("MISSING codec functions for %s" % op["name"])       # report the gap
            failed += 1                                                 # count it as a failure
            continue                                                    # nothing more to test for this opcode

        values = {fld["name"]: random_value(fld, rng) for fld in op["fields"]} # generate one random value per field
        packed = pack_fn(*[values[f["name"]] for f in op["fields"]])   # pack the random values in field order
        unpacked = unpack_fn(packed)                                    # unpack them straight back

        ok = True                                                       # true until any field mismatches
        for fld in op["fields"]:                                       # walk every field, comparing round-tripped value to original
            got = unpacked[fld["name"]]                                 # value that came back out
            want = values[fld["name"]]                                  # value that went in
            if got != want:                                             # round-trip mismatch
                ok = False                                               # mark this opcode's test as failed
        tested += 1                                                     # count this opcode as tested regardless of outcome
        if not ok:                                                      # this opcode's round-trip failed
            failed += 1                                                 # count it as a failure
            print("FAIL %-26s want=%r got=%r" % (op["name"], values, unpacked)) # report the mismatch in detail

    # Opcode uniqueness check - the single most important table invariant.
    codes = [int(op["code"], 16) for op in table["opcodes"]]           # every opcode's numeric code, parsed from its hex string
    if len(codes) != len(set(codes)):                                  # duplicate codes found - fewer unique values than total entries
        print("FAIL duplicate opcode values found in protocol_table.json") # report the invariant violation
        failed += 1                                                     # count it as a failure

    print("")                                                          # blank separator line before the summary
    print("%d fixed-layout opcodes round-tripped, %d failed" % (tested, failed)) # summary line
    sys.exit(1 if failed else 0)                                       # non-zero exit on any failure, for CI wiring


if __name__ == "__main__":                                             # only run when invoked directly, not when imported
    main()                                                              # run every round-trip and uniqueness check
