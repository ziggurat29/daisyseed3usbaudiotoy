"""Talk to the board's USB-MIDI port (the USB=midi build): play MIDI files,
send instrument banks, ask what is there.

    python tools/midisend.py list
    python tools/midisend.py identify
    python tools/midisend.py status
    python tools/midisend.py bank BANK.fmb          send a bank; it stays until
                                                    replaced, released or power-off
    python tools/midisend.py release                back to the built-in patches
    python tools/midisend.py set KEY=VALUE ...      the board's output settings,
                                                    any of:
                                                      volume=DB  -74 to 6, in
                                                        whole dB: 0 is as
                                                        rendered, 6 the loudest
                                                        (it can clip), -74 mute
                                                      mono=0|1   both outputs
                                                        the mix
                                                      swap=0|1   left and right
                                                        exchanged
                                                    they stay until power-off,
                                                    and 'status' shows them
    python tools/midisend.py play SONG.mid [SEC]    play (SEC: stop after so long)
    python tools/midisend.py play --bank BANK.fmb SONG.mid
    python tools/midisend.py play --bank auto SONG.mid
    python tools/midisend.py note [NOTE] [PROGRAM]  one note, as a sign of life

--port NAME picks the first MIDI port whose name contains NAME (default
"Daisy"). '--bank auto' sends SONG.fmb if it is there beside the song, else
default.fmb beside it, else releases the bank.

Banks and queries go as System Exclusive, F0 7D 46 4D <symbols> F7, the
symbols being the FM core's link packets (3rdpty/fw/core/oplport). Bank data
goes CHUNK bytes to a message so that each whole SysEx stays under the 128
bytes a small MIDI receiver can be counted on to take -- libDaisy's limit, and
a common one.

Needs mido and python-rtmidi.
"""
import argparse
import os
import struct
import sys
import time

import mido

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
from oplsend import APP, KIND_OUT, crc16, out_settings, pack7, unpack7  # noqa: E402

# the FM core's own bank tool, for what it knows about .fmb files
sys.path.insert(0, os.path.join(_HERE, "..", "3rdpty", "fw", "core", "tools"))
import wopl_fmb  # noqa: E402

SYSEX_ID = (0x7D, 0x46, 0x4D)
IDENTIFY, STATUS, BEGIN, DATA, END, ABORT = 0x01, 0x02, 0x10, 0x11, 0x12, 0x13
REPLY = 0x80
KIND_BANK = 1
CHUNK = 96          # bank bytes per DATA: 115 bytes of SysEx after the F0
CODES = {0: "OK", 1: "E_TYPE", 2: "E_KIND", 3: "E_SIZE", 4: "E_STATE", 5: "E_SEQ",
         6: "E_LEN", 7: "E_CRC", 8: "E_SINK", 9: "E_BUSY", 10: "E_PKT", 11: "E_ARG"}


def pick(names, want, what):
    for n in names:
        if want.lower() in n.lower():
            return n
    sys.exit("no MIDI %s port matching %r (have: %s)" % (what, want, ", ".join(names) or "none"))


class Board:
    """The board's MIDI port, both directions, open for the whole run."""

    def __init__(self, want):
        self.out = mido.open_output(pick(mido.get_output_names(), want, "output"))
        self.inp = mido.open_input(pick(mido.get_input_names(), want, "input"))
        self.seq = 0
        # an input just opened is not listening yet (Windows): a request sent
        # at once gets its reply lost
        time.sleep(0.05)

    def close(self):
        self.inp.close()
        self.out.close()

    def send(self, ptype, payload=b""):
        """one link packet as our SysEx; returns its seq"""
        seq = self.seq
        self.seq = (self.seq + 1) & 0xFF
        syms = pack7(bytes((ptype, seq)) + bytes(payload))
        self.out.send(mido.Message("sysex", data=bytes(SYSEX_ID) + syms))
        return seq

    def wait(self, ptype, seq, timeout=1.0):
        """(code, text) of the reply to (ptype, seq); exits on silence"""
        end = time.perf_counter() + timeout
        while time.perf_counter() < end:
            for m in self.inp.iter_pending():
                if m.type != "sysex" or tuple(m.data[:3]) != SYSEX_ID:
                    continue
                body = unpack7(bytes(m.data[3:]))
                if len(body) >= 3 and body[0] == ptype | REPLY and body[1] == seq:
                    return body[2], bytes(body[3:]).decode("ascii", "replace")
            time.sleep(0.002)
        sys.exit("no answer from the board (request 0x%02x, seq %d)" % (ptype, seq))

    def ask(self, ptype, payload=b"", timeout=1.0):
        return self.wait(ptype, self.send(ptype, payload), timeout)

    def text(self, ptype):
        code, text = self.ask(ptype)
        if code:
            sys.exit("the board said %s" % CODES.get(code, code))
        return text.strip()

    def bank(self, data):
        """send a bank image; exits on any error"""
        self.transfer(KIND_BANK, data, "bank")

    def set_out(self, data):
        """send output settings (oplsend.out_settings); exits on any error"""
        if ("app=" + APP) not in self.text(IDENTIFY).split():
            sys.exit("this device does not take these settings")
        self.transfer(KIND_OUT, data, "settings")

    def transfer(self, kind, data, what):
        code, text = self.ask(BEGIN, struct.pack("<BI", kind, len(data)))
        if code:
            sys.exit("%s refused: %s %s" % (what, CODES.get(code, code), text))
        for off in range(0, len(data), CHUNK):
            self.send(DATA, data[off:off + CHUNK])
            time.sleep(0.002)   # DATA is not answered: do not outrun the port
        code, text = self.ask(END, struct.pack("<H", crc16(data)), timeout=3.0)
        if code:
            sys.exit("%s failed: %s %s" % (what, CODES.get(code, code), text))

    def release(self):
        """let the bank go: a transfer begun and aborted"""
        code, text = self.ask(BEGIN, struct.pack("<BI", KIND_BANK, 1))
        if not code:
            code, text = self.ask(ABORT)
        if code:
            sys.exit("release failed: %s %s" % (CODES.get(code, code), text))

    def quiet(self):
        for ch in range(16):
            self.out.send(mido.Message("control_change", channel=ch, control=64, value=0))
            self.out.send(mido.Message("control_change", channel=ch, control=123, value=0))


def sequences(mf):
    """lists of (seconds since the last, message), to play one after another:
    one for a format 0 or 1 file, one per track for a format 2 file"""
    tracks = mf.tracks if mf.type == 2 else [mido.merge_tracks(mf.tracks)]
    for tr in tracks:
        tempo, seq = 500000, []
        for msg in tr:
            dt = mido.tick2second(msg.time, mf.ticks_per_beat, tempo)
            if msg.type == "set_tempo":
                tempo = msg.tempo
            seq.append((dt, msg))
        yield seq


def play(board, path, seconds=None):
    mf = mido.MidiFile(path)
    print("%s: format %d, %d track(s)" % (os.path.basename(path), mf.type, len(mf.tracks)))
    board.out.send(mido.Message("sysex", data=[0x7E, 0x7F, 0x09, 0x01]))  # GM System On
    time.sleep(0.05)
    n, t0 = 0, time.perf_counter()
    due = t0
    try:
        for seq in sequences(mf):
            for dt, msg in seq:
                due += dt
                if seconds is not None and due - t0 > seconds:
                    raise StopIteration
                wait = due - time.perf_counter()
                if wait > 0:
                    time.sleep(wait)
                if not msg.is_meta:
                    board.out.send(msg)
                    n += 1
    except (KeyboardInterrupt, StopIteration):
        pass
    finally:
        board.quiet()
    print("  %d messages in %.1f s" % (n, time.perf_counter() - t0))


def song_bank(song):
    """the bank a song asks for by name (the core's rule), or None"""
    for p in wopl_fmb.song_paths(song):
        if os.path.isfile(p):
            return p
    return None


def read_bank(path):
    """a bank file's bytes, checked to be one before it is sent"""
    with open(path, "rb") as fh:
        data = fh.read()
    try:
        wopl_fmb.parse_fmb(data)
    except ValueError as e:
        sys.exit("%s: %s" % (path, e))
    return data


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", default="Daisy", help="MIDI port name (substring)")
    ap.add_argument("--bank", metavar="auto|PATH", help="with play: the bank to send first")
    ap.add_argument("cmd", choices=["list", "identify", "status", "bank", "release", "set", "play", "note"])
    ap.add_argument("args", nargs="*")
    a = ap.parse_intermixed_args()   # so --bank may follow the command

    if a.cmd == "list":
        print("outputs:", *mido.get_output_names(), sep="\n  ")
        print("inputs:", *mido.get_input_names(), sep="\n  ")
        return

    b = Board(a.port)
    try:
        if a.cmd == "identify":
            print(b.text(IDENTIFY))
        elif a.cmd == "status":
            print(b.text(STATUS))
        elif a.cmd == "bank":
            data = read_bank(a.args[0])
            b.bank(data)
            print("bank sent: %s (%d bytes)" % (os.path.basename(a.args[0]), len(data)))
        elif a.cmd == "release":
            b.release()
            print("bank released: built-in patches")
        elif a.cmd == "set":
            b.set_out(out_settings(a.args))
            print(b.text(STATUS))
        elif a.cmd == "play":
            song = a.args[0]
            seconds = float(a.args[1]) if len(a.args) > 1 else None
            if a.bank:
                path = song_bank(song) if a.bank == "auto" else a.bank
                if path:
                    b.bank(read_bank(path))
                    print("bank: %s" % os.path.basename(path))
                else:
                    b.release()
                    print("bank: none for this song, built-in patches")
            play(b, song, seconds)
        elif a.cmd == "note":
            note = int(a.args[0]) if a.args else 60
            if len(a.args) > 1:
                b.out.send(mido.Message("program_change", channel=0, program=int(a.args[1])))
            b.out.send(mido.Message("note_on", channel=0, note=note, velocity=100))
            time.sleep(1.0)
            b.out.send(mido.Message("note_off", channel=0, note=note))
            time.sleep(0.2)
    finally:
        b.close()


if __name__ == "__main__":
    main()
