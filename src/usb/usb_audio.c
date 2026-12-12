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

// ---- the recording stream (audio interrupt) --------------------------------

// Set by the host opening and closing the recording stream (main loop).
static volatile bool s_recording;

static volatile uint16_t s_rec_level;
static volatile uint16_t s_rec_lo = 0xFFFF;
static volatile uint16_t s_rec_hi;
static volatile uint16_t s_rec_peak;
static volatile uint32_t s_rec_overruns;
static volatile uint32_t s_rec_empty;

// A packet has been handed to the USB core, and TinyUSB has taken the next
// from the FIFO. USB interrupt. A packet of no bytes is what TinyUSB sends
// when the FIFO holds less than the smallest packet: a gap in the recording
// (but for the first of a stream, which is always empty).
bool tud_audio_tx_done_isr(uint8_t rhport, uint16_t n_bytes_sent, uint8_t func_id,
                           uint8_t ep_in, uint8_t cur_alt_setting)
{
    (void)rhport;
    (void)func_id;
    (void)ep_in;
    (void)cur_alt_setting;
    if(n_bytes_sent == 0)
        s_rec_empty++;
    return true;
}

static inline int16_t ToS16(float v)
{
    int32_t i = (int32_t)(v * 32767.f + (v < 0.f ? -.5f : .5f));
    return (int16_t)(i > 32767 ? 32767 : i < -32767 ? -32767 : i);
}

void usb_audio_capture(const float *left, const float *right, unsigned n)
{
    enum { CHUNK = 48 }; // frames converted at a time
    int16_t  buf[CHUNK * USB_AUDIO_CHANNELS];
    unsigned peak = 0;

    if(!s_recording)
        return;

    // The mirror of usb_audio_render(): here this interrupt is the one
    // writer and the USB interrupt the one reader, with no lock between
    // them. This interrupt can cut in on a read; then it sees the FIFO as it
    // was before the read, fuller than it is, which errs on the safe side.
    tu_fifo_t *ff = tud_audio_get_ep_in_ff();
    if(!ff)
        return;

    unsigned have = tu_fifo_count(ff);
    s_rec_level   = (uint16_t)have;
    if(have < s_rec_lo)
        s_rec_lo = (uint16_t)have;
    if(have > s_rec_hi)
        s_rec_hi = (uint16_t)have;

    // No room for the whole block: drop it, whole. (Never write into a full
    // FIFO: TinyUSB would make room by moving the reader's place, and the
    // reader is the other interrupt.) This only happens when the host has
    // stopped taking packets without closing the stream.
    if(have + n * USB_AUDIO_FRAME_BYTES > tu_fifo_depth(ff))
    {
        s_rec_overruns++;
        return;
    }

    while(n)
    {
        unsigned c = n < CHUNK ? n : CHUNK;
        for(unsigned i = 0; i < c; i++)
        {
            int16_t l = ToS16(left[i]);
            int16_t r = ToS16(right[i]);
            unsigned al = (unsigned)(l < 0 ? -l : l);
            unsigned ar = (unsigned)(r < 0 ? -r : r);
            if(al > peak)
                peak = al;
            if(ar > peak)
                peak = ar;
            buf[2 * i]     = l;
            buf[2 * i + 1] = r;
        }
        tud_audio_write(buf, (uint16_t)(c * USB_AUDIO_FRAME_BYTES));
        left += c;
        right += c;
        n -= c;
    }
    if(peak > s_rec_peak)
        s_rec_peak = (uint16_t)peak;
}

// Counts what the host does to the streams and the controls (main loop only).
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

static void RecordingIs(bool open)
{
    if(s_recording != open)
        s_changes++;
    s_recording = open;
}

// A recording stream begins with some silence in the FIFO. Left to itself it
// would begin empty and creep up to the level TinyUSB steers it to (half
// full) by one frame every eleven packets, with next to nothing in hand for
// the first second or two. The delay is the same either way once the level
// has settled; this only gets there sooner.
//
// Not the whole half: the host takes its first packet a few milliseconds
// after opening the stream (measured: three blocks pile up first), so with
// half a FIFO of silence the level began at 1356 of 1568 bytes, too near
// full. 2 ms is what puts the start about where it settles.
#define REC_PREFILL_BYTES (2 * (USB_AUDIO_RATE / 1000) * USB_AUDIO_FRAME_BYTES)
//
// Main loop, before the audio interrupt is told the stream is open, so this
// is the FIFO's one writer for now. The FIFO is empty: TinyUSB emptied it
// when the stream last closed, and nothing is written while it is closed.
static void RecordingPrefill(void)
{
    static const int16_t silence[48 * USB_AUDIO_CHANNELS];
    unsigned             want = REC_PREFILL_BYTES;

    while(want)
    {
        unsigned c = want < sizeof silence ? want : sizeof silence;
        tud_audio_write(silence, (uint16_t)c);
        want -= c;
    }
}

void usb_audio_bus_gone(void)
{
    StreamIs(false);
    RecordingIs(false);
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

    s->rec_streaming = s_recording;
    s->rec_level     = s_rec_level;
    s->rec_lo        = s_rec_lo;
    s->rec_hi        = s_rec_hi;
    s->rec_overruns  = s_rec_overruns;
    s->rec_empty     = s_rec_empty;
    s->rec_peak      = s_rec_peak;
    s_rec_lo         = 0xFFFF;
    s_rec_hi         = 0;
    s_rec_peak       = 0;
}

// ---- TinyUSB's callbacks (main loop, from tud_task) ------------------------

// The host opens the stream by selecting the streaming interface's
// "alternate setting 1", the one that has the endpoints, and closes it by
// going back to setting 0, which has none. Windows does so when a program
// starts playing and a few seconds after the last one stops; in between it
// sends silence. The recording interface works the same way, and the request
// says which of the two is meant.
#define REQ_INTERFACE(r) tu_u16_low((r)->wIndex)

bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const *request)
{
    bool open = tu_u16_low(request->wValue) != 0;

    (void)rhport;
    switch(REQ_INTERFACE(request))
    {
        case USB_AUDIO_ITF_PLAY: StreamIs(open); break;
        case USB_AUDIO_ITF_REC:
            if(open && !s_recording)
                RecordingPrefill();
            RecordingIs(open);
            break;
        default: break;
    }
    return true;
}

// Called as a stream's endpoints are closed, before the setting changes.
// TinyUSB has emptied that stream's FIFO by now.
bool tud_audio_set_itf_close_ep_cb(uint8_t rhport, tusb_control_request_t const *request)
{
    (void)rhport;
    switch(REQ_INTERFACE(request))
    {
        case USB_AUDIO_ITF_PLAY: StreamIs(false); break;
        case USB_AUDIO_ITF_REC: RecordingIs(false); break;
        default: break;
    }
    return true;
}

// Asked each time the stream is opened: how the feedback value is to be
// arrived at. From the FIFO's level: TinyUSB watches it as packets arrive,
// smooths it, and asks the host for a little more when it is under the
// threshold and a little less when over. Nothing has to be measured.
// (TinyUSB also asks whenever the recording stream opens or closes while
// playback is open, which starts the smoothing afresh.)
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
