/* tsthimem.c
 *
 * Test program: HIMEM.SYS functions
 * (C) 2010-2012 Jonathan Campbell.
 * Hackipedia DOS library.
 *
 * This code is licensed under the LGPL.
 * <insert LGPL legal text here>
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <conio.h>
#include <dos.h>

#include <hw/cpu/cpu.h>
#include <hw/dos/dos.h>
#include <hw/dos/doswin.h>
#include <hw/dos/himemsys.h>

/* Is DOS in the HMA (DOS=HIGH)? Then DOS has enabled A20 for itself, and the global disable of the test cancels that.
 * A20 must be enabled again after the test, or HIMEM.SYS switches it off later, when it is asked for something else. */
static int dos_in_hma(void) {
	union REGS r;

	memset(&r,0,sizeof(r));
	r.w.ax = 0x3306; /* DOS 5.0 or later: get true version */
#if TARGET_MSDOS == 32
	int386(0x21,&r,&r);
#else
	int86(0x21,&r,&r);
#endif
	return r.h.al != 0xFF && r.h.bl >= 5 && (r.h.dh & 0x10);
}

#if TARGET_MSDOS == 32 && !defined(TARGET_WINDOWS) && !defined(TARGET_OS2)
# include <hw/dos/rmcall.h>

/* Do not switch off A20 with himem_sys_global_a20() or himem_sys_local_a20() in a 32-bit program. The program, and the
 * stack that the DOS extender returns to, are usually above 1MB. Without A20 the memory at 1MB-2MB is not there, and
 * DOS32A crashes when it returns to protected mode. Therefore, do the whole test in one real mode call that switches
 * A20 on again, if it was on before.
 *
 * NTS: Unless DOS is in the HMA, do not use HIMEM.SYS for that, except as the last resort. The DOS extender does not tell HIMEM.SYS that it
 *      switches A20 on. If this program did, HIMEM.SYS would think that A20 is still on after the DOS extender has
 *      switched it off on exit, and then DOS32A crashes the next time a program is started. */
#define A20_TEST_COUNT	10
#define A20_TEST_CODE	0x30
static const unsigned char a20_test_func[A20_TEST_COUNT] = { /* HIMEM.SYS functions */
	7,		/* query */
	3,7,4,7,	/* global: enable, query, disable, query */
	5,7,6,7,	/* local: enable, query, disable, query */
	7		/* replaced with global enable if DOS is in the HMA */
};
/* segment:0x00 HIMEM.SYS entry point, 0x04 a20_test_func[], 0x10 results, 0x30 this code */
static const unsigned char a20_test_code[] = {
	0x56,				/* +0x30 PUSH SI */
	0x31,0xF6,			/* +0x31 XOR SI,SI */
	0x2E,0x8A,0x64,0x04,		/* +0x33 MOV AH,CS:[SI+4] */
	0x56,				/* +0x37 PUSH SI */
	0x2E,0xFF,0x1E,0x00,0x00,	/* +0x38 CALL FAR CS:[0] */
	0x5E,				/* +0x3D POP SI */
	0xD1,0xE6,			/* +0x3E SHL SI,1 */
	0x2E,0x89,0x44,0x10,		/* +0x40 MOV CS:[SI+0x10],AX */
	0xD1,0xEE,			/* +0x44 SHR SI,1 */
	0x46,				/* +0x46 INC SI */
	0x83,0xFE,A20_TEST_COUNT,	/* +0x47 CMP SI,A20_TEST_COUNT */
	0x72,0xE7,			/* +0x4A JB 0x33 */
	0x2E,0x83,0x3E,0x10,0x00,0x00,	/* +0x4C CMP WORD PTR CS:[0x10],0 */
#if defined(TARGET_PC98)
	0x74,0x10,			/* +0x52 JZ 0x64 */
	0x30,0xC0,			/* +0x54 XOR AL,AL */
	0xE6,0xF2,			/* +0x56 OUT 0xF2,AL */
	0xE8,0x0B,0x00,			/* +0x58 CALL 0x66 */
	0x75,0x07,			/* +0x5B JNZ 0x64 */
	0xB4,0x03,			/* +0x5D MOV AH,3 */
	0x2E,0xFF,0x1E,0x00,0x00,	/* +0x5F CALL FAR CS:[0] */
	0x5E,				/* +0x64 POP SI */
	0xCB,				/* +0x65 RETF */
	0xB4,0x07,			/* +0x66 MOV AH,7 */
	0x2E,0xFF,0x1E,0x00,0x00,	/* +0x68 CALL FAR CS:[0] */
	0x85,0xC0,			/* +0x6D TEST AX,AX */
	0xC3,				/* +0x6F RET */
#else
	0x74,0x1E,			/* +0x52 JZ 0x72 */
	0xB8,0x01,0x24,			/* +0x54 MOV AX,0x2401 */
	0xCD,0x15,			/* +0x57 INT 0x15 */
	0xE8,0x18,0x00,			/* +0x59 CALL 0x74 */
	0x75,0x14,			/* +0x5C JNZ 0x72 */
	0xE4,0x92,			/* +0x5E IN AL,0x92 */
	0x0C,0x02,			/* +0x60 OR AL,2 */
	0x24,0xFE,			/* +0x62 AND AL,0xFE */
	0xE6,0x92,			/* +0x64 OUT 0x92,AL */
	0xE8,0x0B,0x00,			/* +0x66 CALL 0x74 */
	0x75,0x07,			/* +0x69 JNZ 0x72 */
	0xB4,0x03,			/* +0x6B MOV AH,3 */
	0x2E,0xFF,0x1E,0x00,0x00,	/* +0x6D CALL FAR CS:[0] */
	0x5E,				/* +0x72 POP SI */
	0xCB,				/* +0x73 RETF */
	0xB4,0x07,			/* +0x74 MOV AH,7 */
	0x2E,0xFF,0x1E,0x00,0x00,	/* +0x76 CALL FAR CS:[0] */
	0x85,0xC0,			/* +0x7B TEST AX,AX */
	0xC3,				/* +0x7D RET */
#endif
};

static void test_a20(void) {
	unsigned char *low = (unsigned char*)rm_alloc(A20_TEST_CODE + sizeof(a20_test_code));
	const uint16_t *res;
	union REGPACK r;

	if (low == NULL) {
		printf("A20 test: not enough memory below 1MB\n");
		return;
	}

	*((uint32_t*)low) = himem_sys_entry;
	memcpy(low+0x04,a20_test_func,sizeof(a20_test_func));
	if (dos_in_hma()) low[0x04+A20_TEST_COUNT-1] = 3;
	memcpy(low+A20_TEST_CODE,a20_test_code,sizeof(a20_test_code));

	memset(&r,0,sizeof(r));
	/* rm_alloc() memory starts at offset 0 of a segment */
	rm_farcall(RM_MK(RM_SEG(RM_FROM_PTR(low)),A20_TEST_CODE),&r);

	res = (const uint16_t*)(low+0x10);
	printf("A20 status: %u\n",res[0]);
	printf("Global A20 line:         en=%u query=%u dis=%u query=%u \n",res[1],res[2],res[3],res[4]);
	printf("Local A20 line:          en=%u query=%u dis=%u query=%u \n",res[5],res[6],res[7],res[8]);
}
#else
static void test_a20(void) {
	printf("A20 status: %u\n",himem_sys_query_a20());
	printf("Global A20 line:         "); fflush(stdout);
	printf("en=%d ",himem_sys_global_a20(1)); fflush(stdout);
	printf("query=%d ",himem_sys_query_a20()); fflush(stdout);
	printf("dis=%d ",himem_sys_global_a20(0)); fflush(stdout);
	printf("query=%d ",himem_sys_query_a20()); fflush(stdout);
	printf("\n");

	printf("Local A20 line:          "); fflush(stdout);
	printf("en=%d ",himem_sys_local_a20(1)); fflush(stdout);
	printf("query=%d ",himem_sys_query_a20()); fflush(stdout);
	printf("dis=%d ",himem_sys_local_a20(0)); fflush(stdout);
	printf("query=%d ",himem_sys_query_a20()); fflush(stdout);
	printf("\n");

	if (dos_in_hma()) himem_sys_global_a20(1);
}
#endif

int main() {
	probe_dos();
	printf("DOS version %x.%02u\n",dos_version>>8,dos_version&0xFF);
	if (detect_windows()) {
		printf("I am running under Windows.\n");
		printf("    Mode: %s\n",windows_mode_str(windows_mode));
		printf("    Ver:  %x.%02u\n",windows_version>>8,windows_version&0xFF);
	}
	else {
		printf("Not running under Windows or OS/2\n");
	}

	if (probe_himem_sys()) {
		int h1,h2,h3;

		printf("HIMEM.SYS detected. Entry point %04x:%04x. v%x.%02x\n",
				(unsigned int)((himem_sys_entry >> 16) & 0xFFFFUL),
				(unsigned int)(himem_sys_entry & 0xFFFFUL),
				(unsigned int)(himem_sys_version >> 8),
				(unsigned int)(himem_sys_version & 0xFF));

		if (himem_sys_flags & HIMEM_F_HMA)
			printf("  - HMA is present\n");
		if (himem_sys_flags & HIMEM_F_4GB)
			printf("  - Extensions are present to address up to 4GB of memory\n");

		test_a20();

		himem_sys_update_free_memory_status();
		printf("Free memory: %luKB (largest block %luKB)\n",
			(unsigned long)himem_sys_total_free,
			(unsigned long)himem_sys_largest_free);

		printf("Attempting to alloc 4KB: ");
		h1 = himem_sys_alloc(4); /* NTS: This is in KB, not bytes */
		if (h1 != -1) printf("ok, handle %u\n",h1);
		else printf("failed\n");

		printf("Attempting to alloc 64KB: ");
		h2 = himem_sys_alloc(46); /* NTS: This is in KB, not bytes */
		if (h2 != -1) printf("ok, handle %u\n",h2);
		else printf("failed\n");

		printf("Attempting to alloc 1MB: ");
		h3 = himem_sys_alloc(1024); /* NTS: This is in KB, not bytes */
		if (h3 != -1) printf("ok, handle %u\n",h3);
		else printf("failed\n");

		if (h1 != -1) {
			if (!himem_sys_free(h1)) printf(" - Free failed\n");
		}
		if (h2 != -1) {
			if (!himem_sys_free(h2)) printf(" - Free failed\n");
		}
		if (h3 != -1) {
			if (!himem_sys_free(h3)) printf(" - Free failed\n");
		}

		printf("Attempting to alloc 1MB (for writing to): ");
		h3 = himem_sys_alloc(1024); /* NTS: This is in KB, not bytes */
		if (h3 != -1) {
			uint32_t ofs;
			unsigned int i;
			struct himem_block_info binf;
#if TARGET_MSDOS == 32
			char *msg;
			unsigned char *tmp;
			uint16_t tmpsel=0,msgsel=0;
			const char *msgref = "Testing 123 hello";
#else
			unsigned char tmp[16];
			const char *msg = "Testing 123 hello";
#endif

#if TARGET_MSDOS == 32
			tmp = dpmi_alloc_dos(16,&tmpsel);
			if (tmp == NULL) abort();
			msg = dpmi_alloc_dos(strlen(msgref)+16,&msgsel);
			if (msg == NULL) abort();
			memcpy(msg,msgref,strlen(msgref)+1);
#endif

			printf("ok, handle %u\n",h3);

			if (himem_sys_get_handle_info(h3,&binf)) {
				printf("Handle info:\n");
				printf("     Lock count=%u  Free handles=%u  Size=%luKB\n",
					(unsigned int)binf.lock_count,
					(unsigned int)binf.free_handles,
					(unsigned long)binf.block_length_kb);
			}
			else {
				printf("Cannot get handle info\n");
			}

#if TARGET_MSDOS == 32
			if (!himem_sys_move(h3,0,0/*conventional memory*/,(unsigned long)(msg),16))
#else
			if (!himem_sys_move(h3,0,0/*conventional memory*/,((unsigned long)FP_SEG(msg) << 4UL) + (unsigned long)FP_OFF(msg),sizeof(tmp)))
#endif
				printf("Copy didn't work\n");

			for (i=0;i < 16;i += 2) {
				tmp[i+0] = 0x55;
				tmp[i+1] = 0xAA;
			}

#if TARGET_MSDOS == 32
			if (!himem_sys_move(0/*conventional memory*/,(unsigned long)(tmp),h3,0,16))
#else
			if (!himem_sys_move(0/*conventional memory*/,((unsigned long)FP_SEG(tmp) << 4UL) + (unsigned long)FP_OFF(tmp),h3,0,sizeof(tmp)))
#endif
				printf("Copy didn't work\n");

			for (i=0;i < 16;i++) printf("%02x ",tmp[i]);
			printf("\n");

			ofs = himem_sys_lock(h3);
			if (ofs != 0UL) {
				printf(" - Locked: Physical memory address 0x%08lX\n",(unsigned long)ofs);
				if (!himem_sys_unlock(h3)) printf(" - Cannot unlock\n");
			}
			else {
				printf(" - Cannot lock\n");
			}

			printf("now resizing to 2MB\n");
			if (himem_sys_realloc(h3,2048)) {
#if TARGET_MSDOS == 32
				if (!himem_sys_move(0/*conventional memory*/,(unsigned long)(tmp),h3,0,16))
#else
				if (!himem_sys_move(0/*conventional memory*/,((unsigned long)FP_SEG(tmp) << 4UL) + (unsigned long)FP_OFF(tmp),h3,0,sizeof(tmp)))
#endif
					printf("Copy didn't work\n");

				for (i=0;i < 16;i++) printf("%02x ",tmp[i]);
				printf("\n");

				ofs = himem_sys_lock(h3);
				if (ofs != 0UL) {
					printf(" - Locked: Physical memory address 0x%08lX\n",(unsigned long)ofs);
					if (!himem_sys_unlock(h3)) printf(" - Cannot unlock\n");
				}
				else {
					printf(" - Cannot lock\n");
				}
			}
			else {
				printf(" - Cannot realloc\n");
			}

			if (!himem_sys_free(h3)) printf(" - Free failed\n");

#if TARGET_MSDOS == 32
			dpmi_free_dos(tmpsel); tmp=NULL;
			dpmi_free_dos(msgsel); msg=NULL;
#endif
		}
		else printf("failed\n");

		printf("Attempting to alloc 129MB (for writing to): ");
		h3 = himem_sys_alloc(129UL * 1024UL); /* NTS: This is in KB, not bytes */
		if (h3 != -1) {
			uint32_t ofs;
			unsigned int i;
			unsigned char tmp[16];
			struct himem_block_info binf;
			const char *msg = "Testing 123 hello";

			printf("ok, handle %u\n",h3);

			if (himem_sys_get_handle_info(h3,&binf)) {
				printf("Handle info:\n");
				printf("     Lock count=%u  Free handles=%u  Size=%luKB\n",
					(unsigned int)binf.lock_count,
					(unsigned int)binf.free_handles,
					(unsigned long)binf.block_length_kb);
			}
			else {
				printf("Cannot get handle info\n");
			}

#if TARGET_MSDOS == 32
			if (!himem_sys_move(h3,0,0/*conventional memory*/,(unsigned long)(msg),16))
#else
			if (!himem_sys_move(h3,0,0/*conventional memory*/,((unsigned long)FP_SEG(msg) << 4UL) + (unsigned long)FP_OFF(msg),sizeof(tmp)))
#endif
				printf("Copy didn't work\n");

			for (i=0;i < 16;i += 2) {
				tmp[i+0] = 0x55;
				tmp[i+1] = 0xAA;
			}

#if TARGET_MSDOS == 32
			if (!himem_sys_move(0/*conventional memory*/,(unsigned long)(tmp),h3,0,16))
#else
			if (!himem_sys_move(0/*conventional memory*/,((unsigned long)FP_SEG(tmp) << 4UL) + (unsigned long)FP_OFF(tmp),h3,0,sizeof(tmp)))
#endif
				printf("Copy didn't work\n");

			for (i=0;i < 16;i++) printf("%02x ",tmp[i]);
			printf("\n");

			ofs = himem_sys_lock(h3);
			if (ofs != 0UL) {
				printf(" - Locked: Physical memory address 0x%08lX\n",(unsigned long)ofs);
				if (!himem_sys_unlock(h3)) printf(" - Cannot unlock\n");
			}
			else {
				printf(" - Cannot lock\n");
			}

			printf("now resizing to 144MB\n");
			if (himem_sys_realloc(h3,144UL*1024UL)) {
				if (himem_sys_get_handle_info(h3,&binf)) {
					printf("Handle info:\n");
					printf("     Lock count=%u  Free handles=%u  Size=%luKB\n",
						(unsigned int)binf.lock_count,
						(unsigned int)binf.free_handles,
						(unsigned long)binf.block_length_kb);
				}
				else {
					printf("Cannot get handle info\n");
				}

#if TARGET_MSDOS == 32
				if (!himem_sys_move(0/*conventional memory*/,(unsigned long)(tmp),h3,0,16))
#else
				if (!himem_sys_move(0/*conventional memory*/,((unsigned long)FP_SEG(tmp) << 4UL) + (unsigned long)FP_OFF(tmp),h3,0,sizeof(tmp)))
#endif
					printf("Copy didn't work\n");

				for (i=0;i < 16;i++) printf("%02x ",tmp[i]);
				printf("\n");

				ofs = himem_sys_lock(h3);
				if (ofs != 0UL) {
					printf(" - Locked: Physical memory address 0x%08lX\n",(unsigned long)ofs);
					if (!himem_sys_unlock(h3)) printf(" - Cannot unlock\n");
				}
				else {
					printf(" - Cannot lock\n");
				}
			}
			else {
				printf(" - Cannot realloc\n");
			}

			if (!himem_sys_free(h3)) printf(" - Free failed\n");
		}
		else printf("failed\n");
	}
	else {
		printf("HIMEM.SYS not found\n");
	}

	return 0;
}

