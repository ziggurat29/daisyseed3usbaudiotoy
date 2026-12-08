// ds3opl3 -- slice 1: board bring-up.
//
// Proves the toolchain, libDaisy, the Daisy bootloader and the codec path:
// the user LED blinks at 1 Hz and both line outputs carry a 440 Hz sine at
// -12 dBFS.
#include <cmath>
#include "daisy_seed.h"

using namespace daisy;

static DaisySeed hw;

static float s_phase;     // radians
static float s_phase_inc; // radians per frame

static void AudioCallback(AudioHandle::InputBuffer  in,
                          AudioHandle::OutputBuffer out,
                          size_t                    size)
{
    (void)in;
    for(size_t i = 0; i < size; i++)
    {
        float s = 0.25f * sinf(s_phase);
        s_phase += s_phase_inc;
        if(s_phase >= 2.f * (float)M_PI)
            s_phase -= 2.f * (float)M_PI;
        out[0][i] = s;
        out[1][i] = s;
    }
}

int main(void)
{
    hw.Init();
    s_phase_inc = 2.f * (float)M_PI * 440.f / hw.AudioSampleRate();
    hw.StartAudio(AudioCallback);

    bool led = false;
    for(;;)
    {
        led = !led;
        hw.SetLed(led);
        System::Delay(500);
    }
}
