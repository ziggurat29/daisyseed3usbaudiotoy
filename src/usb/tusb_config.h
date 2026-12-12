// TinyUSB build configuration for the Daisy Seed's USB-C port.
//
// TinyUSB has no configure step: every source file of the stack includes a
// header called tusb_config.h, found on the include path, and compiles
// itself to suit. This is that header. What the device *looks like* to a host
// (interfaces, endpoints, names) is not here but in usb_descriptors.c; the
// two must agree on which classes exist and how many of each.
#ifndef TUSB_CONFIG_H_
#define TUSB_CONFIG_H_

#ifdef __cplusplus
extern "C"
{
#endif

// ---- the chip and the environment -----------------------------------------

// Selects the port: for an STM32H7 that is Synopsys' "dwc2" USB core
// (3rdpty/tinyusb/src/portable/synopsys/dwc2).
#define CFG_TUSB_MCU OPT_MCU_STM32H7

// No RTOS. The interrupt handler only queues events; everything else, all
// the class callbacks included, runs inside tud_task(), which the main loop
// must call again and again. So "TinyUSB context" here means the main loop.
#define CFG_TUSB_OS OPT_OS_NONE

// 0 = no log output. (1..3 print through a function the application would
// have to supply.)
#define CFG_TUSB_DEBUG 0

// This is a device (not a host), and a full-speed one: 12 Mbit/s is all the
// chip's built-in transceiver can do. High speed would need an external
// "ULPI" transceiver, which the Seed does not have on this port.
#define CFG_TUD_ENABLED 1
#define CFG_TUD_MAX_SPEED OPT_MODE_FULL_SPEED

// Where the stack's transfer buffers go, and how they are aligned. Nothing
// special is needed: TinyUSB's dwc2 port copies to and from the core's FIFO
// by CPU by default (CFG_TUD_DWC2_DMA_ENABLE is 0), so there are no DMA or
// data-cache rules for the buffers to obey.
#define CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_ALIGN __attribute__((aligned(4)))

// ---- the device -----------------------------------------------------------

// Packet size of endpoint 0, the control endpoint every device has. 64 bytes
// is the most full speed allows.
#define CFG_TUD_ENDPOINT0_SIZE 64

// How many of each class. Must match the descriptors:
//   2 x CDC   virtual serial ports: the OPL port and the console
//   1 x MIDI  a USB-MIDI port
//   1 x AUDIO a sound card the host plays to and records from (usb_audio.h)
// Each class left out here is simply not compiled.
#define CFG_TUD_CDC 2
#define CFG_TUD_MIDI 1
#define CFG_TUD_AUDIO 1

// Bytes of software FIFO between each endpoint and the application, per
// port and per direction. A bulk packet at full speed is 64 bytes, so these
// hold four packets. They are first guesses; slice 2 sizes them against the
// real traffic.
#define CFG_TUD_CDC_RX_BUFSIZE 256
#define CFG_TUD_CDC_TX_BUFSIZE 256
#define CFG_TUD_MIDI_RX_BUFSIZE 256
#define CFG_TUD_MIDI_TX_BUFSIZE 256

// ---- the sound card -------------------------------------------------------

// The one format offered: what the converter runs at, so nothing has to be
// resampled. A frame is one sample for each channel.
#define USB_AUDIO_RATE 48000
#define USB_AUDIO_CHANNELS 2
#define USB_AUDIO_SAMPLE_BYTES 2
#define USB_AUDIO_FRAME_BYTES (USB_AUDIO_CHANNELS * USB_AUDIO_SAMPLE_BYTES)

// Playback (host to device: an OUT endpoint), with a feedback endpoint
// beside it to tell the host the rate samples are really used at; and
// recording (device to host: an IN endpoint).
#define CFG_TUD_AUDIO_ENABLE_EP_OUT 1
#define CFG_TUD_AUDIO_ENABLE_FEEDBACK_EP 1
#define CFG_TUD_AUDIO_ENABLE_EP_IN 1

// The largest packet the host may send, in bytes. Nominally a packet is one
// millisecond, 48 frames; the feedback lets the host stretch that by one
// frame when the device is running fast, hence 49 (TUD_AUDIO_EP_SIZE adds
// the one). 196 bytes.
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX \
    TUD_AUDIO_EP_SIZE(false, USB_AUDIO_RATE, USB_AUDIO_SAMPLE_BYTES, USB_AUDIO_CHANNELS)

// The FIFO between the USB interrupt and the audio interrupt: eight packets,
// and the level the feedback steers it to: 4 ms. The level is the delay
// added to PCM, so it wants to be small; but packets arrive on the host's
// millisecond and blocks leave on the board's, so the level swings by a
// packet either way all the time, and it must neither run dry nor fill up.
// TinyUSB asks for at least four packets of FIFO for this way of working.
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ (8 * CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX)
#define USB_AUDIO_FIFO_TARGET (4 * (USB_AUDIO_RATE / 1000) * USB_AUDIO_FRAME_BYTES)

// Recording is the same the other way round. The largest packet the device
// may send is again 49 frames: TinyUSB sends 47, 48 or 49 a millisecond,
// whichever brings its FIFO back toward half full (its "flow control", on
// unless turned off). That FIFO sits between the audio interrupt, which
// fills it a block at a time, and the USB interrupt; eight packets again,
// so the level aimed for, and the delay added to what is recorded, is 4 ms.
#define CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX \
    TUD_AUDIO_EP_SIZE(false, USB_AUDIO_RATE, USB_AUDIO_SAMPLE_BYTES, USB_AUDIO_CHANNELS)
#define CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ (8 * CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX)

#ifdef __cplusplus
}
#endif

#endif // TUSB_CONFIG_H_
