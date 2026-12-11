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

// The USB interrupt. The name is fixed by the vector table in libDaisy's
// startup file, where it is a weak symbol; this definition replaces it.
// TinyUSB does the least it can here (it empties the receive FIFO and queues
// an event) and leaves the rest to tud_task().
//
// The core has two further vectors, OTG_FS_EP1_OUT and OTG_FS_EP1_IN.
// libDaisy enables them; TinyUSB does not use them, so they stay off.
void OTG_FS_IRQHandler(void)
{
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
