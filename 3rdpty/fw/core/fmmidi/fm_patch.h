/* OPL2 2-operator patch: the 11 register bytes in SBI file order.
 *
 *  byte  register  bits
 *   0/1  0x20      mod/car: 7 AM, 6 VIB, 5 EGT (sustain), 4 KSR, 3:0 MULT
 *   2/3  0x40      mod/car: 7:6 KSL, 5:0 TL (0.75 dB steps)
 *   4/5  0x60      mod/car: 7:4 AR, 3:0 DR
 *   6/7  0x80      mod/car: 7:4 SL (3 dB steps), 3:0 RR
 *   8/9  0xE0      mod/car: 1:0 waveform
 *   10   0xC0      3:1 FB (modulator feedback), 0 CNT (0 = FM, 1 = additive)
 *
 * Same layout as .SBI instrument files and many game banks, so banks load as-is.
 */
#ifndef FM_PATCH_H
#define FM_PATCH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
	FM_P_MCHAR, FM_P_CCHAR, FM_P_MKSLTL, FM_P_CKSLTL, FM_P_MARDR, FM_P_CARDR,
	FM_P_MSLRR, FM_P_CSLRR, FM_P_MWAVE, FM_P_CWAVE, FM_P_FBCNT, FM_PATCH_BYTES
};

typedef struct {
	uint8_t r[FM_PATCH_BYTES];
} fm_patch_t;

typedef struct {
	const char *name;
	fm_patch_t p;
} fm_patch_named_t;

/* built-in test bank (fm_patches.c) */
extern const fm_patch_named_t g_fm_patches[];
extern const unsigned g_fm_npatches;

#ifdef __cplusplus
}
#endif

#endif /* FM_PATCH_H */
