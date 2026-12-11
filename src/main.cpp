// ds3usbaudiotoy -- slice 3: an OPL3 on a USB serial port.
//
// The board enumerates as a USB CDC device (libDaisy's) and listens on it for
// the FM core's native OPL port protocol, which is also what DOSBox-X speaks
// with 'oplemu=opl3duoboard'. Register writes are applied to the chip and
// rendered to the codec; packets (identify, status) are answered.
//
// This file is the board's half: libDaisy, the three contexts, and the
// conversions between them. The port's policy and the chip are in opl_dev.c.
//
//   USB interrupt    received bytes        -> opl_dev_rx()
//   audio interrupt  decode, apply, render -> opl_dev_render()
//   main loop        send replies, watch the bus, blink
#include "daisy_seed.h"

#include "fm_opl.h"
#include "opl_dev.h"

// libDaisy's UsbHandle has no way to ask whether a host is there. The USB
// device library's own handle does, so we look at it directly: this is the
// one place this firmware reaches past libDaisy's API.
#include "usbd_def.h"
extern "C" USBD_HandleTypeDef hUsbDeviceFS;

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

// USB interrupt. libDaisy has already re-armed the endpoint, so all there is
// to do is take the bytes.
static void UsbReceive(uint8_t *buf, uint32_t *len)
{
    opl_dev_rx(buf, *len);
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
        opl_dev_render(buf, (unsigned)n);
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
    opl_dev_load(DWT->CYCCNT - t0, s_budget);
}

// Main loop: move reply bytes from the device to the host.
//
// A CDC transmit is asynchronous -- the buffer handed over must stay as it is
// until the transfer completes -- and a new one is refused while the last is
// in flight. So there are two buffers, used alternately: the one being filled
// is never the one in flight.
//
// Chunks are kept one byte short of the 64-byte packet size on purpose. A
// transfer that ends on a full packet is not finished as far as the host is
// concerned until a zero-length packet follows, and this CDC class sends none.
static void PumpReplies(bool connected)
{
    static uint8_t  buf[2][63];
    static size_t   len;
    static unsigned which;

    if(!connected)
    {
        len = 0;
        return;
    }
    if(!len)
        len = opl_dev_tx(buf[which], sizeof buf[which]);
    if(len
       && hw.usb_handle.TransmitInternal(buf[which], len)
              == UsbHandle::Result::OK)
    {
        len = 0;
        which ^= 1u;
    }
}

int main(void)
{
    hw.Init();
    CycleCounterInit();

    s_budget = (uint32_t)((float)System::GetSysClkFreq()
                          * (float)hw.AudioBlockSize() / hw.AudioSampleRate());

    opl_dev_init((uint32_t)hw.AudioSampleRate() << 8);

    hw.usb_handle.Init(UsbHandle::FS_INTERNAL);
    hw.usb_handle.SetReceiveCallback(UsbReceive, UsbHandle::FS_INTERNAL);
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
            opl_dev_hush();
        was_connected = connected;

        PumpReplies(connected);

        // LED: off with no host, a slow blink when idle, a fast one while
        // the port is receiving.
        opl_dev_stats_t st;
        opl_dev_stats(&st);
        if(st.rx != seen_rx)
        {
            seen_rx      = st.rx;
            active_until = now + 250;
        }
        bool active = (int32_t)(active_until - now) > 0;
        hw.SetLed(connected && ((now / (active ? 62u : 500u)) & 1u));
    }
}
