/* rmcall.h
 *
 * Call real mode code, and access what it returns, the same way from 16-bit real mode and 32-bit protected mode
 * (DPMI) MS-DOS programs. Header only, for small programs that talk to TSRs and device drivers.
 * (C) 2026 Jonathan Campbell.
 * Hackipedia DOS library.
 *
 * This code is licensed under the LGPL.
 * <insert LGPL legal text here>
 *
 * A real mode pointer is a uint32_t here, segment in the upper and offset in the lower 16 bits. That is how it is in
 * the data structures of drivers, whatever this program is compiled for.
 *
 *   RM_PTR(type,v)     Pointer to use in C code, "type RMFAR*". RM_PTR of 0 is NULL.
 *   RM_FROM_PTR(p)     The real mode pointer for p. 32-bit: only for memory from rm_alloc() or RM_PTR().
 *   rm_intr(n,r)       Real mode interrupt. All registers are 16-bit, segments are real mode segments.
 *   rm_farcall(v,r)    Call a real mode function that ends with RETF. Flags are not returned.
 *   rm_farcall_cli(v,r) The same, with interrupts disabled.
 *
 * Memory given to real mode code must be below 1MB. A 16-bit program can use any memory, a 32-bit program must get
 * it with rm_alloc(). There is no function to free it, DOS does that when the program ends.
 */

#ifndef __HW_DOS_RMCALL_H
#define __HW_DOS_RMCALL_H

#include <string.h>
#include <stdint.h>
#include <i86.h>
#include <dos.h>

#include <hw/dos/dos.h>

#if defined(TARGET_WINDOWS) || defined(TARGET_OS2)
# error this is for MS-DOS programs only
#endif

#define RM_MK(seg,ofs)          (((uint32_t)(uint16_t)(seg) << 16UL) | (uint32_t)(uint16_t)(ofs))
#define RM_SEG(v)               ((uint16_t)((uint32_t)(v) >> 16UL))
#define RM_OFF(v)               ((uint16_t)(v))
#define RM_LINEAR(v)            (((uint32_t)RM_SEG(v) << 4UL) + (uint32_t)RM_OFF(v))

/* for printf() */
#define RM_FMT                  "%04x:%04x"
#define RM_ARG(v)               RM_SEG(v),RM_OFF(v)

/* interrupt vector */
#define RM_VECTOR(n)            (*RM_PTR(uint32_t,RM_MK(0,(unsigned int)(n) * 4U)))

#if TARGET_MSDOS == 32

#define RMFAR
#define RM_PTR(type,v)          ((type*)RM_LINEAR(v))
#define RM_FROM_PTR(p)          (((uint32_t)(p) >> 4UL) << 16UL | ((uint32_t)(p) & 0xFUL))

#define rm_memcpy               memcpy
#define rm_memcmp               memcmp
#define rm_memchr               memchr
#define rm_strncpy              strncpy

/* size of the stack for real mode code. The one the DPMI server provides can be too small for a network driver. */
#define RM_STACK_SIZE           4096

/* memory below 1MB, filled with zeros. NULL if there is none. */
static inline void *rm_alloc(unsigned int len) {
    uint16_t selector = 0;
    void *p = dpmi_alloc_dos(len,&selector);

    if (p != NULL) memset(p,0,len);
    return p;
}

static inline int rm_setup_call(struct dpmi_realmode_call *rc,const union REGPACK *r) {
    static unsigned char *stack = NULL;

    if (stack == NULL) stack = (unsigned char*)rm_alloc(RM_STACK_SIZE);
    if (stack == NULL) return 0;

    memset(rc,0,sizeof(*rc));
    rc->eax = r->w.ax; rc->ebx = r->w.bx; rc->ecx = r->w.cx; rc->edx = r->w.dx;
    rc->esi = r->w.si; rc->edi = r->w.di; rc->ebp = r->w.bp;
    rc->ds = r->w.ds; rc->es = r->w.es;
    rc->ss = (uint16_t)((uint32_t)stack >> 4UL);
    rc->sp = RM_STACK_SIZE;
    return 1;
}

static inline void rm_finish_call(union REGPACK *r,const struct dpmi_realmode_call *rc) {
    r->w.ax = (uint16_t)rc->eax; r->w.bx = (uint16_t)rc->ebx; r->w.cx = (uint16_t)rc->ecx; r->w.dx = (uint16_t)rc->edx;
    r->w.si = (uint16_t)rc->esi; r->w.di = (uint16_t)rc->edi; r->w.bp = (uint16_t)rc->ebp;
    r->w.ds = rc->ds; r->w.es = rc->es;
    r->w.flags = rc->flags;
}

/* CF is set in the flags if the DPMI server could not do it */
static inline void rm_intr(int n,union REGPACK *r) {
    struct dpmi_realmode_call rc;
    struct dpmi_realmode_call *prc = &rc;
    uint8_t failed = 1;

    if (rm_setup_call(&rc,r)) {
        rc.flags = 0x200/*IF*/;
        __asm {
            push    es
            push    ds
            pop     es
            mov     ax,0x0300       ; simulate real mode interrupt
            mov     ebx,n
            and     ebx,0xFF
            xor     ecx,ecx
            mov     edi,prc
            int     0x31
            setc    failed
            pop     es
        }
        rm_finish_call(r,&rc);
    }

    if (failed) r->w.flags |= 1/*CF*/;
}

static inline void rm_farcall_flags(uint32_t entry,union REGPACK *r,uint16_t flags) {
    struct dpmi_realmode_call rc;
    struct dpmi_realmode_call *prc = &rc;
    uint8_t failed = 0;

    if (!rm_setup_call(&rc,r)) return;
    rc.flags = flags;
    rc.cs = RM_SEG(entry);
    rc.ip = RM_OFF(entry);

    /* NTS: DOS/4GW does not have DPMI function 0301h, and says so. Do not trust dpmi_no_0301h == 0, probe_dpmi()
     *      does not test it unless there is a DPMI server that real mode programs can use, too. */
    if (dpmi_no_0301h <= 0) {
        __asm {
            push    es
            push    ds
            pop     es
            mov     ax,0x0301       ; call real mode function, RETF
            xor     ebx,ebx
            xor     ecx,ecx
            mov     edi,prc
            int     0x31
            setc    failed
            pop     es
        }
        if (failed) dpmi_no_0301h = 1;
    }

    /* does it through an interrupt, therefore interrupts are always disabled */
    if (dpmi_no_0301h > 0) dpmi_alternate_rm_call(&rc);

    rm_finish_call(r,&rc);
}

#define rm_farcall(entry,r)     rm_farcall_flags(entry,r,0x200/*IF*/)
#define rm_farcall_cli(entry,r) rm_farcall_flags(entry,r,0)

#else /* TARGET_MSDOS == 16 */

#define RMFAR                   far
#define RM_PTR(type,v)          ((type far*)(v))
#define RM_FROM_PTR(p)          ((uint32_t)(void far*)(p))

#define rm_memcpy               _fmemcpy
#define rm_memcmp               _fmemcmp
#define rm_memchr               _fmemchr
#define rm_strncpy              _fstrncpy

#define rm_intr(n,r)            intr(n,r)

/* the only thing that must be preserved by the function is SS:SP */
static void rm_farcall(uint32_t entry,union REGPACK *r) {
    uint16_t r_ax = r->w.ax,r_bx = r->w.bx,r_cx = r->w.cx,r_dx = r->w.dx;
    uint16_t r_si = r->w.si,r_di = r->w.di,r_ds = r->w.ds,r_es = r->w.es;
    void far *r_entry = (void far*)entry;

    __asm {
        push    ds
        push    es
        push    si
        push    di
        push    ax
        push    bx
        push    cx
        push    dx
        push    bp
        mov     ax,r_ax
        mov     bx,r_bx
        mov     cx,r_cx
        mov     dx,r_dx
        mov     si,r_si
        mov     di,r_di
        mov     es,r_es
        mov     ds,r_ds
        cld
        call    dword ptr [r_entry]
        cld
        pop     bp
        mov     r_ax,ax
        mov     r_bx,bx
        mov     r_cx,cx
        mov     r_dx,dx
        mov     r_si,si
        mov     r_di,di
        mov     r_es,es
        mov     r_ds,ds
        pop     dx
        pop     cx
        pop     bx
        pop     ax
        pop     di
        pop     si
        pop     es
        pop     ds
    }

    r->w.ax = r_ax; r->w.bx = r_bx; r->w.cx = r_cx; r->w.dx = r_dx;
    r->w.si = r_si; r->w.di = r_di; r->w.ds = r_ds; r->w.es = r_es;
}

#define rm_farcall_cli(entry,r) do { _disable(); rm_farcall(entry,r); _enable(); } while (0)

#endif

#endif /* __HW_DOS_RMCALL_H */
