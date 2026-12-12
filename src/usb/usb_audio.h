// The sound card: PCM the host plays to the board over USB.
//
// To the host this is an ordinary USB loudspeaker (USB Audio Class 1): 48 kHz,
// stereo, 16 bit, with one volume slider and a mute. What arrives is handed
// to the audio interrupt, which mixes it with the synths.
//
// The one hard part is that there are two clocks. The host sends samples at
// the rate of *its* clock (one packet per millisecond of USB time); the
// converter plays them at the rate of the board's crystal. Both say 48 kHz
// and neither is exact, so over minutes one side gets ahead. USB's answer is
// the feedback endpoint: the device keeps telling the host how many samples
// per millisecond it is really using, and the host sends that many. This
// device is the kind called "asynchronous": its own clock is the master.
//
// In between sits a FIFO, and the feedback is worked out from how full it is
// (TinyUSB does that; usb_audio.c only names the level to aim for):
//
//   USB interrupt    a packet arrives: TinyUSB puts it in the FIFO and
//                    recomputes the feedback from the level
//   audio interrupt  usb_audio_render() takes one block out
//   main loop        the control requests (volume, mute, start, stop)
//
// The FIFO's level is the delay PCM has on its way through, about
// USB_AUDIO_FIFO_TARGET bytes' worth.
#ifndef USB_AUDIO_H_
#define USB_AUDIO_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The parts the audio function is described as being made of. The host
// addresses a control request (volume, mute) to one of them by this number,
// so the descriptors and the request handlers have to agree on them:
//
//   [1 USB stream in] --> [2 feature unit: volume, mute] --> [3 loudspeaker]
enum
{
    USB_AUDIO_ENT_INPUT   = 1,
    USB_AUDIO_ENT_FEATURE = 2,
    USB_AUDIO_ENT_OUTPUT  = 3,
};

// Audio interrupt: the next n stereo frames (interleaved L/R) of what the
// host is playing, with the host's volume and mute applied; silence when it
// is playing nothing. This is the one call in the USB layer that belongs to
// the audio interrupt.
void usb_audio_render(int16_t *out, unsigned n);

// Main loop: the bus has gone (unplugged, suspended), and with it any stream
// that was open.
void usb_audio_bus_gone(void);

typedef struct
{
    bool     streaming; // the host has the stream open
    bool     playing;   // the FIFO is being played from
    uint16_t level;     // bytes in the FIFO at the last block
    uint16_t lo, hi;    // its lowest and highest while playing, since last asked
    uint32_t starts;    // times playing began (once per stream, plus re-starts)
    uint32_t underruns; // times the FIFO ran dry in mid-stream
    int16_t  volume_db; // the host's slider, dB (0 = full)
    bool     mute;
} usb_audio_stats_t;

// Main loop. Reading them starts lo and hi afresh.
void usb_audio_stats(usb_audio_stats_t *s);

// Main loop. A number that goes up each time the host opens or closes the
// stream or sets the volume or mute: "has anything happened since I looked".
uint32_t usb_audio_changes(void);

#ifdef __cplusplus
}
#endif

#endif // USB_AUDIO_H_
