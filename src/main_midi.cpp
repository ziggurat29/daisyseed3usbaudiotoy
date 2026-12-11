// ds3usbaudiotoy -- slice 4: a General MIDI FM synth on a USB-MIDI port.
//
// The board enumerates as a USB-MIDI device (libDaisy's) and plays what
// arrives on it through the FM core's synth. An instrument bank (.fmb) can be
// sent over the same port as System Exclusive, and 'identify' and 'status'
// are answered there (tools/midisend.py).
//
// This file is the board's half: libDaisy, the contexts, and the conversions
// between them. The synth and the port's policy are in midi_dev.c.
//
//   USB interrupt    libDaisy parses bytes into MidiEvents, into its queue
//   main loop        events -> midi_dev_in(); midi_dev_out() -> the host
//   audio interrupt  play, answer, render -> midi_dev_render()
//
// MIDI goes through libDaisy's own MIDI layer (MidiUsbHandler) on purpose:
// part of this testbed's job is to find out how far that gets. The FM core
// speaks USB-MIDI event packets, libDaisy hands over parsed events, so each
// event is put back into packets here.
#include "daisy_seed.h"

#include "fm_opl.h"
#include "midi_dev.h"
#include "out_ctl.h"

// libDaisy has no way to ask whether a host is there. The USB device
// library's own handle does, so we look at it directly.
#include "usbd_def.h"
extern "C" USBD_HandleTypeDef hUsbDeviceFS;

using namespace daisy;

static DaisySeed      hw;
static MidiUsbHandler midi;
static uint32_t       s_budget; // CPU cycles in one audio block period

static void CycleCounterInit()
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->LAR = 0xC5ACCE55; // Cortex-M7: unlock the DWT
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

// Above 0 dB the volume can push a sample past full scale.
static inline float Clip(float v)
{
    return v > 1.f ? 1.f : v < -1.f ? -1.f : v;
}

// Audio interrupt, once per block.
static void AudioCallback(AudioHandle::InputBuffer  in,
                          AudioHandle::OutputBuffer out,
                          size_t                    size)
{
    static int16_t buf[2 * FM_BLOCK_MAX]; // interleaved L/R
    uint32_t       t0 = DWT->CYCCNT;

    (void)in;
    for(size_t done = 0; done < size;)
    {
        size_t n = size - done;
        if(n > FM_BLOCK_MAX)
            n = FM_BLOCK_MAX;
        midi_dev_render(buf, (unsigned)n);
        // the volume goes on here, in float, where turning the 16-bit
        // samples down costs them nothing (out_ctl.h)
        const float g = (float)out_ctl_gain_q15() * (1.f / (32768.f * 32768.f));
        for(size_t i = 0; i < n; i++)
        {
            out[0][done + i] = Clip((float)buf[2 * i] * g);
            out[1][done + i] = Clip((float)buf[2 * i + 1] * g);
        }
        done += n;
    }
    midi_dev_load(DWT->CYCCNT - t0, s_budget);
}

// A System Exclusive message, F0 to F7, as USB-MIDI event packets: code
// index 4 while more follows, 5/6/7 for the packet that ends it with one,
// two or three bytes.
static void SysExIn(const uint8_t *data, size_t len)
{
    size_t total = len + 2; // with the F0 and the F7

    for(size_t at = 0; at < total;)
    {
        size_t  left = total - at;
        size_t  k    = left > 3 ? 3 : left;
        uint8_t pkt[4]
            = {(uint8_t)(left > 3 ? 0x04 : 0x05 + (k - 1)), 0, 0, 0};

        for(size_t i = 0; i < k; i++)
        {
            size_t pos = at + i;
            pkt[1 + i] = pos == 0           ? 0xF0
                         : pos == total - 1 ? 0xF7
                                            : data[pos - 1];
        }
        midi_dev_in(pkt);
        at += k;
    }
}

// One event from libDaisy's queue, back into the packets it came from.
static void EventIn(MidiEvent &ev)
{
    uint8_t status;

    switch(ev.type)
    {
        case NoteOff: status = 0x80; break;
        case NoteOn: status = 0x90; break;
        case PolyphonicKeyPressure: status = 0xA0; break;
        case ControlChange: status = 0xB0; break;
        case ChannelMode: status = 0xB0; break; // controllers 120..127
        case ProgramChange: status = 0xC0; break;
        case ChannelPressure: status = 0xD0; break;
        case PitchBend: status = 0xE0; break;
        case SystemCommon:
            if(ev.sc_type == SystemExclusive)
            {
                // libDaisy keeps the first SYSEX_BUFFER_LEN bytes of a
                // SysEx and delivers it as if it were whole, so one that
                // fills the buffer cannot be told from one cut short. It is
                // dropped, and counted, rather than passed on as good.
                if(ev.sysex_message_len >= SYSEX_BUFFER_LEN)
                    midi_dev_note_cut();
                else
                    SysExIn(ev.sysex_data, ev.sysex_message_len);
            }
            return;
        default: return; // realtime and the rest: nothing here wants them
    }

    bool    one = ev.type == ProgramChange || ev.type == ChannelPressure;
    uint8_t pkt[4]
        = {(uint8_t)(status >> 4),
           (uint8_t)(status | (ev.channel & 0x0F)),
           ev.data[0],
           one ? (uint8_t)0 : ev.data[1]};
    midi_dev_in(pkt);
}

// Main loop: move reply packets from the device to the host. libDaisy sends
// whole MIDI messages, so the packets are put back together into one first.
static void PumpReplies(bool connected)
{
    static uint8_t msg[512];
    static size_t  len;
    uint8_t        pkt[4];

    if(!connected)
    {
        len = 0;
        return;
    }
    while(midi_dev_out(pkt))
    {
        unsigned cin = pkt[0] & 0x0F;
        size_t   k   = cin == 0x5 ? 1 : cin == 0x6 ? 2 : 3;

        if(len + k > sizeof msg)
            len = 0; // cannot be one of ours: start again
        for(size_t i = 0; i < k; i++)
            msg[len++] = pkt[1 + i];
        if(cin != 0x4)
        {
            midi.SendMessage(msg, len);
            len = 0;
        }
    }
}

int main(void)
{
    hw.Init();
    CycleCounterInit();

    s_budget = (uint32_t)((float)System::GetSysClkFreq()
                          * (float)hw.AudioBlockSize() / hw.AudioSampleRate());

    midi_dev_init((uint32_t)hw.AudioSampleRate() << 8);

    MidiUsbHandler::Config cfg;
    cfg.transport_config.periph = MidiUsbTransport::Config::INTERNAL;
    // A send is refused while the last is in flight, and libDaisy reports
    // nothing back: all there is to ask for is that it keeps trying. 255
    // tries, 100 us apart, is long enough for the longest reply to go.
    cfg.transport_config.tx_retry_count = 255;
    midi.Init(cfg);
    midi.StartReceive();

    hw.StartAudio(AudioCallback);

    bool     was_connected = false;
    uint32_t seen_rx       = 0;
    uint32_t active_until  = 0;

    for(;;)
    {
        uint32_t now       = System::GetNow();
        bool     connected = hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED;

        // The host went away (unplugged, suspended): do not leave its last
        // notes droning.
        if(was_connected && !connected)
            midi_dev_hush();
        was_connected = connected;

        midi.Listen();
        while(midi.HasEvents())
        {
            MidiEvent ev = midi.PopEvent();
            EventIn(ev);
        }
        PumpReplies(connected);

        // LED: off with no host, a slow blink when idle, a fast one while
        // MIDI is arriving.
        midi_dev_stats_t st;
        midi_dev_stats(&st);
        if(st.rx != seen_rx)
        {
            seen_rx      = st.rx;
            active_until = now + 250;
        }
        bool active = (int32_t)(active_until - now) > 0;
        hw.SetLed(connected && ((now / (active ? 62u : 500u)) & 1u));
    }
}
