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
//
// It is also a line input the host records from, in the same format: what
// the converter's input hears. The same two clocks, the other way round and
// simpler to settle: the device sends the samples it has, so each packet
// carries 47, 48 or 49 frames as needed, and the host takes what comes.
// Again a FIFO in between (TinyUSB picks the packet sizes from its level):
//
//   audio interrupt  usb_audio_capture() puts one block in
//   USB interrupt    a packet has gone: TinyUSB takes the next from the FIFO
//   main loop        start, stop
//
// The two streams are independent: the host opens and closes each alone.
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
//   [4 line input] --> [5 USB stream out]
enum
{
    USB_AUDIO_ENT_INPUT   = 1,
    USB_AUDIO_ENT_FEATURE = 2,
    USB_AUDIO_ENT_OUTPUT  = 3,
    USB_AUDIO_ENT_LINE_IN = 4,
    USB_AUDIO_ENT_REC_OUT = 5,
};

// The two streaming interfaces' numbers. The host names one of them when it
// opens or closes a stream; usb_descriptors.c checks they are the numbers it
// gives out.
enum
{
    USB_AUDIO_ITF_PLAY = 7,
    USB_AUDIO_ITF_REC  = 8,
};

// Audio interrupt: the next n stereo frames (interleaved L/R) of what the
// host is playing, with the host's volume and mute applied; silence when it
// is playing nothing. This and usb_audio_capture() are the two calls in the
// USB layer that belong to the audio interrupt.
void usb_audio_render(int16_t *out, unsigned n);

// Audio interrupt: n frames from the converter's input, left and right, for
// the host to record. Dropped unless the host has the recording stream open.
void usb_audio_capture(const float *left, const float *right, unsigned n);

// Main loop: the bus has gone (unplugged, suspended), and with it any stream
// that was open.
void usb_audio_bus_gone(void);

typedef struct
{
    bool     streaming; // the host has the playback stream open
    bool     playing;   // the FIFO is being played from
    uint16_t level;     // bytes in the FIFO at the last block
    uint16_t lo, hi;    // its lowest and highest while playing, since last asked
    uint32_t starts;    // times playing began (once per stream, plus re-starts)
    uint32_t underruns; // times the FIFO ran dry in mid-stream
    int16_t  volume_db; // the host's slider, dB (0 = full)
    bool     mute;

    bool     rec_streaming; // the host has the recording stream open
    uint16_t rec_level;     // bytes in the recording FIFO at the last block
    uint16_t rec_lo, rec_hi; // its lowest and highest, since last asked
    uint32_t rec_overruns;  // blocks dropped because the FIFO was full
    uint32_t rec_empty;     // packets sent empty because the FIFO had too
                            // little (the first of every stream is one)
    uint16_t rec_peak;      // largest sample sent since last asked, 0..32767
} usb_audio_stats_t;

// Main loop. Reading them starts the lo, hi and peak figures afresh.
void usb_audio_stats(usb_audio_stats_t *s);

// Main loop. A number that goes up each time the host opens or closes a
// stream or sets the volume or mute: "has anything happened since I looked".
uint32_t usb_audio_changes(void);

#ifdef __cplusplus
}
#endif

#endif // USB_AUDIO_H_
