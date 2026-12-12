// The composite USB device on the Seed's USB-C port, built on TinyUSB.
//
// This directory (src/usb) is the whole USB layer and knows nothing about
// the synth:
//
//   tusb_config.h      how TinyUSB is compiled (which classes, buffer sizes)
//   usb_descriptors.c  what the device tells the host it is
//   usb_dev.c          the board: pins, clock, interrupt, start-up
//   usb_audio.c        the sound card: PCM from the host, its volume
//
// The application talks to the ports through TinyUSB's own API ("tusb.h":
// tud_cdc_n_read(), tud_midi_packet_read(), ...), using the port numbers
// below. All of that API, and every tud_*_cb() callback, belongs to the main
// loop: nothing here may be called from the audio interrupt, with the one
// exception of usb_audio_render() (usb_audio.h).
#ifndef USB_DEV_H_
#define USB_DEV_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The two serial ports, as TinyUSB numbers them: the 'itf' argument of the
// tud_cdc_n_*() functions. The order is the order they appear in the
// configuration descriptor.
enum
{
    USB_CDC_OPL     = 0, // the OPL port protocol (and DOSBox-X)
    USB_CDC_CONSOLE = 1, // text for a person: banner, statistics
};

// Set up the port and start the stack. Call once, after the board's own
// initialisation (it relies on the clocks libDaisy sets up). From then on
// the main loop must keep calling tud_task().
void usb_dev_init(void);

// Missed isochronous OUT packets (usb_dev.c says what that is and why it
// needs watching). Main loop.
//
// Watch while a stream is open, and not otherwise: an endpoint that is
// enabled but not being sent to "misses" every frame.
void usb_dev_iso_out_watch(bool on);

// To be told of every packet that does arrive. USB interrupt.
void usb_dev_iso_out_arrived(void);

// Misses counted in the middle of a stream, since start-up.
uint32_t usb_dev_iso_out_missed(void);

#ifdef __cplusplus
}
#endif

#endif // USB_DEV_H_
