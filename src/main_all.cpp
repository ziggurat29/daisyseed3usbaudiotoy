// ds3usbaudiotoy, USB=all -- composite slice 1: enumerate.
//
// The board appears to the host as one USB device with three functions at
// once: two serial ports (the OPL port and a console) and a USB-MIDI port.
// That is more than libDaisy's USB device can be, so this build uses
// TinyUSB instead; src/usb is all of it (start at usb_dev.h).
//
// Nothing is behind the ports yet. Whatever arrives is counted and thrown
// away, the console says hello when it is opened, and the LED shows the
// state. The synth is connected in the next slice.
//
// One context only: there is no audio interrupt in this slice, and TinyUSB's
// interrupt does no more than queue events. Everything in this file,
// TinyUSB's callbacks included, runs in the main loop.
#include "daisy_seed.h"

#include "tusb.h"
#include "usb_dev.h"

using namespace daisy;

static DaisySeed hw;
static uint32_t  s_rx_bytes; // everything received on any port, for the LED

// The console's greeting is owed from this time on (System::GetNow()
// milliseconds); only meaningful while s_banner_due is set.
static bool     s_banner_due;
static uint32_t s_banner_at;

// How long after the port is opened the greeting is sent. Not at once:
// pyserial on Windows raises DTR and then, still inside open(), discards
// whatever has been received, so an immediate greeting is lost (measured:
// never seen with an immediate send, seen when DTR was raised by hand after
// open). The figure is a guess that works here, not a derived one.
#define BANNER_DELAY_MS 100

// Called by TinyUSB (from tud_task) when the host changes a serial port's
// control lines. DTR going high is what "a program opened the port" looks
// like from here: terminal programs and pyserial raise it on open, and
// Windows drops it when the port is closed.
extern "C" void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts)
{
    (void)rts;
    if(itf == USB_CDC_CONSOLE)
    {
        s_banner_due = dtr;
        s_banner_at  = System::GetNow() + BANNER_DELAY_MS;
    }
}

static void ConsoleBanner(uint32_t now)
{
    if(!s_banner_due || (int32_t)(now - s_banner_at) < 0)
        return;
    s_banner_due = false;

    tud_cdc_n_write_str(USB_CDC_CONSOLE,
                        "Daisy Seed 3 USB Audio Toy -- console\r\n");
    // Written bytes wait in the port's FIFO until a full packet has
    // gathered; flush sends what there is now.
    tud_cdc_n_write_flush(USB_CDC_CONSOLE);
}

// Take whatever the host sent and drop it. The ports must be read even with
// nothing to do with the data: once a port's FIFO is full the device stops
// accepting, and the sending program blocks.
static void DrainPorts()
{
    uint8_t buf[64];

    for(uint8_t itf = 0; itf < CFG_TUD_CDC; itf++)
    {
        while(tud_cdc_n_available(itf))
            s_rx_bytes += tud_cdc_n_read(itf, buf, sizeof buf);
    }

    // USB-MIDI travels as 4-byte packets (one MIDI message, or a piece of a
    // SysEx, each).
    while(tud_midi_packet_read(buf))
        s_rx_bytes += 4;
}

int main(void)
{
    hw.Init();

    // Not hw.usb_handle.Init(): that is libDaisy's device, and it must stay
    // out of this build (see usb_dev.c).
    usb_dev_init();

    uint32_t seen_rx      = 0;
    uint32_t active_until = 0;

    for(;;)
    {
        // The whole USB stack runs in here: it handles the events the
        // interrupt queued and calls the tud_*_cb() callbacks. It returns
        // at once when there is nothing to do.
        tud_task();

        DrainPorts();

        // LED: off until the host has configured the device, a slow blink
        // once it has, a fast one for a moment after any byte arrives.
        uint32_t now = System::GetNow();
        ConsoleBanner(now);
        if(s_rx_bytes != seen_rx)
        {
            seen_rx      = s_rx_bytes;
            active_until = now + 250;
        }
        bool active = (int32_t)(active_until - now) > 0;
        hw.SetLed(tud_mounted() && ((now / (active ? 62u : 500u)) & 1u));
    }
}
