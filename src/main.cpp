// ds3opl3 -- slice 2: the FM core, no USB.
//
// Links 3rdpty/fw/core unmodified and plays an embedded DOSBox DRO capture
// (OPL3, stereo) through the codec, looping. The user LED blinks at 1 Hz while
// it plays and stays on if the capture could not be opened.
//
// The chip is owned by the audio callback alone: it applies the capture's
// register writes and renders, once per block. Nothing else touches it.
#include "daisy_seed.h"

#include "dro_blob.h"
#include "fm_dro.h"
#include "fm_opl.h"

using namespace daisy;

static DaisySeed hw;

static fm_opl_t s_opl;
static fm_dro_t s_dro;
static uint32_t s_fs_q8; // sample rate, Q8 Hz
static uint32_t s_tail;  // frames rendered since the capture ended

// Statistics, for a debugger to read (volatile: written in the callback).
// Cycles are CPU cycles spent inside one audio callback.
volatile int      g_dro_rc = 1; // fm_dro_open's result; 1: not yet opened
volatile uint32_t g_blocks;
volatile uint32_t g_loops;
volatile uint32_t g_cyc_last, g_cyc_max;
volatile uint32_t g_cyc_budget; // cycles in one block period

static void CycleCounterInit()
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->LAR = 0xC5ACCE55; // Cortex-M7: unlock the DWT
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static void StartSong()
{
    fm_opl_init(&s_opl, s_fs_q8);
    fm_opl_stereo(&s_opl, true);
    fm_dro_rewind(&s_dro);
    s_tail = 0;
}

static void AudioCallback(AudioHandle::InputBuffer  in,
                          AudioHandle::OutputBuffer out,
                          size_t                    size)
{
    static int16_t buf[2 * 256]; // interleaved L/R; the block is at most 256
    uint32_t       t0 = DWT->CYCCNT;

    (void)in;
    if(g_dro_rc != FM_DRO_OK || size > 256)
    {
        for(size_t i = 0; i < size; i++)
            out[0][i] = out[1][i] = 0.f;
        return;
    }

    fm_dro_render(&s_dro, &s_opl, buf, (unsigned)size);
    for(size_t i = 0; i < size; i++)
    {
        out[0][i] = (float)buf[2 * i] * (1.f / 32768.f);
        out[1][i] = (float)buf[2 * i + 1] * (1.f / 32768.f);
    }

    // Two seconds of release tail after the last event, then start over.
    if(fm_dro_done(&s_dro))
    {
        s_tail += size;
        if(s_tail >= 2u * (s_fs_q8 >> 8))
        {
            StartSong();
            g_loops = g_loops + 1;
        }
    }

    uint32_t dt = DWT->CYCCNT - t0;
    g_cyc_last  = dt;
    if(dt > g_cyc_max)
        g_cyc_max = dt;
    g_blocks = g_blocks + 1;
}

int main(void)
{
    hw.Init();
    CycleCounterInit();

    s_fs_q8      = (uint32_t)hw.AudioSampleRate() << 8;
    g_cyc_budget = (uint32_t)((float)System::GetSysClkFreq()
                              * (float)hw.AudioBlockSize()
                              / hw.AudioSampleRate());

    int rc = fm_dro_open(&s_dro,
                         dro_blob,
                         (uint32_t)(dro_blob_end - dro_blob),
                         s_fs_q8);
    if(rc == FM_DRO_OK)
        StartSong();
    g_dro_rc = rc;

    hw.StartAudio(AudioCallback);

    bool led = false;
    for(;;)
    {
        led = (rc != FM_DRO_OK) || !led;
        hw.SetLed(led);
        System::Delay(500);
    }
}
