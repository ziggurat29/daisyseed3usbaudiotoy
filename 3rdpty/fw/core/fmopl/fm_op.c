/* Portable fixed-point FM operator -- see fm_op.h */
#include "fm_op.h"

/* inc = f * 2^32 / Fs = f_q8 * 2^32 / fs_q8 (both Q8, so the scale cancels).
 * 64-bit math; called at note-on, not per sample. */
uint32_t fm_phase_inc(uint32_t freq_hz_q8, uint32_t fs_hz_q8)
{
	uint64_t num = (uint64_t)freq_hz_q8 << 32;
	return (uint32_t)((num + fs_hz_q8 / 2u) / fs_hz_q8);
}
