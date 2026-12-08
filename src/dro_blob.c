/* The demo DRO capture, embedded as-is from assets/ (see dro_blob.h).
 *
 * .incbin rather than a generated C array: no generator, no build step, and
 * the bytes in the image are provably the bytes of the file. The path is
 * relative to the directory make runs in (the repo root). The assembler does
 * not tell make about the dependency, so the Makefile names it. */
#include "dro_blob.h"

__asm__(".section .rodata.dro_blob, \"a\", %progbits\n"
	".balign 4\n"
	".global dro_blob\n"
	"dro_blob:\n"
	".incbin \"assets/dune_sekence_opl3.dro\"\n"
	".global dro_blob_end\n"
	"dro_blob_end:\n"
	".previous\n");
