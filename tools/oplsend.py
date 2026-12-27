#!/usr/bin/env python3
"""Talk to the board's OPL port. This is the FM core's oplsend.py (its help is
below) and two things of this board's:

    oplsend.py auto ...               any command, on the composite device's
                                      (USB=all) OPL port, found for you; it
                                      says which port that is
    oplsend.py PORT set KEY=VALUE ...

"""
import struct
import sys

import board  # first: it puts the core's tools on the path
import oplsend as core  # the core's, not this file
import serial

__doc__ += board.SET_USAGE + "\nThe core's tool:\n\n" + core.__doc__

# the composite device (src/usb/usb_descriptors.c): its USB ID, and after it
# the interface number its OPL port has there
AUTO = "usb:1209:000c:0"


def set_out(port, words):
    data = board.out_settings(words)
    code, text = core.request(port, core.PKT_IDENTIFY)
    if code:
        sys.exit("identify failed: code=%d %s" % (code, text))
    board.check_app(text)
    code, text = core.request(port, core.PKT_BEGIN, struct.pack("<BI", board.KIND_OUT, len(data)), 2)
    if not code:
        port.write(core.packet(core.PKT_DATA, 3, data))
        code, text = core.request(port, core.PKT_END, struct.pack("<H", core.crc16(data)), 4)
    if code:
        sys.exit("refused: code=%d %s" % (code, text))
    core.ask(port, core.PKT_STATUS, 5)


def main(argv):
    if len(argv) < 3:
        sys.exit(__doc__)
    if argv[1].lower() == "auto":
        argv = [argv[0], AUTO] + argv[2:]
    if argv[2] != "set":
        core.__doc__ = __doc__  # what it prints for a command it does not know
        return core.main(argv)
    name = core.find_port(argv[1]) if argv[1].lower().startswith("usb:") else argv[1]
    with serial.Serial(name, 115200, timeout=0.05, write_timeout=2) as port:
        set_out(port, argv[3:])


if __name__ == "__main__":
    main(sys.argv)
