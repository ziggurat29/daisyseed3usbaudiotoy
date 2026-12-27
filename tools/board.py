"""What oplsend.py and midisend.py here share: where the FM core's tools are,
and the output settings only this firmware has.

The core (a submodule) has generic tools of the same names, which do nearly all
the work: those in this directory only add what belongs to this board. The core
takes "application-defined" transfers and hands them to the firmware unread;
ours sets the volume, mono and left-right swap (src/out_ctl.h).
"""
import os
import sys

CORE_TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                          "..", "3rdpty", "z29fmsynthcore001", "tools")
if not os.path.isfile(os.path.join(CORE_TOOLS, "oplsend.py")):
    sys.exit("the FM core submodule is not here; get it with:\n"
             "  git submodule update --init --recursive")
# First on the path, so that 'import oplsend' is the core's and not the tool
# of the same name beside this file.
sys.path.insert(0, CORE_TOOLS)

# These restate src/out_ctl.h: the name 'identify' gives as app=, the kind of
# transfer, and its payload of (setting, value) byte pairs.
APP = "ds3usbaudiotoy"
KIND_OUT = 128
OUT_HELP = "volume=DB, -74 (mute) to 6; mono=0|1; swap=0|1"
OUT_KEYS = {"volume": (1, -74, 6), "vol": (1, -74, 6), "mono": (2, 0, 1), "swap": (3, 0, 1)}

SET_USAGE = """\
    set KEY=VALUE ...   the board's output settings, any of:
                          volume=DB  -74 to 6, in whole dB: 0 is as rendered,
                                     6 the loudest (it can clip), -74 mute
                          mono=0|1   both outputs the mix
                          swap=0|1   left and right exchanged
                        they stay until power-off, and 'status' shows them
"""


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


def check_app(identify):
    """exit unless 'identify' says this firmware: another application may use
    the same kind number for something else"""
    if ("app=" + APP) not in identify.split():
        sys.exit("this device does not take these settings (%s)" % identify)
