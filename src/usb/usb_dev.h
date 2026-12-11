// The composite USB device on the Seed's USB-C port, built on TinyUSB.
//
// This directory (src/usb) is the whole USB layer and knows nothing about
// the synth:
//
//   tusb_config.h      how TinyUSB is compiled (which classes, buffer sizes)
//   usb_descriptors.c  what the device tells the host it is
//   usb_dev.c          the board: pins, clock, interrupt, start-up
//
// The application talks to the ports through TinyUSB's own API ("tusb.h":
// tud_cdc_n_read(), tud_midi_packet_read(), ...), using the port numbers
// below. All of that API, and every tud_*_cb() callback, belongs to the main
// loop: nothing here may be called from the audio interrupt.
#ifndef USB_DEV_H_
#define USB_DEV_H_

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
    USB_CDC_CONSOLE = 1, // text for a person: banner, later statistics
};

// Set up the port and start the stack. Call once, after the board's own
// initialisation (it relies on the clocks libDaisy sets up). From then on
// the main loop must keep calling tud_task().
void usb_dev_init(void);

#ifdef __cplusplus
}
#endif

#endif // USB_DEV_H_
