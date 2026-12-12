// The sound card's device side: see usb_audio.h for what it is and where the
// three contexts meet. What the host is told about it (the descriptors) is in
// usb_descriptors.c.
#include <math.h>
#include <string.h>

#include "tusb.h"
#include "usb_audio.h"
#include "usb_dev.h"

// ---- volume and mute (main loop) ------------------------------------------

// The slider's range. The audio class counts volume in 1/256 dB, signed;
// 0 dB is "as sent". Windows spreads its 0..100 slider over whatever range
// the device states. There is no boost: the mix has little headroom to give.
#define VOL_UNIT 256
#define VOL_MIN_DB (-60)
#define VOL_MAX_DB 0
#define VOL_STEP_DB 1

static int16_t s_volume; // 1/256 dB, as the host set it
static uint8_t s_mute;

// Volume and mute as one gain in Q15 (32768 = 0 dB, 0 = silent). Written in
// the main loop, read in the audio interrupt: one word, so it is always
// either the old value or the new.
static volatile uint32_t s_gain_q15 = 32768;

static void GainUpdate(void)
{
    float db = (float)s_volume / VOL_UNIT;

    if(s_mute || db <= VOL_MIN_DB)
        s_gain_q15 = 0; // the bottom of the slider is off, not merely quiet
    else if(db >= 0.f)
        s_gain_q15 = 32768;
    else
        s_gain_q15 = (uint32_t)(32768.f * powf(10.f, db / 20.f) + .5f);
}

// ---- the stream (audio interrupt) -----------------------------------------

// Set by the host opening and closing the stream (main loop).
static volatile bool s_streaming;

// Whether the FIFO is being played from. Playing does not begin with the
// first packet but when the FIFO has reached the level the feedback aims
// for; starting on an almost empty FIFO would run it dry at the first
// hiccup, and then again and again.
static volatile bool s_playing;

static volatile uint16_t s_level;
static volatile uint16_t s_lo = 0xFFFF;
static volatile uint16_t s_hi;
static volatile uint32_t s_starts;
static volatile uint32_t s_underruns;

// The FIFO ran dry with the stream open. It only counts as an underrun if
// the same stream then picks up again: TinyUSB empties the FIFO a moment
// before this file hears that the host closed the stream, and that is not a
// fault.
static volatile bool s_dry;

// A packet has arrived and is in the FIFO. USB interrupt.
bool tud_audio_rx_done_isr(uint8_t rhport, uint16_t n_bytes_received, uint8_t func_id,
                           uint8_t ep_out, uint8_t cur_alt_setting)
{
    (void)rhport;
    (void)n_bytes_received;
    (void)func_id;
    (void)ep_out;
    (void)cur_alt_setting;
    usb_dev_iso_out_arrived(); // for the count of missed packets: usb_dev.c
    return true;
}

void usb_audio_render(int16_t *out, unsigned n)
{
    unsigned want = n * USB_AUDIO_FRAME_BYTES;
    // TinyUSB's FIFO is made for exactly this: one side writing (the USB
    // interrupt) and one reading (here), with no lock between them. This
    // interrupt is the more urgent of the two, so it can cut in on a write;
    // it then sees the FIFO as it was before that write.
    unsigned have = tud_audio_available();
    unsigned got  = 0;

    s_level = (uint16_t)have;

    if(!s_playing && have >= (s_streaming ? USB_AUDIO_FIFO_TARGET : 1u))
    {
        // (with the stream closed there is nothing more to wait for: what
        // is left is played out)
        s_playing = true;
        s_starts++;
        if(s_dry)
            s_underruns++;
        s_dry = false;
    }
    if(s_playing)
    {
        if(have < s_lo)
            s_lo = (uint16_t)have;
        if(have > s_hi)
            s_hi = (uint16_t)have;

        if(have >= want)
        {
            got = tud_audio_read(out, (uint16_t)want);
        }
        else
        {
            // Ran dry: play what there is and stop, to fill up again. With
            // the stream closed that is simply the end of it.
            have -= have % USB_AUDIO_FRAME_BYTES;
            got = tud_audio_read(out, (uint16_t)have);
            s_playing = false;
            s_dry     = s_streaming;
        }
    }
    memset((uint8_t *)out + got, 0, want - got);

    // The host's volume. Turning 16-bit samples down drops their low bits;
    // that is accepted here, it is how every simple USB loudspeaker does it.
    uint32_t g = s_gain_q15;
    if(g != 32768)
    {
        unsigned count = got / USB_AUDIO_SAMPLE_BYTES;
        for(unsigned i = 0; i < count; i++)
            out[i] = (int16_t)(((int32_t)out[i] * (int32_t)g) >> 15);
    }
}

// Counts what the host does to the stream and the controls (main loop only).
static uint32_t s_changes;

uint32_t usb_audio_changes(void)
{
    return s_changes;
}

static void StreamIs(bool open)
{
    usb_dev_iso_out_watch(open); // missed packets: usb_dev.c
    if(s_streaming != open)
        s_changes++; // (closing is reported twice over, and counted once)
    s_streaming = open;
    s_dry       = false;
}

void usb_audio_bus_gone(void)
{
    StreamIs(false);
}

void usb_audio_stats(usb_audio_stats_t *s)
{
    s->streaming = s_streaming;
    s->playing   = s_playing;
    s->level     = s_level;
    s->lo        = s_lo;
    s->hi        = s_hi;
    s->starts    = s_starts;
    s->underruns = s_underruns;
    s->volume_db = (int16_t)(s_volume / VOL_UNIT);
    s->mute      = s_mute != 0;
    // (the audio interrupt may put a value in between these two and lose
    // it to the reset: the figures are for a person to look at)
    s_lo = 0xFFFF;
    s_hi = 0;
}

// ---- TinyUSB's callbacks (main loop, from tud_task) ------------------------

// The host opens the stream by selecting the streaming interface's
// "alternate setting 1", the one that has the endpoints, and closes it by
// going back to setting 0, which has none. Windows does so when a program
// starts playing and a few seconds after the last one stops; in between it
// sends silence.
bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const *request)
{
    (void)rhport;
    StreamIs(tu_u16_low(request->wValue) != 0);
    return true;
}

// Called as the endpoints are closed, before the setting changes. TinyUSB
// has emptied the FIFO by now.
bool tud_audio_set_itf_close_ep_cb(uint8_t rhport, tusb_control_request_t const *request)
{
    (void)rhport;
    (void)request;
    StreamIs(false);
    return true;
}

// Asked each time the stream is opened: how the feedback value is to be
// arrived at. From the FIFO's level: TinyUSB watches it as packets arrive,
// smooths it, and asks the host for a little more when it is under the
// threshold and a little less when over. Nothing has to be measured.
void tud_audio_feedback_params_cb(uint8_t func_id, uint8_t alt_itf,
                                  audio_feedback_params_t *param)
{
    (void)func_id;
    (void)alt_itf;
    param->method                    = AUDIO_FEEDBACK_METHOD_FIFO_COUNT;
    param->sample_freq               = USB_AUDIO_RATE;
    param->fifo_count.fifo_threshold = USB_AUDIO_FIFO_TARGET;
}

// A control request is addressed by three numbers: which part of the
// function (the entity), which of its controls, and which channel (0 = all
// of them together, the "master"; the only one this device has).
#define REQ_CONTROL(r) tu_u16_high((r)->wValue)
#define REQ_CHANNEL(r) tu_u16_low((r)->wValue)
#define REQ_ENTITY(r) tu_u16_high((r)->wIndex)

// The host sets a control of the feature unit. 'data' is the value it sent.
bool tud_audio_set_req_entity_cb(uint8_t rhport, tusb_control_request_t const *request,
                                 uint8_t *data)
{
    (void)rhport;
    if(REQ_ENTITY(request) != USB_AUDIO_ENT_FEATURE || REQ_CHANNEL(request) != 0
       || request->bRequest != AUDIO10_CS_REQ_SET_CUR)
        return false; // refused: the host sees a STALL

    switch(REQ_CONTROL(request))
    {
        case AUDIO10_FU_CTRL_MUTE:
            TU_VERIFY(request->wLength == 1);
            s_mute = data[0];
            break;
        case AUDIO10_FU_CTRL_VOLUME:
            TU_VERIFY(request->wLength == 2);
            s_volume = (int16_t)tu_unaligned_read16(data);
            break;
        default: return false;
    }
    GainUpdate();
    s_changes++;
    return true;
}

static bool Reply16(uint8_t rhport, tusb_control_request_t const *request, int16_t v)
{
    return tud_audio_buffer_and_schedule_control_xfer(rhport, request, &v, sizeof v);
}

// The host reads a control: its value, or for the volume its range (lowest,
// highest, step), which is how the host learns what its slider spans.
bool tud_audio_get_req_entity_cb(uint8_t rhport, tusb_control_request_t const *request)
{
    if(REQ_ENTITY(request) != USB_AUDIO_ENT_FEATURE || REQ_CHANNEL(request) != 0)
        return false;

    switch(REQ_CONTROL(request))
    {
        case AUDIO10_FU_CTRL_MUTE:
            if(request->bRequest != AUDIO10_CS_REQ_GET_CUR)
                return false;
            return tud_audio_buffer_and_schedule_control_xfer(rhport, request, &s_mute, 1);
        case AUDIO10_FU_CTRL_VOLUME:
            switch(request->bRequest)
            {
                case AUDIO10_CS_REQ_GET_CUR: return Reply16(rhport, request, s_volume);
                case AUDIO10_CS_REQ_GET_MIN:
                    return Reply16(rhport, request, VOL_MIN_DB * VOL_UNIT);
                case AUDIO10_CS_REQ_GET_MAX:
                    return Reply16(rhport, request, VOL_MAX_DB * VOL_UNIT);
                case AUDIO10_CS_REQ_GET_RES:
                    return Reply16(rhport, request, VOL_STEP_DB * VOL_UNIT);
                default: return false;
            }
        default: return false;
    }
}

// The one control an endpoint has in this class is the sampling rate. The
// descriptors offer a single rate and do not claim the control, so a host
// has no reason to use it; some do all the same. Being told the one rate is
// accepted, and asking gets it.
bool tud_audio_set_req_ep_cb(uint8_t rhport, tusb_control_request_t const *request,
                             uint8_t *data)
{
    (void)rhport;
    return REQ_CONTROL(request) == AUDIO10_EP_CTRL_SAMPLING_FREQ
           && request->bRequest == AUDIO10_CS_REQ_SET_CUR && request->wLength == 3
           && (tu_unaligned_read32(data) & 0x00FFFFFFu) == USB_AUDIO_RATE;
}

bool tud_audio_get_req_ep_cb(uint8_t rhport, tusb_control_request_t const *request)
{
    uint8_t rate[3] = {(uint8_t)(USB_AUDIO_RATE & 0xFF),
                       (uint8_t)((USB_AUDIO_RATE >> 8) & 0xFF),
                       (uint8_t)((USB_AUDIO_RATE >> 16) & 0xFF)};

    if(REQ_CONTROL(request) != AUDIO10_EP_CTRL_SAMPLING_FREQ
       || request->bRequest != AUDIO10_CS_REQ_GET_CUR)
        return false;
    return tud_audio_buffer_and_schedule_control_xfer(rhport, request, rate, sizeof rate);
}
