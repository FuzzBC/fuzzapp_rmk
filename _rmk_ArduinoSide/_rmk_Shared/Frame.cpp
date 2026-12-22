/**
 * File: Frame.cpp
 * Description: Implements generic v1 wire-frame building and parsing
 *              (MAGIC+FLAGS+SEQ+OPCODE+payload+CRC8), shared by both
 *              boards. See Frame.h for the format contract.
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include "Frame.h"                                                      // this module's own declarations

namespace Proto {                                                       // shared wire-protocol namespace

/**
 * Assembles MAGIC+FLAGS+SEQ+OPCODE+payload+CRC8 into out[].
 *
 * @param opcode The opcode byte identifying this frame's payload type.
 * @param seq Sequence number for ACK/dedup tracking.
 * @param flags Frame flags byte.
 * @param payload Pointer to the payload bytes to embed (may be null if payloadLen is 0).
 * @param payloadLen Number of payload bytes.
 * @param out Destination buffer to write the assembled frame into.
 * @param outCap Capacity of the destination buffer, in bytes.
 * @returns The total frame length written, or 0 if it wouldn't fit in outCap or FRAME_MAX_BYTES.
 */
size_t BuildFrame(Opcode opcode, uint8_t seq, uint8_t flags,
                   const uint8_t* payload, size_t payloadLen,
                   uint8_t* out, size_t outCap) {                       // assembles a complete wire frame into out[]
    size_t total = FRAME_OVERHEAD_BYTES + payloadLen;                  // total frame size = fixed overhead + payload
    if (total > FRAME_MAX_BYTES || total > outCap) return 0;           // refuse to build a frame that can't fit anywhere

    out[0] = FRAME_MAGIC;                                               // magic byte, marks the start of a valid frame
    out[1] = flags;                                                     // flags byte
    out[2] = seq;                                                       // sequence number byte
    out[3] = (uint8_t)opcode;                                           // opcode byte
    if (payloadLen > 0 && payload) {                                    // only copy if there's an actual payload
        for (size_t i = 0; i < payloadLen; i++) out[4 + i] = payload[i]; // copy each payload byte after the 4-byte header
    }
    out[4 + payloadLen] = Crc8(out, 4 + payloadLen);                   // append the CRC8 checksum over header+payload
    return total;                                                       // report the total bytes written
}

/**
 * Validates and decodes one received frame.
 *
 * @param data Pointer to the raw received bytes.
 * @param len Number of bytes available at data.
 * @returns A ParsedFrame with ok=true and decoded fields on success, or ok=false (other fields unset/untrustworthy) on a length/magic/CRC failure.
 */
ParsedFrame ParseFrame(const uint8_t* data, size_t len) {           // validates and decodes one received frame
    ParsedFrame f{};                                                    // zero-initialise the result
    f.ok = false;                                                       // default to failure until every check passes
    if (len < FRAME_OVERHEAD_BYTES) return f;                          // too short to even hold the fixed overhead - reject
    if (data[0] != FRAME_MAGIC) return f;                              // wrong magic byte - not a valid frame, reject

    size_t bodyLen = len - 1;  // everything but the trailing CRC byte // length of header+payload, excluding the CRC byte itself
    if (Crc8(data, bodyLen) != data[len - 1]) return f;                // checksum mismatch - corrupted frame, reject

    f.ok = true;                                                        // every check passed - frame is trustworthy
    f.flags = data[1];                                                  // decode the flags byte
    f.seq = data[2];                                                    // decode the sequence number byte
    f.opcode = data[3];                                                 // decode the opcode byte
    f.payload = data + 4;                                               // payload starts right after the 4-byte header
    f.payloadLen = bodyLen - 4;                                        // payload length = body length minus the header
    return f;                                                           // hand back the decoded frame
}

} // namespace Proto
