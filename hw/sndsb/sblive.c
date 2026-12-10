
#include <hw/sndsb/sndsb.h>

#if !defined(TARGET_PC98)
int sblive_sbemu_detect(void) {
	/* According to Claude: SBEINIT.COM hooks INT 2FH and responds to AX=DEE1h, returns AX=DEE2h as an installation check.
	 * The DOS emulation TSR for Sound Blaster Live! cards has a few quirks that we need to handle */
	union REGS regs={0};
	regs.w.ax = 0xDEE1;
#if TARGET_MSDOS == 32
	int386(0x2F,&regs,&regs);
#else
	int86(0x2F,&regs,&regs);
#endif
	if (regs.w.ax == 0xDEE2)
		return 1;

	return 0;
}
#endif

