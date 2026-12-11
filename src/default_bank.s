/* The MIDI synth's default instrument bank, as part of the image.
 *
 * .incbin copies a file's bytes in as they are, so banks/default.fmb needs
 * no conversion step: replace the file, build, and the firmware starts up
 * with the new bank. The two symbols mark where it begins and ends
 * (midi_dev.h); it is read-only data, loaded the way a bank sent by a host
 * is.
 *
 * The path is relative to where the build runs: the top of the repository. */
	.section .rodata.midi_dev_bank, "a", %progbits
	.global midi_dev_bank
	.global midi_dev_bank_end
	.type midi_dev_bank, %object
midi_dev_bank:
	.incbin "banks/default.fmb"
midi_dev_bank_end:
	.size midi_dev_bank, . - midi_dev_bank
