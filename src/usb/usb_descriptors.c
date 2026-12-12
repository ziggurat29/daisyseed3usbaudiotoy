// What the device tells the host it is.
//
// A host learns everything about a USB device by reading its descriptors:
// one device descriptor (who made it, how many configurations), one
// configuration descriptor (a single long blob listing every interface and
// endpoint), and strings. TinyUSB asks the application for each through the
// three tud_descriptor_*_cb() callbacks at the bottom of this file.
//
// This is a COMPOSITE device: several independent functions on one cable,
// each claimed by its own host driver. The layout:
//
//   function     interfaces              endpoints (address: use)
//   -----------  ----------------------  ----------------------------------
//   CDC 1        0 control, 1 data       0x81 IN  interrupt  notifications
//    OPL port                            0x02 OUT bulk       host -> device
//                                        0x82 IN  bulk       device -> host
//   CDC 2        2 control, 3 data       0x83 IN  interrupt  notifications
//    console                             0x04 OUT bulk
//                                        0x84 IN  bulk
//   MIDI         4 audio control,        0x05 OUT bulk
//                5 MIDI streaming        0x85 IN  bulk
//   audio        6 audio control,        0x06 OUT isochronous  PCM to play
//    sound card  7 playback,             0x86 IN  isochronous  rate feedback
//                8 recording             0x87 IN  isochronous  PCM to host
//
// An endpoint address is a number 1..15 plus a direction bit (0x80 = IN,
// device to host); IN and OUT of the same number are separate endpoints.
//
// The budget. The USB core in the STM32H7 has 9 endpoints per direction,
// endpoint 0 (control) included, so 8 are free each way; and 4 KB of FIFO
// memory shared by all of them (both figures: EP_MAX_FS and DFIFO_DEPTH_FS
// in TinyUSB's dwc2_stm32.h). Used now: 7 IN, 4 OUT, so one more IN
// endpoint is all there is. A mass-storage function would take it (and one
// OUT); anything that wants a further IN endpoint rules that out.
//
// Adding a function: append it. New interface numbers after the last one,
// new endpoint numbers after the last one, its descriptor macro at the end
// of s_configuration, its length added to CONFIG_TOTAL_LEN, its class count
// in tusb_config.h. Leave the existing numbers alone: hosts (and
// tools/oplsend.py) find a function by its interface number.
//
// Windows remembers a device's layout by VID/PID and serial number. After
// changing anything here, uninstall the device in Device Manager (View >
// Devices by connection, "USB Composite Device", Uninstall device) and
// re-plug, or Windows may go on using the layout it remembers.
#include "stm32h7xx_hal.h" // the chip's unique ID, for the serial number

#include "tusb.h"
#include "usb_audio.h"
#include "usb_dev.h"

// ---- identity -------------------------------------------------------------

// WARNING: this is a pid.codes TEST ID (https://pid.codes/1209/000C/). It
// is shared by everyone who tests with it and is NOT unique to this device.
// It is for private testing only and must not be used on anything that is
// distributed, sold or manufactured. Get your own before that.
//
// It is deliberately not libDaisy's 0483:5740: Windows would apply the
// one-function layout it remembers for that ID.
#define USB_VID 0x1209
#define USB_PID 0x000C

// Device release number, binary-coded decimal: 1.00.
#define USB_BCD_DEVICE 0x0100

// ---- interface and endpoint numbers ---------------------------------------

enum
{
    ITF_CDC_OPL_CTRL = 0,
    ITF_CDC_OPL_DATA,
    ITF_CDC_CONSOLE_CTRL,
    ITF_CDC_CONSOLE_DATA,
    ITF_MIDI_CTRL,
    ITF_MIDI_STREAM,
    ITF_AUDIO_CTRL,
    ITF_AUDIO_PLAY,
    ITF_AUDIO_REC,
    ITF_COUNT
};

#define EP_CDC_OPL_NOTIF 0x81
#define EP_CDC_OPL_OUT 0x02
#define EP_CDC_OPL_IN 0x82

#define EP_CDC_CONSOLE_NOTIF 0x83
#define EP_CDC_CONSOLE_OUT 0x04
#define EP_CDC_CONSOLE_IN 0x84

#define EP_MIDI_OUT 0x05
#define EP_MIDI_IN 0x85

#define EP_AUDIO_PLAY 0x06
#define EP_AUDIO_FEEDBACK 0x86
#define EP_AUDIO_REC 0x87

// Packet sizes in bytes. 64 is the largest a full-speed bulk endpoint may
// have. The CDC notification endpoint only ever carries a 10-byte serial
// state message, which this firmware does not send at all. The audio
// endpoints' sizes are in tusb_config.h, where TinyUSB needs them too.
#define EP_BULK_SIZE 64
#define EP_CDC_NOTIF_SIZE 8
#define EP_AUDIO_PLAY_SIZE CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX
#define EP_AUDIO_REC_SIZE CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX

// The terminal type "line connector" (Audio Terminal Types 1.0, section
// 2.3), which TinyUSB's audio.h has no name for. It is what makes Windows
// call the recording side a line input and not a microphone.
#define TERM_TYPE_LINE_CONNECTOR 0x0603

// ---- strings --------------------------------------------------------------

// Index 0 is not a string but the list of languages; the others are
// referred to by index from the descriptors.
enum
{
    STR_LANGID = 0,
    STR_MANUFACTURER,
    STR_PRODUCT,
    STR_SERIAL, // made from the chip's unique ID, not in the table
    STR_CDC_OPL,
    STR_CDC_CONSOLE,
    STR_MIDI,
    STR_AUDIO,
    STR_COUNT
};

static const char *const s_strings[STR_COUNT] = {
    [STR_MANUFACTURER] = "ziggurat29",
    [STR_PRODUCT]      = "Daisy Seed 3 USB Audio Toy",
    [STR_CDC_OPL]      = "OPL port",
    [STR_CDC_CONSOLE]  = "Console",
    // Windows names the MIDI ports after this string (seen: "MIDI" here gave
    // ports called "MIDI 0" / "MIDI 1"), so it has to identify the device by
    // itself. COM ports, by contrast, are always "USB Serial Device (COMn)".
    [STR_MIDI]         = "Daisy Seed 3 USB Audio Toy",
    // likewise the sound card: Windows shows "Speakers (<this string>)", and
    // the recording side under the same string
    [STR_AUDIO]        = "Daisy Seed 3 USB Audio Toy",
};

// ---- device descriptor ----------------------------------------------------

// Class/subclass/protocol EF/02/01 at device level means "look at the
// interfaces, and expect Interface Association Descriptors (IADs) grouping
// them into functions". Windows needs exactly this triple to load its
// composite-device driver and give each function its own driver.
static const tusb_desc_device_t s_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = TUSB_CLASS_MISC,
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = USB_VID,
    .idProduct          = USB_PID,
    .bcdDevice          = USB_BCD_DEVICE,
    .iManufacturer      = STR_MANUFACTURER,
    .iProduct           = STR_PRODUCT,
    .iSerialNumber      = STR_SERIAL,
    .bNumConfigurations = 1,
};

// ---- configuration descriptor ---------------------------------------------

// The sound card's descriptors. TinyUSB has no ready-made macro for a whole
// audio function as it has for CDC and MIDI, only one for each descriptor in
// it, so the function is put together here. It is USB Audio Class 1, the
// version every host has a driver for and all a full-speed device needs.
//
// The control interface describes the signal paths as chains of numbered
// parts (usb_audio.h). Playing: the stream from the host, a feature unit
// with the controls, a loudspeaker. The feature unit lists its controls per
// channel; it has a mute and a volume for "channel 0", which means all
// channels together, and none for left and right singly. Recording: the
// line input, and the stream to the host; no controls.
//
// Each streaming interface comes twice, as two "alternate settings" of the
// same interface number: setting 0 has no endpoints, setting 1 has those
// below. The host switches between them to start and stop the stream, and a
// stopped stream reserves no bus time. The two streams start and stop
// independently.
//
// All three endpoints are isochronous: a fixed slot in every 1 ms frame, no
// acknowledge and no retry. The playback endpoint is marked asynchronous
// (the device's clock sets the pace) and names the feedback endpoint, on
// which the device reports that pace (usb_audio.h). The recording endpoint
// is asynchronous too and needs no second endpoint for it: the device just
// sends as many samples as its clock has produced. (TinyUSB also tells its
// data endpoints from a feedback endpoint by that marking.)
//
// The feedback endpoint's refresh field is 0, which the standard does not
// allow (1..9: every 2 ms .. 512 ms). TinyUSB's own example does the same
// and explains why (examples/device/uac2_speaker_fb/src/usb_descriptors.h):
// hosts disagree on which field sets the interval, the USB core has to know
// it, and 0 makes all of them use 1 ms.
//
// In front goes an Interface Association Descriptor, as for CDC, saying that
// interfaces 6 to 8 are one function. The MIDI function before it is audio
// class too, and without this a host could take all five interfaces for a
// single audio function.
#define AUDIO_IAD_LEN 8
#define AUDIO_UNITS_LEN \
    (TUD_AUDIO10_DESC_INPUT_TERM_LEN + TUD_AUDIO10_DESC_FEATURE_UNIT_LEN(USB_AUDIO_CHANNELS) \
     + TUD_AUDIO10_DESC_OUTPUT_TERM_LEN \
     + TUD_AUDIO10_DESC_INPUT_TERM_LEN + TUD_AUDIO10_DESC_OUTPUT_TERM_LEN)
#define AUDIO_PLAY_LEN \
    (TUD_AUDIO10_DESC_STD_AS_LEN + TUD_AUDIO10_DESC_STD_AS_LEN \
     + TUD_AUDIO10_DESC_CS_AS_INT_LEN + TUD_AUDIO10_DESC_TYPE_I_FORMAT_LEN(1) \
     + TUD_AUDIO10_DESC_STD_AS_ISO_EP_LEN + TUD_AUDIO10_DESC_CS_AS_ISO_EP_LEN \
     + TUD_AUDIO10_DESC_STD_AS_ISO_SYNC_EP_LEN)
#define AUDIO_REC_LEN \
    (TUD_AUDIO10_DESC_STD_AS_LEN + TUD_AUDIO10_DESC_STD_AS_LEN \
     + TUD_AUDIO10_DESC_CS_AS_INT_LEN + TUD_AUDIO10_DESC_TYPE_I_FORMAT_LEN(1) \
     + TUD_AUDIO10_DESC_STD_AS_ISO_EP_LEN + TUD_AUDIO10_DESC_CS_AS_ISO_EP_LEN)
#define AUDIO_DESC_LEN \
    (AUDIO_IAD_LEN + TUD_AUDIO10_DESC_STD_AC_LEN + TUD_AUDIO10_DESC_CS_AC_LEN(2) \
     + AUDIO_UNITS_LEN + AUDIO_PLAY_LEN + AUDIO_REC_LEN)

#define AUDIO_DESCRIPTOR \
    /* association: first interface, how many, class audio */ \
    AUDIO_IAD_LEN, TUSB_DESC_INTERFACE_ASSOCIATION, ITF_AUDIO_CTRL, 3, TUSB_CLASS_AUDIO, \
        AUDIO_FUNCTION_SUBCLASS_UNDEFINED, AUDIO_FUNC_PROTOCOL_CODE_V1, 0, \
    /* the control interface: no endpoints of its own */ \
    TUD_AUDIO10_DESC_STD_AC(ITF_AUDIO_CTRL, 0, STR_AUDIO), \
    /* its header: class version 1.00, length of the parts below, and the \
       streaming interfaces that belong to it */ \
    TUD_AUDIO10_DESC_CS_AC(0x0100, AUDIO_UNITS_LEN, ITF_AUDIO_PLAY, ITF_AUDIO_REC), \
    /* part 1: the stream from the host, stereo, left and right */ \
    TUD_AUDIO10_DESC_INPUT_TERM(USB_AUDIO_ENT_INPUT, AUDIO_TERM_TYPE_USB_STREAMING, 0, \
        USB_AUDIO_CHANNELS, \
        AUDIO10_CHANNEL_CONFIG_LEFT_FRONT | AUDIO10_CHANNEL_CONFIG_RIGHT_FRONT, 0, 0), \
    /* part 2: fed by part 1; controls for all channels together, then none \
       for the left, none for the right */ \
    TUD_AUDIO10_DESC_FEATURE_UNIT(USB_AUDIO_ENT_FEATURE, USB_AUDIO_ENT_INPUT, 0, \
        AUDIO10_FU_CONTROL_BM_MUTE | AUDIO10_FU_CONTROL_BM_VOLUME, 0, 0), \
    /* part 3: fed by part 2; a loudspeaker */ \
    TUD_AUDIO10_DESC_OUTPUT_TERM(USB_AUDIO_ENT_OUTPUT, AUDIO_TERM_TYPE_OUT_GENERIC_SPEAKER, \
        0, USB_AUDIO_ENT_FEATURE, 0), \
    /* part 4: the line input, stereo, left and right */ \
    TUD_AUDIO10_DESC_INPUT_TERM(USB_AUDIO_ENT_LINE_IN, TERM_TYPE_LINE_CONNECTOR, 0, \
        USB_AUDIO_CHANNELS, \
        AUDIO10_CHANNEL_CONFIG_LEFT_FRONT | AUDIO10_CHANNEL_CONFIG_RIGHT_FRONT, 0, 0), \
    /* part 5: fed by part 4; the stream to the host */ \
    TUD_AUDIO10_DESC_OUTPUT_TERM(USB_AUDIO_ENT_REC_OUT, AUDIO_TERM_TYPE_USB_STREAMING, \
        0, USB_AUDIO_ENT_LINE_IN, 0), \
    /* the playback interface, setting 0: stopped, no endpoints */ \
    TUD_AUDIO10_DESC_STD_AS_INT(ITF_AUDIO_PLAY, 0, 0, 0), \
    /* setting 1: playing, two endpoints */ \
    TUD_AUDIO10_DESC_STD_AS_INT(ITF_AUDIO_PLAY, 1, 2, 0), \
    /* it carries what part 1 receives, as plain PCM */ \
    TUD_AUDIO10_DESC_CS_AS_INT(USB_AUDIO_ENT_INPUT, 0, AUDIO10_DATA_FORMAT_TYPE_I_PCM), \
    /* the format: channels, bytes per sample, bits used, the one rate */ \
    TUD_AUDIO10_DESC_TYPE_I_FORMAT(USB_AUDIO_CHANNELS, USB_AUDIO_SAMPLE_BYTES, \
        8 * USB_AUDIO_SAMPLE_BYTES, USB_AUDIO_RATE), \
    /* the playback endpoint: every frame (interval 1), paced by the device */ \
    TUD_AUDIO10_DESC_STD_AS_ISO_EP(EP_AUDIO_PLAY, \
        (uint8_t)(TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_ASYNCHRONOUS), \
        EP_AUDIO_PLAY_SIZE, 1, EP_AUDIO_FEEDBACK), \
    /* its class part: no controls (no settable rate, no pitch) */ \
    TUD_AUDIO10_DESC_CS_AS_ISO_EP(0, AUDIO10_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_UNDEFINED, 0), \
    /* the feedback endpoint */ \
    TUD_AUDIO10_DESC_STD_AS_ISO_SYNC_EP(EP_AUDIO_FEEDBACK, 0), \
    /* the recording interface, setting 0: stopped, no endpoints */ \
    TUD_AUDIO10_DESC_STD_AS_INT(ITF_AUDIO_REC, 0, 0, 0), \
    /* setting 1: recording, one endpoint */ \
    TUD_AUDIO10_DESC_STD_AS_INT(ITF_AUDIO_REC, 1, 1, 0), \
    /* it carries what part 5 is fed, as plain PCM */ \
    TUD_AUDIO10_DESC_CS_AS_INT(USB_AUDIO_ENT_REC_OUT, 0, AUDIO10_DATA_FORMAT_TYPE_I_PCM), \
    /* the same format as playback */ \
    TUD_AUDIO10_DESC_TYPE_I_FORMAT(USB_AUDIO_CHANNELS, USB_AUDIO_SAMPLE_BYTES, \
        8 * USB_AUDIO_SAMPLE_BYTES, USB_AUDIO_RATE), \
    /* the recording endpoint: every frame, paced by the device, no \
       companion endpoint */ \
    TUD_AUDIO10_DESC_STD_AS_ISO_EP(EP_AUDIO_REC, \
        (uint8_t)(TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_ASYNCHRONOUS), \
        EP_AUDIO_REC_SIZE, 1, 0), \
    /* its class part: no controls */ \
    TUD_AUDIO10_DESC_CS_AS_ISO_EP(0, AUDIO10_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_UNDEFINED, 0)

#define CONFIG_TOTAL_LEN \
    (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_CDC_DESC_LEN + TUD_MIDI_DESC_LEN \
     + AUDIO_DESC_LEN)

// Current the device may draw from the bus, in mA. 100 is what a host
// grants any device without question, and all a bus-powered hub has to give
// per port, so staying at or under it keeps the board usable everywhere.
// Measured at the USB connector: about 70 mA before the audio was started
// (the enumerate-only build), about 80 mA with it running, and the same
// whether the synths are playing or idle. To be measured again
// when something is added that could draw more; if it goes over 100, this
// figure has to go up with it.
#define USB_MAX_POWER_MA 100

// TinyUSB's macros expand to the raw bytes of each function's descriptors.
// A CDC function is two interfaces (control + data) with an IAD in front
// that ties them together. The MIDI function is two interfaces too (an
// audio-control one that exists only because the audio class demands it, and
// the MIDI streaming one); it has no IAD, the audio class links them itself.
static const uint8_t s_configuration[] = {
    // configuration number 1, bus powered (attribute 0: neither self
    // powered nor able to wake the host)
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CONFIG_TOTAL_LEN, 0, USB_MAX_POWER_MA),

    TUD_CDC_DESCRIPTOR(ITF_CDC_OPL_CTRL, STR_CDC_OPL, EP_CDC_OPL_NOTIF,
                       EP_CDC_NOTIF_SIZE, EP_CDC_OPL_OUT, EP_CDC_OPL_IN, EP_BULK_SIZE),

    TUD_CDC_DESCRIPTOR(ITF_CDC_CONSOLE_CTRL, STR_CDC_CONSOLE, EP_CDC_CONSOLE_NOTIF,
                       EP_CDC_NOTIF_SIZE, EP_CDC_CONSOLE_OUT, EP_CDC_CONSOLE_IN,
                       EP_BULK_SIZE),

    TUD_MIDI_DESCRIPTOR(ITF_MIDI_CTRL, STR_MIDI, EP_MIDI_OUT, EP_MIDI_IN, EP_BULK_SIZE),

    AUDIO_DESCRIPTOR,
};

// The macros above lay the interfaces out in a fixed order, and TinyUSB
// numbers its CDC ports in that same order. usb_dev.h promises which is
// which; these fail the build if the two ever drift apart.
_Static_assert(ITF_CDC_OPL_CTRL / 2 == USB_CDC_OPL, "CDC port order");
_Static_assert(ITF_CDC_CONSOLE_CTRL / 2 == USB_CDC_CONSOLE, "CDC port order");
_Static_assert(sizeof s_configuration == CONFIG_TOTAL_LEN, "config length");
_Static_assert((int)ITF_AUDIO_PLAY == (int)USB_AUDIO_ITF_PLAY, "playback interface number");
_Static_assert((int)ITF_AUDIO_REC == (int)USB_AUDIO_ITF_REC, "recording interface number");

// ---- callbacks ------------------------------------------------------------
// All three run in the main loop, from tud_task(), while the host is
// enumerating. The pointers returned must stay valid after returning.

const uint8_t *tud_descriptor_device_cb(void)
{
    return (const uint8_t *)&s_device;
}

const uint8_t *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index; // there is only one configuration
    return s_configuration;
}

// The serial number: the chip's 96-bit unique ID as 24 hex digits. A serial
// number lets Windows recognise this board on any port (the same COM
// numbers each time) and tell two boards apart.
static unsigned SerialString(uint16_t *out)
{
    static const char hex[] = "0123456789ABCDEF";
    const uint32_t    uid[3] = {HAL_GetUIDw0(), HAL_GetUIDw1(), HAL_GetUIDw2()};
    unsigned          n      = 0;

    for(unsigned w = 0; w < 3; w++)
        for(int shift = 28; shift >= 0; shift -= 4)
            out[n++] = (uint16_t)hex[(uid[w] >> shift) & 0xFu];
    return n;
}

// A string descriptor is a 2-byte header (length in bytes, type) followed by
// the text in UTF-16, without a terminator.
const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    enum { MAX_CHARS = 32 };
    static uint16_t desc[1 + MAX_CHARS]; // header + text
    unsigned        n = 0;

    (void)langid; // one language only, whatever is asked for

    if(index == STR_LANGID)
    {
        desc[1] = 0x0409; // English (United States)
        n       = 1;
    }
    else if(index == STR_SERIAL)
    {
        n = SerialString(&desc[1]);
    }
    else if(index < STR_COUNT && s_strings[index])
    {
        // the table is plain ASCII, so widening each char is the conversion
        const char *s = s_strings[index];
        while(s[n] && n < MAX_CHARS)
        {
            desc[1 + n] = (uint16_t)(unsigned char)s[n];
            n++;
        }
    }
    else
    {
        return NULL; // no such string: the request is refused (STALL)
    }

    desc[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
    return desc;
}
