/* mmx.c
 *
 * MMX instruction test for MS-DOS.
 * (C) 2026 Jonathan Campbell, DOSLIB project.
 *
 * Tests the MMX instruction set of the Pentium MMX and later CPUs in real
 * mode (or virtual 8086 mode), against reference models written in C:
 *
 *   MOVD/MOVQ:   every register pair, register and memory forms, the 0F 7F
 *                register form, zero extension, 16-bit and 32-bit addressing
 *                and segment overrides.
 *   Arithmetic:  every PADD/PSUB/PCMP/logic/multiply/pack/unpack instruction
 *                with register and memory operands over 32x32 operand pairs
 *                (edge values and pseudo-random values). The other MMX
 *                registers, the general registers and FLAGS must not change.
 *   Shifts:      register, memory and immediate counts, counts of 2^32 and up.
 *   FPU alias:   TOP = 0 and all registers tagged valid after an MMX
 *                instruction, exponent FFFFh after an MMX write, reads do not
 *                change the exponent, the FSAVE tag word follows the register
 *                contents, the rest of the status word is unchanged, EMMS
 *                empties the tag word, the full 64-bit mantissa is the MMX
 *                register.
 *   Exceptions:  CR0.EM gives #UD and CR0.TS gives #NM (real mode only).
 *   Prefixes:    66h/F2h/F3h/segment prefixes on MMX instructions, LOCK #UD.
 *   Undefined:   the reserved encodings in the MMX opcode space and the SSE,
 *                SSE2 and 3DNow! opcodes raise #UD on a CPU without them.
 *
 * All 386 and MMX code is generated machine code: the 16-bit build is
 * compiled for the 8086 and the inline assembler would not accept it.
 *
 * Requires a CPU with MMX (CPUID). 16-bit large memory model only. The 32-bit
 * build is a stub.
 *
 * Results are also written to MMX.TXT in the current directory.
 *
 * Command line: -n   do not wait for a key at the end */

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

/* -------------------------------------------------------- global state */
/* Everything the generated code reads or writes is in DGROUP and addressed
 * as [disp16] with DS = DGROUP (checked at startup) */
u64				mmi[8],mmo[8],mme[8];	/* MM0-MM7 in, out, expected */
u64				mmem[4],meme[4];	/* memory operands, expected afterwards */
unsigned long			gri[8],gro[8],gre[8];	/* EAX..EDI in, out, expected (ESP is not loaded) */
unsigned short			fli,flo;		/* FLAGS in, out */
unsigned short			es_in;			/* ES while the test code runs */
unsigned long			cr0_save;
unsigned char			fsbuf[96];		/* FNSAVE image, 16-bit real mode format */
unsigned char			fx80[10],fx80o[10];	/* 80-bit FLD source, FSTP result */
unsigned short			fsw_a,fsw_b,tmpw;
void				(__far *thunk_ptr)(void);

static u64 __far		fbuf[4];		/* in another segment, for segment override tests */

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

/* exception capture, written by the INT 6/INT 7 handlers */
volatile unsigned short		x_cnt,x_vec,x_ip,x_land,x_active;

/* CPU detection results */
static unsigned char		c_386,c_v86,c_cpuid,c_mmx,c_sse,c_sse2,c_intel;
static unsigned long		c_sig,c_feat;
static char			c_vendor[13];
static char			cpu_name[64];

static int			key_wait = 1;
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
			logf = fopen("MMX.TXT","a");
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


static void skip(const char *why) {
	grp_skip = 1;
	if (logf) fprintf(logf,"  SKIP %s: %s\n",grp_name,why);
}

/* u64 as hex, rotating buffers so that several can be used in one printf */
static char hxb[8][17];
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
 * every run */
#define RUNS		2

static void run1(void) {
	x_cnt = 0;
	x_active = 1;
	__asm {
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
	}
	x_active = 0;
}

static void run(void) {
	unsigned k;

	for (k=0;k < RUNS;k++) run1();
}

static void (__interrupt __far *old6)();
static void (__interrupt __far *old7)();

static void __interrupt __far __loadds h6(union INTPACK r) {
	if (x_active && r.w.cs == thunk_seg) {
		x_cnt++; x_vec = 6; x_ip = r.w.ip; r.w.ip = x_land;
		return;
	}
	_chain_intr(old6);
}

static void __interrupt __far __loadds h7(union INTPACK r) {
	if (x_active && r.w.cs == thunk_seg) {
		x_cnt++; x_vec = 7; x_ip = r.w.ip; r.w.ip = x_land;
		return;
	}
	_chain_intr(old7);
}

static void hook(void) {
	old6 = _dos_getvect(6); _dos_setvect(6,h6);
	old7 = _dos_getvect(7); _dos_setvect(7,h7);
}

static void unhook(void) {
	_dos_setvect(6,old6);
	_dos_setvect(7,old7);
}

/* --------------------------------------------- standard test framing */
/* Default state: background values in MM0-MM7, the general registers and
 * memory, flags with every arithmetic flag set */
static void setup(void) {
	unsigned r;

	for (r=0;r < 8;r++) mmi[r] = 0x0101010101010101ull * (u64)(0x10u + r * 0x11u);
	for (r=0;r < 4;r++) mmem[r] = 0xA5A5A5A55A5A5A5Aull ^ ((u64)r << 8u);
	gri[0] = 0x11223344ul; gri[1] = 0x55667788ul; gri[2] = 0x99AABBCCul; gri[3] = 0xDDEEFF00ul;
	gri[4] = 0;            gri[5] = 0x13579BDFul; gri[6] = 0x2468ACE0ul; gri[7] = DO(mmem[3]);
	fli = 0x0AD7;
	es_in = dgroup;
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

/* load the general registers, MM0-MM7 and FLAGS */
static void e_pre(void) {
	unsigned r;

	for (r=0;r < 8;r++) {
		if (r == 4) continue;
		EB(3, 0x66,0x8B,0x06 | (r << 3)); EW(DO(gri[r]));	/* mov r32,[gri+r*4] */
	}
	for (r=0;r < 8;r++) {
		EB(3, 0x0F,0x6F,0x06 | (r << 3)); EW(DO(mmi[r]));	/* movq mmr,[mmi+r*8] */
	}
	EB(2, 0xFF,0x36); EW(DO(fli));					/* push word [fli] */
	E(0x9D);							/* popf */
}

/* landing point (also where a fault resumes), store FLAGS, MM0-MM7, the general registers */
static void e_post(void) {
	unsigned r;

	x_land = here();
	E(0x9C); EB(2, 0x8F,0x06); EW(DO(flo));				/* pushf; pop word [flo] */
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
	memcpy(gre,gri,sizeof(gre));
	memcpy(meme,mmem,sizeof(meme));
}

static const char *rn32[8] = { "EAX","ECX","EDX","EBX","ESP","EBP","ESI","EDI" };

/* compare the state after the test against the expected state */
static int verify(const char *what) {
	unsigned r;

	grp_tests++;
	if (x_cnt) {
		failm("%s: INT %02X at %04X",what,x_vec,x_ip);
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
	for (r=0;r < 4;r++) {
		if (mmem[r] != meme[r]) {
			failm("%s: memory qword %u = %s, expected %s",what,r,hx(mmem[r]),hx(meme[r]));
			return 0;
		}
	}
	if ((flo ^ fli) & 0x0FD5) {
		failm("%s: FLAGS %04X, expected %04X",what,flo,fli);
		return 0;
	}
	return 1;
}

/* ------------------------------------------------- reference models */
enum {
	K_ADD=0,K_ADDS,K_ADDUS,K_SUB,K_SUBS,K_SUBUS,K_CMPEQ,K_CMPGT,K_AND,K_ANDN,K_OR,K_XOR,
	K_MULL,K_MULH,K_MADD,K_PACKSS,K_PACKUS,K_UNPL,K_UNPH,K_SLL,K_SRL,K_SRA
};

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
	if (bits >= 32u) return (long)x;
	if (x & (1ul << (bits - 1u))) return (long)x - (long)(1ul << bits);
	return (long)x;
}

static long clampl(long v,long lo,long hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

/* shifts, cnt = the full 64-bit count */
static u64 shref(unsigned kind,unsigned bits,u64 d,u64 cnt) {
	unsigned i,n,c;
	u64 r = 0;

	if (bits == 64u) {
		if (kind == K_SRA) return 0;			/* no PSRAQ */
		if (cnt > 63u) return 0;
		return kind == K_SLL ? (d << (unsigned)cnt) : (d >> (unsigned)cnt);
	}
	n = 64u / bits;
	for (i=0;i < n;i++) {
		unsigned long a = lane(d,bits,i);

		if (kind == K_SRA) {
			c = (cnt > (u64)(bits - 1u)) ? (bits - 1u) : (unsigned)cnt;
			r = setlane(r,bits,i,(unsigned long)(sx(a,bits) >> c));
		}
		else if (cnt > (u64)(bits - 1u)) {
			r = setlane(r,bits,i,0);
		}
		else {
			c = (unsigned)cnt;
			r = setlane(r,bits,i,kind == K_SLL ? (a << c) : (a >> c));
		}
	}
	return r;
}

static u64 mref(unsigned kind,unsigned bits,u64 d,u64 s) {
	unsigned i,n;
	u64 r = 0;
	long smax = (bits == 8u) ? 127l : 32767l,smin = -smax - 1l;
	unsigned long umax = lmask(bits);

	switch (kind) {
		case K_AND:	return d & s;
		case K_ANDN:	return ~d & s;
		case K_OR:	return d | s;
		case K_XOR:	return d ^ s;
		case K_SLL:
		case K_SRL:
		case K_SRA:	return shref(kind,bits,d,s);
		case K_MADD:
			for (i=0;i < 2;i++) {
				unsigned long p0 = (unsigned long)(sx(lane(d,16,i*2u),16) * sx(lane(s,16,i*2u),16));
				unsigned long p1 = (unsigned long)(sx(lane(d,16,i*2u+1u),16) * sx(lane(s,16,i*2u+1u),16));
				r = setlane(r,32,i,p0 + p1);
			}
			return r;
		case K_PACKSS:	/* bits = source element size, 16 (to bytes) or 32 (to words) */
			n = 64u / bits;
			smax = (bits == 16u) ? 127l : 32767l; smin = -smax - 1l;
			for (i=0;i < n;i++) {
				r = setlane(r,bits/2u,i,(unsigned long)clampl(sx(lane(d,bits,i),bits),smin,smax));
				r = setlane(r,bits/2u,i+n,(unsigned long)clampl(sx(lane(s,bits,i),bits),smin,smax));
			}
			return r;
		case K_PACKUS:
			for (i=0;i < 4;i++) {
				r = setlane(r,8,i,(unsigned long)clampl(sx(lane(d,16,i),16),0,255));
				r = setlane(r,8,i+4u,(unsigned long)clampl(sx(lane(s,16,i),16),0,255));
			}
			return r;
		case K_UNPL:
		case K_UNPH:
			n = 32u / bits;
			for (i=0;i < n;i++) {
				unsigned j = (kind == K_UNPH) ? i + n : i;
				r = setlane(r,bits,i*2u,lane(d,bits,j));
				r = setlane(r,bits,i*2u+1u,lane(s,bits,j));
			}
			return r;
		default:
			break;
	}

	n = 64u / bits;
	for (i=0;i < n;i++) {
		unsigned long a = lane(d,bits,i),b = lane(s,bits,i),x = 0;
		long sa = sx(a,bits),sb = sx(b,bits);

		switch (kind) {
			case K_ADD:	x = a + b; break;
			case K_ADDS:	x = (unsigned long)clampl(sa + sb,smin,smax); break;
			case K_ADDUS:	x = (a + b > umax) ? umax : a + b; break;
			case K_SUB:	x = a - b; break;
			case K_SUBS:	x = (unsigned long)clampl(sa - sb,smin,smax); break;
			case K_SUBUS:	x = (a < b) ? 0 : a - b; break;
			case K_CMPEQ:	x = (a == b) ? umax : 0; break;
			case K_CMPGT:	x = (sa > sb) ? umax : 0; break;
			case K_MULL:	x = a * b; break;
			case K_MULH:	x = (unsigned long)((sa * sb) >> 16); break;
		}
		r = setlane(r,bits,i,x);
	}
	return r;
}

/* operands: fixed edge values, then pseudo-random values */
#define NVEC		32
static u64 vec[NVEC];

static void init_vec(void) {
	static const u64 fixed[16] = {
		0x0000000000000000ull,0xFFFFFFFFFFFFFFFFull,0x8000800080008000ull,0x7FFF7FFF7FFF7FFFull,
		0x8080808080808080ull,0x7F7F7F7F7F7F7F7Full,0x0101010101010101ull,0x8000000080000000ull,
		0x7FFFFFFF7FFFFFFFull,0x00000001FFFFFFFFull,0x0123456789ABCDEFull,0xFEDCBA9876543210ull,
		0x00FF00FF00FF00FFull,0xFF00FF00FF00FF00ull,0x8001FFFF00007FFFull,0x807F01FF7F80FE02ull
	};
	u64 x = 0x9E3779B97F4A7C15ull;
	unsigned i;

	for (i=0;i < 16;i++) vec[i] = fixed[i];
	for (;i < NVEC;i++) {
		x = x * 6364136223846793005ull + 1442695040888963407ull;
		vec[i] = x ^ (x >> 29u);
	}
}

/* ---------------------------------------------------- CPU detection */
static void detect_cpu(void) {
	/* 386: FLAGS bits 12-14 can be set in real mode (cleared on 8086 and 286) */
	setup();
	EB(10, 0x9C,0x58,0x25,0xFF,0x0F,0x0D,0x00,0x70,0x50,0x9D);	/* pushf; pop ax; and ax,0FFFh; or ax,7000h; push ax; popf */
	EB(3, 0x9C,0x58,0xA3); EW(DO(tmpw));				/* pushf; pop ax; mov [tmpw],ax */
	EB(5, 0xB8,0x02,0x02,0x50,0x9D);				/* mov ax,0202h; push ax; popf */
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

	setup();
	EB(2, 0x66,0xB8); ED(0); EB(2, 0x0F,0xA2);			/* mov eax,0; cpuid */
	EB(2, 0x66,0xA3); EW(DO(gro[0]));
	EB(3, 0x66,0x89,0x1E); EW(DO(gro[3]));
	EB(3, 0x66,0x89,0x16); EW(DO(gro[2]));
	EB(3, 0x66,0x89,0x0E); EW(DO(gro[1]));
	E(0xCB);
	run();
	memcpy(c_vendor+0,&gro[3],4);
	memcpy(c_vendor+4,&gro[2],4);
	memcpy(c_vendor+8,&gro[1],4);
	c_vendor[12] = 0;
	c_intel = strcmp(c_vendor,"GenuineIntel") == 0 ? 1 : 0;
	if (gro[0] >= 1ul) {
		setup();
		EB(2, 0x66,0xB8); ED(1); EB(2, 0x0F,0xA2);		/* mov eax,1; cpuid */
		EB(2, 0x66,0xA3); EW(DO(gro[0]));
		EB(3, 0x66,0x89,0x16); EW(DO(gro[2]));
		E(0xCB);
		run();
		c_sig = gro[0];
		c_feat = gro[2];
	}
	c_mmx = (c_feat & 0x00800000ul) ? 1 : 0;
	c_sse = (c_feat & 0x02000000ul) ? 1 : 0;
	c_sse2 = (c_feat & 0x04000000ul) ? 1 : 0;
	sprintf(cpu_name,"%s family %lu model %lu stepping %lu%s%s%s%s",c_vendor,
		(c_sig >> 8ul) & 0xFul,(c_sig >> 4ul) & 0xFul,c_sig & 0xFul,
		c_mmx ? ", MMX" : ", no MMX",c_sse ? ", SSE" : "",c_sse2 ? ", SSE2" : "",c_v86 ? ", V86 mode" : "");
}

/* =========================================================== TESTS */

/* ------------------------------------------------------- MOVD */
static void t_movd(void) {
	unsigned m,r,k;
	char what[48];

	begin("MOVD");
	for (k=0;k < 2;k++) {
		for (m=0;m < 8;m++) {
			for (r=0;r < 8;r++) {
				if (r == 4) continue;
				/* movd mm,r32 */
				setup(); e_pre(); EB(3, 0x0F,0x6E,0xC0 | (m << 3) | r); e_post();
				gri[r] = k ? 0x89ABCDEFul : 0x7F00FF01ul;
				if (r == 7) gri[r] = DO(mmem[3]) | (k ? 0x80000000ul : 0ul);
				expect_same(); mme[m] = (u64)gri[r];
				run(); sprintf(what,"MOVD MM%u,%s",m,rn32[r]); verify(what);
				/* movd r32,mm */
				setup(); e_pre(); EB(3, 0x0F,0x7E,0xC0 | (m << 3) | r); e_post();
				mmi[m] = k ? 0xFEDCBA9876543210ull : 0x0000000180000001ull;
				expect_same(); gre[r] = (unsigned long)mmi[m];
				run(); sprintf(what,"MOVD %s,MM%u",rn32[r],m); verify(what);
			}
			/* movd mm,m32: the upper half is zeroed, the upper memory dword is not read into it */
			setup(); e_pre(); EB(3, 0x0F,0x6E,0x06 | (m << 3)); EW(DO(mmem[1])); e_post();
			mmem[1] = k ? 0x12345678F00DBEEFull : 0xFFFFFFFF00000080ull;
			expect_same(); mme[m] = mmem[1] & 0xFFFFFFFFull;
			run(); sprintf(what,"MOVD MM%u,m32",m); verify(what);
			/* movd m32,mm: writes 4 bytes */
			setup(); e_pre(); EB(3, 0x0F,0x7E,0x06 | (m << 3)); EW(DO(mmem[1])); e_post();
			mmi[m] = k ? 0x0102030405060708ull : 0xF0E0D0C0B0A09080ull;
			expect_same(); meme[1] = (mmem[1] & 0xFFFFFFFF00000000ull) | (mmi[m] & 0xFFFFFFFFull);
			run(); sprintf(what,"MOVD m32,MM%u",m); verify(what);
		}
	}
	end();
}

/* ------------------------------------------------------- MOVQ */
static void t_movq(void) {
	unsigned d,s;
	char what[48];

	begin("MOVQ");
	for (d=0;d < 8;d++) {
		for (s=0;s < 8;s++) {
			/* 0F 6F /r: movq mm(reg),mm(rm) */
			setup(); e_pre(); EB(3, 0x0F,0x6F,0xC0 | (d << 3) | s); e_post();
			mmi[s] = 0x8000000000000001ull ^ ((u64)s << 40u);
			expect_same(); mme[d] = mmi[s];
			run(); sprintf(what,"MOVQ MM%u,MM%u (6F)",d,s); verify(what);
			/* 0F 7F /r: movq mm(rm),mm(reg) */
			setup(); e_pre(); EB(3, 0x0F,0x7F,0xC0 | (s << 3) | d); e_post();
			mmi[s] = 0x7FFFFFFFFFFFFFFEull ^ ((u64)s << 20u);
			expect_same(); mme[d] = mmi[s];
			run(); sprintf(what,"MOVQ MM%u,MM%u (7F)",d,s); verify(what);
		}
		setup(); e_pre(); EB(3, 0x0F,0x6F,0x06 | (d << 3)); EW(DO(mmem[2])); e_post();
		mmem[2] = 0xDEADBEEFCAFEF00Dull ^ (u64)d;
		expect_same(); mme[d] = mmem[2];
		run(); sprintf(what,"MOVQ MM%u,m64",d); verify(what);
		setup(); e_pre(); EB(3, 0x0F,0x7F,0x06 | (d << 3)); EW(DO(mmem[2])); e_post();
		expect_same(); meme[2] = mmi[d];
		run(); sprintf(what,"MOVQ m64,MM%u",d); verify(what);
	}
	end();
}

/* ------------------------------------------------- addressing modes */
static void t_addr(void) {
	begin("MMX addr");

	/* movq mm2,[bx+si] */
	setup(); e_pre(); EB(3, 0x0F,0x6F,0x10); e_post();
	gri[3] = DO(mmem[2]) - 6u; gri[6] = 0xFFFF0006ul;	/* upper halves ignored with 16-bit addressing */
	gri[3] |= 0x12340000ul;
	expect_same(); mme[2] = mmem[2];
	run(); verify("MOVQ MM2,[BX+SI]");

	/* movq [bx+si+disp8],mm5 */
	setup(); e_pre(); EB(4, 0x0F,0x7F,0x68,0x10); e_post();
	gri[3] = DO(mmem[1]) - 0x10u - 6u; gri[6] = 6;
	expect_same(); meme[1] = mmi[5];
	run(); verify("MOVQ [BX+SI+10h],MM5");

	/* movq mm1,[ebx+esi*2+4] (67h prefix) */
	setup(); e_pre(); EB(6, 0x67,0x0F,0x6F,0x4C,0x73,0x04); e_post();
	gri[6] = 6; gri[3] = (unsigned long)DO(mmem[2]) - 4ul - 12ul;
	expect_same(); mme[1] = mmem[2];
	run(); verify("MOVQ MM1,[EBX+ESI*2+4]");

	/* paddw mm6,[ebx+esi*2+4] (67h prefix) */
	setup(); e_pre(); EB(6, 0x67,0x0F,0xFD,0x74,0x73,0x04); e_post();
	gri[6] = 6; gri[3] = (unsigned long)DO(mmem[0]) - 4ul - 12ul;
	expect_same(); mme[6] = mref(K_ADD,16,mmi[6],mmem[0]);
	run(); verify("PADDW MM6,[EBX+ESI*2+4]");

	/* movq mm0,es:[di] with ES = another segment */
	setup(); e_pre(); EB(4, 0x26,0x0F,0x6F,0x05); e_post();
	es_in = FP_SEG(fbuf); gri[7] = FP_OFF(&fbuf[1]);
	fbuf[1] = 0x0F1E2D3C4B5A6978ull;
	expect_same(); mme[0] = fbuf[1];
	run(); verify("MOVQ MM0,ES:[DI]");

	/* movq es:[di],mm7 */
	setup(); e_pre(); EB(4, 0x26,0x0F,0x7F,0x3D); e_post();
	es_in = FP_SEG(fbuf); gri[7] = FP_OFF(&fbuf[2]);
	fbuf[2] = 0;
	expect_same();
	run();
	if (verify("MOVQ ES:[DI],MM7") && !checkm(fbuf[2] == mmi[7])) failm("MOVQ ES:[DI],MM7: memory %s, expected %s",hx(fbuf[2]),hx(mmi[7]));

	/* movd mm3,es:[di] and movd es:[di],mm4 */
	setup(); e_pre(); EB(4, 0x26,0x0F,0x6E,0x1D); e_post();
	es_in = FP_SEG(fbuf); gri[7] = FP_OFF(&fbuf[1]);
	expect_same(); mme[3] = fbuf[1] & 0xFFFFFFFFull;
	run(); verify("MOVD MM3,ES:[DI]");

	setup(); e_pre(); EB(4, 0x26,0x0F,0x7E,0x25); e_post();
	es_in = FP_SEG(fbuf); gri[7] = FP_OFF(&fbuf[3]);
	fbuf[3] = 0xFFFFFFFFFFFFFFFFull;
	expect_same();
	run();
	if (verify("MOVD ES:[DI],MM4") && !checkm(fbuf[3] == (0xFFFFFFFF00000000ull | (mmi[4] & 0xFFFFFFFFull))))
		failm("MOVD ES:[DI],MM4: memory %s",hx(fbuf[3]));
	end();
}

/* ------------------------------------------------ arithmetic and logic */
struct mop {
	const char	*name;
	unsigned char	opc;
	unsigned char	kind;
	unsigned char	bits;
};

static const struct mop mops[] = {
	{"PADDB",0xFC,K_ADD,8},		{"PADDW",0xFD,K_ADD,16},	{"PADDD",0xFE,K_ADD,32},
	{"PADDSB",0xEC,K_ADDS,8},	{"PADDSW",0xED,K_ADDS,16},
	{"PADDUSB",0xDC,K_ADDUS,8},	{"PADDUSW",0xDD,K_ADDUS,16},
	{"PSUBB",0xF8,K_SUB,8},		{"PSUBW",0xF9,K_SUB,16},	{"PSUBD",0xFA,K_SUB,32},
	{"PSUBSB",0xE8,K_SUBS,8},	{"PSUBSW",0xE9,K_SUBS,16},
	{"PSUBUSB",0xD8,K_SUBUS,8},	{"PSUBUSW",0xD9,K_SUBUS,16},
	{"PCMPEQB",0x74,K_CMPEQ,8},	{"PCMPEQW",0x75,K_CMPEQ,16},	{"PCMPEQD",0x76,K_CMPEQ,32},
	{"PCMPGTB",0x64,K_CMPGT,8},	{"PCMPGTW",0x65,K_CMPGT,16},	{"PCMPGTD",0x66,K_CMPGT,32},
	{"PAND",0xDB,K_AND,64},		{"PANDN",0xDF,K_ANDN,64},	{"POR",0xEB,K_OR,64},		{"PXOR",0xEF,K_XOR,64},
	{"PMULLW",0xD5,K_MULL,16},	{"PMULHW",0xE5,K_MULH,16},	{"PMADDWD",0xF5,K_MADD,16},
	{"PACKSSWB",0x63,K_PACKSS,16},	{"PACKSSDW",0x6B,K_PACKSS,32},	{"PACKUSWB",0x67,K_PACKUS,16},
	{"PUNPCKLBW",0x60,K_UNPL,8},	{"PUNPCKLWD",0x61,K_UNPL,16},	{"PUNPCKLDQ",0x62,K_UNPL,32},
	{"PUNPCKHBW",0x68,K_UNPH,8},	{"PUNPCKHWD",0x69,K_UNPH,16},	{"PUNPCKHDQ",0x6A,K_UNPH,32},
	{"PSLLW",0xF1,K_SLL,16},	{"PSLLD",0xF2,K_SLL,32},	{"PSLLQ",0xF3,K_SLL,64},
	{"PSRLW",0xD1,K_SRL,16},	{"PSRLD",0xD2,K_SRL,32},	{"PSRLQ",0xD3,K_SRL,64},
	{"PSRAW",0xE1,K_SRA,16},	{"PSRAD",0xE2,K_SRA,32}
};
#define NMOPS		(sizeof(mops) / sizeof(mops[0]))

/* shift counts for the register and memory forms */
static const u64 sh_cnt[] = {
	0,1,2,3,7,8,9,15,16,17,31,32,33,63,64,65,127,128,255,256,0x100000000ull,0x100000001ull,
	0x8000000000000000ull,0xFFFFFFFFFFFFFFFFull,0x0000000100000003ull,0xFFFFFFFF00000004ull
};
#define NSHCNT		(sizeof(sh_cnt) / sizeof(sh_cnt[0]))

static void alu_check(const struct mop *o,unsigned d,unsigned s,int mem,u64 a,u64 b) {
	char what[64];

	expect_same();
	mme[d] = mref(o->kind,o->bits,a,b);
	run();
	if (mem) sprintf(what,"%s MM%u,m64 [%s,%s]",o->name,d,hx(a),hx(b));
	else sprintf(what,"%s MM%u,MM%u [%s,%s]",o->name,d,s,hx(a),hx(b));
	verify(what);
}

static void t_alu(unsigned oi) {
	const struct mop *o = &mops[oi];
	unsigned d = (oi * 3u + 1u) & 7u,s = (d + 5u) & 7u;
	unsigned i,j,mem,nb;
	int shift = (o->kind == K_SLL || o->kind == K_SRL || o->kind == K_SRA);

	begin(o->name);
	for (mem=0;mem < 2;mem++) {
		setup(); e_pre();
		if (mem) { EB(3, 0x0F,o->opc,0x06 | (d << 3)); EW(DO(mmem[1])); }
		else EB(3, 0x0F,o->opc,0xC0 | (d << 3) | s);
		e_post();
		nb = shift ? NSHCNT : NVEC;
		for (i=0;i < NVEC;i++) {
			for (j=0;j < nb;j++) {
				u64 a = vec[i],b = shift ? sh_cnt[j] : vec[j];

				fli = (j & 1) ? 0x0AD7 : 0x0202;
				mmi[d] = a;
				if (mem) mmem[1] = b; else mmi[s] = b;
				alu_check(o,d,s,mem,a,b);
			}
		}
	}
	end();
}

/* every register pair with PSUBW (not commutative), dest = src included */
static void t_regpairs(void) {
	unsigned d,s;
	char what[48];

	begin("Reg pairs");
	for (d=0;d < 8;d++) {
		for (s=0;s < 8;s++) {
			setup(); e_pre(); EB(3, 0x0F,0xF9,0xC0 | (d << 3) | s); e_post();
			mmi[d] = 0x1000200030004000ull;
			mmi[s] = (s == d) ? mmi[d] : 0x0001000200030004ull + (u64)s;
			expect_same(); mme[d] = mref(K_SUB,16,mmi[d],mmi[s]);
			run(); sprintf(what,"PSUBW MM%u,MM%u",d,s); verify(what);
		}
	}
	end();
}

/* shifts by an immediate count */
static void t_shimm(void) {
	static const struct { const char *name; unsigned char opc,sub,kind,bits; } sh[8] = {
		{"PSRLW",0x71,2,K_SRL,16},{"PSRAW",0x71,4,K_SRA,16},{"PSLLW",0x71,6,K_SLL,16},
		{"PSRLD",0x72,2,K_SRL,32},{"PSRAD",0x72,4,K_SRA,32},{"PSLLD",0x72,6,K_SLL,32},
		{"PSRLQ",0x73,2,K_SRL,64},{"PSLLQ",0x73,6,K_SLL,64}
	};
	static const unsigned char cnts[] = { 0,1,2,7,8,9,15,16,17,31,32,33,63,64,65,127,128,200,255 };
	unsigned k,c,i,d;
	char what[64];

	begin("Shift imm");
	for (k=0;k < 8;k++) {
		d = (k + 2u) & 7u;
		for (c=0;c < sizeof(cnts);c++) {
			setup(); e_pre(); EB(3, 0x0F,sh[k].opc,0xC0 | (sh[k].sub << 3) | d); E(cnts[c]); e_post();
			for (i=0;i < NVEC;i++) {
				mmi[d] = vec[i];
				expect_same(); mme[d] = shref(sh[k].kind,sh[k].bits,vec[i],(u64)cnts[c]);
				run(); sprintf(what,"%s MM%u,%u [%s]",sh[k].name,d,cnts[c],hx(vec[i])); verify(what);
			}
		}
	}
	end();
}

/* ------------------------------------------------------- FPU alias */
static u64 fs_mant(unsigned st) {
	u64 m;
	memcpy(&m,fsbuf + 14u + st * 10u,8);
	return m;
}

static unsigned fs_exp(unsigned st) {
	return (unsigned)fsbuf[14u + st * 10u + 8u] | ((unsigned)fsbuf[14u + st * 10u + 9u] << 8u);
}

static unsigned fs_word(unsigned o) {
	return (unsigned)fsbuf[o] | ((unsigned)fsbuf[o + 1u] << 8u);
}

/* the tag FSAVE/FSTENV report for a non-empty register */
static unsigned tag_of(u64 m,unsigned e) {
	e &= 0x7FFFu;
	if (e == 0x7FFFu) return 2;
	if (e == 0) return m ? 2 : 1;
	return (m >> 63u) ? 0 : 2;
}

/* expected tag word from the FSAVE register contents, all registers non-empty */
static unsigned tags_from_contents(void) {
	unsigned i,top = (fs_word(2) >> 11u) & 7u,tw = 0;

	for (i=0;i < 8;i++) {
		unsigned st = (i - top) & 7u;
		tw |= tag_of(fs_mant(st),fs_exp(st)) << (i * 2u);
	}
	return tw;
}

static void e_ldall(void) {
	unsigned r;

	for (r=0;r < 8;r++) {
		EB(3, 0x0F,0x6F,0x06 | (r << 3)); EW(DO(mmi[r]));
	}
}

static void t_fpu(void) {
	unsigned r,tw,ex;

	begin("FPU alias");

	/* A: MMX writes after FLD: TOP = 0, written registers get exponent FFFFh,
	 * the tag word follows the contents of all 8 registers */
	setup();
	mmi[1] = 0x8000000000000000ull; mmi[3] = 0x0000000000000000ull;
	mmem[0] = 0xC000000000000001ull; mmem[1] = 0x0123456789ABCDEFull;
	e_ldall();
	EB(2, 0x0F,0x77);						/* emms */
	EB(2, 0xDB,0xE3);						/* fninit */
	EB(6, 0xD9,0xE8,0xD9,0xE8,0xD9,0xE8);				/* fld1 x3: R7,R6,R5 = 1.0 */
	EB(2, 0xD9,0xEE);						/* fldz: R4 = 0.0, TOP = 4 */
	EB(3, 0x0F,0x6F,0x06); EW(DO(mmem[0]));				/* movq mm0,[mmem0] */
	EB(3, 0x0F,0x6F,0x16); EW(DO(mmem[1]));				/* movq mm2,[mmem1] */
	EB(2, 0xDD,0x36); EW(DO(fsbuf));				/* fnsave [fsbuf] */
	E(0xCB);
	run();
	tw = fs_word(4);
	if (!checkm(((fs_word(2) >> 11u) & 7u) == 0)) failm("A: FSW %04X after MMX write, TOP should be 0",fs_word(2));
	if (!checkm(fs_mant(0) == mmem[0] && fs_exp(0) == 0xFFFFu)) failm("A: R0 %04X:%s, expected FFFF:%s",fs_exp(0),hx(fs_mant(0)),hx(mmem[0]));
	if (!checkm(fs_mant(2) == mmem[1] && fs_exp(2) == 0xFFFFu)) failm("A: R2 %04X:%s, expected FFFF:%s",fs_exp(2),hx(fs_mant(2)),hx(mmem[1]));
	if (!checkm(fs_mant(1) == mmi[1] && fs_exp(1) == 0xFFFFu)) failm("A: R1 %04X:%s, expected FFFF:%s (MMX write before EMMS+FNINIT)",fs_exp(1),hx(fs_mant(1)),hx(mmi[1]));
	if (!checkm(fs_mant(4) == 0 && fs_exp(4) == 0)) failm("A: R4 %04X:%s, expected 0000:0 (FLDZ)",fs_exp(4),hx(fs_mant(4)));
	for (r=5;r < 8;r++) {
		if (!checkm(fs_mant(r) == 0x8000000000000000ull && fs_exp(r) == 0x3FFFu))
			failm("A: R%u %04X:%s, expected 3FFF:8000000000000000 (FLD1)",r,fs_exp(r),hx(fs_mant(r)));
	}
	if (!checkm(tw == 0x01AAu)) failm("A: FSAVE tag word %04X, expected 01AA",tw);
	if (!checkm(tw == tags_from_contents())) failm("A: FSAVE tag word %04X does not follow the register contents (%04X)",tw,tags_from_contents());

	/* B: MMX reads of an FPU register: the full mantissa, the exponent is not changed */
	setup();
	EB(2, 0xDB,0xE3);						/* fninit */
	EB(2, 0xD9,0xE8);						/* fld1: R7 = 1.0, TOP = 7 */
	EB(3, 0x0F,0x7F,0x3E); EW(DO(mmem[2]));				/* movq [mmem2],mm7 */
	EB(3, 0x0F,0x7E,0xF8);						/* movd eax,mm7 */
	EB(2, 0x66,0xA3); EW(DO(gro[0]));
	EB(2, 0xDD,0x36); EW(DO(fsbuf));				/* fnsave */
	E(0xCB);
	run();
	if (!checkm(mmem[2] == 0x8000000000000000ull)) failm("B: MOVQ m64,MM7 after FLD1 = %s, expected 8000000000000000",hx(mmem[2]));
	if (!checkm(gro[0] == 0)) failm("B: MOVD EAX,MM7 after FLD1 = %08lX, expected 0",gro[0]);
	if (!checkm(((fs_word(2) >> 11u) & 7u) == 0)) failm("B: FSW %04X after MMX read, TOP should be 0",fs_word(2));
	if (!checkm(fs_exp(7) == 0x3FFFu && fs_mant(7) == 0x8000000000000000ull)) failm("B: R7 %04X:%s after MMX read, expected 3FFF:8000000000000000",fs_exp(7),hx(fs_mant(7)));
	tw = fs_word(4);
	if (!checkm(tw == tags_from_contents())) failm("B: FSAVE tag word %04X does not follow the register contents (%04X)",tw,tags_from_contents());

	/* C: the rest of the status word is not changed by an MMX instruction */
	setup();
	EB(2, 0xDB,0xE3);						/* fninit */
	EB(4, 0xD9,0xE8,0xD9,0xEE);					/* fld1; fldz */
	EB(2, 0xD8,0xD1);						/* fcom st(1): 0 < 1, C0 = 1 */
	EB(2, 0xDD,0x3E); EW(DO(fsw_a));				/* fnstsw [fsw_a] */
	EB(3, 0x0F,0x6F,0x0E); EW(DO(mmi[1]));				/* movq mm1,[mmi1] */
	EB(2, 0xDD,0x3E); EW(DO(fsw_b));				/* fnstsw [fsw_b] */
	EB(2, 0x0F,0x77);
	E(0xCB);
	run();
	if (!checkm(fsw_b == (fsw_a & ~0x3800u))) failm("C: FSW %04X before MMX, %04X after, expected %04X",fsw_a,fsw_b,fsw_a & ~0x3800u);
	if (!checkm((fsw_a & 0x4700u) == 0x0100u)) failm("C: FCOM 0,1 gave FSW %04X (C3 C2 C1 C0 = 0001 expected)",fsw_a);

	/* D: EMMS empties the tag word, TOP stays 0; FLD then pushes to R7 */
	setup();
	EB(3, 0x0F,0x6F,0x0E); EW(DO(mmi[1]));
	EB(2, 0x0F,0x77);						/* emms */
	EB(2, 0xD9,0x36); EW(DO(fsbuf));				/* fnstenv [fsbuf] */
	EB(2, 0xD9,0xE8);						/* fld1 */
	EB(2, 0xDD,0x3E); EW(DO(fsw_b));
	EB(2, 0xDB,0xE3);						/* fninit */
	E(0xCB);
	run();
	if (!checkm(fs_word(4) == 0xFFFFu)) failm("D: tag word after EMMS %04X, expected FFFF",fs_word(4));
	if (!checkm(((fs_word(2) >> 11u) & 7u) == 0)) failm("D: FSW %04X after EMMS, TOP should be 0",fs_word(2));
	if (!checkm(((fsw_b >> 11u) & 7u) == 7u)) failm("D: FSW %04X after EMMS+FLD1, TOP should be 7",fsw_b);

	/* E: the MMX register is the full 64-bit mantissa (FLDPI and an 80-bit load) */
	setup();
	memset(fx80,0,sizeof(fx80));
	fx80[0] = 0xEF; fx80[1] = 0xCD; fx80[2] = 0xAB; fx80[3] = 0x89; fx80[4] = 0x67; fx80[5] = 0x45; fx80[6] = 0x23; fx80[7] = 0xC1;
	fx80[8] = 0xFF; fx80[9] = 0x3F;
	EB(2, 0xDB,0xE3);						/* fninit */
	EB(2, 0xD9,0xEB);						/* fldpi */
	EB(3, 0x0F,0x7F,0x3E); EW(DO(mmem[2]));				/* movq [mmem2],mm7 */
	EB(2, 0xDB,0xE3);
	EB(2, 0xDB,0x2E); EW(DO(fx80));					/* fld tbyte [fx80] */
	EB(3, 0x0F,0x7F,0x3E); EW(DO(mmem[3]));				/* movq [mmem3],mm7 */
	EB(2, 0x0F,0x77);
	E(0xCB);
	run();
	if (!checkm(mmem[2] == 0xC90FDAA22168C235ull)) failm("E: MM7 after FLDPI = %s, expected C90FDAA22168C235",hx(mmem[2]));
	if (!checkm(mmem[3] == 0xC123456789ABCDEFull)) failm("E: MM7 after FLD m80 = %s, expected C123456789ABCDEF",hx(mmem[3]));

	/* F: an MMX write read back by the FPU: FSTP m80 stores FFFFh and the mantissa */
	setup();
	memset(fx80o,0,sizeof(fx80o));
	mmem[0] = 0xC000000000000000ull;
	EB(2, 0xDB,0xE3);						/* fninit */
	EB(3, 0x0F,0x6F,0x3E); EW(DO(mmem[0]));				/* movq mm7,[mmem0] */
	EB(2, 0xD9,0xF6);						/* fdecstp: TOP = 7, ST0 = R7 */
	EB(2, 0xDB,0x3E); EW(DO(fx80o));				/* fstp tbyte [fx80o] */
	EB(2, 0xDD,0x3E); EW(DO(fsw_b));
	EB(2, 0x0F,0x77);
	EB(2, 0xDB,0xE3);
	E(0xCB);
	run();
	{
		u64 m;
		memcpy(&m,fx80o,8);
		ex = (unsigned)fx80o[8] | ((unsigned)fx80o[9] << 8u);
		if (!checkm(m == mmem[0] && ex == 0xFFFFu)) failm("F: FSTP m80 of MM7 = %04X:%s, expected FFFF:%s",ex,hx(m),hx(mmem[0]));
		if (!checkm((fsw_b & 0x3801u) == 0)) failm("F: FSW %04X after FSTP, expected TOP 0 and no IE",fsw_b);
	}
	end();
}

/* ------------------------------------------------------- exceptions */
static void t_exc(void) {
	static const struct { const char *name; unsigned long bits; unsigned char len,b[3]; unsigned char vec; } ex[] = {
		{"PADDB, CR0 clear",	0x0ul,3,{0x0F,0xFC,0xC1},0},
		{"PADDB, EM",		0x4ul,3,{0x0F,0xFC,0xC1},6},
		{"PADDB, TS",		0x8ul,3,{0x0F,0xFC,0xC1},7},
		{"PADDB, EM+TS",	0xCul,3,{0x0F,0xFC,0xC1},6},
		{"MOVD EAX,MM1, TS",	0x8ul,3,{0x0F,0x7E,0xC8},7},
		{"MOVQ MM1,MM2, EM",	0x4ul,3,{0x0F,0x6F,0xCA},6},
		{"EMMS, TS",		0x8ul,2,{0x0F,0x77,0x00},7},
		{"EMMS, EM",		0x4ul,2,{0x0F,0x77,0x00},6},
		{"PSRLW MM1,1, TS",	0x8ul,3,{0x0F,0x71,0xD1},7}
	};
	unsigned k,i,s;

	begin("CR0 EM/TS");
	if (c_v86) {
		skip("virtual 8086 mode, CR0 cannot be changed");
		end();
		return;
	}
	for (k=0;k < sizeof(ex)/sizeof(ex[0]);k++) {
		setup();
		EB(3, 0x0F,0x20,0xC0);					/* mov eax,cr0 */
		EB(2, 0x66,0xA3); EW(DO(cr0_save));
		EB(2, 0x66,0x0D); ED(ex[k].bits);			/* or eax,bits */
		EB(3, 0x0F,0x22,0xC0);					/* mov cr0,eax */
		s = here();
		for (i=0;i < ex[k].len;i++) E(ex[k].b[i]);
		if (ex[k].b[1] == 0x71) E(0x01);			/* the immediate */
		x_land = here();
		EB(2, 0x66,0xA1); EW(DO(cr0_save));			/* mov eax,[cr0_save] */
		EB(3, 0x0F,0x22,0xC0);					/* mov cr0,eax */
		EB(2, 0x0F,0x77);
		E(0xCB);
		run();
		if (ex[k].vec) {
			if (!checkm(x_cnt == 1 && x_vec == ex[k].vec && x_ip == s))
				failm("%s: expected INT %u at %04X, got %u faults, INT %u at %04X",ex[k].name,ex[k].vec,s,x_cnt,x_vec,x_ip);
		}
		else {
			if (!checkm(x_cnt == 0)) failm("%s: INT %u at %04X",ex[k].name,x_vec,x_ip);
		}
	}
	end();
}

/* ------------------------------------------------------- prefixes */
static void t_prefix(void) {
	static const unsigned char pfx[] = { 0x66,0xF2,0xF3,0x26,0x2E,0x3E,0xF0 };
	static const char *iname[4] = { "PADDB MM3,MM5","MOVQ MM3,m64","PSRLW MM3,3","MOVD MM3,EAX" };
	unsigned p,i,s;
	int expect_known = !c_sse;		/* the 66h/F2h/F3h forms are SSE/SSE2 instructions on later CPUs */
	char what[64],res[16],line[96];

	begin("Prefixes");
	for (p=0;p < sizeof(pfx);p++) {
		sprintf(line,"%02X:",pfx[p]);
		for (i=0;i < 4;i++) {
			if (i == 1 && pfx[p] == 0x2E) { strcat(line," -"); continue; }	/* CS: would read the code segment */
			setup(); e_pre();
			s = here();
			E(pfx[p]);
			switch (i) {
				case 0: EB(3, 0x0F,0xFC,0xDD); break;
				case 1: EB(3, 0x0F,0x6F,0x1E); EW(DO(mmem[1])); break;
				case 2: EB(4, 0x0F,0x71,0xD3,0x03); break;
				case 3: EB(3, 0x0F,0x6E,0xD8); break;
			}
			e_post();
			expect_same();
			switch (i) {
				case 0: mme[3] = mref(K_ADD,8,mmi[3],mmi[5]); break;
				case 1: mme[3] = mmem[1]; break;
				case 2: mme[3] = shref(K_SRL,16,mmi[3],3); break;
				case 3: mme[3] = (u64)gri[0]; break;
			}
			run();
			if (x_cnt) sprintf(res," #%s",x_vec == 6 ? "UD" : (x_vec == 7 ? "NM" : "??"));
			else if (mmo[3] == mme[3]) strcpy(res," ok");
			else strcpy(res," diff");
			strcat(line,res);
			sprintf(what,"%02X %s",pfx[p],iname[i]);
			if (pfx[p] == 0xF0) {
				if (!checkm(x_cnt == 1 && x_vec == 6 && x_ip == s)) failm("%s: LOCK should raise #UD",what);
			}
			else if (expect_known || pfx[p] == 0x26 || pfx[p] == 0x2E || pfx[p] == 0x3E) {
				verify(what);
			}
		}
		info("%s",line);
	}
	end();
}

/* ------------------------------------------------- undefined opcodes */
#define NEED_NONE	0	/* #UD on every CPU */
#define NEED_SSE	1	/* #UD unless SSE (integer SSE in the MMX space) */
#define NEED_SSE2	2	/* #UD unless SSE2 */
#define NEED_3DNOW	3	/* #UD on Intel */

static void t_undef(void) {
	static const struct { unsigned char need,len,b[6]; } uo[] = {
		{NEED_SSE,4,{0x0F,0x70,0xC1,0x00}},		/* PSHUFW */
		{NEED_SSE,4,{0x0F,0xC4,0xC1,0x00}},		/* PINSRW mm0,ecx,0 */
		{NEED_SSE,4,{0x0F,0xC5,0xC1,0x00}},		/* PEXTRW eax,mm1,0 */
		{NEED_SSE,3,{0x0F,0xD7,0xC1}},			/* PMOVMSKB eax,mm1 */
		{NEED_SSE,3,{0x0F,0xDA,0xC1}},			/* PMINUB */
		{NEED_SSE,3,{0x0F,0xDE,0xC1}},			/* PMAXUB */
		{NEED_SSE,3,{0x0F,0xE0,0xC1}},			/* PAVGB */
		{NEED_SSE,3,{0x0F,0xE3,0xC1}},			/* PAVGW */
		{NEED_SSE,3,{0x0F,0xE4,0xC1}},			/* PMULHUW */
		{NEED_SSE,3,{0x0F,0xEA,0xC1}},			/* PMINSW */
		{NEED_SSE,3,{0x0F,0xEE,0xC1}},			/* PMAXSW */
		{NEED_SSE,3,{0x0F,0xF6,0xC1}},			/* PSADBW */
		{NEED_SSE,3,{0x0F,0xF7,0xC1}},			/* MASKMOVQ */
		{NEED_SSE,5,{0x0F,0xE7,0x06,0,0}},		/* MOVNTQ m64,mm0 (disp16 patched) */
		{NEED_SSE2,3,{0x0F,0xD4,0xC1}},			/* PADDQ */
		{NEED_SSE2,3,{0x0F,0xF4,0xC1}},			/* PMULUDQ */
		{NEED_SSE2,3,{0x0F,0xFB,0xC1}},			/* PSUBQ */
		{NEED_NONE,3,{0x0F,0x6C,0xC1}},			/* PUNPCKLQDQ without 66h */
		{NEED_NONE,3,{0x0F,0x6D,0xC1}},			/* PUNPCKHQDQ without 66h */
		{NEED_NONE,3,{0x0F,0x7C,0xC1}},			/* HADDPD/HADDPS without 66h/F2h */
		{NEED_NONE,3,{0x0F,0x7D,0xC1}},			/* HSUBPD/HSUBPS without 66h/F2h */
		{NEED_NONE,3,{0x0F,0x7A,0xC1}},
		{NEED_NONE,3,{0x0F,0x7B,0xC1}},
		{NEED_3DNOW,2,{0x0F,0x0E}},			/* FEMMS */
		{NEED_3DNOW,4,{0x0F,0x0F,0xC1,0xB4}}		/* PFMUL */
	};
	unsigned k,i,s,opc,sub,mem;
	char line[96],tmp[16];
	unsigned nf = 0;

	begin("Undefined");
	line[0] = 0;

	/* the shift-by-immediate groups: unused /reg values, and memory operands */
	for (opc=0x71;opc <= 0x73;opc++) {
		for (sub=0;sub < 8;sub++) {
			for (mem=0;mem < 2;mem++) {
				int valid = !mem && (sub == 2 || sub == 6 || (sub == 4 && opc != 0x73));

				if (valid) continue;
				if (opc == 0x73 && !mem && (sub == 3 || sub == 7) && c_sse2) continue;	/* PSRLDQ/PSLLDQ need 66h, but skip on SSE2 anyway */
				setup(); e_pre();
				s = here();
				if (mem) { EB(3, 0x0F,opc,0x06 | (sub << 3)); EW(DO(mmem[1])); }
				else EB(3, 0x0F,opc,0xC0 | (sub << 3) | 1u);
				E(0x01);
				EB(8, 0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90);
				e_post();
				run();
				if (!checkm(x_cnt == 1 && x_vec == 6 && x_ip == s)) {
					nf++;
					failm("0F %02X /%u%s: expected #UD, got %u faults (INT %u)",opc,sub,mem ? " mem" : "",x_cnt,x_cnt ? x_vec : 0);
				}
			}
		}
	}

	for (k=0;k < sizeof(uo)/sizeof(uo[0]);k++) {
		int expect_ud = (uo[k].need == NEED_NONE) || (uo[k].need == NEED_SSE && !c_sse) ||
			(uo[k].need == NEED_SSE2 && !c_sse2) || (uo[k].need == NEED_3DNOW && c_intel);

		setup(); e_pre();
		s = here();
		for (i=0;i < uo[k].len;i++) E(uo[k].b[i]);
		if (uo[k].b[1] == 0xE7) { tp -= 2; EW(DO(mmem[1])); }
		EB(8, 0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90);
		e_post();
		run();
		if (!(x_cnt == 1 && x_vec == 6 && x_ip == s)) {
			sprintf(tmp," 0F%02X",uo[k].b[1]);
			if (strlen(line) < 80) strcat(line,tmp);
		}
		if (expect_ud) {
			if (!checkm(x_cnt == 1 && x_vec == 6 && x_ip == s))
				failm("0F %02X %02X: expected #UD, got %u faults (INT %u)",uo[k].b[1],uo[k].b[2],x_cnt,x_cnt ? x_vec : 0);
		}
	}
	if (line[0]) info("no #UD:%s",line);
	(void)nf;
	end();
}

/* ======================================================== MAIN */
int main(int argc,char **argv) {
	unsigned i;
	char tmp[96];

	for (i=1;i < (unsigned)argc;i++) {
		if (!strcmp(argv[i],"-n") || !strcmp(argv[i],"/n") || !strcmp(argv[i],"/N")) key_wait = 0;
	}

#if defined(TARGET_PC98)
	pc98 = 1;
#endif

	__asm {
		mov	ax,seg mmi
		mov	ds,ax
		mov	dgroup,ax
	}

	thunk_ptr = (void (__far*)(void))thunk;
	thunk_seg = FP_SEG(thunk);
	tp = thunk;
	{ unsigned s; tarea_seg = (_dos_allocmem(TAREA_PARAS,&s) == 0) ? (unsigned short)s : 0; }

	logf = fopen("MMX.TXT","w");
	video_init();

	if (FP_SEG((void __far*)&mmi[0]) != dgroup || FP_SEG((void __far*)&fsbuf[0]) != dgroup ||
		FP_SEG((void __far*)&thunk_ptr) != dgroup || FP_SEG((void __far*)&es_in) != dgroup || FP_SEG((void __far*)&fx80o[0]) != dgroup) {
		strcpy(tmp,"Internal error: test data is not in DGROUP.");
		show_bottom(23,COL_FAIL,tmp);
		if (logf) { fprintf(logf,"%s\n",tmp); fclose(logf); }
		if (key_wait) getch();
		video_exit();
		return 1;
	}

	hook();
	detect_cpu();

	sprintf(tmp,"MMX CPU instruction test (%s)",pc98 ? "NEC PC-98" : (ibm_mono ? "IBM PC, mono" : "IBM PC, color"));
	put_str(0,0,COL_TITLE,tmp);
	sprintf(tmp,"CPU: %s",cpu_name);
	put_str(0,1,COL_NORM,tmp);
	if (logf) {
		fprintf(logf,"MMX CPU instruction test, %s\n",pc98 ? "NEC PC-98" : "IBM PC");
		fprintf(logf,"%s\n",tmp);
		if (!tarea_seg) fprintf(logf,"Note: no memory for the 128KB code area, all tests run from one buffer\n");
		fprintf(logf,"\n");
		log_commit();
	}

	if (!c_mmx) {
		strcpy(tmp,"This test requires a CPU with MMX.");
		show_bottom(23,COL_FAIL,tmp);
		if (logf) fprintf(logf,"%s\n",tmp);
	}
	else {
		init_vec();
		t_movd();
		t_movq();
		t_addr();
		t_regpairs();
		for (i=0;i < NMOPS;i++) t_alu(i);
		t_shimm();
		t_fpu();
		t_exc();
		t_prefix();
		t_undef();
		/* leave the FPU usable */
		setup(); EB(2, 0x0F,0x77); EB(2, 0xDB,0xE3); E(0xCB); run();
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
