/* dos.c
 *
 * Code to detect the surrounding DOS/Windows environment and support routines to work with it
 * (C) 2009-2012 Jonathan Campbell.
 * Hackipedia DOS library.
 *
 * This code is licensed under the LGPL.
 * <insert LGPL legal text here>
 */

#ifdef TARGET_WINDOWS
# include <windows.h>
#endif

#include <stdio.h>
#include <conio.h> /* this is where Open Watcom hides the outp() etc. functions */
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <unistd.h>
#include <malloc.h>
#include <assert.h>
#include <fcntl.h>
#include <dos.h>

#include <hw/cpu/cpu.h>
#include <hw/dos/dos.h>
#include <hw/dos/doswin.h>
#include <hw/dos/dosntvdm.h>

#if TARGET_MSDOS == 32 && !defined(TARGET_WINDOWS) && !defined(TARGET_OS2)
unsigned int dpmi_test_rm_entry_call(struct dpmi_realmode_call *rc) {
	unsigned int res = 0;

	__asm {
		mov	ax,0x0301
		xor	bx,bx
		xor	cx,cx
		mov	edi,rc		; we trust Watcom has left ES == DS
		int	0x31		; call DPMI
		jnc	ok
		
		mov	res,1		; just incase some fucked up DPMI server returns CF=1 EAX=0
		or	eax,eax
		jz	ok
		
		mov	res,eax		; OK store the error code as-is
ok:
	}

	return res;
}

static unsigned char *alt_rm_call = NULL;
static uint16_t alt_rm_call_sel = 0;
#define ALT_RM_CALL_SIZE 64 /* both functions below share it */

/* using this hack, subvert INT 06h (invalid opcode exception)
   which the BIOS and DOS are unlikely to use during this hack */
#define ALT_INT 0x06

int dpmi_alternate_rm_call(struct dpmi_realmode_call *rc) {
	uint32_t oe;

	if (alt_rm_call == NULL) {
		alt_rm_call = dpmi_alloc_dos(ALT_RM_CALL_SIZE,&alt_rm_call_sel);
		if (alt_rm_call == NULL) {
			fprintf(stderr,"FATAL: DPMI alternate call: cannot alloc\n");
			return 0;
		}
	}

	/* Fuck you DOS4/GW! */
	/* prepare executable code */
	alt_rm_call[0] = 0x9A;	/* CALL FAR IMM */
	*((uint16_t*)(alt_rm_call+1)) = rc->ip;
	*((uint16_t*)(alt_rm_call+3)) = rc->cs;
	alt_rm_call[5] = 0xCF;	/* IRET */

	/* replace real-mode interrupt vector */
	_cli();
	oe = ((uint32_t*)0x00000000)[ALT_INT];
	((uint32_t*)0x00000000)[ALT_INT] =
		(((uint32_t)alt_rm_call >> 4UL) << 16UL) | /* seg */
		((uint32_t)alt_rm_call & 0xFUL); /* ofs */
	_sti();

	/* call it! */
	__asm {
		mov	ax,0x0300
		mov	bx,ALT_INT
		xor	cx,cx
		mov	edi,rc		; we trust Watcom has left ES == DS
		int	0x31		; call DPMI
	}

	/* restore interrupt vector */
	_cli();
	((uint32_t*)0x00000000)[ALT_INT] = oe;
	_sti();

	return 1;
}

/* the same, for real mode functions that take parameters from the stack. rc->ss:rc->sp must point at the parameters,
 * up to 32 bytes of them are copied to the stack of the call.
 *
 * NTS: Do not assume that the real mode code runs with SS:SP == rc->ss:rc->sp. DOS4/GW 1.8 ignores these fields and
 *      always uses its own stack. */
int dpmi_alternate_rm_call_stacko(struct dpmi_realmode_call *rc) {
	uint32_t oe;

	if (alt_rm_call == NULL) {
		alt_rm_call = dpmi_alloc_dos(ALT_RM_CALL_SIZE,&alt_rm_call_sel);
		if (alt_rm_call == NULL) {
			fprintf(stderr,"FATAL: DPMI alternate call: cannot alloc\n");
			return 0;
		}
	}

	/* Fuck you DOS4/GW! */
	/* prepare executable code */
	{
		static const unsigned char code[] = {
			0xFC,		/* +0x00 CLD */
			0x89,0xE5,	/* +0x01 MOV BP,SP */
			0x83,0xEC,0x20,	/* +0x03 SUB SP,0x20 */
			0x8C,0xD0,	/* +0x06 MOV AX,SS */
			0x8E,0xC0,	/* +0x08 MOV ES,AX */
			0xB8,0x00,0x00,	/* +0x0A MOV AX,<rc->ss> */
			0x8E,0xD8,	/* +0x0D MOV DS,AX */
			0xBE,0x00,0x00,	/* +0x0F MOV SI,<rc->sp> */
			0x89,0xE7,	/* +0x12 MOV DI,SP */
			0xB9,0x10,0x00,	/* +0x14 MOV CX,0x10 */
			0xF3,0xA5,	/* +0x17 REP MOVSW */
			0x8C,0xD0,	/* +0x19 MOV AX,SS */
			0x8E,0xD8,	/* +0x1B MOV DS,AX */
			0x9A,0x00,0x00,0x00,0x00, /* +0x1D CALL FAR <rc->cs:rc->ip> */
			0x89,0xEC,	/* +0x22 MOV SP,BP */
			0xCF		/* +0x24 IRET */
		};
		memcpy(alt_rm_call,code,sizeof(code));
		*((uint16_t*)(alt_rm_call+0x0B)) = rc->ss;
		*((uint16_t*)(alt_rm_call+0x10)) = rc->sp;
		*((uint16_t*)(alt_rm_call+0x1E)) = rc->ip;
		*((uint16_t*)(alt_rm_call+0x20)) = rc->cs;
	}

	/* replace real-mode interrupt vector */
	_cli();
	oe = ((uint32_t*)0x00000000)[ALT_INT];
	((uint32_t*)0x00000000)[ALT_INT] =
		(((uint32_t)alt_rm_call >> 4UL) << 16UL) | /* seg */
		((uint32_t)alt_rm_call & 0xFUL); /* ofs */
	_sti();

	/* call it! */
	__asm {
		mov	ax,0x0300
		mov	bx,ALT_INT
		xor	cx,cx
		mov	edi,rc		; we trust Watcom has left ES == DS
		int	0x31		; call DPMI
	}

	/* restore interrupt vector */
	_cli();
	((uint32_t*)0x00000000)[ALT_INT] = oe;
	_sti();

	return 1;
}
#undef ALT_INT
#undef ALT_RM_CALL_SIZE
#endif

#if TARGET_MSDOS == 32 && !defined(TARGET_WINDOWS) && !defined(TARGET_OS2)
void mux_realmode_2F_call(struct dpmi_realmode_call *rc) {
	__asm {
		mov	ax,0x0300
		mov	bx,0x002F
		xor	cx,cx
		mov	edi,rc		; we trust Watcom has left ES == DS
		int	0x31		; call DPMI
	}
}
#endif
#if TARGET_MSDOS == 16 && defined(TARGET_WINDOWS) && !defined(TARGET_OS2)
void mux_realmode_2F_call(struct dpmi_realmode_call far *rc) {
	__asm {
		push	es
		mov	ax,0x0300
		mov	bx,0x002F
		xor	cx,cx
		mov	di,word ptr [rc+2]
		mov	es,di
		mov	di,word ptr [rc]
		int	0x31		; call DPMI
		pop	es
	}
}
#endif

