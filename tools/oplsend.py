#!/usr/bin/env python3
"""Talk to the board's OPL port from the host, in the FM core's native protocol.

    oplsend.py COM23 identify
    oplsend.py COM23 status
    oplsend.py COM23 play song.dro [SEC]  stream a DOSBox DRO (v2.0) capture,
                                          all of it or its first SEC seconds
    oplsend.py COM23 silence | reset
    oplsend.py COM23 stereo 0|1
    oplsend.py COM23 vol DB               the same volume as 'set volume='
    oplsend.py COM23 set KEY=VALUE ...    the board's output settings, any of:
                                            volume=DB  -74 to 6, in whole dB:
                                                       0 is as rendered, 6 the
                                                       loudest (it can clip),
                                                       -74 mute
                                            mono=0|1   both outputs the mix
                                            swap=0|1   left and right exchanged
                                          they stay until power-off, and
                                          'status' shows them
    oplsend.py COM23 write REG VAL        one register write (numbers as 0x..)
    oplsend.py auto ...                   any of the above, on the composite
                                          device's (USB=all) OPL port, found
                                          for you; it says which port that is

The port is whatever your system calls it (COM23, /dev/ttyACM0). 'auto' only
knows the composite device: it looks for its USB ID and takes the first of its
two serial ports, which is the OPL one.

It is a test tool for this firmware, written from the protocol's description in
3rdpty/fw/core/oplport (opl_wire.h, opl_link.h, ../stream/pkt7.h). Needs
pyserial.
"""
import struct
import sys
import time

import serial
import serial.tools.list_ports

# the composite device (src/usb/usb_descriptors.c): its USB ID, and the
# interface number its OPL port has there
USB_ID = (0x1209, 0x000C)
OPL_ITF = 0

CMD_SILENCE = 0x1801
CMD_RESET = 0x1802
CMD_STEREO = 0x1810
CMD_VOLUME = 0x1811

PKT_IDENTIFY = 0x01
PKT_STATUS = 0x02
PKT_BEGIN = 0x10
PKT_DATA = 0x11
PKT_END = 0x12
PKT_REPLY = 0x80

# the board's output settings (src/out_ctl.h): one application-defined
# transfer kind, whose payload is (setting, value) byte pairs
APP = "ds3usbaudiotoy"
KIND_OUT = 128
OUT_HELP = "volume=DB, -74 (mute) to 6; mono=0|1; swap=0|1"
OUT_KEYS = {"volume": (1, -74, 6), "vol": (1, -74, 6), "mono": (2, 0, 1), "swap": (3, 0, 1)}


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


def crc16(data, crc=0xFFFF):
    """CRC-16/CCITT-FALSE"""
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def out_settings(words):
    """KEY=VALUE words as the payload of a KIND_OUT transfer"""
    out = bytearray()
    for w in words:
        key, eq, val = w.partition("=")
        if not eq or key.lower() not in OUT_KEYS:
            sys.exit("not a setting: %r (%s)" % (w, OUT_HELP))
        code, lo, hi = OUT_KEYS[key.lower()]
        try:
            v = int(val, 0)
        except ValueError:
            sys.exit("not a number: %r" % w)
        if not lo <= v <= hi:
            sys.exit("%s is %d to %d (%s)" % (key, lo, hi, OUT_HELP))
        out += bytes((code, v & 0xFF))
    if not out:
        sys.exit("set what? %s" % OUT_HELP)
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


def request(port, ptype, payload=b"", seq=1):
    """(code, text) of the device's answer to one packet"""
    port.reset_input_buffer()
    port.write(packet(ptype, seq, payload))
    reply = read_reply(port)
    if reply is None:
        sys.exit("no reply")
    rtype, rseq, code, text = reply
    if rtype != (ptype | PKT_REPLY) or rseq != seq:
        sys.exit("unexpected reply: type=0x%02x seq=%d" % (rtype, rseq))
    return code, text.strip()


def ask(port, ptype, seq=1):
    print("code=%d %s" % request(port, ptype, seq=seq))


def set_out(port, words):
    data = out_settings(words)
    code, text = request(port, PKT_IDENTIFY)
    if code or ("app=" + APP) not in text.split():
        sys.exit("this device does not take these settings (%s)" % text)
    code, text = request(port, PKT_BEGIN, struct.pack("<BI", KIND_OUT, len(data)), 2)
    if not code:
        port.write(packet(PKT_DATA, 3, data))
        code, text = request(port, PKT_END, struct.pack("<H", crc16(data)), 4)
    if code:
        sys.exit("refused: code=%d %s" % (code, text))
    ask(port, PKT_STATUS, 5)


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


def find_port():
    """The composite device's OPL port, by USB ID and interface number.

    The device has two serial ports and the system's names for them say
    nothing about which is which. The interface number does, and pyserial
    gives it as the end of the port's location: '1-5.3:1.0' on Linux,
    '1-5.3:x.0' on Windows, the last number being the interface.
    """
    found = []
    for p in serial.tools.list_ports.comports():
        if (p.vid, p.pid) != USB_ID or not p.location:
            continue
        if p.location.rpartition(".")[2] == str(OPL_ITF):
            found.append(p.device)
    if not found:
        sys.exit("auto: no OPL port found (no serial port of USB device %04x:%04x, "
                 "interface %d); name the port instead" % (USB_ID + (OPL_ITF,)))
    if len(found) > 1:
        sys.exit("auto: more than one board (%s); name the port instead" % ", ".join(sorted(found)))
    print("port: %s" % found[0])
    return found[0]


def main(argv):
    if len(argv) < 3:
        sys.exit(__doc__)
    cmd, args = argv[2], argv[3:]
    name = find_port() if argv[1].lower() == "auto" else argv[1]
    with serial.Serial(name, 115200, timeout=0.05, write_timeout=2) as port:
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
        elif cmd == "set":
            set_out(port, args)
        elif cmd == "write":
            port.write(frame(int(args[0], 0), int(args[1], 0)))
        else:
            sys.exit(__doc__)
        port.flush()


if __name__ == "__main__":
    main(sys.argv)
