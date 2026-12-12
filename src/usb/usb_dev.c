// The board's half of the USB device: everything TinyUSB cannot know about
// a Daisy Seed. TinyUSB drives the USB core's registers itself; what it
// leaves to the board is pins, clocks, the interrupt vector and a clock to
// tell the time by.
//
// Which port. The STM32H750 has two USB cores. ST's names for them are
// confusing: the one on the Seed's USB-C socket is
// "USB2_OTG_FS" in the reference manual, "USB_OTG_FS" in the headers, and it
// is the one with a built-in full-speed transceiver on PA11/PA12. TinyUSB
// calls it root-hub port 0 on every STM32. The other core (TinyUSB's port 1)
// is not used here.
//
// Living beside libDaisy. libDaisy has a USB device of its own for this port
// (UsbHandle, src/hid/usb.cpp, on ST's USB device library). The two cannot
// both drive the core, and they do not have to:
//
//   - Never call hw.usb_handle.Init(), nor use anything that does: the USB
//     logger (hw.PrintLine and friends), MidiUsbHandler. Then the linker
//     leaves libDaisy's usb.cpp out altogether, and with it the one symbol
//     both sides define, OTG_FS_IRQHandler. If something does pull it in,
//     the link fails with a duplicate definition: that is the tripwire.
//   - The USB clock is libDaisy's doing and is simply used: System::Init
//     switches on the 48 MHz RC oscillator (HSI48) and selects it as the USB
//     clock (src/sys/system.cpp). Nothing synchronises that oscillator to
//     the host's frame timing, so it runs at its factory trim. libDaisy's
//     device works that way on this board; that is the evidence it is good
//     enough, not a measurement.
//   - Pins and interrupt are set up below, the way libDaisy's
//     HAL_PCD_MspInit does (src/usbd/usbd_conf.c). That function is never
//     called here. (Its file, and ST's USB library with it, still end up in
//     the image as dead weight: libDaisy's system.cpp refers to the *other*
//     USB core's handles in its interrupt handlers, whatever the
//     application uses. Harmless; the link map shows it.)
#include "stm32h7xx_hal.h"

#include "tusb.h"
#include "usb_dev.h"

// TinyUSB's root-hub port number of the core on the USB-C socket (above).
#define USB_DEV_RHPORT 0

// Interrupt priority, 0 = most urgent. libDaisy runs the audio (DMA)
// interrupts at 0; this is one step below, so USB never delays an audio
// block, while an audio block can delay USB by as long as it takes to
// render. That is far inside what USB tolerates: the core answers the bus by
// itself (NAK) until the handler gets round to it.
#define USB_DEV_IRQ_PRIORITY 1

void usb_dev_init(void)
{
    GPIO_InitTypeDef pin = {0};

    // PA11 = D-, PA12 = D+: hand them to the USB core (alternate function
    // 10). The 1.5k pull-up on D+ that announces a full-speed device is
    // inside the chip, and TinyUSB switches it.
    __HAL_RCC_GPIOA_CLK_ENABLE();
    pin.Pin       = GPIO_PIN_11 | GPIO_PIN_12;
    pin.Mode      = GPIO_MODE_AF_PP;
    pin.Pull      = GPIO_NOPULL;
    pin.Speed     = GPIO_SPEED_FREQ_LOW;
    pin.Alternate = GPIO_AF10_OTG2_FS;
    HAL_GPIO_Init(GPIOA, &pin);

    // PA9 = VBUS sense: the core watches the cable's 5 V here to know
    // whether a host is attached at all.
    pin.Pin  = GPIO_PIN_9;
    pin.Mode = GPIO_MODE_INPUT;
    pin.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &pin);

    // The transceiver has its own supply pin with a detector on it, which
    // must be enabled or the transceiver stays off. System::Init has done
    // this already; it is repeated so this file reads complete.
    HAL_PWREx_EnableUSBVoltageDetector();

    // Bus clock to the core. (The 48 MHz USB clock itself: see the top.)
    __HAL_RCC_USB2_OTG_FS_CLK_ENABLE();

    // Only the priority is set here: TinyUSB enables the interrupt itself
    // once it is ready to take one.
    HAL_NVIC_SetPriority(OTG_FS_IRQn, USB_DEV_IRQ_PRIORITY, 0);

    // Tell the port to use the VBUS sense pin. With it the stack sees the
    // cable being pulled (tud_mounted() goes false, tud_umount_cb() runs);
    // without it the device would have to pretend a host is always there.
    tud_configure_dwc2_t dwc2 = CFG_TUD_CONFIGURE_DWC2_DEFAULT;
    dwc2.vbus_sensing         = true;
    tud_configure(USB_DEV_RHPORT, TUD_CFGID_DWC2, &dwc2);

    // Start the stack as a full-speed device. This ends by connecting the
    // pull-up, so the host starts enumerating straight away: the main loop
    // must be calling tud_task() soon after.
    const tusb_rhport_init_t init = {
        .role  = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_FULL,
    };
    tusb_init(USB_DEV_RHPORT, &init);
}

// ---- a missed isochronous OUT packet --------------------------------------
//
// An isochronous endpoint is armed for one frame at a time: besides being
// enabled it carries one bit saying "even frame" or "odd frame", and the
// core takes a packet only in a frame of that kind. TinyUSB arms the
// endpoint for the next frame each time a packet has come in. So if a packet
// does NOT come in, nothing arms it again: it stays armed for a frame that is
// over, the next frame is the wrong kind and its packet is refused too, and
// only the frame after that matches again. One missed packet costs two.
//
// The core does say when it happens: near the end of each frame it raises
// "incomplete isochronous OUT" if an endpoint armed for that frame got
// nothing. TinyUSB 0.21 acts on the IN flavour of that interrupt and ignores
// this one. Here it is taken before TinyUSB sees the interrupt, and the miss
// is counted. That is all: it is a number to look at when the sound drops
// out, and it counts the first packet of each such pair, so about half of
// what is lost.
//
// It is not repaired, because where it happens a repair is no use. Measured
// on this board (2026-12): on a PC port directly no packet is missed while
// something plays (a couple were as a program first opened the device), nor
// behind a hub in most arrangements tried. One arrangement does it,
// repeatably: a certain hub with a low-speed device on another of its ports
// (the same hub without that device is clean, and so is another hub with
// it). Then packets are missed in bursts: every few seconds, some tens of
// milliseconds in which a third to a half of them do not arrive. Giving the
// endpoint the other frame bit on a miss, so that it is armed for the next
// frame, did what it should (the misses stopped coming in pairs) and the
// buffer ran dry as often as before: the bursts are longer than it is deep.
static volatile bool     s_iso_watch;
static volatile uint32_t s_iso_missed;

// A host opens a stream some milliseconds before it sends the first packet,
// and stops sending some tens of milliseconds before it closes it; every one
// of those frames looks like a miss, and is not. So only a hole is counted:
// frames without a packet that have a packet before them and after them.
// "flowing" is "a packet has come in since the stream opened"; "maybe" is
// the frames without one since the last that did.
static volatile bool     s_iso_flowing;
static volatile uint32_t s_iso_maybe;

#define USB_DEV_OUT_EP(n) \
    ((USB_OTG_OUTEndpointTypeDef *)(USB_OTG_FS_PERIPH_BASE + USB_OTG_OUT_ENDPOINT_BASE \
                                    + (n) * USB_OTG_EP_REG_SIZE))
#define USB_DEV_DEVICE \
    ((USB_OTG_DeviceTypeDef *)(USB_OTG_FS_PERIPH_BASE + USB_OTG_DEVICE_BASE))
// "armed for an odd frame", read back. The vendor header names this bit for
// IN endpoints only; it is the same bit for OUT.
#define USB_DEV_EP_ODD_FRAME USB_OTG_DIEPCTL_EONUM_DPID
#define USB_DEV_OUT_EP_COUNT 9// endpoint 0 included (the budget in usb_descriptors.c)

// USB interrupt, ahead of TinyUSB.
static void IsoOutWatch(void)
{
    // TinyUSB does not ask for this interrupt, and rewrites the mask now and
    // then; asking again each time round keeps it asked for.
    USB_OTG_FS->GINTMSK |= USB_OTG_GINTMSK_PXFRM_IISOOXFRM;

    if(!(USB_OTG_FS->GINTSTS & USB_OTG_GINTSTS_PXFR_INCOMPISOOUT))
        return;
    USB_OTG_FS->GINTSTS = USB_OTG_GINTSTS_PXFR_INCOMPISOOUT; // writing 1 clears it

    // the frame that is ending: odd or even (lowest bit of its number)
    const uint32_t odd_now = (USB_DEV_DEVICE->DSTS >> USB_OTG_DSTS_FNSOF_Pos) & 1u;

    for(unsigned n = 1; n < USB_DEV_OUT_EP_COUNT; n++)
    {
        const uint32_t ctl = USB_DEV_OUT_EP(n)->DOEPCTL;

        // enabled, isochronous, and armed for this very frame: it missed
        if(!(ctl & USB_OTG_DOEPCTL_EPENA)
           || (ctl & USB_OTG_DOEPCTL_EPTYP) != USB_OTG_DOEPCTL_EPTYP_0
           || ((ctl & USB_DEV_EP_ODD_FRAME) ? 1u : 0u) != odd_now)
            continue;
        if(s_iso_flowing)
            s_iso_maybe++;
    }
}

void usb_dev_iso_out_arrived(void)
{
    s_iso_missed += s_iso_maybe;
    s_iso_maybe   = 0;
    s_iso_flowing = true;
}

void usb_dev_iso_out_watch(bool on)
{
    if(on)
    {
        s_iso_flowing = false; // set again by the USB interrupt, later
        s_iso_maybe   = 0;
    }
    s_iso_watch = on;
    if(!on)
    {
        // Stop asking. The interrupt handler changes this register too, so
        // it is kept out meanwhile.
        HAL_NVIC_DisableIRQ(OTG_FS_IRQn);
        USB_OTG_FS->GINTMSK &= ~USB_OTG_GINTMSK_PXFRM_IISOOXFRM;
        HAL_NVIC_EnableIRQ(OTG_FS_IRQn);
    }
}

uint32_t usb_dev_iso_out_missed(void)
{
    return s_iso_missed;
}

// The USB interrupt. The name is fixed by the vector table in libDaisy's
// startup file, where it is a weak symbol; this definition replaces it.
// TinyUSB does the least it can here (it empties the receive FIFO and queues
// an event) and leaves the rest to tud_task(). While a stream is open, the
// watch above gets a look first.
//
// The core has two further vectors, OTG_FS_EP1_OUT and OTG_FS_EP1_IN.
// libDaisy enables them; TinyUSB does not use them, so they stay off.
void OTG_FS_IRQHandler(void)
{
    if(s_iso_watch)
        IsoOutWatch();
    tusb_int_handler(USB_DEV_RHPORT, true);
}

// TinyUSB asks the application for the time when there is no RTOS to ask.
// HAL_GetTick() counts milliseconds from the SysTick interrupt, which
// libDaisy keeps running (System::GetNow() is a different, timer-based
// clock; either would do).
uint32_t tusb_time_millis_api(void)
{
    return HAL_GetTick();
}
