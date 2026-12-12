// ds3usbaudiotoy, USB=all -- composite slice 4: both synths and a sound card
// that plays and records.
//
// The board appears to the host as one USB device with four functions at
// once: two serial ports (the OPL port and a console), a USB-MIDI port and
// a sound card. That is more than libDaisy's USB device can be, so this
// build uses TinyUSB instead; src/usb is all of it (start at usb_dev.h).
//
// Behind the OPL port is the bare OPL3 of the USB=cdc build (opl_dev.c), and
// behind the MIDI port the General MIDI synth of the USB=midi build
// (midi_dev.c): two separate chips, each with its own port. What the host
// plays to the sound card (usb/usb_audio.c) is a third source. All three are
// mixed into the one output, and none knows about the others. The other way,
// what the converter's input hears goes to the host as the sound card's
// line input; it is not mixed with anything. The console
// greets, and reports on the sound card when a key is pressed or the host
// changes something about it.
//
// Two contexts:
//
//   main loop        TinyUSB (tud_task), and every byte to and from a port:
//                    opl_dev_rx/_tx, midi_dev_in/_out, the hushes, the LED
//   audio interrupt  decode, apply, render and mix: opl_dev_render,
//                    midi_dev_render, usb_audio_render; usb_audio_capture
//
// TinyUSB's interrupt does no more than queue events for tud_task, so none
// of this firmware's code runs in it. That is a change for the OPL port:
// in the USB=cdc build its bytes arrive in the USB interrupt, here in the
// main loop. Either way one context feeds opl_dev_rx, which is all it asks.
// (The sound card's samples do move in TinyUSB's interrupt, from the USB
// core into a FIFO: usb_audio.h.)
#include "daisy_seed.h"

#include "fm_opl.h"
#include "midi_dev.h"
#include "opl_dev.h"
#include "out_ctl.h"
#include "tusb.h"
#include "usb_audio.h"
#include "usb_dev.h"

using namespace daisy;

static DaisySeed hw;
static uint32_t  s_budget; // CPU cycles in one audio block period

static void CycleCounterInit()
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->LAR = 0xC5ACCE55; // Cortex-M7: unlock the DWT
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

// Three full-scale sources can add up to three times full scale, and above
// 0 dB the volume can push a sample further still.
static inline float Clip(float v)
{
    return v > 1.f ? 1.f : v < -1.f ? -1.f : v;
}

// Audio interrupt, once per block.
static void AudioCallback(AudioHandle::InputBuffer  in,
                          AudioHandle::OutputBuffer out,
                          size_t                    size)
{
    static int16_t opl[2 * FM_BLOCK_MAX]; // interleaved L/R
    static int16_t gm[2 * FM_BLOCK_MAX];
    static int16_t pcm[2 * FM_BLOCK_MAX];
    uint32_t       t0 = DWT->CYCCNT;

    // The input goes to the host as it comes, untouched by anything below.
    usb_audio_capture(in[0], in[1], (unsigned)size);

    for(size_t done = 0; done < size;)
    {
        size_t n = size - done;
        if(n > FM_BLOCK_MAX)
            n = FM_BLOCK_MAX;
        opl_dev_render(opl, (unsigned)n);
        midi_dev_render(gm, (unsigned)n);
        // The sound card's samples come with the host's own volume on them
        // already; the board's mono and swap apply to them as to the synths
        // (which apply them in their render).
        usb_audio_render(pcm, (unsigned)n);
        out_ctl_apply(pcm, (unsigned)n);
        // The three are simply added: each is at the level it has on its
        // own. The board's volume goes on here, in float, where turning the
        // 16-bit samples down costs them nothing (out_ctl.h).
        const float g = (float)out_ctl_gain_q15() * (1.f / (32768.f * 32768.f));
        for(size_t i = 0; i < n; i++)
        {
            out[0][done + i] = Clip(
                (float)((int32_t)opl[2 * i] + gm[2 * i] + pcm[2 * i]) * g);
            out[1][done + i] = Clip(
                (float)((int32_t)opl[2 * i + 1] + gm[2 * i + 1] + pcm[2 * i + 1])
                * g);
        }
        done += n;
    }

    // Both are told what the whole block cost, the other one included: what
    // 'cyc=' and 'und=' are for is whether the board is keeping up, and it
    // keeps up or fails as one.
    uint32_t cost = DWT->CYCCNT - t0;
    opl_dev_load(cost, s_budget);
    midi_dev_load(cost, s_budget);
}

// ---- the OPL port (the first serial port) ----

// Host to chip. TinyUSB has the bytes in the port's FIFO already; they are
// moved on to the device, which queues them for the audio interrupt.
static void OplReceive()
{
    uint8_t buf[64];

    while(tud_cdc_n_available(USB_CDC_OPL))
    {
        uint32_t n = tud_cdc_n_read(USB_CDC_OPL, buf, sizeof buf);
        opl_dev_rx(buf, n);
    }
}

// Replies to the host. Only as much is taken from the device as TinyUSB has
// room for, so nothing taken is ever dropped here.
static void OplReplies()
{
    uint8_t  buf[64];
    uint32_t room = tud_cdc_n_write_available(USB_CDC_OPL);
    bool     any  = false;

    while(room)
    {
        size_t n = opl_dev_tx(buf, room < sizeof buf ? room : sizeof buf);
        if(!n)
            break;
        tud_cdc_n_write(USB_CDC_OPL, buf, (uint32_t)n);
        room -= (uint32_t)n;
        any = true;
    }
    // Written bytes wait in the port's FIFO until a full packet has
    // gathered; flush sends what there is now.
    if(any)
        tud_cdc_n_write_flush(USB_CDC_OPL);
}

// ---- the MIDI port ----

// USB-MIDI travels as 4-byte event packets (one MIDI message, or a piece of
// a SysEx, each), which is exactly what the device takes and gives: nothing
// is parsed or rebuilt here, and a SysEx can be any length.
static void MidiReceive()
{
    uint8_t pkt[4];

    while(tud_midi_packet_read(pkt))
        midi_dev_in(pkt);
}

// Replies to the host. A packet TinyUSB has no room for is kept and offered
// again the next time round.
static void MidiReplies(bool flush)
{
    static uint8_t pkt[4];
    static bool    held;

    if(flush)
        held = false;
    for(;;)
    {
        if(!held && !midi_dev_out(pkt))
            return;
        held = !tud_midi_packet_write(pkt);
        if(held)
            return;
    }
}

// ---- the console (the second serial port) ----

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

// Text for the console, built up in a buffer: a string, or a number in
// decimal. (No printf: it would be the only use of it in the image.)
struct Line
{
    char   text[160];
    size_t len = 0;

    void Str(const char *s)
    {
        while(*s && len < sizeof text)
            text[len++] = *s++;
    }
    void Num(int32_t v)
    {
        char     digits[11];
        int      n = 0;
        uint32_t u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;

        if(v < 0)
            Str("-");
        do
            digits[n++] = (char)('0' + u % 10);
        while(u /= 10);
        while(n && len < sizeof text)
            text[len++] = digits[--n];
    }
};

// Two lines about the sound card. Playing: is the host streaming, is it being
// played, how full the FIFO is (and the least and most it has been since the
// last line, of its size), how many packets were seen not to arrive
// (usb_dev.c), and what the host's volume control says. Recording: is the
// host streaming, the FIFO likewise, blocks dropped for want of room,
// packets sent empty for want of samples, and the largest sample sent since
// the last line (32767 is full scale).
static void ConsoleStatus()
{
    usb_audio_stats_t s;
    Line              t;

    usb_audio_stats(&s);
    t.Str("pcm: stream=");
    t.Num(s.streaming);
    t.Str(" play=");
    t.Num(s.playing);
    t.Str(" fifo=");
    t.Num(s.level);
    if(s.lo <= s.hi)
    {
        t.Str(" lo=");
        t.Num(s.lo);
        t.Str(" hi=");
        t.Num(s.hi);
    }
    t.Str(" starts=");
    t.Num((int32_t)s.starts);
    t.Str(" und=");
    t.Num((int32_t)s.underruns);
    t.Str(" target=");
    t.Num(USB_AUDIO_FIFO_TARGET);
    t.Str(" size=");
    t.Num(CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ);
    t.Str(" missed=");
    t.Num((int32_t)usb_dev_iso_out_missed());
    t.Str(" vol=");
    t.Num(s.volume_db);
    t.Str("dB mute=");
    t.Num(s.mute);
    t.Str("\r\n");
    tud_cdc_n_write(USB_CDC_CONSOLE, t.text, (uint32_t)t.len);

    Line r;
    r.Str("rec: stream=");
    r.Num(s.rec_streaming);
    r.Str(" fifo=");
    r.Num(s.rec_level);
    if(s.rec_lo <= s.rec_hi)
    {
        r.Str(" lo=");
        r.Num(s.rec_lo);
        r.Str(" hi=");
        r.Num(s.rec_hi);
    }
    r.Str(" over=");
    r.Num((int32_t)s.rec_overruns);
    r.Str(" empty=");
    r.Num((int32_t)s.rec_empty);
    r.Str(" size=");
    r.Num(CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ);
    r.Str(" peak=");
    r.Num(s.rec_peak);
    r.Str("\r\n");
    tud_cdc_n_write(USB_CDC_CONSOLE, r.text, (uint32_t)r.len);
    tud_cdc_n_write_flush(USB_CDC_CONSOLE);
}

static void Console(uint32_t now)
{
    static uint32_t seen_changes;
    uint8_t         buf[64];
    bool            key = false;

    // What is typed must be read whatever it is: once the port's FIFO is
    // full the device stops accepting, and the sending program blocks. Any
    // key at all asks for a status line.
    while(tud_cdc_n_available(USB_CDC_CONSOLE))
        key |= tud_cdc_n_read(USB_CDC_CONSOLE, buf, sizeof buf) > 0;

    // They are also sent unasked when the host opens or closes a stream
    // or moves its volume or mute, to a console that is open to read it.
    uint32_t changes = usb_audio_changes();
    bool     changed = changes != seen_changes;
    seen_changes     = changes;

    if(key || (changed && tud_cdc_n_connected(USB_CDC_CONSOLE)))
        ConsoleStatus();

    if(!s_banner_due || (int32_t)(now - s_banner_at) < 0)
        return;
    s_banner_due = false;

    tud_cdc_n_write_str(USB_CDC_CONSOLE,
                        "Daisy Seed 3 USB Audio Toy -- console\r\n"
                        "any key: sound card status (also sent when\r\n"
                        "a stream opens or closes, or volume or mute change)\r\n");
    tud_cdc_n_write_flush(USB_CDC_CONSOLE);
}

int main(void)
{
    hw.Init();
    CycleCounterInit();

    s_budget = (uint32_t)((float)System::GetSysClkFreq()
                          * (float)hw.AudioBlockSize() / hw.AudioSampleRate());

    opl_dev_init((uint32_t)hw.AudioSampleRate() << 8);
    midi_dev_init((uint32_t)hw.AudioSampleRate() << 8);

    // Not hw.usb_handle.Init(): that is libDaisy's device, and it must stay
    // out of this build (see usb_dev.c).
    usb_dev_init();
    hw.StartAudio(AudioCallback);

    bool     was_ready    = false;
    bool     was_open     = false;
    uint32_t seen_opl     = 0;
    uint32_t seen_midi    = 0;
    uint32_t active_until = 0;

    for(;;)
    {
        // The whole USB stack runs in here: it handles the events the
        // interrupt queued and calls the tud_*_cb() callbacks. It returns
        // at once when there is nothing to do.
        tud_task();

        uint32_t now = System::GetNow();

        // Whoever was playing has gone: do not leave the last notes
        // droning. For MIDI that can only be the host itself going
        // (unplugged, suspended). A serial port says more: the host drops
        // DTR when the program that had the port closes it, and "connected"
        // is DTR on a live bus. Data is taken with or without DTR -- not
        // every program raises it -- so this only ever adds a hush.
        bool ready = tud_ready();
        bool open  = tud_cdc_n_connected(USB_CDC_OPL);
        if(was_ready && !ready)
        {
            midi_dev_hush();
            usb_audio_bus_gone();
        }
        if(was_open && !open)
        {
            opl_dev_hush();
            tud_cdc_n_write_clear(USB_CDC_OPL); // and what TinyUSB still held
        }

        OplReceive();
        OplReplies();
        MidiReceive();
        MidiReplies(was_ready && !ready);
        Console(now);

        was_ready = ready;
        was_open  = open;

        // LED: off until the host has configured the device, a slow blink
        // once it has, a fast one while either port is receiving.
        opl_dev_stats_t  os;
        midi_dev_stats_t ms;
        opl_dev_stats(&os);
        midi_dev_stats(&ms);
        if(os.rx != seen_opl || ms.rx != seen_midi)
        {
            seen_opl     = os.rx;
            seen_midi    = ms.rx;
            active_until = now + 250;
        }
        bool active = (int32_t)(active_until - now) > 0;
        hw.SetLed(tud_mounted() && ((now / (active ? 62u : 500u)) & 1u));
    }
}
