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
//   -- planned, not present yet: numbers kept free for them --
//   audio        6 control, 7 playback,  0x06 OUT isochronous  PCM to DAC
//                8 capture               0x86 IN  isochronous  rate feedback
//                                        0x87 IN  isochronous  PCM to host
//
// An endpoint address is a number 1..15 plus a direction bit (0x80 = IN,
// device to host); IN and OUT of the same number are separate endpoints.
//
// The budget. The USB core in the STM32H7 has 9 endpoints per direction,
// endpoint 0 (control) included, so 8 are free each way; and 4 KB of FIFO
// memory shared by all of them (both figures: EP_MAX_FS and DFIFO_DEPTH_FS
// in TinyUSB's dwc2_stm32.h). Used now: 5 IN, 3 OUT. With audio: 7 IN,
// 4 OUT.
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

// Packet sizes in bytes. 64 is the largest a full-speed bulk endpoint may
// have. The CDC notification endpoint only ever carries a 10-byte serial
// state message, which this firmware does not send at all.
#define EP_BULK_SIZE 64
#define EP_CDC_NOTIF_SIZE 8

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

#define CONFIG_TOTAL_LEN \
    (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_CDC_DESC_LEN + TUD_MIDI_DESC_LEN)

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
};

// The macros above lay the interfaces out in a fixed order, and TinyUSB
// numbers its CDC ports in that same order. usb_dev.h promises which is
// which; these fail the build if the two ever drift apart.
_Static_assert(ITF_CDC_OPL_CTRL / 2 == USB_CDC_OPL, "CDC port order");
_Static_assert(ITF_CDC_CONSOLE_CTRL / 2 == USB_CDC_CONSOLE, "CDC port order");
_Static_assert(sizeof s_configuration == CONFIG_TOTAL_LEN, "config length");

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
