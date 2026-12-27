#!/usr/bin/env python3
"""Talk to the board's MIDI port. This is the FM core's midisend.py (its help
is below) and two things of this board's: --port may be left out (it is then
"Daisy", which finds the board by its name), and

    midisend.py set KEY=VALUE ...

"""
import argparse
import sys

import board  # first: it puts the core's tools on the path
import midisend as core  # the core's, not this file

__doc__ += board.SET_USAGE + "\nThe core's tool:\n\n" + core.__doc__


def set_out(want, words):
    data = board.out_settings(words)
    dev = core.Device(want)
    try:
        board.check_app(dev.text(core.IDENTIFY))
        dev.transfer(board.KIND_OUT, data, "settings")
        print(dev.text(core.STATUS))
    finally:
        dev.close()


def main():
    # only --port is looked at here; the rest is the core's to parse
    ap = argparse.ArgumentParser(add_help=False)
    ap.add_argument("--port", default="Daisy")
    a, rest = ap.parse_known_args()
    if rest[:1] == ["set"]:
        return set_out(a.port, rest[1:])
    core.__doc__ = __doc__  # what its --help prints
    sys.argv = [sys.argv[0], "--port", a.port] + rest
    core.main()


if __name__ == "__main__":
    main()
