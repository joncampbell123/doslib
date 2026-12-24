/* odi.c
 *
 * Test program: Detect the Novell ODI (Open Data-Link Interface) network stack, and print the Link Support
 *               Layer, network cards (MLIDs), protocol stacks, and what is running on top.
 * (C) 2026 Jonathan Campbell.
 * Hackipedia DOS library.
 *
 * This code is licensed under the LGPL.
 * <insert LGPL legal text here>
 *
 * Reference: Novell ODI Specification: NetWare 16-Bit DOS Protocol Stacks and MLIDs, version 1.03 (February 2, 1996)
 *
 * How this works:
 *
 *  - The Link Support Layer (LSL.COM) takes the first free INT 2Fh multiplex number from C0h to FFh. The
 *    installation check returns the signature LINKSUP$ and an entry point, which in turn gives the
 *    "protocol support" and "general services" entry points.
 *
 *  - Protocol support returns a control entry point for each logical board (a card and frame type
 *    combination), and for each protocol stack. Those return configuration and statistics tables.
 *
 *  - LSL 1.x has function numbers up to 1Ah only. LSL 2.x can also report which stacks are bound to a board.
 *
 * All of that is real mode code. The 32-bit version of this program calls it through DPMI, see rmcall.h.
 *
 * Nothing here changes the state of the network. Only functions that return information are called.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <malloc.h>
#include <unistd.h>
#include <stdio.h>
#include <conio.h>
#include <fcntl.h>
#include <ctype.h>
#include <i86.h>
#include <dos.h>

#include <hw/dos/dos.h>
#include <hw/dos/rmcall.h>

/* LSL initialization entry point */
#define LSLINIT_GET_PROTSUP_ENTRY               0x02

/* LSL protocol support entry point */
#define PROTSUP_GET_PID_PROTNUM_MLIDNUM         0x11
#define PROTSUP_GET_MLID_CTL_ENTRY              0x12
#define PROTSUP_GET_PROTO_CTL_ENTRY             0x13
#define PROTSUP_GET_LSL_STATS                   0x14
#define PROTSUP_GET_LSL_CONFIG                  0x19
#define PROTSUP_GET_START_CHAIN                 0x21 /* LSL 2.x */
#define PROTSUP_GET_BOUND_BOARD_INFO            0x2A /* LSL 2.x */

/* LSL general services entry point */
#define GENSERV_GET_NETCFG_PATH                 0x07

/* MLID control entry point */
#define GET_MLID_CONFIGURATION                  0x00
#define GET_MLID_STATISTICS                     0x01

/* protocol stack control entry point */
#define GET_STACK_CONFIGURATION                 0x00
#define GET_STACK_STATISTICS                    0x01

/* completion codes */
#define LSL_SUCCESSFUL                          0x0000
#define LSLERR_NO_MORE_ITEMS                    0x8003

/* LSL 1.x: stack IDs that mean the prescan and default stack of the board in CX */
#define STACKID_PRESCAN                         0xFFFE
#define STACKID_DEFAULT                         0xFFFF

/* NTS: the pointers in these tables are real mode pointers, see RM_PTR() */
#pragma pack(push,1)
struct lsl_config {
    uint8_t                 table_major;            /* +0x00 */
    uint8_t                 table_minor;            /* +0x01 */
    uint16_t                num_ecb;                /* +0x02 table version 1.11 */
    uint16_t                reserved0;              /* +0x04 */
    uint16_t                ecb_data_size;          /* +0x06 table version 1.11 */
    uint16_t                reserved1;              /* +0x08 */
    uint8_t                 lsl_major;              /* +0x0A */
    uint8_t                 lsl_minor;              /* +0x0B */
    uint16_t                max_boards;             /* +0x0C LSL 1.10 */
    uint16_t                max_stacks;             /* +0x0E LSL 1.10 */
};

struct mlid_config {
    char                    signature[26];          /* +0x00 */
    uint8_t                 table_major;            /* +0x1A */
    uint8_t                 table_minor;            /* +0x1B */
    uint8_t                 node_address[6];        /* +0x1C */
    uint16_t                mode_flags;             /* +0x22 */
    uint16_t                board_number;           /* +0x24 */
    uint16_t                board_instance;         /* +0x26 */
    uint16_t                max_packet_size;        /* +0x28 */
    uint16_t                best_data_size;         /* +0x2A */
    uint16_t                worst_data_size;        /* +0x2C */
    uint32_t                card_long_name;         /* +0x2E */
    uint32_t                card_short_name;        /* +0x32 */
    uint32_t                frame_string;           /* +0x36 */
    uint16_t                reserved0;              /* +0x3A */
    uint16_t                frame_id;               /* +0x3C */
    uint16_t                transport_time;         /* +0x3E */
    uint32_t                route_handler;          /* +0x40 */
    uint16_t                lookahead_size;         /* +0x44 */
    uint16_t                line_speed;             /* +0x46 */
    uint8_t                 reserved1[6];           /* +0x48 */
    uint8_t                 priority_support;       /* +0x4E */
    uint8_t                 bus_id;                 /* +0x4F */
    uint8_t                 mlid_major;             /* +0x50 */
    uint8_t                 mlid_minor;             /* +0x51 */
    uint16_t                flags;                  /* +0x52 */
    uint16_t                send_retries;           /* +0x54 */
    uint32_t                link;                   /* +0x56 */
    uint16_t                sharing_flags;          /* +0x5A */
    uint16_t                slot;                   /* +0x5C */
    uint16_t                io_address1;            /* +0x5E */
    uint16_t                io_range1;              /* +0x60 */
    uint16_t                io_address2;            /* +0x62 */
    uint16_t                io_range2;              /* +0x64 */
    uint32_t                memory_address1;        /* +0x66 */
    uint16_t                memory_size1;           /* +0x6A paragraphs */
    uint32_t                memory_address2;        /* +0x6C */
    uint16_t                memory_size2;           /* +0x70 paragraphs */
    uint8_t                 irq1;                   /* +0x72 */
    uint8_t                 irq2;                   /* +0x73 */
    uint8_t                 dma1;                   /* +0x74 */
    uint8_t                 dma2;                   /* +0x75 */
};                                                      /* =0x76 */

struct stack_config {
    uint8_t                 table_major;            /* +0x00 */
    uint8_t                 table_minor;            /* +0x01 */
    uint32_t                long_name;              /* +0x02 */
    uint32_t                short_name;             /* +0x06 */
    uint8_t                 stack_major;            /* +0x0A */
    uint8_t                 stack_minor;            /* +0x0B */
};

/* the LSL, MLID and protocol stack statistics tables all begin like this, followed by
 * uint32_t counter[num_counters], uint16_t num_custom, uint32_t custom[num_custom], uint32_t     name[num_custom] */
struct odi_stats {
    uint8_t                 table_major;            /* +0x00 */
    uint8_t                 table_minor;            /* +0x01 */
    uint16_t                num_counters;           /* +0x02 */
    uint32_t                valid_mask;             /* +0x04 bit 31 is the first counter. 0=valid */
};

struct stack_chain {
    uint32_t                link;                   /* +0x00 */
    uint16_t                board_number;           /* +0x04 */
    uint16_t                position;               /* +0x06 */
    uint32_t                handler;                /* +0x08 */
    uint32_t                control;                /* +0x0C */
    uint16_t                stack_id;               /* +0x10 */
    uint16_t                mask;                   /* +0x12 */
    uint32_t                reserved;               /* +0x14 */
};

/* everything that real mode code gets a pointer to */
struct odi_low {
    uint32_t                entry[2];               /* LSL: protocol support, general services */
    uint8_t                 pid[6];
    uint8_t                 ipx_addr[10];
    char                    env[41];
};
#pragma pack(pop)

#define MAX_BOARDS              32
#define MAX_STACKS              32

static uint8_t                  lsl_mux = 0;
static uint32_t                 lsl_init_entry = 0;
static uint32_t                 lsl_entry[2] = {0,0}; /* protocol support, general services */
static struct lsl_config        lsl;
static unsigned int             board_count = 0;
static uint8_t                  board_present[MAX_BOARDS];
static unsigned int             stack_count = 0;
static uint8_t                  stack_present[MAX_STACKS];
static uint32_t                 stack_name[MAX_STACKS]; /* real mode pointer */

#if TARGET_MSDOS == 32
static struct odi_low*          low = NULL; /* below 1MB */
#else
static struct odi_low           low_data;
# define low                    (&low_data)
#endif

/* clear the registers, DS and ES are the segment of struct odi_low */
static void clear_regs(union REGPACK *r) {
    memset(r,0,sizeof(*r));
    r->w.ds = r->w.es = RM_SEG(RM_FROM_PTR(low));
}

/* call a function that takes AX and CX, and returns a pointer in ES:SI. returns 0 on failure. */
static uint32_t get_pointer(uint32_t entry,uint16_t func,uint16_t ax,uint16_t cx,uint16_t *status) {
    union REGPACK r;

    clear_regs(&r);
    r.w.ax = ax;
    r.w.bx = func;
    r.w.cx = cx;
    rm_farcall(entry,&r);
    if (status != NULL) *status = r.w.ax;
    return (r.w.ax == LSL_SUCCESSFUL) ? RM_MK(r.w.es,r.w.si) : 0;
}

static const struct stack_config RMFAR *get_stack_config(uint32_t ctl) {
    return RM_PTR(const struct stack_config,get_pointer(ctl,GET_STACK_CONFIGURATION,0,0,NULL));
}

/*------------------------------------------------------------------------------------------------*/

static void print_str(const char RMFAR *s,unsigned int max) {
    unsigned char c;

    while (max-- != 0 && (c=(unsigned char)(*s++)) != 0)
        putchar((c >= 32 && c != 127) ? c : '.');
}

/* strings in ODI tables have a length byte, and a NUL at the end */
static void print_lstr(uint32_t v) {
    const uint8_t RMFAR *s = RM_PTR(const uint8_t,v);

    if (s == NULL)
        printf("(none)");
    else
        print_str((const char RMFAR*)(s+1),s[0]);
}

static void print_bytes(const uint8_t *a,unsigned int len,const char *sep) {
    unsigned int i;

    for (i=0;i < len;i++) printf("%s%02X",i != 0 ? sep : "",a[i]);
}

struct flagname {
    uint16_t                mask;
    const char*             name;
};

static void print_flags(uint16_t v,const struct flagname *f) {
    unsigned int c = 0;

    for (;f->name != NULL;f++) {
        if (v & f->mask) {
            printf("%s%s",c != 0 ? ", " : "",f->name);
            c++;
        }
    }

    if (c == 0) printf("none");
}

static void print_stats(uint32_t table,const char **names,unsigned int name_count) {
    const struct odi_stats RMFAR *st = RM_PTR(const struct odi_stats,table);
    const uint32_t RMFAR *ctr;
    const uint32_t RMFAR *custom;
    const uint32_t RMFAR *custom_name;
    unsigned int i,count;

    if (st == NULL || st->num_counters > 32) return;

    ctr = (const uint32_t RMFAR*)(st+1);
    for (i=0;i < st->num_counters && i < name_count;i++) {
        if (!(st->valid_mask & (0x80000000UL >> (uint32_t)i)))
            printf("    %-29s%lu\n",names[i],(unsigned long)ctr[i]);
    }

    ctr += st->num_counters;
    count = *((const uint16_t RMFAR*)ctr);
    if (count > 64) return;
    custom = (const uint32_t RMFAR*)((const uint16_t RMFAR*)ctr + 1);
    custom_name = custom + count;
    for (i=0;i < count;i++) {
        const uint32_t n = custom_name[i];
        const unsigned int l = (n != 0) ? *RM_PTR(const uint8_t,n) : 6;

        printf("    ");
        print_lstr(n);
        printf("%*s%lu\n",(int)(l < 28 ? (29 - l) : 1),"",(unsigned long)custom[i]);
    }
}

/*------------------------------------------------------------------------------------------------*/

static int find_lsl(void) {
    const uint32_t p_entry = RM_FROM_PTR(low->entry);
    union REGPACK r;
    unsigned int m;

    for (m=0xC0;m <= 0xFF;m++) {
        clear_regs(&r);
        r.w.ax = m << 8U;
        rm_intr(0x2F,&r);
        if (r.h.al != 0xFF) continue;
        if (rm_memcmp(RM_PTR(const char,RM_MK(r.w.es,r.w.si)),"LINKSUP$",8) != 0) continue;

        lsl_mux = (uint8_t)m;
        lsl_init_entry = RM_MK(r.w.dx,r.w.bx);

        clear_regs(&r);
        r.w.bx = LSLINIT_GET_PROTSUP_ENTRY;
        r.w.es = RM_SEG(p_entry);
        r.w.si = RM_OFF(p_entry);
        rm_farcall(lsl_init_entry,&r);
        lsl_entry[0] = low->entry[0];
        lsl_entry[1] = low->entry[1];
        return lsl_entry[0] != 0;
    }

    return 0;
}

static const char *lsl_counters[] = {
    "Packets sent",
    "ECB requests",
    "ECB request failures",
    "AES events",
    "Postponed events",
    "Event cancel failures",
    "Buffers reused",
    "Events canceled",
    "Packets received",
    "Unclaimed packets"
};

static void print_lsl(void) {
    uint32_t p;

    printf("Link Support Layer (LSL):\n");
    printf("  Multiplex number:    INT 2Fh AH=%02Xh\n",lsl_mux);
    printf("  Entry points:        init " RM_FMT ", protocol " RM_FMT ", general " RM_FMT "\n",
        RM_ARG(lsl_init_entry),RM_ARG(lsl_entry[0]),RM_ARG(lsl_entry[1]));

    memset(&lsl,0,sizeof(lsl));
    p = get_pointer(lsl_entry[0],PROTSUP_GET_LSL_CONFIG,0,0,NULL);
    if (p != 0) {
        rm_memcpy(&lsl,RM_PTR(void,p),sizeof(lsl));

        printf("  Version:             %u.%02u (configuration table %u.%02u)\n",
            lsl.lsl_major,lsl.lsl_minor,lsl.table_major,lsl.table_minor);

        /* these fields are reserved in older versions */
        if (lsl.lsl_major > 1 || lsl.lsl_minor >= 10)
            printf("  Limits:              %u boards, %u protocol IDs\n",lsl.max_boards,lsl.max_stacks);
        else
            lsl.max_boards = lsl.max_stacks = 0;

        if ((lsl.table_major > 1 || lsl.table_minor >= 11) && lsl.num_ecb != 0)
            printf("  Receive buffers:     %u of %u bytes\n",lsl.num_ecb,lsl.ecb_data_size);
    }

    print_stats(get_pointer(lsl_entry[0],PROTSUP_GET_LSL_STATS,0,0,NULL),
        lsl_counters,sizeof(lsl_counters)/sizeof(lsl_counters[0]));
}

/*------------------------------------------------------------------------------------------------*/

static const struct flagname mlid_mode_flags[] = {
    {0x0002U,"DMA or bus master"},
    {0x0008U,"multicast"},
    {0x0010U,"point to point"},
    {0x0020U,"needs polling"},
    {0x0040U,"raw send"},
    {0x2000U,"promiscuous"},
    {0,NULL}
};

static const struct flagname mlid_sharing_flags[] = {
    {0x0002U,"I/O 1"},
    {0x0004U,"I/O 2"},
    {0x0008U,"memory 1"},
    {0x0010U,"memory 2"},
    {0x0020U,"IRQ 1"},
    {0x0040U,"IRQ 2"},
    {0x0080U,"DMA 1"},
    {0x0100U,"DMA 2"},
    {0,NULL}
};

static const char *mlid_counters[] = {
    "Packets transmitted",
    "Packets received",
    "No ECB available",
    "Transmit packet too big",
    "Transmit packet too small",
    "Receive overflow",
    "Receive packet too big",
    "Receive packet too small",
    "Transmit misc errors",
    "Receive misc errors",
    "Transmit retries",
    "Receive checksum errors",
    "Receive mismatch errors",
    "Transmit queue depth"
};

static const char *bus_str(uint8_t b) {
    static const char *names[6] = {"ISA","Micro Channel","EISA","PCMCIA","PCI","VESA"};
    return (b < 6) ? names[b] : "not specified";
}

/* v is a pointer to the pointer to the first one */
static void print_chain(const char *what,uint32_t v) {
    const struct stack_chain RMFAR *c = RM_PTR(const struct stack_chain,*RM_PTR(const uint32_t,v));
    unsigned int count = 0;

    if (c == NULL) return;

    printf("    %-19s",what);
    for (;c != NULL && count < 16;count++,c = RM_PTR(const struct stack_chain,c->link)) {
        const struct stack_config RMFAR *sc = NULL;

        if (c->control != 0) sc = get_stack_config(c->control);

        if (count != 0) printf(", ");
        if (sc != NULL) print_lstr(sc->short_name);
        else printf("ID %u",c->stack_id);
    }
    printf("\n");
}

static void print_old_chain(const char *what,uint16_t id,unsigned int board) {
    const struct stack_config RMFAR *sc;
    uint32_t ctl;

    ctl = get_pointer(lsl_entry[0],PROTSUP_GET_PROTO_CTL_ENTRY,id,board,NULL);
    if (ctl == 0) return;

    printf("    %-19s",what);
    sc = get_stack_config(ctl);
    if (sc != NULL) print_lstr(sc->short_name);
    else printf("yes");
    printf("\n");
}

/* which protocol stacks use the board */
static void print_board_stacks(unsigned int board) {
    const uint32_t pid = RM_FROM_PTR(low->pid);
    union REGPACK r;
    unsigned int i,count;

    printf("    Protocol IDs:      ");
    for (i=count=0;i < stack_count;i++) {
        if (!stack_present[i]) continue;

        memset(low->pid,0,sizeof(low->pid));
        clear_regs(&r);
        r.w.ax = i;
        r.w.bx = PROTSUP_GET_PID_PROTNUM_MLIDNUM;
        r.w.cx = board;
        r.w.es = RM_SEG(pid);
        r.w.si = RM_OFF(pid);
        rm_farcall(lsl_entry[0],&r);
        if (r.w.ax != LSL_SUCCESSFUL) continue;

        if (count++ != 0) printf(", ");
        print_lstr(stack_name[i]);
        printf("=");
        print_bytes(low->pid,6,"");
    }
    printf("%s\n",count == 0 ? "none" : "");

    if (lsl.lsl_major < 2) {
        print_old_chain("Prescan stack:",STACKID_PRESCAN,board);
        print_old_chain("Default stack:",STACKID_DEFAULT,board);
        return;
    }

    clear_regs(&r);
    r.w.ax = board;
    r.w.bx = PROTSUP_GET_BOUND_BOARD_INFO;
    rm_farcall(lsl_entry[0],&r);
    if (r.w.ax == LSL_SUCCESSFUL) {
        uint32_t mask = ((uint32_t)r.w.dx << 16UL) | r.w.bx;

        printf("    Bound stacks:      ");
        for (i=count=0;i < stack_count && i < 32;i++) {
            if (!stack_present[i] || !(mask & (1UL << (uint32_t)i))) continue;
            if (count++ != 0) printf(", ");
            print_lstr(stack_name[i]);
        }
        printf("%s\n",count == 0 ? "none" : "");
    }

    /* must be called with interrupts disabled */
    clear_regs(&r);
    r.w.bx = PROTSUP_GET_START_CHAIN;
    r.w.cx = board;
    rm_farcall_cli(lsl_entry[0],&r);
    if (r.w.ax == LSL_SUCCESSFUL) {
        print_chain("Prescan receive:",RM_MK(r.w.es,r.w.si));
        print_chain("Prescan transmit:",RM_MK(r.w.es,r.w.di));
        print_chain("Default stacks:",RM_MK(r.w.es,r.w.bx));
    }
}

static void print_board(unsigned int board,uint32_t ctl) {
    static struct mlid_config mc;
    uint32_t p;

    /* NET.CFG and the drivers count from 1 */
    printf("  Board %u: ",board+1U);

    p = get_pointer(ctl,GET_MLID_CONFIGURATION,board,0,NULL);
    if (p == 0) {
        printf("driver did not return its configuration\n");
        return;
    }
    rm_memcpy(&mc,RM_PTR(void,p),sizeof(mc));
    if (memcmp(mc.signature,"HardwareDriverMLID",18) != 0) {
        printf("driver returned an invalid configuration table\n");
        return;
    }

    print_lstr(mc.card_long_name);
    printf("\n");
    printf("    Driver:            ");
    print_lstr(mc.card_short_name);
    /* the version was added after table version 1.0 */
    if (mc.mlid_major != 0 || mc.mlid_minor != 0) printf(" version %u.%02u",mc.mlid_major,mc.mlid_minor);
    printf(", instance %u, configuration table %u.%02u\n",mc.board_instance+1U,mc.table_major,mc.table_minor);
    printf("    Frame type:        ");
    print_lstr(mc.frame_string);
    printf(" (ID %u)\n",mc.frame_id);
    printf("    Node address:      ");
    print_bytes(mc.node_address,6,":");
    if (mc.mode_flags & 0x8000U) printf(" (%s)",(mc.mode_flags & 0x4000U) ? "noncanonical" : "canonical");
    printf("\n");

    printf("    Bus:               %s",bus_str(mc.bus_id));
    if (mc.slot != 0) printf(", slot %u",mc.slot);
    printf("\n");

    if (mc.io_address1 != 0 || mc.io_range1 != 0)
        printf("    I/O 1:             %03Xh, %u ports\n",mc.io_address1,mc.io_range1);
    if (mc.io_address2 != 0 || mc.io_range2 != 0)
        printf("    I/O 2:             %03Xh, %u ports\n",mc.io_address2,mc.io_range2);
    if (mc.memory_address1 != 0)
        printf("    Memory 1:          %05lXh, %lu bytes\n",(unsigned long)mc.memory_address1,(unsigned long)mc.memory_size1 << 4UL);
    if (mc.memory_address2 != 0)
        printf("    Memory 2:          %05lXh, %lu bytes\n",(unsigned long)mc.memory_address2,(unsigned long)mc.memory_size2 << 4UL);
    if (mc.irq1 != 0xFF) printf("    IRQ 1:             %u\n",mc.irq1);
    if (mc.irq2 != 0xFF) printf("    IRQ 2:             %u\n",mc.irq2);
    if (mc.dma1 != 0xFF) printf("    DMA 1:             %u\n",mc.dma1);
    if (mc.dma2 != 0xFF) printf("    DMA 2:             %u\n",mc.dma2);

    if (mc.line_speed != 0)
        printf("    Line speed:        %u %s\n",mc.line_speed & 0x7FFFU,(mc.line_speed & 0x8000U) ? "Kbps" : "Mbps");
    printf("    Max packet size:   %u bytes, data %u to %u\n",mc.max_packet_size,mc.worst_data_size,mc.best_data_size);
    printf("    Modes:             ");
    print_flags(mc.mode_flags,mlid_mode_flags);
    printf("\n");
    printf("    Can share:         ");
    print_flags(mc.sharing_flags,mlid_sharing_flags);
    printf("\n");
    printf("    State:             %s\n",(mc.sharing_flags & 1U) ? "shut down" : "active");

    print_board_stacks(board);
    print_stats(get_pointer(ctl,GET_MLID_STATISTICS,board,0,NULL),
        mlid_counters,sizeof(mlid_counters)/sizeof(mlid_counters[0]));
}

static void print_boards(void) {
    unsigned int i,count = 0;
    uint16_t status;
    uint32_t ctl;

    for (i=0;i < MAX_BOARDS;i++) {
        if (lsl.max_boards != 0 && i >= lsl.max_boards) break;
        ctl = get_pointer(lsl_entry[0],PROTSUP_GET_MLID_CTL_ENTRY,i,0,&status);
        if (status == LSLERR_NO_MORE_ITEMS) break;
        if (ctl != 0) {
            board_present[i] = 1;
            count++;
        }
        board_count = i + 1;
    }

    printf("\nNetwork cards (MLID logical boards): %u\n",count);
    for (i=0;i < board_count;i++) {
        if (!board_present[i]) continue;
        ctl = get_pointer(lsl_entry[0],PROTSUP_GET_MLID_CTL_ENTRY,i,0,NULL);
        if (ctl != 0) print_board(i,ctl);
    }
}

/*------------------------------------------------------------------------------------------------*/

static const char *stack_counters[] = {
    "Packets transmitted",
    "Packets received",
    "Packets ignored"
};

static void find_stacks(void) {
    const struct stack_config RMFAR *sc;
    uint16_t status;
    uint32_t ctl;
    unsigned int i;

    for (i=0;i < MAX_STACKS;i++) {
        if (lsl.max_stacks != 0 && i >= lsl.max_stacks) break;
        ctl = get_pointer(lsl_entry[0],PROTSUP_GET_PROTO_CTL_ENTRY,i,0,&status);
        if (status == LSLERR_NO_MORE_ITEMS) break;
        if (ctl != 0) {
            sc = get_stack_config(ctl);
            stack_name[i] = (sc != NULL) ? sc->short_name : 0;
            stack_present[i] = 1;
        }
        stack_count = i + 1;
    }
}

static void print_stacks(void) {
    const struct stack_config RMFAR *sc;
    unsigned int i,count = 0;
    uint32_t ctl;

    for (i=0;i < stack_count;i++) {
        if (stack_present[i]) count++;
    }

    printf("\nProtocol stacks: %u\n",count);
    for (i=0;i < stack_count;i++) {
        if (!stack_present[i]) continue;
        ctl = get_pointer(lsl_entry[0],PROTSUP_GET_PROTO_CTL_ENTRY,i,0,NULL);
        if (ctl == 0) continue;

        printf("  Stack ID %u: ",i);
        print_lstr(stack_name[i]);
        printf("\n");

        sc = get_stack_config(ctl);
        if (sc != NULL) {
            printf("    Description:       ");
            print_lstr(sc->long_name);
            printf("\n");
            printf("    Version:           %u.%02u\n",sc->stack_major,sc->stack_minor);
        }

        print_stats(get_pointer(ctl,GET_STACK_STATISTICS,0,0,NULL),
            stack_counters,sizeof(stack_counters)/sizeof(stack_counters[0]));
    }
}

/*------------------------------------------------------------------------------------------------*/

static void print_config(void) {
    static char path[130];
    static char line[256];
    union REGPACK r;
    char *s,*e;
    FILE *fp;

    path[0] = 0;
    if (lsl_entry[1] != 0) {
        clear_regs(&r);
        r.w.bx = GENSERV_GET_NETCFG_PATH;
        rm_farcall(lsl_entry[1],&r);
        if (r.w.ax == LSL_SUCCESSFUL) {
            rm_strncpy(path,RM_PTR(char,RM_MK(r.w.ds,r.w.dx)),sizeof(path)-1);
            path[sizeof(path)-1] = 0;
        }
    }
    if (path[0] == 0) strcpy(path,"NET.CFG");

    fp = fopen(path,"r");
    if (fp == NULL) {
        printf("\nConfiguration: %s not found\n",path);
        return;
    }

    printf("\nConfiguration, from %s:\n",path);
    while (fgets(line,sizeof(line),fp) != NULL) {
        /* options are indented below their section. keep that. */
        s = line;
        while (*s == ' ' || *s == '\t') s++;
        e = s + strlen(s);
        while (e > s && (unsigned char)e[-1] <= 32) e--;
        *e = 0;
        if (*s == 0 || *s == ';' || *s == '#') continue;
        printf("  %s%s\n",s == line ? "" : "  ",s);
    }
    fclose(fp);
}

/*------------------------------------------------------------------------------------------------*/

static void print_ipx(void) {
    const uint32_t addr = RM_FROM_PTR(low->ipx_addr);
    uint32_t entry;
    union REGPACK r;

    memset(&r,0,sizeof(r));
    r.w.ax = 0x7A00;
    rm_intr(0x2F,&r);
    if (r.h.al != 0xFF) {
        printf("  IPX:                 no\n");
        return;
    }
    entry = RM_MK(r.w.es,r.w.di);

    /* IPXGetInternetworkAddress */
    memset(low->ipx_addr,0,sizeof(low->ipx_addr));
    clear_regs(&r);
    r.w.bx = 0x0009;
    r.w.es = RM_SEG(addr);
    r.w.si = RM_OFF(addr);
    rm_farcall(entry,&r);
    printf("  IPX:                 yes, entry point " RM_FMT ", network ",RM_ARG(entry));
    print_bytes(low->ipx_addr,4,"");
    printf(" node ");
    print_bytes(low->ipx_addr+4,6,"");
    printf("\n");

    /* SPXInitialize, which is only an installation check */
    clear_regs(&r);
    r.w.bx = 0x0010;
    r.w.ax = 0x0000;
    rm_farcall(entry,&r);
    if ((r.w.ax & 0xFF) == 0xFF)
        printf("  SPX:                 version %u.%02u, %u of %u connections free\n",
            r.w.bx >> 8,r.w.bx & 0xFF,r.w.dx,r.w.cx);
    else
        printf("  SPX:                 no\n");
}

static void print_netware(void) {
    const uint32_t p_env = RM_FROM_PTR(low->env);
    char *env = low->env;
    union REGPACK r;

    /* VLM.EXE (NetWare DOS Requester) */
    memset(&r,0,sizeof(r));
    r.w.ax = 0x7A20;
    rm_intr(0x2F,&r);
    if (r.w.ax == 0x0000)
        printf("  NetWare requester:   VLM, entry point " RM_FMT "\n",r.w.es,r.w.bx);

    /* NETX, and the requester emulating it. DOS itself does not know this function and leaves the buffer alone. */
    memset(low->env,0,sizeof(low->env));
    memset(&r,0,sizeof(r));
    r.w.ax = 0xEA01;
    r.w.es = RM_SEG(p_env);
    r.w.di = RM_OFF(p_env);
    rm_intr(0x21,&r);
    if (env[0] != 0) {
        const char *s = env;
        const char *end = env + 40;

        printf("  NetWare shell:       version %u.%02u revision %u, workstation",r.h.bh,r.h.bl,r.h.cl);
        /* operating system, version, hardware type, short hardware type */
        while (s < end && *s != 0) {
            printf(" \"");
            print_str(s,end-s);
            printf("\"");
            s += strlen(s) + 1;
        }
        printf("\n");
    }
    else {
        printf("  NetWare shell:       no\n");
    }
}

static void print_packet_drivers(void) {
    union REGPACK r;
    unsigned int i;
    uint32_t v;

    /* ODIPKT and others provide the packet driver interface on top of ODI */
    for (i=0x60;i <= 0x80;i++) {
        v = RM_VECTOR(i);
        if (v == 0 || RM_OFF(v) > 0xFFF0U) continue;
        if (rm_memcmp(RM_PTR(const unsigned char,v)+3,"PKT DRVR",8) != 0) continue;

        printf("  Packet driver:       INT %02Xh",i);

        memset(&r,0,sizeof(r));
        r.w.ax = 0x01FF; /* driver_info */
        rm_intr(i,&r);
        if (!(r.w.flags & 1/*CF*/)) {
            printf(", class %u, \"",r.h.ch);
            print_str(RM_PTR(const char,RM_MK(r.w.ds,r.w.si)),40);
            printf("\"");
        }
        printf("\n");
    }
}

static void print_upper(void) {
    printf("\nOther network software:\n");
    print_ipx();
    print_netware();
    print_packet_drivers();
}

/*------------------------------------------------------------------------------------------------*/

int main(int argc,char **argv) {
    (void)argv;

    if (argc > 1) {
        printf("ODI\nDetect the Novell ODI network stack and print what is there. No options.\n");
        return 1;
    }

#if TARGET_MSDOS == 32
    low = (struct odi_low*)rm_alloc(sizeof(*low));
    if (low == NULL) {
        printf("Not enough memory below 1MB\n");
        return 1;
    }
#endif

    if (RM_VECTOR(0x2F) == 0) {
        printf("No INT 2Fh handler, this version of DOS is too old\n");
        return 1;
    }

    if (!find_lsl()) {
        printf("ODI Link Support Layer not found\n");
        print_upper();
        return 1;
    }

    print_lsl();
    find_stacks();
    print_boards();
    print_stacks();
    print_config();
    print_upper();
    return 0;
}
