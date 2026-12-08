# oplport -- the OPL port protocol

**Read this first: this group is the protocol, not the port.**

The OPL port is a serial link that a PC (DOSBox-X's `oplemu=opl2board`, or our
own tools) writes OPL register frames to. Those frames are write-only: fire and
forget, applied in order with the music. Anything that needs an *answer* --
identify, status, diagnostics, uploading an instrument bank -- is a **packet**
instead, and packets are the only thing the port ever sends back, so both
directions speak one framing.

Both halves live here: the register wire format (what is on the wire, and the
decoder for it) and the packet layer (the conversation). What does **not** live
here is any port's own business -- whose line it is, when it is listening, what
it keeps, how long a half-written frame may wait. See "What is still not here"
below before you assume this directory is a working port.

## Files

| file | purpose |
| --- | --- |
| `opl_wire.[ch]` | the register wire format: the two byte forms, the three protocols over them, the address space and command page, and the decoder that turns a burst of bytes into register writes through a caller's sink |
| `opl_link.[ch]` | one port's conversation: packet assembly, request dispatch, replies, and the chunked transfer state machine (BEGIN / DATA / END / ABORT) with its CRC and sequence checks |
| `opl_sysex.[ch]` | the same packets wrapped as MIDI System Exclusive on the USB-MIDI port, for a sender that has only MIDI; plus a reply to MIDI's own Identity Request |

## What the packet layer is

On the OPL port's wire, a packet is a register frame in the address range
`0x1C00`-`0x1FFF` whose low 10 address bits are a length:

```
b0 = 0xF0 | (N >> 6)    b1 = (N & 0x3F) << 1 | 0    then N symbols, bit 7 clear
```

The `N` symbols are the packet body, packed 8-to-7 (`stream/pkt7.h`), and
the body is `u8 type, u8 seq, payload`.

Requests, host to device: `IDENTIFY`, `STATUS`, `DIAG` (each answered with one
line of text), and `BEGIN` / `DATA` / `END` / `ABORT` for a transfer. Every
request but `DATA` gets **exactly one** reply: `type | 0x80`, the request's own
`seq`, a result code, then any text. An unknown type is answered with `E_TYPE`,
so a newer host degrades rather than hangs.

A transfer is `BEGIN` at seq *s*, `DATA` at *s+1*, *s+2*, ..., `END` at the
next (mod 256), carrying a CRC-16 over every `DATA` byte in order. The first
error sticks: later `DATA` is ignored and the `END` reports that error. There
is **no retransmission** -- the host starts again from `BEGIN`. `DATA` reaches
the sink a byte at a time as it is unpacked, so nothing buffers a whole packet:
the sequence catches a lost packet, the declared length catches a transfer cut
short, the CRC catches anything else.

Both numbers a packet carries are split the way the command page is, and for
the same reason. A transfer kind `1`-`127` is this protocol's, named in
`opl_link.h`; **`128`-`255` (`OPL_LINK_KIND_APP`) belong to whichever
application is carrying the protocol**, to number as it pleases. Nothing in
`opl_link.c` needs to know where that line falls -- it routes by looking a kind
up in the sink table its owner supplies, so an application payload is served by
registering a sink for it and the core never learns what is inside. The
constant is the reservation, not a mechanism.

Kinds need that discipline more than request types do, because the two degrade
differently: an unknown type always draws `E_TYPE`, but an unknown kind draws
`E_KIND` only when no sink claims it -- so two projects that numbered different
payloads alike would **not** be refused, and the bytes would reach a sink that
went on to parse them as something else. A host tool is expected to read
identify's `app=` key before it sends anything from the application range.

Request types are **not** split: `1`-`127`, `0x80` the reply flag, all
dispatched inside `opl_link.c`, with no hook for one it does not recognise. So
an application capability can be a command-page register at `0x1A00`+ or a
transfer kind at `128`+ today, but not a request type of its own -- worth
knowing before designing one that wants an answer.

`opl_sysex` is the same body, the same `pkt7` packing and the same decoder,
wrapped as `F0 7D 46 4D <symbols> F7` with no length (the `F7` ends it).

## What the wire format is

The other half, and the one a register stream actually arrives as. `opl_wire.h`
has it in full; in outline:

- two byte forms -- 2 raw bytes (opl2board: register then value, bank 0 only),
  or 3 framed ones carrying a 13-bit address, where only the first byte has
  bit 7 set and so the stream self-synchronises;
- three protocols over those two forms, differing only in what is in reach:
  ours (framed, command page, packets), opl3duoboard (the same frames, strictly
  nothing else), opl2board;
- the address space: the chip's own `0x000`-`0x1FF`, `0x200`-`0x3FF` reserved
  for a real OPL3 Duo's second chip, `0x400`-`0x17FF` reserved and unused, the
  command page at `0x1800`-`0x1BFF`, and the packet headers above from `0x1C00`;
- the command page itself in two halves: `0x1800`-`0x19FF` is
  protocol-defined -- the things the chip should have had and did not, such as
  reset, silence and a master volume, which any implementation of this protocol
  can be asked for -- while `0x1A00`-`0x1BFF` (`OPL_CMD_APP`) is reserved for
  the application: whatever belongs to one board or one product rather than to
  an OPL port, a status lamp's cadence being the example that prompted the
  split. This group defines nothing there and never will; the integrator does,
  and the owner of the port dispatches both halves. An address nobody
  implements is ignored and counted either way, so a sender that reaches for an
  application register costs nothing where the firmware has none.

`opl_wire.c` is the decoder for all three. It has no clock, no file-scope
state, no buffer and nowhere to put what it decodes: bytes in as they arrive,
register writes out through the caller's sink, and everything it remembers
between calls in an `opl_wire_t` the caller owns. A half-written frame is
dropped when the *caller* says the line has been quiet too long
(`opl_wire_gap`), because how long that is belongs to the link and not to the
format.

## What is still not here

A working port is this group plus a policy, and the policy is the consumer's.
Everything unportable is left to it: when the port is listening and when it is
not, the queue that carries the writes to whatever owns the chip, the frame
guard's clock, any session switches, handing the line back to a console where
the port is shared with one, and the operating system, if there is one.

`stream/pkt7.[ch]` is a third piece, and it stayed put deliberately:
8-to-7 packing and CRC-16/CCITT-FALSE are generic (MIDI SysEx needs them as
much as our port does), so they live where other code can reach them rather
than being pulled in here. `oplport` depends on it; that is the one in-repo
dependency.

## Depends on exactly this

- `<stdint.h>`, `<stdbool.h>`, `<stddef.h>`, `<string.h>`.
- `stream/pkt7.[ch]` -- the only in-tree dependency, and a deliberate one.
- No `fmopl`, no `fmmidi`, no chip and no synth. Bank images are carried as
  opaque bytes to a caller-supplied sink; what an `"FMBK"` image means is
  `fmmidi`'s business.
- No HAL, no RTOS, no board header. Where two links run on two tasks, the
  caller installs a mutex through `opl_link_set_lock()` -- two function
  pointers, no RTOS type crosses the boundary.

Build-time configuration: **five macros, all `OPLPORT_*`, all defaulted in this
group's own headers**. Nothing here reads an application's macros or an `FM_*` one, which
is the point -- a project that drops this directory in has never heard of them,
and `-c oplport/*.c` with no `-D` at all gives it a whole working port.

| macro | default | read by | effect |
| --- | --- | --- | --- |
| `OPLPORT_WIRE` | 1 | `opl_wire.c` | 0 compiles the file to nothing |
| `OPLPORT_LINK` | 1 | `opl_link.c`, `opl_wire.c` | 0 compiles the file to nothing (and the wire then drops packet bodies without reaching for it) |
| `OPLPORT_SYSEX` | 1 | `opl_sysex.c` | 0 compiles the file to nothing |
| `OPLPORT_DEVICE` | 0 | `opl_sysex.c` | the Identity Reply's member code: 1 a device build, 0 a full one |
| `OPLPORT_CHIP` | 3 | `opl_sysex.c` | the Identity Reply's chip byte: 3 an OPL3, 2 an OPL2 |

The first three are "is this part in". The last two are not switches at all but
the two build facts an identity reply has to state; they are built facts, not
behaviour, and a consumer whose build is neither says so on the command line or
trims the reply.

An integrator with build knobs of its own maps them onto these on the command
line (`-DOPLPORT_WIRE=$(MY_KNOB)` and so on); nothing in this tree reads any
macro but its own.

## Integration contract

The caller owns the state and drives everything.

```c
static const opl_link_sink_t k_sinks[] = { { OPL_LINK_KIND_BANK, bank_begin, bank_feed, bank_end, bank_abort } };
static const opl_link_ops_t k_ops = { my_say, my_identity, my_status, k_sinks, 1, my_diag };
static opl_link_t s_link;        /* the caller allocates it: ~720 bytes on the host */

opl_link_init(&s_link, &k_ops);  /* ops must outlive the link */
```

`opl_link_ops_t` is what the owner of the port provides: `say` sends an encoded
reply and must **never block** (on this board it drops instead);
`identity`, `status` and `diag` each write one line of text; `sinks` say where
each kind of transfer goes. Any of the text callbacks may be NULL -- a request
with no answer gets an empty line.

On the OPL port the decoder is `opl_wire.c`, and it is driven the same way --
the caller allocates it, feeds it, and owns the clock:

```c
static bool wrote(void *ctx, uint16_t reg, uint8_t val);  /* true: stop here */
static const opl_wire_sink_t k_sink = { NULL, wrote };
static opl_wire_t s_wire;        /* the caller allocates it: 40 bytes on the host, 24 on ARM */

opl_wire_init(&s_wire, OPL_PROTO_NATIVE, &k_sink, &s_link);  /* link may be NULL */
k = opl_wire_feed(&s_wire, buf, n);  /* how many bytes were the stream's */
opl_wire_gap(&s_wire);           /* the caller's frame guard fired */
```

`opl_wire_feed` returns short of `n` only when the sink asked it to stop, which
is how a command that hands the line back to a console (`OPL_CMD_PARK`) says
exactly where the stream ended. Whether any address means that is the sink's
policy, never the wire's.

The link's own decoder side is fed from whatever reads the wire (`opl_wire.c`
for the OPL port, `opl_sysex.c` for USB-MIDI), from that link's task and no
other:

```c
opl_link_start(&s_link);              /* a header was read; symbols follow */
opl_link_sym(&s_link, sym);           /* each body symbol */
opl_link_done(&s_link);               /* the body ended normally */
opl_link_cut(&s_link);                /* it ended early (a start byte, the frame guard) */
opl_link_malformed(&s_link);          /* a header no sender could have written */
opl_link_reset(&s_link);              /* arming: drop the packet, abort the transfer */
```

`opl_link_encode()` is the other direction, for a sender: header plus packed
body into a caller-supplied buffer.

Two pieces of state are **not** caller-owned, and you should know which --
`opl_wire.c` is not one of them, having no file-scope state at all (measured:
its `bss` is 0 below, on the host and on ARM alike):

- `opl_link.c` keeps one file-scope transfer owner, because the sinks are the
  *device's* and not a port's. One transfer at a time, device-wide; the most
  recent `BEGIN` wins and aborts the other port's, whose next `DATA` or `END`
  then finds `E_BUSY`. That is what stops an abandoned transfer on one port
  from locking the other out, and it is why there is a lock hook at all.
- `opl_sysex.c` is a singleton: one static link, one static reply buffer, ~1072
  bytes of bss. `opl_sysex_init(ops, put)` installs the caller's ops and a
  `put` for one USB-MIDI event packet at a time; `opl_sysex_usb(pkt)` takes a
  packet from the PC and says whether it was ours; `opl_sysex_pump()` sends
  what of a reply now fits. It runs on the USB task alone. A reply nobody
  collects waits in that buffer, and a reply due while one waits is dropped --
  nothing here ever waits for the PC.

## Measured code size

Host x86-64, gcc 13.3, `-Os`, with no `-D` at all (`size`, bytes). Indicative of relative weight,
not ARM truth.

| translation unit | text | data | bss |
| --- | --- | --- | --- |
| `opl_wire.c` | 791 | 0 | 0 |
| `opl_link.c` | 2618 | 0 | 24 |
| `opl_sysex.c` | 1668 | 1 | 1072 |
| total | 5077 | 1 | 1096 |
| `stream/pkt7.c` (not in this group) | 364 | 0 | 0 |

`opl_wire.c` has no state of its own: every byte it remembers is in the caller's
`opl_wire_t`, 40 bytes on the host and 24 on ARM (`-fshort-enums` there).
`opl_link.c`'s 24 bytes of bss are the device-wide transfer owner and the lock
hooks. `opl_sysex.c`'s 1072 are its static link and reply buffer. RAM otherwise
is one `opl_link_t` per port, which the caller allocates: 720 bytes on the
host, most of it the reply text, reply body and encoded wire buffers sized by
`OPL_LINK_REPLY_MAX`.

`OPLPORT_CHIP=2` (an OPL2 build) changes one byte of a reply and nothing
measurable. Set `OPLPORT_WIRE`, `OPLPORT_LINK` and `OPLPORT_SYSEX` to 0 and the
three units compile to 32 bytes of text and nothing else, which is how a board
with no OPL port pays nothing.

## Building it standalone

```sh
gcc -Os -I oplport -I stream -c oplport/*.c
```

Two `-I` paths, no `-D`, and that is the whole of it.
