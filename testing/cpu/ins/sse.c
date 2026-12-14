/* sse.c
 *
 * SSE instruction test for MS-DOS.
 * (C) 2026 Jonathan Campbell, DOSLIB project.
 *
 * Tests the SSE instruction set of the Pentium III and later CPUs in real
 * mode against reference models written in C. The floating point reference
 * is a software IEEE single precision model (round to nearest, down, up,
 * toward zero, FTZ, the MXCSR exception flags, tininess after rounding), so
 * the result does not depend on the x87 FPU of the CPU under test.
 *
 *   CPUID:       leaves 0-3 and 80000000h as INFO.
 *   Moves:       MOVAPS/MOVUPS/MOVSS/MOVLPS/MOVHPS/MOVHLPS/MOVLHPS/MOVMSKPS,
 *                MOVNTPS/MOVNTQ/MASKMOVQ, every XMM register pair.
 *   Arithmetic:  ADD/SUB/MUL/DIV/MIN/MAX/SQRT PS and SS, CMPPS/CMPSS with all
 *                8 predicates, COMISS/UCOMISS, register and memory operands,
 *                over pairs of edge and pseudo-random values, in every
 *                rounding mode and with FTZ. MXCSR flags must match.
 *   Approximate: RCPPS/RSQRTPS/RCPSS/RSQRTSS within 1.5*2^-12, specials.
 *   Conversions: CVTPI2PS/CVTSI2SS/CVTPS2PI/CVTTPS2PI/CVTSS2SI/CVTTSS2SI.
 *   Logic, shuffles: ANDPS/ANDNPS/ORPS/XORPS/SHUFPS/UNPCKLPS/UNPCKHPS.
 *   Integer:     the SSE MMX extensions PAVGB/PAVGW/PMINUB/PMAXUB/PMINSW/
 *                PMAXSW/PMULHUW/PSADBW/PSHUFW/PINSRW/PEXTRW/PMOVMSKB.
 *   MXCSR:       LDMXCSR/STMXCSR, reserved bits #GP, FXSAVE/FXRSTOR image,
 *                MXCSR_MASK, alignment #GP of 16-byte memory operands.
 *   Exceptions:  unmasked SIMD exceptions (#XM, or #UD when CR4.OSXMMEXCPT is
 *                clear), CR0.EM, CR0.TS, CR4.OSFXSR.
 *   Prefixes:    66h/F2h/F3h on the SSE opcodes (INFO), SSE2 encodings.
 *
 * All 386 and SSE code is generated machine code: the 16-bit build is
 * compiled for the 8086 and the inline assembler would not accept it.
 *
 * Requires a CPU with SSE (CPUID) in real mode: CR4.OSFXSR has to be set,
 * which cannot be done in virtual 8086 mode (EMM386). 16-bit large memory
 * model only. The 32-bit build is a stub.
 *
 * Results are also written to SSE.TXT in the current directory.
 *
 * Command line: -n   do not wait for a key at the end
 *               -a   also write RCPPS/RSQRTPS results to APPROX.BIN (see dump_approx) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <conio.h>
#include <dos.h>
#include <io.h>

#if TARGET_MSDOS == 32

int main(int argc,char **argv) {
	(void)argc;
	(void)argv;
	printf("No test for this build\n");
	return 0;
}

#else

typedef unsigned long long	u64;
typedef unsigned long		u32;

/* -------------------------------------------------------- global state */
/* Everything the generated code reads or writes is in DGROUP and addressed
 * as [disp16] with DS = DGROUP (checked at startup) */
u64				mmi[8],mmo[8],mme[8];	/* MM0-MM7 in, out, expected */
u32				xmi[8][4],xmo[8][4],xme[8][4];	/* XMM0-XMM7 in, out, expected */
u32				mxi,mxo,mxe;		/* MXCSR in, out, expected */
unsigned char			mraw[16*8+16];		/* memory operands, 16-byte aligned area in it */
unsigned char			meme[16*8];		/* expected memory afterwards */
unsigned long			gri[8],gro[8],gre[8];	/* EAX..EDI in, out, expected (ESP is not loaded) */
unsigned short			fli,flo,fle;		/* FLAGS in, out, expected */
unsigned short			es_in;			/* ES while the test code runs */
unsigned long			cr0_save,cr4_save,cr4_cur;
unsigned char			fxraw[512+16];		/* FXSAVE area, 16-byte aligned in it */
unsigned char			fsbuf[96];		/* FNSAVE/FNSTENV image */
unsigned short			tmpw;
void				(__far *thunk_ptr)(void);

static unsigned char		*mem;			/* 16-byte aligned, 8 x 16 bytes */
static unsigned char		*fxa;			/* 16-byte aligned FXSAVE area */

static unsigned char __far	thunk[1024];		/* generated code, if the thunk area cannot be allocated */
static unsigned char __far	*tp;			/* thunk write pointer */
static unsigned short		dgroup,thunk_seg;

/* Each test's code goes to a new place in a 128KB area: a dynamic recompiler
 * (DOSBox-X dynamic_x86) hands code to its interpreter when the same bytes
 * have been rewritten a few times, so code that is always written to the
 * same place would not test the recompiler */
#define TAREA_PARAS	0x2000u
#define THUNK_PARAS	0x40u			/* largest thunk, 1KB */
static unsigned short		tarea_seg = 0,tarea_pos = 0;

/* exception capture, written by the INT 6/7/0Dh/13h handlers */
volatile unsigned short		x_cnt,x_vec,x_ip,x_land,x_active;
static unsigned			x_want;		/* expected exception vector, 0 = none */

/* CPU detection results */
static unsigned char		c_386,c_v86,c_cpuid,c_mmx,c_sse,c_sse2,c_intel,c_fxsr;
static unsigned long		c_sig,c_feat,c_maxleaf;
static char			c_vendor[13];
static char			cpu_name[80];
static unsigned long		mx_mask = 0xFFBFul;	/* MXCSR_MASK from FXSAVE */

static int			key_wait = 1;
static int			approx_dump = 0;
static unsigned char		pc98 = 0;
static FILE*			logf = NULL;

/* ------------------------------------------------------------- display */
enum { COL_NORM=0, COL_TITLE, COL_PASS, COL_FAIL, COL_INFO, COL_SKIP, COL_RUN, COL_MAX };

static const unsigned char	attr_color[COL_MAX] = { 0x07, 0x1F, 0x0A, 0x0C, 0x0B, 0x08, 0x0E };
static const unsigned char	attr_mono[COL_MAX]  = { 0x07, 0x70, 0x07, 0x0F, 0x0F, 0x07, 0x01 };
static const unsigned char	attr_pc98[COL_MAX]  = { 0xE1, 0xE5, 0x81, 0x41, 0xA1, 0x21, 0xC1 };	/* GRB color, bit 0 = visible */

static unsigned short __far	*vram_c;	/* IBM: char+attr, PC-98: char codes */
static unsigned short __far	*vram_a;	/* PC-98: attributes */
static const unsigned char	*attr_tab;
static unsigned char		ibm_mono = 0;
static unsigned char		pc98_fkey = 0;

static void put_ch(unsigned x,unsigned y,int col,char c) {
	unsigned o;

	if (x >= 80 || y >= 25) return;
	o = (y * 80u) + x;
	if (pc98) {
		vram_c[o] = (unsigned char)c;
		vram_a[o] = attr_tab[col];
	}
	else {
		vram_c[o] = (unsigned char)c | ((unsigned short)attr_tab[col] << 8u);
	}
}

static void put_str(unsigned x,unsigned y,int col,const char *s) {
	while (*s && x < 80) put_ch(x++,y,col,*s++);
}

static void put_strpad(unsigned x,unsigned y,unsigned w,int col,const char *s) {
	while (w > 0 && x < 80) { put_ch(x++,y,col,*s ? *s++ : ' '); w--; }
}

static void dos_puts(const char *s) {
	union REGS r;

	while (*s) {
		r.h.ah = 0x02;
		r.h.dl = (unsigned char)(*s++);
		int86(0x21,&r,&r);
	}
}

static void video_init(void) {
	union REGS r;
	unsigned i;

	if (pc98) {
		r.h.ah = 0x0A; r.h.al = 0x00; int86(0x18,&r,&r);	/* 80x25 text */
		r.h.ah = 0x0C; int86(0x18,&r,&r);			/* text layer on */
		r.h.ah = 0x12; int86(0x18,&r,&r);			/* cursor off */
		pc98_fkey = *((unsigned char __far*)MK_FP(0x60,0x111));	/* function key row shown? */
		if (pc98_fkey) dos_puts("\x1B[>1h");
		vram_c = (unsigned short __far*)MK_FP(0xA000,0);
		vram_a = (unsigned short __far*)MK_FP(0xA200,0);
		attr_tab = attr_pc98;
	}
	else {
		int86(0x11,&r,&r);
		ibm_mono = ((r.x.ax & 0x30) == 0x30) ? 1 : 0;		/* 80x25 monochrome initial video mode */
		r.x.ax = ibm_mono ? 0x0007 : 0x0003; int86(0x10,&r,&r);
		r.h.ah = 0x01; r.x.cx = 0x2000; int86(0x10,&r,&r);	/* cursor off */
		vram_c = (unsigned short __far*)MK_FP(ibm_mono ? 0xB000 : 0xB800,0);
		attr_tab = ibm_mono ? attr_mono : attr_color;
	}

	for (i=0;i < 80u*25u;i++) put_ch(i%80u,i/80u,COL_NORM,' ');
}

static void video_exit(void) {
	union REGS r;

	if (pc98) {
		r.h.ah = 0x11; int86(0x18,&r,&r);			/* cursor on */
		if (pc98_fkey) dos_puts("\x1B[>1l");
		dos_puts(pc98_fkey ? "\x1B[24;1H" : "\x1B[25;1H");
	}
	else {
		r.h.ah = 0x01; r.x.cx = ibm_mono ? 0x0B0C : 0x0607; int86(0x10,&r,&r);
		r.h.ah = 0x02; r.h.bh = 0; r.x.dx = 0x1800; int86(0x10,&r,&r);	/* row 24 col 0 */
	}
}

/* ----------------------------------------------------------- test groups */
#define GRID_TOP	2
#define GRID_ROWS	20
#define GRID_COLS	4
#define CELL_W		20
#define LOG_FAILS	10

static const char*	grp_name;
static unsigned		grp_cell = 0;
static unsigned long	grp_tests;
static unsigned		grp_fails;
static unsigned char	grp_info,grp_skip;
static unsigned		total_pass = 0,total_fail = 0,total_info = 0,total_skip = 0;
static char		diffbuf[256];
static char		linebuf[256];

static void cell_draw(int col,const char *status) {
	unsigned x = (grp_cell / GRID_ROWS) * CELL_W,y = GRID_TOP + (grp_cell % GRID_ROWS);

	put_strpad(x,y,11,COL_NORM,grp_name);
	put_strpad(x+12,y,7,col,status);
}

static void log_commit(void) {
	if (logf) {
		fflush(logf);
		if (fsync(fileno(logf)) != 0) {
			/* DOS before 3.30 has no commit call. Closing the file updates the directory entry */
			fclose(logf);
			logf = fopen("SSE.TXT","a");
		}
	}
}

/* screen page full: commit results to disk, then clear the grid for the next page */
static void page_done(void) {
	unsigned x,y;

	log_commit();
	for (y=GRID_TOP;y < GRID_TOP+GRID_ROWS;y++) {
		for (x=0;x < 80;x++) put_ch(x,y,COL_NORM,' ');
	}
	grp_cell = 0;
}

static void begin(const char *name) {
	grp_name = name;
	grp_tests = 0;
	grp_fails = 0;
	grp_info = 0;
	grp_skip = 0;
	cell_draw(COL_RUN,"...");
}

static void end(void) {
	char tmp[16];
	int col;

	if (grp_fails) {
		sprintf(tmp,"FAIL%3u",grp_fails > 999 ? 999 : grp_fails);
		col = COL_FAIL;
		total_fail++;
	}
	else if (grp_skip) {
		strcpy(tmp,"SKIP");
		col = COL_SKIP;
		total_skip++;
	}
	else if (grp_info) {
		strcpy(tmp,"INFO");
		col = COL_INFO;
		total_info++;
	}
	else {
		strcpy(tmp,"PASS");
		col = COL_PASS;
		total_pass++;
	}

	cell_draw(col,tmp);
	if (logf) {
		fprintf(logf,"%-12s %-8s tests=%lu fails=%u\n",grp_name,tmp,grp_tests,grp_fails);
		fflush(logf);
	}
	if (++grp_cell >= GRID_ROWS * GRID_COLS) page_done();
}

static void show_bottom(unsigned y,int col,const char *s) {
	put_strpad(0,y,80,col,s);
}

static void failv(int with_diff,const char *fmt,va_list va) {
	grp_fails++;
	if (grp_fails <= LOG_FAILS) {
		vsprintf(linebuf,fmt,va);
		if (logf) fprintf(logf,"  FAIL %s: %s%s\n",grp_name,linebuf,with_diff ? diffbuf : "");
		if (grp_fails == 1) {
			char tmp[96];

			sprintf(tmp,"FAIL %s: ",grp_name);
			strncat(tmp,linebuf,sizeof(tmp)-1-strlen(tmp));
			show_bottom(23,COL_FAIL,tmp);
			show_bottom(24,COL_FAIL,with_diff ? diffbuf : "");
		}
	}
}

/* failure, message only */
static void failm(const char *fmt,...) {
	va_list va;
	va_start(va,fmt);
	failv(0,fmt,va);
	va_end(va);
}

static void info(const char *fmt,...) {
	va_list va;
	char tmp[96];

	grp_info = 1;
	va_start(va,fmt);
	vsprintf(linebuf,fmt,va);
	va_end(va);
	if (logf) fprintf(logf,"  INFO %s: %s\n",grp_name,linebuf);
	sprintf(tmp,"INFO %s: ",grp_name);
	strncat(tmp,linebuf,sizeof(tmp)-1-strlen(tmp));
	show_bottom(22,COL_INFO,tmp);
}

/* count a check that is not done through verify() */
static int checkm(int ok) {
	grp_tests++;
	return ok;
}


/* u64 as hex, rotating buffers so that several can be used in one printf */
static char hxb[8][40];
static unsigned hxi = 0;

static const char *hx(u64 v) {
	char *p = hxb[(hxi++) & 7];
	sprintf(p,"%08lX%08lX",(unsigned long)(v >> 32u),(unsigned long)v);
	return p;
}

/* ------------------------------------------------------- thunk emitter */
#define DO(v)		((unsigned)FP_OFF((void __far*)&(v)))	/* DGROUP offset */

static unsigned here(void) {
	return FP_OFF(tp);
}

static void E(unsigned b) {
	*tp++ = (unsigned char)b;
}

static void EW(unsigned w) {
	E(w & 0xFF);
	E(w >> 8);
}

static void ED(unsigned long d) {
	EW((unsigned)(d & 0xFFFFul));
	EW((unsigned)(d >> 16ul));
}

static void EB(unsigned n,...) {
	va_list va;

	va_start(va,n);
	while (n-- > 0) E(va_arg(va,unsigned));
	va_end(va);
}


/* ----------------------------------------------------------- the runner */
/* Each test runs RUNS times and the last run is checked: a dynamic recompiler
 * (DOSBox-X dynamic cores) may run new code with its interpreter at first and
 * translate it only when it runs again. Every test gives the same result on
 * every run. Interrupts are disabled while the test code runs: in real mode
 * the #GP vector 0Dh is also IRQ 5 */
#define RUNS		2

static void run1(void) {
	x_cnt = 0;
	x_active = 1;
	__asm {
		pushf
		cli
		push	bp
		push	si
		push	di
		push	bx
		push	cx
		push	dx
		push	es
		push	ds
		mov	ax,seg mmi			; Watcom does not keep DS = DGROUP in the large model
		mov	ds,ax
		mov	ax,es_in
		mov	es,ax
		call	dword ptr thunk_ptr
		pop	ds
		pop	es
		pop	dx
		pop	cx
		pop	bx
		pop	di
		pop	si
		pop	bp
		popf
	}
	x_active = 0;
}

static void run(void) {
	unsigned k;

	for (k=0;k < RUNS;k++) run1();
}

static void (__interrupt __far *old6)();
static void (__interrupt __far *old7)();
static void (__interrupt __far *oldd)();
static void (__interrupt __far *old13)();

#define XHANDLER(name,vec,old) \
static void __interrupt __far __loadds name(union INTPACK r) { \
	if (x_active && r.w.cs == thunk_seg) { \
		x_cnt++; x_vec = vec; x_ip = r.w.ip; r.w.ip = x_land; \
		return; \
	} \
	_chain_intr(old); \
}

XHANDLER(h6,6,old6)
XHANDLER(h7,7,old7)
XHANDLER(hd,0x0D,oldd)
XHANDLER(h13,0x13,old13)

static void hook(void) {
	old6 = _dos_getvect(6); _dos_setvect(6,h6);
	old7 = _dos_getvect(7); _dos_setvect(7,h7);
	oldd = _dos_getvect(0x0D); _dos_setvect(0x0D,hd);
	old13 = _dos_getvect(0x13); _dos_setvect(0x13,h13);
}

static void unhook(void) {
	_dos_setvect(6,old6);
	_dos_setvect(7,old7);
	_dos_setvect(0x0D,oldd);
	_dos_setvect(0x13,old13);
}

static const char *vname(unsigned v) {
	switch (v) {
		case 0:		return "none";
		case 6:		return "#UD";
		case 7:		return "#NM";
		case 0x0D:	return "#GP";
		case 0x13:	return "#XM";
	}
	return "?";
}

/* --------------------------------------------- standard test framing */
#define MXCSR_DEF	0x1F80ul

/* Default state: background values in MM0-MM7, XMM0-XMM7, the general
 * registers and memory, flags with every arithmetic flag set and IF clear */
static void setup(void) {
	unsigned r,k;

	for (r=0;r < 8;r++) mmi[r] = 0x0101010101010101ull * (u64)(0x10u + r * 0x11u);
	for (r=0;r < 8;r++) for (k=0;k < 4;k++) xmi[r][k] = 0x3F800000ul + ((u32)r << 20) + ((u32)k << 8) + 0x11ul;
	for (k=0;k < 16*8;k++) mem[k] = (unsigned char)(0xA5u ^ (k * 7u));
	gri[0] = 0x11223344ul; gri[1] = 0x55667788ul; gri[2] = 0x99AABBCCul; gri[3] = 0xDDEEFF00ul;
	gri[4] = 0;            gri[5] = 0x13579BDFul; gri[6] = 0x2468ACE0ul; gri[7] = 0x00000010ul;
	fli = 0x08D7;
	mxi = MXCSR_DEF;
	es_in = dgroup;
	x_want = 0;
	if (tarea_seg) {
		/* after the previous thunk, on a paragraph boundary */
		if (FP_SEG(tp) == thunk_seg) tarea_pos += (here() + 15u) >> 4u;
		if (tarea_pos + THUNK_PARAS > TAREA_PARAS) tarea_pos = 0;
		thunk_seg = tarea_seg + tarea_pos;
		tp = (unsigned char __far*)MK_FP(thunk_seg,0);
	}
	else {
		thunk_seg = FP_SEG(thunk);
		tp = thunk;
	}
	thunk_ptr = (void (__far*)(void))tp;
}

#define MO(slot)	((unsigned)FP_OFF((void __far*)(mem + (slot) * 16u)))	/* DGROUP offset of a 16-byte slot */

/* load the general registers, MM0-MM7, XMM0-XMM7, MXCSR and FLAGS */
static void e_pre(void) {
	unsigned r;

	for (r=0;r < 8;r++) {
		if (r == 4) continue;
		EB(3, 0x66,0x8B,0x06 | (r << 3)); EW(DO(gri[r]));	/* mov r32,[gri+r*4] */
	}
	for (r=0;r < 8;r++) {
		EB(3, 0x0F,0x6F,0x06 | (r << 3)); EW(DO(mmi[r]));	/* movq mmr,[mmi+r*8] */
	}
	for (r=0;r < 8;r++) {
		EB(3, 0x0F,0x10,0x06 | (r << 3)); EW(DO(xmi[r]));	/* movups xmmr,[xmi+r*16] */
	}
	EB(3, 0x0F,0xAE,0x16); EW(DO(mxi));				/* ldmxcsr [mxi] */
	EB(2, 0xFF,0x36); EW(DO(fli));					/* push word [fli] */
	E(0x9D);							/* popf */
}

/* landing point (also where a fault resumes), store FLAGS, MXCSR, XMM0-XMM7, MM0-MM7, the general registers */
static void e_post(void) {
	unsigned r;

	x_land = here();
	E(0x9C); EB(2, 0x8F,0x06); EW(DO(flo));				/* pushf; pop word [flo] */
	EB(3, 0x0F,0xAE,0x1E); EW(DO(mxo));				/* stmxcsr [mxo] */
	for (r=0;r < 8;r++) {
		EB(3, 0x0F,0x11,0x06 | (r << 3)); EW(DO(xmo[r]));	/* movups [xmo+r*16],xmmr */
	}
	for (r=0;r < 8;r++) {
		EB(3, 0x0F,0x7F,0x06 | (r << 3)); EW(DO(mmo[r]));	/* movq [mmo+r*8],mmr */
	}
	for (r=0;r < 8;r++) {
		if (r == 4) continue;
		EB(3, 0x66,0x89,0x06 | (r << 3)); EW(DO(gro[r]));	/* mov [gro+r*4],r32 */
	}
	E(0xCB);							/* retf */
}

/* expected = input */
static void expect_same(void) {
	memcpy(mme,mmi,sizeof(mme));
	memcpy(xme,xmi,sizeof(xme));
	memcpy(gre,gri,sizeof(gre));
	memcpy(meme,mem,sizeof(meme));
	fle = fli;
	mxe = mxi;
	x_want = 0;
}

static const char *rn32[8] = { "EAX","ECX","EDX","EBX","ESP","EBP","ESI","EDI" };

static const char *x4(const u32 *v) {
	char *p = hxb[(hxi++) & 7];
	sprintf(p,"%08lX:%08lX:%08lX:%08lX",v[3],v[2],v[1],v[0]);
	return p;
}

/* compare the state after the test against the expected state */
static int verify(const char *what) {
	unsigned r;

	grp_tests++;
	if (x_cnt != (x_want ? 1u : 0u) || (x_want && x_vec != x_want)) {
		if (x_cnt) failm("%s: %s at %04X, expected %s",what,vname(x_vec),x_ip,vname(x_want));
		else failm("%s: no exception, expected %s",what,vname(x_want));
		return 0;
	}
	for (r=0;r < 8;r++) {
		if (memcmp(xmo[r],xme[r],16)) {
			failm("%s: XMM%u = %s, expected %s",what,r,x4(xmo[r]),x4(xme[r]));
			return 0;
		}
	}
	if (mxo != mxe) {
		failm("%s: MXCSR = %08lX, expected %08lX",what,mxo,mxe);
		return 0;
	}
	for (r=0;r < 8;r++) {
		if (mmo[r] != mme[r]) {
			failm("%s: MM%u = %s, expected %s",what,r,hx(mmo[r]),hx(mme[r]));
			return 0;
		}
	}
	for (r=0;r < 8;r++) {
		if (r == 4) continue;
		if (gro[r] != gre[r]) {
			failm("%s: %s = %08lX, expected %08lX",what,rn32[r],gro[r],gre[r]);
			return 0;
		}
	}
	for (r=0;r < 16*8;r++) {
		if (mem[r] != meme[r]) {
			failm("%s: memory byte %u = %02X, expected %02X",what,r,mem[r],meme[r]);
			return 0;
		}
	}
	if ((flo ^ fle) & 0x0FD5) {
		failm("%s: FLAGS %04X, expected %04X",what,flo,fle);
		return 0;
	}
	return 1;
}

static u32 mem32(unsigned o) {
	u32 v;
	memcpy(&v,mem + o,4);
	return v;
}

static void set32(unsigned char *p,unsigned o,u32 v) {
	memcpy(p + o,&v,4);
}

/* =================================================== float reference */
/* MXCSR flags */
#define F_IE		0x01u
#define F_DE		0x02u
#define F_ZE		0x04u
#define F_OE		0x08u
#define F_UE		0x10u
#define F_PE		0x20u

#define QNAN_DEF	0xFFC00000ul

static unsigned		g_rc;		/* rounding control 0-3 */
static unsigned		g_ftz;
static unsigned		g_um;		/* underflow masked */
static unsigned		g_om;		/* overflow masked */

static void mode_from(u32 mx) {
	g_rc = (unsigned)(mx >> 13) & 3u;
	g_ftz = (mx & 0x8000ul) ? 1 : 0;
	g_um = (mx & 0x0800ul) ? 1 : 0;
	g_om = (mx & 0x0400ul) ? 1 : 0;
}

#define SGN(x)		((unsigned)((x) >> 31))
#define EXPF(x)		((unsigned)((x) >> 23) & 0xFFu)
#define MANF(x)		((x) & 0x7FFFFFul)

static int f_isnan(u32 x) { return EXPF(x) == 0xFFu && MANF(x) != 0; }
static int f_issnan(u32 x) { return f_isnan(x) && !(x & 0x400000ul); }
static int f_isinf(u32 x) { return (x & 0x7FFFFFFFul) == 0x7F800000ul; }
static int f_iszero(u32 x) { return (x & 0x7FFFFFFFul) == 0; }
static int f_isden(u32 x) { return EXPF(x) == 0 && MANF(x) != 0; }

/* value = m * 2^e, m < 2^24 */
static void f_unp(u32 x,int *e,u32 *m) {
	if (EXPF(x)) {
		*m = MANF(x) | 0x800000ul;
		*e = (int)EXPF(x) - 150;
	}
	else {
		*m = MANF(x);
		*e = -149;
	}
}

/* round m right by sh bits in the current rounding mode, *inx = inexact */
static u64 rnd(u64 m,unsigned sh,unsigned sign,int *inx) {
	u64 q,rem,half;

	if (sh == 0) { *inx = 0; return m; }
	if (sh >= 64u) {
		q = 0; rem = m; half = 0;
		*inx = (rem != 0);
		if (!*inx) return 0;
		if ((g_rc == 1 && sign) || (g_rc == 2 && !sign)) return 1;
		return 0;					/* nearest: m < 2^63 is below half */
	}
	q = m >> sh;
	rem = m & ((((u64)1) << sh) - 1u);
	half = ((u64)1) << (sh - 1u);
	*inx = (rem != 0);
	if (rem) {
		switch (g_rc) {
			case 0: if (rem > half || (rem == half && (q & 1u))) q++; break;
			case 1: if (sign) q++; break;
			case 2: if (!sign) q++; break;
			default: break;
		}
	}
	return q;
}

/* round and pack sign * m * 2^e, the post-computation flags to *post */
static u32 rpack(unsigned sign,int e,u64 m,unsigned *post) {
	long E;
	u64 q;
	int inx,tiny;
	u32 s = (u32)sign << 31;

	if (m == 0) return s;
	while (!(m & 0x4000000000000000ull)) {
		if (!(m & 0x7FFF800000000000ull)) { m <<= 16; e -= 16; }
		else { m <<= 1; e--; }
	}
	/* value = (m / 2^62) * 2^(e+62), biased exponent */
	E = (long)e + 62l + 127l;
	tiny = 0;
	if (E < 1) {
		tiny = 1;
		if (E == 0) {
			/* tininess after rounding: round to 24 bits with an unbounded exponent */
			q = rnd(m,39,sign,&inx);
			if (q >= 0x1000000ull) tiny = 0;
		}
	}
	if (tiny) {
		long sh = 39l + 1l - E;

		if (g_ftz && g_um) {
			*post |= F_UE | F_PE;
			return s;
		}
		if (!g_um) {
			/* unmasked: no result is written, PE if the 24-bit rounding is inexact */
			rnd(m,39,sign,&inx);
			*post |= F_UE | (inx ? F_PE : 0u);
			return s;
		}
		q = rnd(m,sh > 64l ? 64u : (unsigned)sh,sign,&inx);
		if (inx) *post |= F_PE;
		if (inx) *post |= F_UE;
		return s | (u32)q;		/* q = 800000h is the smallest normal */
	}
	q = rnd(m,39,sign,&inx);
	if (q >= 0x1000000ull) { q >>= 1; E++; }
	if (inx) *post |= F_PE;
	if (E >= 255l) {
		/* masked: PE always (the result is infinity or the largest number),
		 * unmasked: no result is written, PE if the 24-bit rounding is inexact */
		*post |= F_OE | ((g_om || inx) ? F_PE : 0u);
		if (g_rc == 3 || (g_rc == 1 && !sign) || (g_rc == 2 && sign)) return s | 0x7F7FFFFFul;
		return s | 0x7F800000ul;
	}
	return s | ((u32)E << 23) | ((u32)q & 0x7FFFFFul);
}

static u32 nan2(u32 a,u32 b,unsigned *pre) {
	if (f_issnan(a) || f_issnan(b)) *pre |= F_IE;
	if (f_isnan(a)) return a | 0x400000ul;
	return b | 0x400000ul;
}

static u32 f_add(u32 a,u32 b,int sub,unsigned *pre,unsigned *post) {
	int ea,eb,d;
	u32 ma,mb;
	unsigned sa,sb;
	u64 A,B,S;

	if (f_isnan(a) || f_isnan(b)) return nan2(a,b,pre);
	if (sub) b ^= 0x80000000ul;
	if (f_isden(a) || f_isden(b)) *pre |= F_DE;
	sa = SGN(a); sb = SGN(b);
	if (f_isinf(a) && f_isinf(b) && sa != sb) { *pre |= F_IE; return QNAN_DEF; }
	if (f_isinf(a)) return a;
	if (f_isinf(b)) return b;
	if (f_iszero(a) && f_iszero(b)) {
		if (sa == sb) return a;
		return g_rc == 1 ? 0x80000000ul : 0;
	}
	f_unp(a,&ea,&ma); f_unp(b,&eb,&mb);
	if (ea < eb || (ea == eb && ma < mb)) {
		u32 t; int te; unsigned ts;
		t = ma; ma = mb; mb = t;
		te = ea; ea = eb; eb = te;
		ts = sa; sa = sb; sb = ts;
	}
	A = (u64)ma << 38; B = (u64)mb << 38;
	d = ea - eb;
	if (d >= 63) B = B ? 1 : 0;
	else if (d > 0) B = (B >> d) | ((B & ((((u64)1) << d) - 1u)) ? 1 : 0);
	if (sa == sb) S = A + B;
	else S = A - B;
	if (S == 0) return g_rc == 1 ? 0x80000000ul : 0;
	return rpack(sa,ea - 38,S,post);
}

static u32 f_mul(u32 a,u32 b,unsigned *pre,unsigned *post) {
	int ea,eb;
	u32 ma,mb;
	unsigned s;

	if (f_isnan(a) || f_isnan(b)) return nan2(a,b,pre);
	s = SGN(a) ^ SGN(b);
	if ((f_isinf(a) && f_iszero(b)) || (f_iszero(a) && f_isinf(b))) { *pre |= F_IE; return QNAN_DEF; }
	if (f_isden(a) || f_isden(b)) *pre |= F_DE;
	if (f_isinf(a) || f_isinf(b)) return ((u32)s << 31) | 0x7F800000ul;
	if (f_iszero(a) || f_iszero(b)) return (u32)s << 31;
	f_unp(a,&ea,&ma); f_unp(b,&eb,&mb);
	return rpack(s,ea + eb,(u64)ma * (u64)mb,post);
}

static void f_norm(int *e,u32 *m) {
	while (!(*m & 0x800000ul)) { *m <<= 1; (*e)--; }
}

static u32 f_div(u32 a,u32 b,unsigned *pre,unsigned *post) {
	int ea,eb;
	u32 ma,mb;
	unsigned s;
	u64 q,r;

	if (f_isnan(a) || f_isnan(b)) return nan2(a,b,pre);
	s = SGN(a) ^ SGN(b);
	if ((f_isinf(a) && f_isinf(b)) || (f_iszero(a) && f_iszero(b))) { *pre |= F_IE; return QNAN_DEF; }
	if (f_iszero(b) && !f_isinf(a)) { *pre |= F_ZE; return ((u32)s << 31) | 0x7F800000ul; }	/* no DE for a denormal dividend */
	if (f_isden(a) || f_isden(b)) *pre |= F_DE;
	if (f_isinf(a)) return ((u32)s << 31) | 0x7F800000ul;
	if (f_isinf(b)) return (u32)s << 31;
	if (f_iszero(a)) return (u32)s << 31;
	f_unp(a,&ea,&ma); f_unp(b,&eb,&mb);
	f_norm(&ea,&ma); f_norm(&eb,&mb);
	q = ((u64)ma << 39) / (u64)mb;
	r = ((u64)ma << 39) % (u64)mb;
	return rpack(s,ea - 40 - eb,(q << 1) | (r ? 1u : 0u),post);
}

static u32 isqrt64(u64 v,int *exact) {
	u64 res = 0,bit = ((u64)1) << 62;

	while (bit > v) bit >>= 2;
	while (bit) {
		if (v >= res + bit) { v -= res + bit; res = (res >> 1) + bit; }
		else res >>= 1;
		bit >>= 2;
	}
	*exact = (v == 0);
	return (u32)res;
}

static u32 f_sqrt(u32 a,unsigned *pre,unsigned *post) {
	int e,ex;
	u32 m,r;

	if (f_isnan(a)) { if (f_issnan(a)) *pre |= F_IE; return a | 0x400000ul; }
	if (f_iszero(a)) return a;
	if (SGN(a)) { *pre |= F_IE; return QNAN_DEF; }
	if (f_isinf(a)) return a;
	if (f_isden(a)) *pre |= F_DE;
	f_unp(a,&e,&m);
	f_norm(&e,&m);
	if (e & 1) { m <<= 1; e--; }
	r = isqrt64((u64)m << 38,&ex);
	e -= 38;
	return rpack(0,e / 2 - 1,((u64)r << 1) | (ex ? 0u : 1u),post);
}

/* compare: 0 lt, 1 eq, 2 gt, 3 unordered */
static unsigned f_cmp(u32 a,u32 b) {
	long ia,ib;

	if (f_isnan(a) || f_isnan(b)) return 3;
	if (f_iszero(a) && f_iszero(b)) return 1;
	ia = SGN(a) ? -(long)(a & 0x7FFFFFFFul) : (long)a;
	ib = SGN(b) ? -(long)(b & 0x7FFFFFFFul) : (long)b;
	return ia < ib ? 0 : (ia == ib ? 1 : 2);
}

static u32 f_minmax(u32 a,u32 b,int max,unsigned *pre) {
	unsigned c;

	if (f_isnan(a) || f_isnan(b)) { *pre |= F_IE; return b; }
	if (f_isden(a) || f_isden(b)) *pre |= F_DE;
	c = f_cmp(a,b);
	if (max) return c == 2 ? a : b;
	return c == 0 ? a : b;
}

static u32 f_cmpp(u32 a,u32 b,unsigned pred,unsigned *pre) {
	unsigned c = f_cmp(a,b),t = 0;

	if (f_issnan(a) || f_issnan(b)) *pre |= F_IE;
	else if (c == 3 && (pred == 1 || pred == 2 || pred == 5 || pred == 6)) *pre |= F_IE;
	if (c != 3 && (f_isden(a) || f_isden(b))) *pre |= F_DE;
	switch (pred & 7u) {
		case 0: t = (c == 1); break;			/* EQ */
		case 1: t = (c == 0); break;			/* LT */
		case 2: t = (c == 0 || c == 1); break;		/* LE */
		case 3: t = (c == 3); break;			/* UNORD */
		case 4: t = (c != 1); break;			/* NEQ */
		case 5: t = !(c == 0); break;			/* NLT */
		case 6: t = !(c == 0 || c == 1); break;		/* NLE */
		case 7: t = (c != 3); break;			/* ORD */
	}
	return t ? 0xFFFFFFFFul : 0;
}

static u32 f_fromint(long v,unsigned *post) {
	u32 u;
	unsigned s = 0;

	if (v == 0) return 0;
	u = (u32)v;
	if (v < 0) { s = 1; u = (u32)0 - u; }
	return rpack(s,0,(u64)u,post);
}

/* float to int32, trunc = round toward zero */
static u32 f_toint(u32 a,int trunc,unsigned *pre,unsigned *post) {
	int e,inx;
	u32 m;
	u64 q;
	unsigned s = SGN(a),rcs = g_rc;

	if (f_isnan(a) || f_isinf(a)) { *pre |= F_IE; return 0x80000000ul; }
	if (f_iszero(a)) return 0;
	f_unp(a,&e,&m);
	if (e >= 0) {
		if (e > 8) { *pre |= F_IE; return 0x80000000ul; }
		q = (u64)m << e;
		inx = 0;
	}
	else {
		if (trunc) g_rc = 3;
		q = rnd((u64)m,(unsigned)(-e) > 64u ? 64u : (unsigned)(-e),s,&inx);
		g_rc = rcs;
	}
	if (q > (s ? 0x80000000ull : 0x7FFFFFFFull)) { *pre |= F_IE; return 0x80000000ul; }
	if (inx) *post |= F_PE;
	return s ? (u32)0 - (u32)q : (u32)q;
}

/* operation kinds */
enum { K_ADD=0,K_SUB,K_MUL,K_DIV,K_MIN,K_MAX,K_SQRT,K_CMP };

static u32 fp_lane(unsigned kind,u32 a,u32 b,unsigned imm,unsigned *pre,unsigned *post) {
	switch (kind) {
		case K_ADD:	return f_add(a,b,0,pre,post);
		case K_SUB:	return f_add(a,b,1,pre,post);
		case K_MUL:	return f_mul(a,b,pre,post);
		case K_DIV:	return f_div(a,b,pre,post);
		case K_MIN:	return f_minmax(a,b,0,pre);
		case K_MAX:	return f_minmax(a,b,1,pre);
		case K_SQRT:	return f_sqrt(b,pre,post);
		case K_CMP:	return f_cmpp(a,b,imm,pre);
	}
	return 0;
}

static unsigned xm_vector(void) {
	return (cr4_cur & 0x400ul) ? 0x13u : 6u;
}

/* apply the exception rules of MXCSR mxi to lane results: pre-computation
 * exceptions (IE, DE, ZE) of all lanes first, an unmasked one stops the
 * instruction, then post-computation (OE, UE, PE). Returns 1 if the
 * destination is written */
static int fp_resolve(unsigned pre,unsigned post) {
	unsigned um = (unsigned)(~(mxi >> 7)) & 0x3Fu;

	if (pre & um) {
		mxe = mxi | pre;
		x_want = xm_vector();
		return 0;
	}
	mxe = mxi | pre | post;
	if (post & um) {
		x_want = xm_vector();
		return 0;
	}
	return 1;
}

/* operands: edge values, then pseudo-random values */
static const u32 fv_fixed[] = {
	0x00000000ul,0x80000000ul,0x00000001ul,0x80000001ul,0x007FFFFFul,0x807FFFFFul,0x00400000ul,0x00800000ul,
	0x80800000ul,0x00800001ul,0x00FFFFFFul,0x3F800000ul,0xBF800000ul,0x3FC00000ul,0x3F7FFFFFul,0x3F800001ul,
	0x40000000ul,0xC0400000ul,0x7F7FFFFFul,0xFF7FFFFFul,0x7F000000ul,0x7F800000ul,0xFF800000ul,0x7FC00000ul,
	0xFFC00000ul,0x7F800001ul,0xFFBFFFFFul,0x7FC12345ul,0x33800000ul,0x4B800000ul,0x1F800000ul,0x5F800000ul,
	0x0C000000ul,0x34000000ul,0x3EAAAAABul,0x40490FDBul,0x3F000000ul,0xBFC00000ul,0x00000003ul,0x40400000ul
};
#define NFIX		(sizeof(fv_fixed) / sizeof(fv_fixed[0]))
#define NFV		52
static u32 fv[NFV];

static u64 rng_state = 0x9E3779B97F4A7C15ull;

static u32 rng32(void) {
	rng_state = rng_state * 6364136223846793005ull + 1442695040888963407ull;
	return (u32)(rng_state >> 32);
}

static void init_vec(void) {
	unsigned i;

	for (i=0;i < NFIX;i++) fv[i] = fv_fixed[i];
	for (;i < NFV;i++) {
		u32 r = rng32();
		/* exponents spread over the whole range, some near the ends */
		unsigned ex = (unsigned)(rng32() % 254u) + 1u;
		if (i & 1) ex = (i & 2) ? (unsigned)(rng32() % 30u) + 1u : 254u - (unsigned)(rng32() % 30u);
		fv[i] = (r & 0x807FFFFFul) | ((u32)ex << 23);
	}
}

/* ---------------------------------------------------- CPU detection */
static void cpuid_regs(unsigned long leaf) {
	setup();
	EB(2, 0x66,0xB8); ED(leaf); EB(3, 0x66,0x31,0xC9);		/* mov eax,leaf; xor ecx,ecx */
	EB(2, 0x0F,0xA2);						/* cpuid */
	EB(2, 0x66,0xA3); EW(DO(gro[0]));
	EB(3, 0x66,0x89,0x0E); EW(DO(gro[1]));
	EB(3, 0x66,0x89,0x16); EW(DO(gro[2]));
	EB(3, 0x66,0x89,0x1E); EW(DO(gro[3]));
	E(0xCB);
	run();
}

static void detect_cpu(void) {
	/* 386: FLAGS bits 12-14 can be set in real mode (cleared on 8086 and 286) */
	setup();
	EB(10, 0x9C,0x58,0x25,0xFF,0x0F,0x0D,0x00,0x70,0x50,0x9D);	/* pushf; pop ax; and ax,0FFFh; or ax,7000h; push ax; popf */
	EB(3, 0x9C,0x58,0xA3); EW(DO(tmpw));				/* pushf; pop ax; mov [tmpw],ax */
	EB(5, 0xB8,0x02,0x00,0x50,0x9D);				/* mov ax,0002h; push ax; popf */
	E(0xCB);
	run();
	c_386 = ((tmpw & 0xF000u) != 0xF000u && (tmpw & 0x7000u) != 0) ? 1 : 0;
	strcpy(cpu_name,c_386 ? "386 or later" : "8086/286");
	if (!c_386) return;

	setup();
	EB(4, 0x0F,0x01,0xE0,0xA3); EW(DO(tmpw)); E(0xCB);		/* smsw ax; mov [tmpw],ax */
	run();
	c_v86 = (tmpw & 1) ? 1 : 0;

	/* CPUID: the ID flag (EFLAGS bit 21) can be toggled */
	setup();
	EB(4, 0x66,0x9C,0x66,0x58);					/* pushfd; pop eax */
	EB(3, 0x66,0x89,0xC1);						/* mov ecx,eax */
	EB(2, 0x66,0x35); ED(0x00200000ul);				/* xor eax,200000h */
	EB(4, 0x66,0x50,0x66,0x9D);					/* push eax; popfd */
	EB(4, 0x66,0x9C,0x66,0x58);					/* pushfd; pop eax */
	EB(4, 0x66,0x51,0x66,0x9D);					/* push ecx; popfd */
	EB(2, 0x66,0xA3); EW(DO(gro[0]));
	EB(3, 0x66,0x89,0x0E); EW(DO(gro[1]));
	E(0xCB);
	run();
	c_cpuid = ((gro[0] ^ gro[1]) & 0x00200000ul) ? 1 : 0;
	if (!c_cpuid) {
		strcpy(cpu_name,"386 or later, no CPUID");
		return;
	}

	cpuid_regs(0);
	c_maxleaf = gro[0];
	memcpy(c_vendor+0,&gro[3],4);
	memcpy(c_vendor+4,&gro[2],4);
	memcpy(c_vendor+8,&gro[1],4);
	c_vendor[12] = 0;
	c_intel = strcmp(c_vendor,"GenuineIntel") == 0 ? 1 : 0;
	if (c_maxleaf >= 1ul) {
		cpuid_regs(1);
		c_sig = gro[0];
		c_feat = gro[2];
	}
	c_mmx = (c_feat & 0x00800000ul) ? 1 : 0;
	c_fxsr = (c_feat & 0x01000000ul) ? 1 : 0;
	c_sse = (c_feat & 0x02000000ul) ? 1 : 0;
	c_sse2 = (c_feat & 0x04000000ul) ? 1 : 0;
	sprintf(cpu_name,"%s family %lu model %lu stepping %lu%s%s%s%s",c_vendor,
		(c_sig >> 8ul) & 0xFul,(c_sig >> 4ul) & 0xFul,c_sig & 0xFul,
		c_mmx ? ", MMX" : ", no MMX",c_sse ? ", SSE" : ", no SSE",c_sse2 ? ", SSE2" : "",c_v86 ? ", V86 mode" : "");
}

/* write CR4 (and remember it) */
static void set_cr4(unsigned long v) {
	cr4_cur = v;
	setup();
	EB(2, 0x66,0xA1); EW(DO(cr4_cur));				/* mov eax,[cr4_cur] */
	EB(3, 0x0F,0x22,0xE0);						/* mov cr4,eax */
	E(0xCB);
	run();
}

static void get_cr(void) {
	setup();
	EB(3, 0x0F,0x20,0xE0); EB(2, 0x66,0xA3); EW(DO(cr4_save));	/* mov eax,cr4 */
	EB(3, 0x0F,0x20,0xC0); EB(2, 0x66,0xA3); EW(DO(cr0_save));	/* mov eax,cr0 */
	E(0xCB);
	run();
}

/* =========================================================== TESTS */

/* ------------------------------------------------------- CPUID */
static void t_cpuid(void) {
	unsigned long l;

	begin("CPUID");
	for (l=0;l <= c_maxleaf && l <= 3ul;l++) {
		cpuid_regs(l);
		info("%08lX: %08lX %08lX %08lX %08lX",l,gro[0],gro[3],gro[1],gro[2]);
	}
	cpuid_regs(0x80000000ul);
	info("80000000: %08lX %08lX %08lX %08lX",gro[0],gro[3],gro[1],gro[2]);
	checkm(1);
	end();
}

/* ------------------------------------------------------- moves */
static void lanes_from_mem(u32 *d,unsigned o,unsigned n) {
	unsigned k;
	for (k=0;k < n;k++) d[k] = mem32(o + k * 4u);
}

static void t_moves(void) {
	unsigned d,s,k;
	char what[64];

	begin("MOVAPS/UPS");
	for (d=0;d < 8;d++) {
		for (s=0;s < 8;s++) {
			/* 0F 28: movaps xmm(reg),xmm(rm), 0F 29: movaps xmm(rm),xmm(reg), 0F 10/11 movups */
			static const unsigned char op[4] = { 0x28,0x29,0x10,0x11 };
			for (k=0;k < 4;k++) {
				setup(); e_pre();
				if (op[k] & 1) EB(3, 0x0F,op[k],0xC0 | (s << 3) | d);
				else EB(3, 0x0F,op[k],0xC0 | (d << 3) | s);
				e_post();
				xmi[s][0] = 0x80000001ul ^ s; xmi[s][3] = 0x7FC00000ul + s;
				expect_same(); memcpy(xme[d],xmi[s],16);
				run(); sprintf(what,"0F %02X XMM%u,XMM%u",op[k],d,s); verify(what);
			}
		}
		/* loads and stores, aligned slot 1, and unaligned +4 for MOVUPS */
		setup(); e_pre(); EB(3, 0x0F,0x28,0x06 | (d << 3)); EW(MO(1)); e_post();
		expect_same(); lanes_from_mem(xme[d],16,4);
		run(); sprintf(what,"MOVAPS XMM%u,m128",d); verify(what);
		setup(); e_pre(); EB(3, 0x0F,0x29,0x06 | (d << 3)); EW(MO(2)); e_post();
		expect_same(); memcpy(meme + 32,xmi[d],16);
		run(); sprintf(what,"MOVAPS m128,XMM%u",d); verify(what);
		setup(); e_pre(); EB(3, 0x0F,0x10,0x06 | (d << 3)); EW(MO(1) + 4u); e_post();
		expect_same(); lanes_from_mem(xme[d],20,4);
		run(); sprintf(what,"MOVUPS XMM%u,m128+4",d); verify(what);
		setup(); e_pre(); EB(3, 0x0F,0x11,0x06 | (d << 3)); EW(MO(2) + 7u); e_post();
		expect_same(); memcpy(meme + 39,xmi[d],16);
		run(); sprintf(what,"MOVUPS m128+7,XMM%u",d); verify(what);
		/* MOVNTPS m128,xmm */
		setup(); e_pre(); EB(3, 0x0F,0x2B,0x06 | (d << 3)); EW(MO(3)); e_post();
		expect_same(); memcpy(meme + 48,xmi[d],16);
		run(); sprintf(what,"MOVNTPS m128,XMM%u",d); verify(what);
	}
	end();

	begin("MOVSS");
	for (d=0;d < 8;d++) {
		s = (d + 3u) & 7u;
		/* reg-reg: only the low dword */
		setup(); e_pre(); EB(4, 0xF3,0x0F,0x10,0xC0 | (d << 3) | s); e_post();
		expect_same(); xme[d][0] = xmi[s][0];
		run(); sprintf(what,"MOVSS XMM%u,XMM%u (10)",d,s); verify(what);
		setup(); e_pre(); EB(4, 0xF3,0x0F,0x11,0xC0 | (s << 3) | d); e_post();
		expect_same(); xme[d][0] = xmi[s][0];
		run(); sprintf(what,"MOVSS XMM%u,XMM%u (11)",d,s); verify(what);
		/* load zeroes the upper three dwords */
		setup(); e_pre(); EB(4, 0xF3,0x0F,0x10,0x06 | (d << 3)); EW(MO(1) + 4u); e_post();
		expect_same(); xme[d][0] = mem32(20); xme[d][1] = xme[d][2] = xme[d][3] = 0;
		run(); sprintf(what,"MOVSS XMM%u,m32",d); verify(what);
		setup(); e_pre(); EB(4, 0xF3,0x0F,0x11,0x06 | (d << 3)); EW(MO(2) + 2u); e_post();
		expect_same(); set32(meme,34,xmi[d][0]);
		run(); sprintf(what,"MOVSS m32,XMM%u",d); verify(what);
	}
	end();

	begin("MOVLPS/HPS");
	for (d=0;d < 8;d++) {
		s = (d + 5u) & 7u;
		setup(); e_pre(); EB(3, 0x0F,0x12,0x06 | (d << 3)); EW(MO(1) + 8u); e_post();
		expect_same(); lanes_from_mem(xme[d],24,2);
		run(); sprintf(what,"MOVLPS XMM%u,m64",d); verify(what);
		setup(); e_pre(); EB(3, 0x0F,0x13,0x06 | (d << 3)); EW(MO(2) + 1u); e_post();
		expect_same(); memcpy(meme + 33,xmi[d],8);
		run(); sprintf(what,"MOVLPS m64,XMM%u",d); verify(what);
		setup(); e_pre(); EB(3, 0x0F,0x16,0x06 | (d << 3)); EW(MO(1) + 4u); e_post();
		expect_same(); lanes_from_mem(xme[d] + 2,20,2);
		run(); sprintf(what,"MOVHPS XMM%u,m64",d); verify(what);
		setup(); e_pre(); EB(3, 0x0F,0x17,0x06 | (d << 3)); EW(MO(2) + 3u); e_post();
		expect_same(); memcpy(meme + 35,xmi[d] + 2,8);
		run(); sprintf(what,"MOVHPS m64,XMM%u",d); verify(what);
		/* MOVHLPS: low qword = source high qword, MOVLHPS: high qword = source low qword */
		setup(); e_pre(); EB(3, 0x0F,0x12,0xC0 | (d << 3) | s); e_post();
		expect_same(); xme[d][0] = xmi[s][2]; xme[d][1] = xmi[s][3];
		run(); sprintf(what,"MOVHLPS XMM%u,XMM%u",d,s); verify(what);
		setup(); e_pre(); EB(3, 0x0F,0x16,0xC0 | (d << 3) | s); e_post();
		expect_same(); xme[d][2] = xmi[s][0]; xme[d][3] = xmi[s][1];
		run(); sprintf(what,"MOVLHPS XMM%u,XMM%u",d,s); verify(what);
		/* same register */
		setup(); e_pre(); EB(3, 0x0F,0x12,0xC0 | (d << 3) | d); e_post();
		expect_same(); xme[d][0] = xmi[d][2]; xme[d][1] = xmi[d][3];
		run(); sprintf(what,"MOVHLPS XMM%u,XMM%u",d,d); verify(what);
	}
	end();

	begin("MOVMSKPS");
	for (d=0;d < 8;d++) {
		for (s=0;s < 8;s++) {
			if (d == 4) continue;
			setup(); e_pre(); EB(3, 0x0F,0x50,0xC0 | (d << 3) | s); e_post();
			for (k=0;k < 4;k++) xmi[s][k] = (((s + d + k) * 5u) & 2u) ? 0x80000000ul | k : 0x7FFFFFFFul - k;
			expect_same();
			gre[d] = 0;
			for (k=0;k < 4;k++) gre[d] |= (xmi[s][k] >> 31) << k;
			run(); sprintf(what,"MOVMSKPS %s,XMM%u",rn32[d],s); verify(what);
		}
	}
	end();
}

/* -------------------------------------------- logic and shuffles */
static void t_logic(void) {
	static const struct { const char *name; unsigned char opc; } lo[7] = {
		{"ANDPS",0x54},{"ANDNPS",0x55},{"ORPS",0x56},{"XORPS",0x57},{"UNPCKLPS",0x14},{"UNPCKHPS",0x15},{"SHUFPS",0xC6}
	};
	unsigned i,k,mf,d,s,imm,n;
	u32 *a,b[4];
	char what[64];

	begin("Logic/shuf");
	for (i=0;i < 7;i++) {
		d = (i + 1u) & 7u; s = (i + 6u) & 7u;
		n = (lo[i].opc == 0xC6) ? 256u : 4u;
		for (mf=0;mf < 2;mf++) {
			for (imm=0;imm < n;imm++) {
				setup(); e_pre();
				if (mf) { EB(3, 0x0F,lo[i].opc,0x06 | (d << 3)); EW(MO(1)); }
				else EB(3, 0x0F,lo[i].opc,0xC0 | (d << 3) | s);
				if (lo[i].opc == 0xC6) E(imm);
				e_post();
				for (k=0;k < 4;k++) {
					xmi[d][k] = rng32();
					xmi[s][k] = rng32();
					set32(mem,16 + k * 4u,rng32());
				}
				expect_same();
				a = xme[d];
				if (mf) lanes_from_mem(b,16,4); else memcpy(b,xmi[s],16);
				switch (lo[i].opc) {
					case 0x54: for (k=0;k < 4;k++) a[k] &= b[k]; break;
					case 0x55: for (k=0;k < 4;k++) a[k] = ~a[k] & b[k]; break;
					case 0x56: for (k=0;k < 4;k++) a[k] |= b[k]; break;
					case 0x57: for (k=0;k < 4;k++) a[k] ^= b[k]; break;
					case 0x14: a[3] = b[1]; a[2] = xmi[d][1]; a[1] = b[0]; break;
					case 0x15: a[0] = xmi[d][2]; a[1] = b[2]; a[2] = xmi[d][3]; a[3] = b[3]; break;
					case 0xC6:
						a[0] = xmi[d][imm & 3u]; a[1] = xmi[d][(imm >> 2) & 3u];
						a[2] = b[(imm >> 4) & 3u]; a[3] = b[(imm >> 6) & 3u];
						break;
				}
				run(); sprintf(what,"%s XMM%u,%s imm %02X",lo[i].name,d,mf ? "m128" : "XMM",imm); verify(what);
			}
		}
		/* same register as both operands */
		setup(); e_pre(); EB(3, 0x0F,lo[i].opc,0xC0 | (d << 3) | d); if (lo[i].opc == 0xC6) E(0x1B); e_post();
		expect_same();
		memcpy(b,xmi[d],16); a = xme[d];
		switch (lo[i].opc) {
			case 0x54: case 0x56: break;
			case 0x55: case 0x57: a[0] = a[1] = a[2] = a[3] = 0; break;
			case 0x14: a[0] = b[0]; a[1] = b[0]; a[2] = b[1]; a[3] = b[1]; break;
			case 0x15: a[0] = b[2]; a[1] = b[2]; a[2] = b[3]; a[3] = b[3]; break;
			case 0xC6: a[0] = b[3]; a[1] = b[2]; a[2] = b[1]; a[3] = b[0]; break;
		}
		run(); sprintf(what,"%s XMM%u,XMM%u",lo[i].name,d,d); verify(what);
	}
	end();
}

/* ---------------------------------------------- float arithmetic */
struct fop {
	const char	*name;
	unsigned char	opc;
	unsigned char	kind;
	unsigned char	scalar;
};

static const struct fop fops[] = {
	{"ADDPS",0x58,K_ADD,0},	{"ADDSS",0x58,K_ADD,1},
	{"SUBPS",0x5C,K_SUB,0},	{"SUBSS",0x5C,K_SUB,1},
	{"MULPS",0x59,K_MUL,0},	{"MULSS",0x59,K_MUL,1},
	{"DIVPS",0x5E,K_DIV,0},	{"DIVSS",0x5E,K_DIV,1},
	{"MINPS",0x5D,K_MIN,0},	{"MINSS",0x5D,K_MIN,1},
	{"MAXPS",0x5F,K_MAX,0},	{"MAXSS",0x5F,K_MAX,1},
	{"SQRTPS",0x51,K_SQRT,0},{"SQRTSS",0x51,K_SQRT,1},
	{"CMPPS",0xC2,K_CMP,0},	{"CMPSS",0xC2,K_CMP,1}
};
#define NFOPS		(sizeof(fops) / sizeof(fops[0]))

static const char *rcname[4] = { "RN","RD","RU","RZ" };

/* emit the instruction: dest d, source register s or memory slot 1 (mem) */
static void e_fop(const struct fop *o,unsigned d,unsigned s,int mf,unsigned imm) {
	if (o->scalar) E(0xF3);
	if (mf) { EB(3, 0x0F,o->opc,0x06 | (d << 3)); EW(MO(1)); }
	else EB(3, 0x0F,o->opc,0xC0 | (d << 3) | s);
	if (o->kind == K_CMP) E(imm);
}

/* compute the expected state for the inputs now in xmi/mem */
static void fop_expect(const struct fop *o,unsigned d,unsigned s,int mf,unsigned imm,u32 *src) {
	unsigned k,n = o->scalar ? 1u : 4u,pre = 0,post = 0;
	u32 res[4];

	expect_same();
	mode_from(mxi);
	if (mf) lanes_from_mem(src,16,4); else memcpy(src,xmi[s],16);
	for (k=0;k < n;k++) res[k] = fp_lane(o->kind,xmi[d][k],src[k],imm,&pre,&post);
	if (fp_resolve(pre,post)) for (k=0;k < n;k++) xme[d][k] = res[k];
}

static void fop_verify(const struct fop *o,unsigned d,int mf,unsigned imm,const u32 *src) {
	unsigned k,n = o->scalar ? 1u : 4u,l = 0;
	char what[160];

	for (k=0;k < n;k++) if (xmo[d][k] != xme[d][k]) { l = k; break; }
	sprintf(what,"%s%s %s%s%s mx %04lX lane %u [%08lX,%08lX]",o->name,mf ? " m" : "",rcname[(mxi >> 13) & 3u],
		(mxi & 0x8000ul) ? " FTZ" : "",o->kind == K_CMP ? (imm & 4u ? " pN" : " p") : "",mxi,l,xmi[d][l],src[l]);
	if (o->kind == K_CMP) sprintf(what + strlen(what)," pred %u",imm);
	verify(what);
}

/* every pair of test values in lane 0, other pairs in lanes 1-3 */
static void fop_pairs(const struct fop *o,unsigned d,unsigned s,int mf,unsigned imm,unsigned part) {
	unsigned i,j,k;
	u32 src[4];
	u32 mxs = mxi;

	for (i=0;i < NFV;i++) {
		for (j=0;j < NFV;j++) {
			if (part > 1u && ((i + j * 7u) % part) != 0) continue;
			for (k=0;k < 4;k++) {
				xmi[d][k] = fv[(i + k * 11u) % NFV];
				if (mf) set32(mem,16 + k * 4u,fv[(j + k * 5u) % NFV]);
				else xmi[s][k] = fv[(j + k * 5u) % NFV];
			}
			mxi = mxs | ((i + j) & 1u ? 0x3Ful : 0ul);	/* flags already set must stay */
			fop_expect(o,d,s,mf,imm,src);
			run();
			fop_verify(o,d,mf,imm,src);
		}
	}
	mxi = mxs;
}

static void t_fop(unsigned oi) {
	const struct fop *o = &fops[oi];
	unsigned d = (oi * 3u + 1u) & 7u,s = (d + 5u) & 7u,mode,imm;

	begin(o->name);
	if (o->kind == K_CMP) {
		for (imm=0;imm < 8;imm++) {
			setup(); e_pre(); e_fop(o,d,s,0,imm); e_post();
			fop_pairs(o,d,s,0,imm,1);
			setup(); e_pre(); e_fop(o,d,s,1,imm); e_post();
			fop_pairs(o,d,s,1,imm,3);
		}
	}
	else {
		/* RN, RD, RU, RZ, then RN with FTZ, RZ with FTZ */
		for (mode=0;mode < 6;mode++) {
			setup(); e_pre(); e_fop(o,d,s,0,0); e_post();
			mxi = MXCSR_DEF | ((u32)(mode & 3u) << 13);
			if (mode == 4) mxi = MXCSR_DEF | 0x8000ul;
			if (mode == 5) mxi = MXCSR_DEF | 0x8000ul | 0x6000ul;
			fop_pairs(o,d,s,0,0,mode ? 3 : 1);
		}
		setup(); e_pre(); e_fop(o,d,s,1,0); e_post();
		fop_pairs(o,d,s,1,0,3);
	}
	end();
}

/* the predicate immediate above 7 (reserved): the result of imm & 7 is expected */
static void t_cmpimm(void) {
	unsigned sc,imm,k;
	char what[64];

	begin("CMP imm>7");
	for (sc=0;sc < 2;sc++) {
		for (imm=8;imm < 256;imm += (imm < 32 ? 1 : 37)) {
			setup(); e_pre(); if (sc) E(0xF3); EB(3, 0x0F,0xC2,0xCA); E(imm); e_post();
			for (k=0;k < 4;k++) { xmi[1][k] = fv[(imm + k * 3u) % NFV]; xmi[2][k] = fv[(imm * 7u + k) % NFV]; }
			expect_same(); mode_from(mxi);
			{
				unsigned pre = 0,n = sc ? 1u : 4u;
				u32 res[4];
				for (k=0;k < n;k++) res[k] = f_cmpp(xmi[1][k],xmi[2][k],imm & 7u,&pre);
				if (fp_resolve(pre,0)) for (k=0;k < n;k++) xme[1][k] = res[k];
			}
			run();
			sprintf(what,"%s imm %02X",sc ? "CMPSS" : "CMPPS",imm);
			verify(what);
		}
	}
	end();
}

/* unmasked exceptions: one exception unmasked at a time */
static void t_unmasked(void) {
	static const unsigned char oi_list[] = { 0,1,4,6,7,10,12,15 };	/* ADDPS ADDSS MULPS DIVPS DIVSS MAXPS SQRTPS CMPSS */
	unsigned b,i,d,s,on;
	const struct fop *o;

	begin("Unmasked");
	for (on=0;on < 2;on++) {
		set_cr4(on ? (cr4_save | 0x600ul) : ((cr4_save | 0x200ul) & ~0x400ul));
		for (b=0;b < 6;b++) {
			for (i=0;i < sizeof(oi_list);i++) {
				if (!on && b != 2) continue;		/* #UD without OSXMMEXCPT: ZE only */
				o = &fops[oi_list[i]];
				d = (i + 2u) & 7u; s = (d + 3u) & 7u;
				setup(); e_pre(); e_fop(o,d,s,0,1); e_post();
				mxi = MXCSR_DEF & ~(0x80ul << b);
				fop_pairs(o,d,s,0,1,7);
			}
		}
	}
	set_cr4(cr4_save | 0x600ul);
	end();
}

/* ------------------------------------------------------ COMISS */
static void t_comiss(void) {
	unsigned u,i,j,d,s,mf;
	char what[96];

	for (u=0;u < 2;u++) {
		begin(u ? "UCOMISS" : "COMISS");
		d = u ? 2 : 5; s = u ? 7 : 0;
		for (mf=0;mf < 2;mf++) {
			setup(); e_pre();
			if (mf) { EB(3, 0x0F,u ? 0x2E : 0x2F,0x06 | (d << 3)); EW(MO(1)); }
			else EB(3, 0x0F,u ? 0x2E : 0x2F,0xC0 | (d << 3) | s);
			e_post();
			for (i=0;i < NFV;i++) {
				for (j=0;j < NFV;j++) {
					unsigned pre = 0,c;
					u32 a = fv[i],bb = fv[j];

					xmi[d][0] = a;
					if (mf) set32(mem,16,bb); else xmi[s][0] = bb;
					fli = (i & 1) ? 0x08D7 : 0x0002;
					expect_same();
					c = f_cmp(a,bb);
					if (f_issnan(a) || f_issnan(bb) || (!u && c == 3)) pre |= F_IE;
					if (c != 3 && (f_isden(a) || f_isden(bb))) pre |= F_DE;
					fle = fli & ~0x08D5u;
					if (c == 3) fle |= 0x45u;
					else if (c == 1) fle |= 0x40u;
					else if (c == 0) fle |= 0x01u;
					if (!fp_resolve(pre,0)) fle = fli;
					run();
					sprintf(what,"%s%s [%08lX,%08lX]",u ? "UCOMISS" : "COMISS",mf ? " m32" : "",a,bb);
					verify(what);
				}
			}
		}
		end();
	}
}

/* ------------------------------------------------- conversions */
static const u32 cvi[] = {
	0x00000000ul,0x00000001ul,0xFFFFFFFFul,0x01000000ul,0x01000001ul,0x01000003ul,0x7FFFFFFFul,0x80000000ul,
	0x80000001ul,0xFEFFFFFDul,0x075BCD15ul,0x00FFFFFFul,0x7FFFFFC0ul,0x7FFFFF80ul,0xFFFFFF81ul,0x12345678ul
};
#define NCVI		(sizeof(cvi) / sizeof(cvi[0]))

static const u32 cvf_extra[] = {
	0x3F000000ul,0xBF000000ul,0x3FC00000ul,0xBFC00000ul,0x40200000ul,0xC0200000ul,0x4EFFFFFFul,0x4F000000ul,
	0xCF000000ul,0xCF000001ul,0xCEFFFFFFul,0x3F7FFFFFul,0x3F400000ul,0x3EFFFFFFul,0x4B7FFFFFul,0x4B000001ul
};

static void t_cvt(void) {
	unsigned mode,i,k,d,s,mf,form;
	unsigned pre,post;
	u32 r[2];
	char what[96];

	begin("CVTPI2PS");
	for (mode=0;mode < 4;mode++) {
		for (mf=0;mf < 2;mf++) {
			d = 3; s = 6;
			setup(); e_pre();
			if (mf) { EB(3, 0x0F,0x2A,0x06 | (d << 3)); EW(MO(1)); }
			else EB(3, 0x0F,0x2A,0xC0 | (d << 3) | s);
			e_post();
			for (i=0;i < NCVI;i++) {
				u32 lo = cvi[i],hi = cvi[(i * 7u + 3u) % NCVI];
				mxi = MXCSR_DEF | ((u32)mode << 13);
				if (mf) { set32(mem,16,lo); set32(mem,20,hi); }
				else mmi[s] = ((u64)hi << 32) | lo;
				expect_same(); mode_from(mxi);
				pre = post = 0;
				r[0] = f_fromint((long)lo,&post); r[1] = f_fromint((long)hi,&post);
				if (fp_resolve(pre,post)) { xme[d][0] = r[0]; xme[d][1] = r[1]; }
				run(); sprintf(what,"CVTPI2PS%s %s [%08lX,%08lX]",mf ? " m64" : "",rcname[mode],lo,hi); verify(what);
			}
		}
	}
	end();

	begin("CVTSI2SS");
	for (mode=0;mode < 4;mode++) {
		for (mf=0;mf < 2;mf++) {
			d = 5; s = 2;
			setup(); e_pre();
			if (mf) { EB(4, 0xF3,0x0F,0x2A,0x06 | (d << 3)); EW(MO(1)); }
			else EB(4, 0xF3,0x0F,0x2A,0xC0 | (d << 3) | s);
			e_post();
			for (i=0;i < NCVI;i++) {
				mxi = MXCSR_DEF | ((u32)mode << 13);
				if (mf) set32(mem,16,cvi[i]); else gri[s] = cvi[i];
				expect_same(); mode_from(mxi);
				pre = post = 0;
				r[0] = f_fromint((long)cvi[i],&post);
				if (fp_resolve(pre,post)) xme[d][0] = r[0];
				run(); sprintf(what,"CVTSI2SS%s %s [%08lX]",mf ? " m32" : "",rcname[mode],cvi[i]); verify(what);
			}
		}
	}
	end();

	/* float to integer: form 0 CVTPS2PI, 1 CVTTPS2PI, 2 CVTSS2SI, 3 CVTTSS2SI */
	for (form=0;form < 4;form++) {
		static const char *fn[4] = { "CVTPS2PI","CVTTPS2PI","CVTSS2SI","CVTTSS2SI" };
		unsigned trunc = form & 1u,sc = form >> 1;
		unsigned nv = NFV + sizeof(cvf_extra) / sizeof(cvf_extra[0]);

		begin(fn[form]);
		for (mode=0;mode < 4;mode++) {
			for (mf=0;mf < 2;mf++) {
				d = sc ? 1 : 4; s = 7;
				setup(); e_pre();
				if (sc) E(0xF3);
				if (mf) { EB(3, 0x0F,trunc ? 0x2C : 0x2D,0x06 | (d << 3)); EW(MO(1)); }
				else EB(3, 0x0F,trunc ? 0x2C : 0x2D,0xC0 | (d << 3) | s);
				e_post();
				for (i=0;i < nv;i++) {
					u32 v[2];
					for (k=0;k < 2;k++) {
						unsigned x = (i + k * 17u) % nv;
						v[k] = x < NFV ? fv[x] : cvf_extra[x - NFV];
					}
					mxi = MXCSR_DEF | ((u32)mode << 13);
					if (mf) { set32(mem,16,v[0]); set32(mem,20,v[1]); }
					else { xmi[s][0] = v[0]; xmi[s][1] = v[1]; }
					expect_same(); mode_from(mxi);
					pre = post = 0;
					r[0] = f_toint(v[0],trunc,&pre,&post);
					if (!sc) r[1] = f_toint(v[1],trunc,&pre,&post);
					if (fp_resolve(pre,post)) {
						if (sc) gre[d] = r[0];
						else mme[d] = ((u64)r[1] << 32) | r[0];
					}
					run(); sprintf(what,"%s%s %s [%08lX,%08lX]",fn[form],mf ? " m" : "",rcname[mode],v[0],v[1]); verify(what);
				}
			}
		}
		end();
	}
}

/* --------------------------------------------- RCPPS / RSQRTPS */
static unsigned long	approx_sum;

/* allowed error of an approximation: |r - e| <= 1.5 * 2^-12 * |e|, both normal */
static int approx_ok(u32 r,u32 e) {
	u64 mr,me,diff;
	int er,ee;

	if ((r ^ e) & 0x80000000ul) return 0;
	if (EXPF(r) == 0 || EXPF(e) == 0 || EXPF(r) == 0xFFu || EXPF(e) == 0xFFu) return r == e;
	er = (int)EXPF(r); ee = (int)EXPF(e);
	if (er - ee > 1 || ee - er > 1) return 0;
	mr = (u64)(MANF(r) | 0x800000ul) << 1; me = (u64)(MANF(e) | 0x800000ul) << 1;
	if (er > ee) mr <<= 1;
	if (ee > er) me <<= 1;
	diff = mr > me ? mr - me : me - mr;
	return (diff << 13) <= me * 3u;
}

/* returns the exact rounded value, or the required special result with *exact_req = 1 */
static u32 approx_ref(int rsq,u32 x,int *exact_req) {
	unsigned pre = 0,post = 0,s = SGN(x);
	u32 t;

	*exact_req = 1;
	g_rc = 0; g_ftz = 0; g_um = 1; g_om = 1;
	if (f_isnan(x)) return x | 0x400000ul;
	if (rsq) {
		if (f_iszero(x) || f_isden(x)) return ((u32)s << 31) | 0x7F800000ul;
		if (s) return QNAN_DEF;
		if (f_isinf(x)) return 0;
		t = f_sqrt(x,&pre,&post);
		*exact_req = 0;
		return f_div(0x3F800000ul,t,&pre,&post);
	}
	if (f_iszero(x) || f_isden(x)) return ((u32)s << 31) | 0x7F800000ul;
	if (f_isinf(x)) return (u32)s << 31;
	if ((x & 0x7FFFFFFFul) > 0x7E800000ul) return (u32)s << 31;	/* 1/x below 2^-126: zero */
	*exact_req = 0;
	if ((x & 0x7FFFFFFFul) >= 0x7E7FF000ul) *exact_req = 2;		/* near the flush point: record only */
	return f_div(0x3F800000ul,x,&pre,&post);
}

static void t_approx(void) {
	unsigned rsq,sc,i,k,d,s;
	char what[96];

	for (rsq=0;rsq < 2;rsq++) {
		for (sc=0;sc < 2;sc++) {
			static const char *an[4] = { "RCPPS","RCPSS","RSQRTPS","RSQRTSS" };
			begin(an[rsq * 2u + sc]);
			approx_sum = 0;
			d = 2 + rsq; s = 6 - sc;
			setup(); e_pre();
			if (sc) E(0xF3);
			EB(3, 0x0F,rsq ? 0x52 : 0x53,0xC0 | (d << 3) | s);
			e_post();
			for (i=0;i < NFV + 512u;i++) {
				for (k=0;k < 4;k++) {
					unsigned x = i + k * 13u;
					/* after the test values: 1.0-2.0 (and 2.0-4.0 for RSQRT) in 2048 steps, then random */
					if (x < NFV) xmi[s][k] = fv[x];
					else if (x < NFV + 512u) xmi[s][k] = 0x3F800000ul + ((u32)(x - NFV) << 13) + ((u32)(x - NFV) & 0x1FFFul);
					else xmi[s][k] = (rng32() & 0x807FFFFFul) | (((rng32() % 200u) + 27ul) << 23);
					if (rsq && x >= NFV && (x & 1u)) xmi[s][k] = (xmi[s][k] & 0x007FFFFFul) | 0x40000000ul;
				}
				mxi = MXCSR_DEF | ((i & 3u) << 13);
				expect_same();
				run();
				grp_tests++;
				for (k=0;k < (sc ? 1u : 4u);k++) {
					int ex;
					u32 e = approx_ref(rsq,xmi[s][k],&ex),r = xmo[d][k];

					approx_sum = (approx_sum * 31ul) ^ r;
					if (x_cnt) { failm("%s: %s",an[rsq * 2u + sc],vname(x_vec)); break; }
					if (ex == 1 ? (r != e) : (ex == 0 && !approx_ok(r,e))) {
						failm("%s [%08lX] = %08lX, expected %08lX%s",an[rsq * 2u + sc],xmi[s][k],r,e,ex ? "" : " +/-1.5*2^-12");
						break;
					}
				}
				/* the other lanes of the scalar form, other registers, MXCSR */
				if (sc) { memcpy(xme[d] + 1,xmi[d] + 1,12); memcpy(xmo[d],xme[d],4); }
				else memcpy(xmo[d],xme[d],16);
				sprintf(what,"%s other state",an[rsq * 2u + sc]);
				grp_tests--;
				verify(what);
			}
			info("result checksum %08lX",approx_sum);
			end();
		}
	}
}

/* ------------------------------------------ integer MMX extensions */
enum { I_AVGB=0,I_AVGW,I_MINUB,I_MAXUB,I_MINSW,I_MAXSW,I_MULHUW,I_SADBW };

static unsigned long lmask(unsigned bits) {
	return bits >= 32u ? 0xFFFFFFFFul : ((1ul << bits) - 1ul);
}

static unsigned long lane(u64 v,unsigned bits,unsigned i) {
	return (unsigned long)(v >> (i * bits)) & lmask(bits);
}

static u64 setlane(u64 r,unsigned bits,unsigned i,unsigned long x) {
	u64 m = (u64)lmask(bits) << (i * bits);
	return (r & ~m) | (((u64)(x & lmask(bits))) << (i * bits));
}

static long sx(unsigned long x,unsigned bits) {
	if (x & (1ul << (bits - 1u))) return (long)x - (long)(1ul << bits);
	return (long)x;
}

static u64 iref(unsigned kind,u64 d,u64 s) {
	unsigned i,bits = (kind == I_AVGB || kind == I_MINUB || kind == I_MAXUB || kind == I_SADBW) ? 8u : 16u,n = 64u / bits;
	u64 r = 0;
	unsigned long sum = 0;

	for (i=0;i < n;i++) {
		unsigned long a = lane(d,bits,i),b = lane(s,bits,i),x = 0;
		switch (kind) {
			case I_AVGB: case I_AVGW:	x = (a + b + 1ul) >> 1; break;
			case I_MINUB:			x = a < b ? a : b; break;
			case I_MAXUB:			x = a > b ? a : b; break;
			case I_MINSW:			x = sx(a,16) < sx(b,16) ? a : b; break;
			case I_MAXSW:			x = sx(a,16) > sx(b,16) ? a : b; break;
			case I_MULHUW:			x = (unsigned long)(((u64)a * (u64)b) >> 16); break;
			case I_SADBW:			sum += a > b ? a - b : b - a; break;
		}
		r = setlane(r,bits,i,x);
	}
	if (kind == I_SADBW) return (u64)sum;
	return r;
}

/* operands: edge values, then pseudo-random values */
#define NIV		24
static u64 iv[NIV];

static void init_ivec(void) {
	static const u64 fixed[12] = {
		0x0000000000000000ull,0xFFFFFFFFFFFFFFFFull,0x8000800080008000ull,0x7FFF7FFF7FFF7FFFull,
		0x8080808080808080ull,0x7F7F7F7F7F7F7F7Full,0x0101010101010101ull,0xFFFE0001FFFF0000ull,
		0x0123456789ABCDEFull,0xFEDCBA9876543210ull,0x00FF00FF00FF00FFull,0x807F01FF7F80FE02ull
	};
	unsigned i;

	for (i=0;i < 12;i++) iv[i] = fixed[i];
	for (;i < NIV;i++) iv[i] = ((u64)rng32() << 32) | rng32();
}

static void t_intext(void) {
	static const struct { const char *name; unsigned char opc,kind; } io[8] = {
		{"PAVGB",0xE0,I_AVGB},{"PAVGW",0xE3,I_AVGW},{"PMINUB",0xDA,I_MINUB},{"PMAXUB",0xDE,I_MAXUB},
		{"PMINSW",0xEA,I_MINSW},{"PMAXSW",0xEE,I_MAXSW},{"PMULHUW",0xE4,I_MULHUW},{"PSADBW",0xF6,I_SADBW}
	};
	unsigned o,mf,i,j,d,s,imm,r;
	char what[96];

	for (o=0;o < 8;o++) {
		begin(io[o].name);
		d = (o + 1u) & 7u; s = (o + 4u) & 7u;
		for (mf=0;mf < 2;mf++) {
			setup(); e_pre();
			if (mf) { EB(3, 0x0F,io[o].opc,0x06 | (d << 3)); EW(MO(1)); }
			else EB(3, 0x0F,io[o].opc,0xC0 | (d << 3) | s);
			e_post();
			for (i=0;i < NIV;i++) {
				for (j=0;j < NIV;j++) {
					mmi[d] = iv[i];
					if (mf) memcpy(mem + 16,&iv[j],8); else mmi[s] = iv[j];
					expect_same(); mme[d] = iref(io[o].kind,iv[i],iv[j]);
					run(); sprintf(what,"%s MM%u,%s [%s,%s]",io[o].name,d,mf ? "m64" : "MM",hx(iv[i]),hx(iv[j])); verify(what);
				}
			}
		}
		/* same register */
		setup(); e_pre(); EB(3, 0x0F,io[o].opc,0xC0 | (d << 3) | d); e_post();
		mmi[d] = iv[9];
		expect_same(); mme[d] = iref(io[o].kind,iv[9],iv[9]);
		run(); sprintf(what,"%s MM%u,MM%u",io[o].name,d,d); verify(what);
		end();
	}

	begin("PSHUFW");
	for (mf=0;mf < 2;mf++) {
		for (imm=0;imm < 256;imm++) {
			d = imm & 7u; s = (imm >> 3) & 7u;
			setup(); e_pre();
			if (mf) { EB(3, 0x0F,0x70,0x06 | (d << 3)); EW(MO(1)); }
			else EB(3, 0x0F,0x70,0xC0 | (d << 3) | s);
			E(imm); e_post();
			mmi[s] = iv[8 + (imm % 16u)];
			memcpy(mem + 16,&iv[(imm * 3u) % NIV],8);
			expect_same();
			{
				u64 src = mf ? iv[(imm * 3u) % NIV] : mmi[s],res = 0;
				for (i=0;i < 4;i++) res = setlane(res,16,i,lane(src,16,(imm >> (i * 2u)) & 3u));
				mme[d] = res;
			}
			run(); sprintf(what,"PSHUFW MM%u,%s,%02X",d,mf ? "m64" : "MM",imm); verify(what);
		}
	}
	end();

	begin("PINSRW");
	for (mf=0;mf < 2;mf++) {
		for (imm=0;imm < 16;imm++) {
			unsigned sel = imm < 8 ? imm : (imm * 17u + 4u) & 0xFFu;
			d = imm & 7u; r = (imm + 3u) & 7u;
			if (r == 4) r = 0;
			setup(); e_pre();
			if (mf) { EB(3, 0x0F,0xC4,0x06 | (d << 3)); EW(MO(1) + 6u); }
			else EB(3, 0x0F,0xC4,0xC0 | (d << 3) | r);
			E(sel); e_post();
			gri[r] = 0xABCD0000ul | (0x1111u * (imm + 1u));
			mmi[d] = iv[8];
			expect_same();
			mme[d] = setlane(mmi[d],16,sel & 3u,mf ? (unsigned long)mem[22] | ((unsigned long)mem[23] << 8) : gri[r] & 0xFFFFul);
			run(); sprintf(what,"PINSRW MM%u,%s,%u",d,mf ? "m16" : rn32[r],sel); verify(what);
		}
	}
	end();

	begin("PEXTRW");
	for (imm=0;imm < 64;imm++) {
		unsigned sel = imm < 32 ? (imm & 3u) : imm * 5u;
		r = imm & 7u; s = (imm >> 3) & 7u;
		if (r == 4) continue;
		setup(); e_pre(); EB(3, 0x0F,0xC5,0xC0 | (r << 3) | s); E(sel); e_post();
		mmi[s] = iv[imm % NIV];
		gri[r] = 0xFFFFFFFFul;
		expect_same(); gre[r] = lane(mmi[s],16,sel & 3u);
		run(); sprintf(what,"PEXTRW %s,MM%u,%u",rn32[r],s,sel & 0xFFu); verify(what);
	}
	end();

	begin("PMOVMSKB");
	for (i=0;i < 64;i++) {
		r = i & 7u; s = (i >> 3) & 7u;
		if (r == 4) continue;
		setup(); e_pre(); EB(3, 0x0F,0xD7,0xC0 | (r << 3) | s); e_post();
		mmi[s] = iv[i % NIV];
		gri[r] = 0xFFFFFFFFul;
		expect_same(); gre[r] = 0;
		for (j=0;j < 8;j++) gre[r] |= (lane(mmi[s],8,j) >> 7) << j;
		run(); sprintf(what,"PMOVMSKB %s,MM%u",rn32[r],s); verify(what);
	}
	end();

	begin("MASKMOVQ");
	for (i=0;i < 32;i++) {
		unsigned pfx = (i & 8u) ? 1u : 0u;		/* 67h: address EDI */
		d = i & 7u; s = (i + 3u) & 7u;
		if (d == s) s = (s + 1u) & 7u;
		setup(); e_pre();
		if (pfx) E(0x67);
		EB(3, 0x0F,0xF7,0xC0 | (d << 3) | s); e_post();
		mmi[d] = iv[(i + 5u) % NIV];
		mmi[s] = iv[i % NIV];
		gri[7] = (pfx ? 0ul : 0x12340000ul) | (u32)(MO(2) + (i & 7u));
		expect_same();
		for (j=0;j < 8;j++) if (lane(mmi[s],8,j) & 0x80u) meme[32u + (i & 7u) + j] = (unsigned char)lane(mmi[d],8,j);
		run(); sprintf(what,"MASKMOVQ MM%u,MM%u%s DI %08lX",d,s,pfx ? " (67h)" : "",gri[7]); verify(what);
	}
	end();

	begin("MOVNTQ");
	for (d=0;d < 8;d++) {
		setup(); e_pre(); EB(3, 0x0F,0xE7,0x06 | (d << 3)); EW(MO(3) + d); e_post();
		expect_same(); memcpy(meme + 48 + d,&mmi[d],8);
		run(); sprintf(what,"MOVNTQ m64,MM%u",d); verify(what);
	}
	end();

	/* hints: no change to any state */
	begin("PREFETCH");
	for (i=0;i < 5;i++) {
		setup(); e_pre();
		if (i < 4) { EB(3, 0x0F,0x18,0x06 | (i << 3)); EW(MO(1)); }	/* prefetchnta/t0/t1/t2 */
		else EB(3, 0x0F,0xAE,0xF8);					/* sfence */
		e_post();
		expect_same();
		run(); sprintf(what,i < 4 ? "PREFETCH /%u" : "SFENCE",i); verify(what);
	}
	end();
}

/* ------------------------------------------------------- MXCSR */
static void t_mxcsr(void) {
	static const u32 vals[] = { 0x1F80ul,0x0000ul,0xFFBFul,0x7F80ul,0x9F80ul,0x1FBFul,0x003Ful,0x8040ul,0x0040ul };
	static const unsigned char rbits[] = { 6,16,17,24,31 };
	unsigned i;
	char what[64];

	begin("MXCSR");
	/* LDMXCSR/STMXCSR round trip of the defined bits */
	for (i=0;i < sizeof(vals)/sizeof(vals[0]);i++) {
		u32 v = vals[i] & mx_mask;
		setup(); e_pre();
		EB(3, 0x0F,0xAE,0x16); EW(MO(1));				/* ldmxcsr [m] */
		EB(3, 0x0F,0xAE,0x1E); EW(MO(2));				/* stmxcsr [m] */
		e_post();
		set32(mem,16,v);
		expect_same(); mxe = v; set32(meme,32,v);
		run(); sprintf(what,"LDMXCSR %08lX",v); verify(what);
	}
	/* reserved bits: #GP(0) */
	for (i=0;i < sizeof(rbits);i++) {
		u32 v = MXCSR_DEF | (1ul << rbits[i]);
		int ok = (mx_mask >> rbits[i]) & 1u;
		setup(); e_pre();
		EB(3, 0x0F,0xAE,0x16); EW(MO(1));
		e_post();
		set32(mem,16,v);
		expect_same();
		if (ok) mxe = v; else x_want = 0x0D;
		run(); sprintf(what,"LDMXCSR %08lX (MXCSR_MASK %08lX)",v,mx_mask); verify(what);
	}
	/* STMXCSR with 16-bit addressing, segment override */
	setup(); e_pre(); EB(4, 0x26,0x0F,0xAE,0x1D); e_post();		/* stmxcsr es:[di] */
	gri[7] = MO(3) + 1u;
	mxi = 0x1F80ul | 0x2Bul;
	expect_same(); set32(meme,49,mxi);
	run(); verify("STMXCSR ES:[DI]");
	end();
}

/* ------------------------------------------------ FXSAVE/FXRSTOR */
static unsigned fxw(unsigned o) {
	return (unsigned)fxa[o] | ((unsigned)fxa[o + 1u] << 8u);
}

static u32 fxd(unsigned o) {
	u32 v;
	memcpy(&v,fxa + o,4);
	return v;
}

#define FXO	((unsigned)FP_OFF((void __far*)fxa))

static void t_fxsave(void) {
	unsigned r,k,ok;
	char line[100];

	begin("FXSAVE");
	/* A: the image after FNINIT, FLD1, FLDPI, known XMM and MXCSR */
	setup();
	memset(fxa,0xCC,512);
	memset(fxa + 28,0,4);						/* MXCSR_MASK: 0 if not written */
	e_pre();
	EB(2, 0xDB,0xE3);						/* fninit */
	EB(4, 0xD9,0xE8,0xD9,0xEB);					/* fld1; fldpi */
	EB(3, 0x0F,0xAE,0x06); EW(FXO);					/* fxsave [fxa] */
	e_post();
	mxi = 0x1F80ul | 0x21ul | 0x2000ul;
	for (r=0;r < 8;r++) for (k=0;k < 4;k++) xmi[r][k] = 0x01020304ul * (r + 1u) + k;
	expect_same(); mme[6] = 0xC90FDAA22168C235ull; mme[7] = 0x8000000000000000ull;	/* R6 = pi (ST0), R7 = 1.0 */
	run();
	verify("FXSAVE state");
	if (!checkm(fxw(0) == 0x037Fu)) failm("A: FCW %04X, expected 037F",fxw(0));
	if (!checkm((fxw(2) & 0x3800u) == 0x3000u)) failm("A: FSW %04X, expected TOP 6",fxw(2));
	if (!checkm(fxa[4] == 0xC0u)) failm("A: abridged tag byte %02X, expected C0",fxa[4]);
	if (!checkm(fxd(24) == mxi)) failm("A: MXCSR %08lX, expected %08lX",fxd(24),mxi);
	if (!checkm(fxd(32) == 0x2168C235ul && fxd(36) == 0xC90FDAA2ul && fxw(40) == 0x4000u)) failm("A: ST0 %04X:%08lX%08lX, expected pi",fxw(40),fxd(36),fxd(32));
	if (!checkm(fxd(48) == 0 && fxd(52) == 0x80000000ul && fxw(56) == 0x3FFFu)) failm("A: ST1 %04X:%08lX%08lX, expected 1.0",fxw(56),fxd(52),fxd(48));
	ok = 1;
	for (r=0;r < 8;r++) if (memcmp(fxa + 160u + r * 16u,xmi[r],16)) ok = 0;
	if (!checkm(ok)) failm("A: XMM registers in the image differ");
	mx_mask = fxd(28) ? fxd(28) : 0xFFBFul;
	info("MXCSR_MASK %08lX%s",fxd(28),fxd(28) ? "" : " (not written or 0: FFBF)");
	sprintf(line,"image 0-31:");
	for (k=0;k < 32;k += 2) sprintf(line + strlen(line)," %04X",fxw(k));
	info("%s",line);
	ok = 1;
	for (k=288;k < 512;k++) if (fxa[k] != 0xCCu) ok = 0;
	if (!ok) info("FXSAVE wrote bytes 288-511");

	/* B: FXRSTOR loads XMM, MXCSR and the FPU state */
	set32(fxa,160 + 3 * 16 + 4,0xDEADBEEFul);
	set32(fxa,24,0x1F80ul | 0x4000ul | 0x10ul);
	setup(); e_pre();
	EB(3, 0x0F,0xAE,0x0E); EW(FXO);					/* fxrstor [fxa] */
	EB(2, 0xDD,0x36); EW(DO(fsbuf));				/* fnsave [fsbuf] */
	e_post();
	expect_same();
	for (r=0;r < 8;r++) memcpy(xme[r],fxa + 160u + r * 16u,16);
	mxe = 0x1F80ul | 0x4000ul | 0x10ul;
	mme[6] = 0xC90FDAA22168C235ull; mme[7] = 0x8000000000000000ull;
	run();
	verify("FXRSTOR");
	if (!checkm(((fsbuf[2] | (fsbuf[3] << 8)) & 0x3800u) == 0x3000u)) failm("B: FSW %02X%02X after FXRSTOR, expected TOP 6",fsbuf[3],fsbuf[2]);
	if (!checkm((fsbuf[4] | (fsbuf[5] << 8)) == 0x0FFFu)) failm("B: tag word %02X%02X after FXRSTOR, expected 0FFF",fsbuf[5],fsbuf[4]);

	/* C: FXRSTOR with a reserved MXCSR bit: #GP */
	set32(fxa,24,0x1F80ul | 0x10000ul);
	setup(); e_pre(); EB(3, 0x0F,0xAE,0x0E); EW(FXO); e_post();
	expect_same(); x_want = 0x0D;
	run(); verify("FXRSTOR, MXCSR bit 16");

	/* D: misaligned FXSAVE/FXRSTOR: #GP */
	setup(); e_pre(); EB(3, 0x0F,0xAE,0x06); EW(FXO + 8u); e_post();
	expect_same(); x_want = 0x0D;
	run();
	if (x_cnt != 1 || x_vec != 0x0D) info("FXSAVE at +8: %s",x_cnt ? vname(x_vec) : "no fault");
	checkm(1);
	setup(); e_pre(); EB(2, 0xDB,0xE3); EB(3, 0x0F,0xAE,0x06); EW(FXO); EB(2, 0xDB,0xE3); E(0xCB);	/* fresh image */
	run();
	setup(); e_pre(); EB(3, 0x0F,0xAE,0x0E); EW(FXO + 4u); e_post();
	expect_same(); x_want = 0x0D;
	run();
	if (x_cnt != 1 || x_vec != 0x0D) info("FXRSTOR at +4: %s",x_cnt ? vname(x_vec) : "no fault");

	/* E: with CR4.OSFXSR clear, are XMM/MXCSR saved? (implementation dependent) */
	set_cr4(cr4_save & ~0x600ul);
	memset(fxa,0xCC,512);
	setup(); EB(3, 0x0F,0xAE,0x06); EW(FXO); E(0xCB);
	run();
	set_cr4(cr4_save | 0x600ul);
	info("OSFXSR=0: FXSAVE %s, MXCSR field %08lX, XMM0 field %08lX",x_cnt ? vname(x_vec) : "ok",fxd(24),fxd(160));
	end();
}

/* -------------------------------------------- alignment checks */
static void t_align(void) {
	static const struct { const char *name; unsigned char pf,opc,gp,len; } al[] = {
		{"MOVAPS load",0,0x28,1,16},{"MOVAPS store",0,0x29,1,16},{"MOVUPS load",0,0x10,0,16},{"MOVUPS store",0,0x11,0,16},
		{"MOVNTPS",0,0x2B,1,16},{"ADDPS",0,0x58,1,16},{"ADDSS",0xF3,0x58,0,4},{"MULPS",0,0x59,1,16},
		{"ANDPS",0,0x54,1,16},{"CMPPS",0,0xC2,1,16},{"SHUFPS",0,0xC6,1,16},{"UNPCKLPS",0,0x14,1,16},
		{"MOVLPS",0,0x12,0,8},{"MOVHPS",0,0x16,0,8},{"CVTPS2PI",0,0x2D,0,8},{"COMISS",0,0x2F,0,4},
		{"SQRTPS",0,0x51,1,16},{"RCPPS",0,0x53,1,16},{"MOVNTQ",0,0xE7,0,8},{"PAVGB",0,0xE0,0,8}
	};
	static const unsigned char offs[3] = { 4,8,1 };
	unsigned i,o,got;
	char what[64];

	begin("Alignment");
	for (i=0;i < sizeof(al)/sizeof(al[0]);i++) {
		for (o=0;o < 3;o++) {
			setup(); e_pre();
			if (al[i].pf) E(al[i].pf);
			EB(3, 0x0F,al[i].opc,0x06 | (1u << 3)); EW(MO(1) + offs[o]);
			if (al[i].opc == 0xC2 || al[i].opc == 0xC6) E(0);
			e_post();
			run();
			got = x_cnt ? x_vec : 0;
			sprintf(what,"%s at +%u",al[i].name,offs[o]);
			if (!checkm(got == (al[i].gp ? 0x0Du : 0u))) failm("%s: %s, expected %s",what,vname(got),al[i].gp ? "#GP" : "none");
		}
	}
	end();
}

/* -------------------------------------------- CR0/CR4 exceptions */
static void t_exc(void) {
	static const struct { const char *name; unsigned long cr0or,cr4clr; unsigned char len,b[5]; unsigned char vec; } ex[] = {
		{"ADDPS",		0x0ul,0x000ul,3,{0x0F,0x58,0xC1},0},
		{"ADDPS, EM",		0x4ul,0x000ul,3,{0x0F,0x58,0xC1},6},
		{"ADDPS, TS",		0x8ul,0x000ul,3,{0x0F,0x58,0xC1},7},
		{"ADDPS, EM+TS",	0xCul,0x000ul,3,{0x0F,0x58,0xC1},6},
		{"ADDPS, no OSFXSR",	0x0ul,0x200ul,3,{0x0F,0x58,0xC1},6},
		{"MOVAPS, TS",		0x8ul,0x000ul,3,{0x0F,0x28,0xC1},7},
		{"MOVAPS, no OSFXSR",	0x0ul,0x200ul,3,{0x0F,0x28,0xC1},6},
		{"ADDSS, TS",		0x8ul,0x000ul,4,{0xF3,0x0F,0x58,0xC1},7},
		{"STMXCSR, no OSFXSR",	0x0ul,0x200ul,5,{0x0F,0xAE,0x1E,0,0},6},
		{"STMXCSR, TS",		0x8ul,0x000ul,5,{0x0F,0xAE,0x1E,0,0},7},
		{"STMXCSR, EM",		0x4ul,0x000ul,5,{0x0F,0xAE,0x1E,0,0},6},
		{"FXSAVE, TS",		0x8ul,0x000ul,5,{0x0F,0xAE,0x06,0,0},7},
		{"FXSAVE, EM",		0x4ul,0x000ul,5,{0x0F,0xAE,0x06,0,0},7},
		{"PAVGB, no OSFXSR",	0x0ul,0x200ul,3,{0x0F,0xE0,0xC1},0},
		{"PAVGB, EM",		0x4ul,0x000ul,3,{0x0F,0xE0,0xC1},6},
		{"PAVGB, TS",		0x8ul,0x000ul,3,{0x0F,0xE0,0xC1},7},
		{"PMOVMSKB, no OSFXSR",	0x0ul,0x200ul,3,{0x0F,0xD7,0xC1},0},
		{"CVTPI2PS, no OSFXSR",	0x0ul,0x200ul,3,{0x0F,0x2A,0xC1},6},
		{"CVTPS2PI, TS",	0x8ul,0x000ul,3,{0x0F,0x2D,0xC1},7},
		{"SFENCE, EM+TS",	0xCul,0x000ul,3,{0x0F,0xAE,0xF8},0},
		{"SFENCE, no OSFXSR",	0x0ul,0x200ul,3,{0x0F,0xAE,0xF8},0},
		{"PREFETCHNTA, EM+TS",	0xCul,0x000ul,5,{0x0F,0x18,0x06,0,0},0},
		{"PREFETCHNTA, no OSFXSR",0x0ul,0x200ul,5,{0x0F,0x18,0x06,0,0},0},
		{"MASKMOVQ, TS",	0x8ul,0x000ul,3,{0x0F,0xF7,0xC1},7}
	};
	unsigned k,i,s;

	begin("CR0/CR4");
	for (k=0;k < sizeof(ex)/sizeof(ex[0]);k++) {
		setup();
		EB(2, 0x66,0xB8); ED(MXCSR_DEF); EB(2, 0x66,0xA3); EW(DO(mxi));	/* mxi = default */
		EB(3, 0x0F,0xAE,0x16); EW(DO(mxi));				/* ldmxcsr */
		EB(3, 0x0F,0x20,0xC0);						/* mov eax,cr0 */
		EB(2, 0x66,0x0D); ED(ex[k].cr0or);				/* or eax,bits */
		EB(3, 0x0F,0x22,0xC0);						/* mov cr0,eax */
		EB(3, 0x0F,0x20,0xE0);						/* mov eax,cr4 */
		EB(2, 0x66,0x25); ED(~ex[k].cr4clr);				/* and eax,~bits */
		EB(3, 0x0F,0x22,0xE0);						/* mov cr4,eax */
		E(0xBF); EW(MO(1));						/* mov di,slot 1 (MASKMOVQ) */
		s = here();
		for (i=0;i < ex[k].len;i++) E(ex[k].b[i]);
		if (ex[k].len == 5) { tp -= 2; EW(ex[k].b[1] == 0xAE && ex[k].b[2] == 0x06 ? FXO : MO(1)); }
		x_land = here();
		EB(2, 0x66,0xA1); EW(DO(cr0_save));				/* mov eax,[cr0_save] */
		EB(3, 0x0F,0x22,0xC0);						/* mov cr0,eax */
		EB(2, 0x66,0xA1); EW(DO(cr4_cur));				/* mov eax,[cr4_cur] */
		EB(3, 0x0F,0x22,0xE0);						/* mov cr4,eax */
		EB(2, 0x0F,0x77);						/* emms */
		E(0xCB);
		run();
		if (!checkm(x_cnt == (ex[k].vec ? 1u : 0u) && (!ex[k].vec || (x_vec == ex[k].vec && x_ip == s))))
			failm("%s: expected %s, got %u faults (%s at %04X)",ex[k].name,vname(ex[k].vec),x_cnt,x_cnt ? vname(x_vec) : "-",x_ip);
	}
	end();
}

/* ------------------------------------------------------- prefixes */
/* 66h/F2h/F3h on the SSE opcodes. The result of each is reported as INFO:
 * U = #UD, N = same as without the prefix, S = same as the F3h form,
 * G = #GP, D = different from both */
static void snap(u32 *x,u64 *m,unsigned long *g,u32 *mx,unsigned *v) {
	memcpy(x,xmo,sizeof(xmo)); memcpy(m,mmo,sizeof(mmo)); memcpy(g,gro,sizeof(gro)); *mx = mxo; *v = x_cnt ? x_vec : 0;
}

static u32 ps_x[3][8][4];
static u64 ps_m[3][8];
static unsigned long ps_g[3][8];
static u32 ps_mx[3];
static unsigned ps_v[3];
static unsigned char ps_mem[3][16*8];

static void t_prefix(void) {
	static const unsigned char ops[] = {
		0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x28,0x29,0x2A,0x2B,0x2C,0x2D,0x2E,0x2F,
		0x50,0x51,0x52,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5C,0x5D,0x5E,0x5F,0xC2,0xC6,
		0x70,0xC4,0xC5,0xD7,0xDA,0xDE,0xE0,0xE3,0xE4,0xE7,0xEA,0xEE,0xF6,0xF7,0x18,0xAE
	};
	static const unsigned char pfx[3] = { 0x66,0xF2,0xF3 };
	unsigned p,i,v,memf;
	char line[100],tmp[8];

	begin("Prefixes");
	for (p=0;p < 3;p++) {
		line[0] = 0;
		for (i=0;i < sizeof(ops);i++) {
			unsigned char op = ops[i],c;

			memf = (op == 0x13 || op == 0x17 || op == 0x2B || op == 0xE7 || op == 0x18 || op == 0xAE);
			for (v=0;v < 3;v++) {
				/* v = 0: no prefix, 1: F3h, 2: the prefix */
				setup(); e_pre();
				if (v == 1) E(0xF3);
				if (v == 2) E(pfx[p]);
				if (op == 0xAE) { EB(3, 0x0F,0xAE,0x1E); EW(MO(2)); }		/* stmxcsr */
				else if (memf) { EB(3, 0x0F,op,0x0E); EW(MO(2)); }
				else EB(3, 0x0F,op,0xCA);
				if (op == 0xC2 || op == 0xC6 || op == 0x70 || op == 0xC4 || op == 0xC5) E(0x1B);
				e_post();
				xmi[2][0] = 0x40400000ul; xmi[2][1] = 0xBF800000ul; xmi[2][2] = 0x3FC00000ul; xmi[2][3] = 0x41200000ul;
				xmi[1][0] = 0x3F800000ul; xmi[1][1] = 0x40000000ul; xmi[1][2] = 0xC0A00000ul; xmi[1][3] = 0x3E800000ul;
				gri[7] = MO(3);
				run();
				snap(ps_x[v][0],ps_m[v],ps_g[v],&ps_mx[v],&ps_v[v]);
				memcpy(ps_mem[v],mem,sizeof(ps_mem[v]));
			}
#define SAMEAS(a,b) (!memcmp(ps_x[a],ps_x[b],sizeof(ps_x[a])) && !memcmp(ps_m[a],ps_m[b],sizeof(ps_m[a])) && \
	!memcmp(ps_g[a],ps_g[b],sizeof(ps_g[a])) && ps_mx[a] == ps_mx[b] && ps_v[a] == ps_v[b] && !memcmp(ps_mem[a],ps_mem[b],sizeof(ps_mem[a])))
			if (ps_v[2] == 6) c = 'U';
			else if (ps_v[2] == 0x0D) c = 'G';
			else if (SAMEAS(2,0)) c = 'N';
			else if (SAMEAS(2,1)) c = 'S';
			else c = 'D';
			sprintf(tmp,"%02X%c ",op,c);
			strcat(line,tmp);
			if (strlen(line) >= 64) { info("%02X: %s",pfx[p],line); line[0] = 0; }
		}
		if (line[0]) info("%02X: %s",pfx[p],line);
	}
	checkm(1);
	end();
}

/* ------------------------------------------------- undefined opcodes */
static void t_undef(void) {
	static const struct { unsigned char sse2,len,b[6]; } uo[] = {
		{0,3,{0x0F,0x2B,0xC1}},			/* MOVNTPS reg */
		{0,3,{0x0F,0xE7,0xC1}},			/* MOVNTQ reg */
		{0,3,{0x0F,0x13,0xC1}},			/* MOVLPS store reg */
		{0,3,{0x0F,0x17,0xC1}},			/* MOVHPS store reg */
		{0,5,{0x0F,0x50,0x06,0,0}},		/* MOVMSKPS mem */
		{0,5,{0x0F,0xD7,0x06,0,0}},		/* PMOVMSKB mem */
		{0,5,{0x0F,0xF7,0x06,0,0}},		/* MASKMOVQ mem */
		{0,6,{0x0F,0xC5,0x06,0,0,0}},		/* PEXTRW mem */
		{0,3,{0x0F,0xAE,0xC0}},			/* FXSAVE reg */
		{0,3,{0x0F,0xAE,0xC8}},			/* FXRSTOR reg */
		{0,3,{0x0F,0xAE,0xD0}},			/* LDMXCSR reg */
		{0,3,{0x0F,0xAE,0xD8}},			/* STMXCSR reg */
		{1,3,{0x0F,0xAE,0xE8}},			/* LFENCE */
		{1,3,{0x0F,0xAE,0xF0}},			/* MFENCE */
		{1,5,{0x0F,0xAE,0x3E,0,0}},		/* CLFLUSH */
		{1,5,{0x0F,0xC3,0x06,0,0}},		/* MOVNTI */
		{0,5,{0x0F,0xAE,0x26,0,0}},		/* 0F AE /4 mem (XSAVE) */
		{0,5,{0x0F,0xAE,0x2E,0,0}}		/* 0F AE /5 mem (XRSTOR) */
	};
	static const unsigned char pf18[8] = { 0x06,0x0E,0x16,0x1E,0x26,0x2E,0x36,0x3E };
	unsigned k,i,s;
	char line[100],tmp[16];

	begin("Undefined");
	for (k=0;k < sizeof(uo)/sizeof(uo[0]);k++) {
		setup(); e_pre();
		s = here();
		for (i=0;i < uo[k].len;i++) E(uo[k].b[i]);
		if (uo[k].len >= 5) { tp -= uo[k].len - 3u; EW(MO(2)); if (uo[k].len == 6) E(0); }
		EB(8, 0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90);
		e_post();
		run();
		if (!uo[k].sse2 || !c_sse2) {
			if (!checkm(x_cnt == 1 && x_vec == 6 && x_ip == s))
				failm("0F %02X %02X: expected #UD, got %s",uo[k].b[1],uo[k].b[2],x_cnt ? vname(x_vec) : "none");
		}
	}
	/* 0F 18 /4-/7 and the register forms: reserved hint space */
	line[0] = 0;
	for (k=0;k < 16;k++) {
		setup(); e_pre();
		if (k < 8) { EB(3, 0x0F,0x18,pf18[k]); EW(MO(2)); }
		else EB(3, 0x0F,0x18,0xC0 | ((k - 8u) << 3));
		e_post();
		run();
		sprintf(tmp," /%u%s:%s",k & 7u,k < 8 ? "m" : "r",x_cnt ? vname(x_vec) : "ok");
		strcat(line,tmp);
		if (strlen(line) > 60) { info("0F 18%s",line); line[0] = 0; }
	}
	if (line[0]) info("0F 18%s",line);
	end();
}

/* -a: RCPPS/RSQRTPS outputs to APPROX.BIN, for emulators. For each of the 4096 values of the top
 * 12 mantissa bits, with the low 11 bits 0, 7FFh, 400h and pseudo-random: RCPPS of 1.m, RSQRTPS of
 * 1.m and of 2*1.m (an odd exponent). 12 dwords per entry */
static void dump_approx(void) {
	static const char *fn = "APPROX.BIN";
	u32 seed = 0x12345678ul;	/* own generator: -a leaves the other tests' inputs as they are */
	FILE *f;
	unsigned p,k;

	f = fopen(fn,"wb");
	if (!f) return;
	setup();
	EB(3, 0x0F,0x10,0x06); EW(DO(xmi[0]));				/* movups xmm0,[xmi0] (exponent 127) */
	EB(3, 0x0F,0x10,0x0E); EW(DO(xmi[1]));				/* movups xmm1,[xmi1] (exponent 128) */
	EB(3, 0x0F,0x53,0xD0);						/* rcpps xmm2,xmm0 */
	EB(3, 0x0F,0x52,0xD8);						/* rsqrtps xmm3,xmm0 */
	EB(3, 0x0F,0x52,0xE1);						/* rsqrtps xmm4,xmm1 */
	EB(3, 0x0F,0x11,0x16); EW(DO(xmo[2]));
	EB(3, 0x0F,0x11,0x1E); EW(DO(xmo[3]));
	EB(3, 0x0F,0x11,0x26); EW(DO(xmo[4]));
	E(0xCB);
	for (p=0;p < 4096u;p++) {
		static const u32 lo[3] = { 0x000ul,0x7FFul,0x400ul };
		for (k=0;k < 4;k++) {
			u32 m = ((u32)p << 11) | (k < 3 ? lo[k] : ((seed = seed * 1103515245ul + 12345ul) >> 16) & 0x7FFul);
			xmi[0][k] = 0x3F800000ul | m;
			xmi[1][k] = 0x40000000ul | m;
		}
		run1();
		fwrite(xmo[2],16,1,f);
		fwrite(xmo[3],16,1,f);
		fwrite(xmo[4],16,1,f);
		if ((p & 255u) == 0) { char tmp[32]; sprintf(tmp,"APPROX.BIN %u/4096",p); show_bottom(24,COL_RUN,tmp); }
	}
	fclose(f);
	show_bottom(24,COL_NORM,"APPROX.BIN written");
}

/* ======================================================== MAIN */
int main(int argc,char **argv) {
	unsigned i;
	char tmp[96];

	for (i=1;i < (unsigned)argc;i++) {
		if (!strcmp(argv[i],"-n") || !strcmp(argv[i],"/n") || !strcmp(argv[i],"/N")) key_wait = 0;
		if (!strcmp(argv[i],"-a") || !strcmp(argv[i],"/a") || !strcmp(argv[i],"/A")) approx_dump = 1;
	}

#if defined(TARGET_PC98)
	pc98 = 1;
#endif

	__asm {
		mov	ax,seg mmi
		mov	ds,ax
		mov	dgroup,ax
	}

	mem = mraw + ((16u - (FP_OFF((void __far*)mraw) & 15u)) & 15u);
	fxa = fxraw + ((16u - (FP_OFF((void __far*)fxraw) & 15u)) & 15u);

	thunk_ptr = (void (__far*)(void))thunk;
	thunk_seg = FP_SEG(thunk);
	tp = thunk;
	{ unsigned s; tarea_seg = (_dos_allocmem(TAREA_PARAS,&s) == 0) ? (unsigned short)s : 0; }

	logf = fopen("SSE.TXT","w");
	video_init();

	if (FP_SEG((void __far*)&mmi[0]) != dgroup || FP_SEG((void __far*)&fsbuf[0]) != dgroup || FP_SEG((void __far*)&mraw[0]) != dgroup ||
		FP_SEG((void __far*)&thunk_ptr) != dgroup || FP_SEG((void __far*)&es_in) != dgroup || FP_SEG((void __far*)&fxraw[0]) != dgroup ||
		FP_SEG((void __far*)&xmi[0][0]) != dgroup || FP_SEG((void __far*)&mxi) != dgroup) {
		strcpy(tmp,"Internal error: test data is not in DGROUP.");
		show_bottom(23,COL_FAIL,tmp);
		if (logf) { fprintf(logf,"%s\n",tmp); fclose(logf); }
		if (key_wait) getch();
		video_exit();
		return 1;
	}

	hook();
	detect_cpu();

	sprintf(tmp,"SSE CPU instruction test (%s)",pc98 ? "NEC PC-98" : (ibm_mono ? "IBM PC, mono" : "IBM PC, color"));
	put_str(0,0,COL_TITLE,tmp);
	sprintf(tmp,"CPU: %s",cpu_name);
	put_str(0,1,COL_NORM,tmp);
	if (logf) {
		fprintf(logf,"SSE CPU instruction test, %s\n",pc98 ? "NEC PC-98" : "IBM PC");
		fprintf(logf,"%s\n",tmp);
		if (!tarea_seg) fprintf(logf,"Note: no memory for the 128KB code area, all tests run from one buffer\n");
		fprintf(logf,"\n");
		log_commit();
	}

	if (!c_sse || !c_fxsr || c_v86) {
		strcpy(tmp,c_v86 ? "This test needs real mode (no EMM386): CR4 cannot be set in V86 mode." : "This test requires a CPU with SSE.");
		show_bottom(23,COL_FAIL,tmp);
		if (logf) fprintf(logf,"%s\n",tmp);
		total_fail++;
	}
	else {
		get_cr();
		set_cr4(cr4_save | 0x600ul);				/* OSFXSR, OSXMMEXCPT */
		init_vec();
		init_ivec();
		if (approx_dump) dump_approx();
		t_cpuid();
		t_fxsave();						/* reads MXCSR_MASK */
		t_mxcsr();
		t_moves();
		t_logic();
		for (i=0;i < NFOPS;i++) t_fop(i);
		t_cmpimm();
		t_unmasked();
		t_comiss();
		t_cvt();
		t_approx();
		t_intext();
		t_align();
		t_exc();
		t_prefix();
		t_undef();
		/* leave the FPU usable, MXCSR at its default, CR4 as it was */
		setup(); e_pre(); EB(2, 0x0F,0x77); EB(2, 0xDB,0xE3); E(0xCB); run();
		set_cr4(cr4_save);
	}
	unhook();
	if (tarea_seg) _dos_freemem(tarea_seg);

	sprintf(tmp,"Done: %u pass, %u fail, %u info, %u skip.%s",total_pass,total_fail,total_info,total_skip,
		key_wait ? " Press any key." : "");
	put_strpad(0,0,80,total_fail ? COL_FAIL : COL_PASS,tmp);
	if (logf) {
		fprintf(logf,"\n%s\n",tmp);
		log_commit();
		fclose(logf);
	}

	if (key_wait) getch();
	video_exit();
	return total_fail ? 1 : 0;
}

#endif
