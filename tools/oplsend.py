#!/usr/bin/env python3
"""Talk to the board's OPL port from the host, in the FM core's native protocol.

    oplsend.py COM23 identify
    oplsend.py COM23 status
    oplsend.py COM23 play song.dro [SEC]  stream a DOSBox DRO (v2.0) capture,
                                          all of it or its first SEC seconds
    oplsend.py COM23 silence | reset
    oplsend.py COM23 stereo 0|1
    oplsend.py COM23 vol DB               -74 (mute) .. 6
    oplsend.py COM23 write REG VAL        one register write (numbers as 0x..)

It is a test tool for this firmware, written from the protocol's description in
3rdpty/fw/core/oplport (opl_wire.h, opl_link.h, ../stream/pkt7.h). Needs
pyserial.
"""
import struct
import sys
import time

import serial

CMD_SILENCE = 0x1801
CMD_RESET = 0x1802
CMD_STEREO = 0x1810
CMD_VOLUME = 0x1811

PKT_IDENTIFY = 0x01
PKT_STATUS = 0x02
PKT_REPLY = 0x80


def frame(reg, val):
    """One register write: three bytes, only the first with bit 7 set."""
    return bytes(((reg >> 6) | 0x80, ((reg & 0x3F) << 1) | (val >> 7), val & 0x7F))


def pack7(data):
    """8-bit bytes as 7-bit symbols: per group of up to 7, an MSB symbol first."""
    out = bytearray()
    for i in range(0, len(data), 7):
        group = data[i:i + 7]
        out.append(sum(((b >> 7) & 1) << k for k, b in enumerate(group)))
        out.extend(b & 0x7F for b in group)
    return bytes(out)


def unpack7(syms):
    out = bytearray()
    for i in range(0, len(syms), 8):
        msb, group = syms[i], syms[i + 1:i + 8]
        out.extend(b | (((msb >> k) & 1) << 7) for k, b in enumerate(group))
    return bytes(out)


def packet(ptype, seq, payload=b""):
    syms = pack7(bytes((ptype, seq)) + payload)
    n = len(syms)
    return bytes((0xF0 | (n >> 6), (n & 0x3F) << 1)) + syms


def read_reply(port, timeout=1.0):
    """The next packet from the device as (type, seq, code, text), or None."""
    deadline = time.monotonic() + timeout
    port.timeout = 0.05

    def get(n):
        buf = bytearray()
        while len(buf) < n and time.monotonic() < deadline:
            buf.extend(port.read(n - len(buf)))
        return bytes(buf) if len(buf) == n else None

    while time.monotonic() < deadline:
        b0 = get(1)
        if b0 is None or b0[0] < 0xF0:
            continue  # not a packet header: skip it
        b1 = get(1)
        if b1 is None:
            break
        syms = get(((b0[0] & 0x0F) << 6) | (b1[0] >> 1))
        if syms is None:
            break
        body = unpack7(syms)
        if len(body) < 3:
            break
        return body[0], body[1], body[2], body[3:].decode("ascii", "replace")
    return None


def ask(port, ptype, seq=1):
    port.reset_input_buffer()
    port.write(packet(ptype, seq))
    reply = read_reply(port)
    if reply is None:
        sys.exit("no reply")
    rtype, rseq, code, text = reply
    if rtype != (ptype | PKT_REPLY) or rseq != seq:
        sys.exit("unexpected reply: type=0x%02x seq=%d" % (rtype, rseq))
    print("code=%d %s" % (code, text.strip()))


def dro_events(data):
    """A DRO v2.0 image as (delay_ms_before, reg, val) register writes."""
    if data[:8] != b"DBRAWOPL":
        sys.exit("not a DRO file")
    major, minor, npairs, _length_ms, _hw, fmt, comp, short_code, long_code, maplen = \
        struct.unpack_from("<HHIIBBBBBB", data, 8)
    if (major, minor) != (2, 0) or fmt != 0 or comp != 0:
        sys.exit("only uncompressed, interleaved DRO v2.0 is supported")
    codemap = data[26:26 + maplen]
    at = 26 + maplen
    delay = 0
    for i in range(npairs):
        code, val = data[at + 2 * i], data[at + 2 * i + 1]
        if code == short_code:
            delay += val + 1
        elif code == long_code:
            delay += (val + 1) << 8
        else:
            yield delay, codemap[code & 0x7F] | (0x100 if code & 0x80 else 0), val
            delay = 0


def play(port, path, seconds=None):
    with open(path, "rb") as f:
        events = list(dro_events(f.read()))
    if seconds is not None:
        kept, at_ms = [], 0
        for ev in events:
            at_ms += ev[0]
            if at_ms > seconds * 1000:
                break
            kept.append(ev)
        events = kept
    total_ms = sum(d for d, _, _ in events)
    print("%d writes, %.1f s" % (len(events), total_ms / 1000.0))

    port.write(frame(CMD_RESET, 0) + frame(CMD_STEREO, 1))
    start = time.perf_counter()
    due_ms = 0
    batch = bytearray()
    try:
        for delay, reg, val in events:
            if delay:
                port.write(batch)
                batch.clear()
                due_ms += delay
                # sleep most of the way, then spin: Windows sleeps are coarse
                while True:
                    left = start + due_ms / 1000.0 - time.perf_counter()
                    if left <= 0:
                        break
                    if left > 0.003:
                        time.sleep(left - 0.002)
            batch.extend(frame(reg, val))
        port.write(batch)
        time.sleep(2.0)  # the release tails
    except KeyboardInterrupt:
        pass
    finally:
        port.write(frame(CMD_SILENCE, 0))
        port.flush()


def main(argv):
    if len(argv) < 3:
        sys.exit(__doc__)
    cmd, args = argv[2], argv[3:]
    with serial.Serial(argv[1], 115200, timeout=0.05, write_timeout=2) as port:
        if cmd == "identify":
            ask(port, PKT_IDENTIFY)
        elif cmd == "status":
            ask(port, PKT_STATUS)
        elif cmd == "play":
            play(port, args[0], float(args[1]) if len(args) > 1 else None)
        elif cmd == "silence":
            port.write(frame(CMD_SILENCE, 0))
        elif cmd == "reset":
            port.write(frame(CMD_RESET, 0))
        elif cmd == "stereo":
            port.write(frame(CMD_STEREO, int(args[0], 0)))
        elif cmd == "vol":
            port.write(frame(CMD_VOLUME, int(args[0], 0) & 0xFF))
        elif cmd == "write":
            port.write(frame(int(args[0], 0), int(args[1], 0)))
        else:
            sys.exit(__doc__)
        port.flush()


if __name__ == "__main__":
    main(sys.argv)
