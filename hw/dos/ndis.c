/* ndis.c
 *
 * Test program: Detect the NDIS 2.x (LAN Manager) real mode network stack, and print the Protocol
 *               Manager, network cards (MAC drivers), protocol drivers, and what is running on top.
 * (C) 2026 Jonathan Campbell.
 * Hackipedia DOS library.
 *
 * This code is licensed under the LGPL.
 * <insert LGPL legal text here>
 *
 * Reference: 3Com/Microsoft LAN Manager Network Driver Interface Specification 2.0.1 (October 8, 1990)
 *
 * How this works:
 *
 *  - The Protocol Manager (PROTMAN.DOS) is the character device PROTMAN$, controlled through INT 21h AX=4402h.
 *
 *  - The BindStatus request returns the tree of bound modules, but only after binding, and only if PROTOCOL.INI
 *    has BINDSTATUS=YES in the PROTMAN$ section, which is not the default. No other request lists modules.
 *
 *  - So this program also searches DOS memory for the "common characteristics table" every NDIS module must have.
 *    The Protocol Manager fills in the module ID on registration, which tells a live table from a leftover copy of
 *    the driver file in a disk buffer.
 *
 *  - The parsed PROTOCOL.INI is available from the Protocol Manager only until NETBIND (or NET START) runs.
 *    After that this program reads the file itself.
 *
 * Nothing here changes the state of the network. Only requests that return information are issued.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <malloc.h>
#include <unistd.h>
#include <stdio.h>
#include <conio.h>
#include <fcntl.h>
#include <share.h>
#include <ctype.h>
#include <i86.h>
#include <dos.h>

#include <hw/dos/dos.h>

#if defined(TARGET_WINDOWS) || defined(TARGET_OS2) || TARGET_MSDOS != 16
# error this is a 16-bit real mode MS-DOS program
#endif

/* Protocol Manager requests */
#define PM_GETPROTOCOLMANAGERINFO       1
#define PM_GETPROTOCOLMANAGERLINKAGE    4
#define PM_GETPROTOCOLINIPATH           5
#define PM_BINDSTATUS                   9

#pragma pack(push,1)
struct ndis_request {
    uint16_t                opcode;
    uint16_t                status;
    void far*               pointer1;
    void far*               pointer2;
    uint16_t                word1;
};

/* common characteristics table, the same for all modules */
struct ndis_cct {
    uint16_t                size;                   /* +0x00 */
    uint8_t                 ndis_major;             /* +0x02 BCD */
    uint8_t                 ndis_minor;             /* +0x03 BCD */
    uint16_t                reserved;               /* +0x04 */
    uint8_t                 module_major;           /* +0x06 BCD */
    uint8_t                 module_minor;           /* +0x07 BCD */
    uint32_t                function_flags;         /* +0x08 */
    char                    name[16];               /* +0x0C */
    uint8_t                 upper_level;            /* +0x1C */
    uint8_t                 upper_type;             /* +0x1D */
    uint8_t                 lower_level;            /* +0x1E */
    uint8_t                 lower_type;             /* +0x1F */
    uint16_t                module_id;              /* +0x20 set by the Protocol Manager */
    uint16_t                module_ds;              /* +0x22 */
    void far*               system_request;         /* +0x24 */
    void far*               characteristics;        /* +0x28 */
    void far*               status;                 /* +0x2C */
    void far*               upper_dispatch;         /* +0x30 */
    void far*               lower_dispatch;         /* +0x34 */
    uint32_t                reserved2[2];           /* +0x38 */
};                                                      /* =0x40 */

/* MAC service specific characteristics */
struct ndis_mac_char {
    uint16_t                size;                   /* +0x00 */
    char                    type_name[16];          /* +0x02 */
    uint16_t                address_length;         /* +0x12 */
    uint8_t                 permanent_address[16];  /* +0x14 */
    uint8_t                 current_address[16];    /* +0x24 */
    uint32_t                functional_address;     /* +0x34 */
    uint16_t far*           multicast_list;         /* +0x38 */
    uint32_t                link_speed;             /* +0x3C bits/sec */
    uint32_t                service_flags;          /* +0x40 */
    uint16_t                max_frame_size;         /* +0x44 */
    uint32_t                tx_buffer_total;        /* +0x46 */
    uint16_t                tx_buffer_block;        /* +0x4A */
    uint32_t                rx_buffer_total;        /* +0x4C */
    uint16_t                rx_buffer_block;        /* +0x50 */
    uint8_t                 vendor_code[3];         /* +0x52 */
    uint8_t                 vendor_adapter;         /* +0x55 */
    char far*               vendor_description;     /* +0x56 */
    uint16_t                irq;                    /* +0x5A NDIS 2.0.1 */
    uint16_t                tx_queue_depth;         /* +0x5C NDIS 2.0.1 */
    uint16_t                max_data_blocks;        /* +0x5E NDIS 2.0.1 */
};                                                      /* =0x60 */

/* MAC service specific status */
struct ndis_mac_status {
    uint16_t                size;                   /* +0x00 */
    uint32_t                diag_time;              /* +0x02 */
    uint32_t                mac_status;             /* +0x06 */
    uint16_t                packet_filter;          /* +0x0A */
    void far*               media_statistics;       /* +0x0C */
    uint32_t                clear_time;             /* +0x10 */
    uint32_t                counter[20];            /* +0x14 */
};                                                      /* =0x64 */

/* protocol service specific characteristics */
struct ndis_protocol_char {
    uint16_t                size;                   /* +0x00 */
    char                    type_name[16];          /* +0x02 */
    uint16_t                type_code;              /* +0x12 */
};                                                      /* =0x14 */

struct ndis_bindnode {
    struct ndis_cct far*            cct;
    struct ndis_bindnode far*       down;
    struct ndis_bindnode far*       right;
};

/* parsed PROTOCOL.INI */
struct ndis_config_keyword {
    struct ndis_config_keyword far* next;
    struct ndis_config_keyword far* prev;
    char                            name[16];
    uint16_t                        count;
    /* followed by count times { uint16_t type, uint16_t length, data } */
};

struct ndis_config_module {
    struct ndis_config_module far*  next;
    struct ndis_config_module far*  prev;
    char                            name[16];
    struct ndis_config_keyword      keyword;
};

/* NetBIOS Network Control Block */
struct netbios_ncb {
    uint8_t                 command;                /* +0x00 */
    uint8_t                 retcode;                /* +0x01 */
    uint8_t                 lsn;                    /* +0x02 */
    uint8_t                 num;                    /* +0x03 */
    void far*               buffer;                 /* +0x04 */
    uint16_t                length;                 /* +0x08 */
    char                    callname[16];           /* +0x0A */
    char                    name[16];               /* +0x1A */
    uint8_t                 rto,sto;                /* +0x2A */
    void far*               post;                   /* +0x2C */
    uint8_t                 lana_num;               /* +0x30 */
    uint8_t                 cmd_cplt;               /* +0x31 */
    uint8_t                 reserved[14];           /* +0x32 */
};                                                      /* =0x40 */
#pragma pack(pop)

#define MAX_MODULES             48

static struct ndis_cct far*     modules[MAX_MODULES];
static unsigned int             module_count = 0;
static unsigned int             mac_count = 0;
static unsigned int             protocol_count = 0;
static unsigned int             vector_count = 0;

static struct ndis_request      req;
static int                      protman_fd = -1;
static char                     protocol_ini_path[130];
static char                     line[256];

static uint32_t far_linear(const void far *p) {
    return ((uint32_t)FP_SEG(p) << 4UL) + (uint32_t)FP_OFF(p);
}

/* print a string from driver memory, up to max chars or the first NUL */
static void print_str(const char far *s,unsigned int max) {
    unsigned char c;

    if (s == NULL) {
        printf("(none)");
        return;
    }

    while (max-- != 0 && (c=(unsigned char)(*s++)) != 0)
        putchar((c >= 32 && c != 127) ? c : '.');
}

/* print only the first line. some adapter descriptions have a copyright message after it. */
static void print_line(const char far *s,unsigned int max) {
    unsigned int i = 0;

    if (s != NULL) {
        while (i < max && s[i] != 0 && s[i] != '\r' && s[i] != '\n') i++;
    }

    print_str(s,i);
}

static void print_address(const uint8_t far *a,unsigned int len) {
    unsigned int i;

    if (len > 16) len = 16;
    for (i=0;i < len;i++) printf("%s%02X",i != 0 ? ":" : "",a[i]);
}

struct flagname {
    uint32_t                mask;
    const char*             name;
};

static void print_flags(uint32_t v,const struct flagname *f) {
    unsigned int c = 0;

    for (;f->name != NULL;f++) {
        if (v & f->mask) {
            printf("%s%s",c != 0 ? ", " : "",f->name);
            c++;
        }
    }

    if (c == 0) printf("none");
}

static const char *ndis_status_str(uint16_t s) {
    switch (s) {
        case 0x00: return "success";
        case 0x06: return "out of resources";
        case 0x07: return "invalid parameter";
        case 0x08: return "invalid function";
        case 0x09: return "not supported";
        case 0x0D: return "buffer too small";
        case 0x20: return "already started";
        case 0x21: return "incomplete binding";
        case 0x22: return "driver not initialized";
        case 0x29: return "no binding";
        case 0x2D: return "path not found";
        case 0x2F: return "information not found";
        case 0xFF: return "general failure";
    }

    return "?";
}

static const char *level_str(uint8_t l) {
    static const char *names[6] = {"physical","MAC","data link","network","transport","session"};
    return (l <= 5) ? names[l] : (l == 0xFF ? "none" : "?");
}

/*------------------------------------------------------------------------------------------------*/

/* issue a Protocol Manager request, return the NDIS status */
static uint16_t protman_request(uint16_t opcode) {
    union REGPACK r;

    req.opcode = opcode;
    req.status = 0xFFFFU;

    memset(&r,0,sizeof(r));
    r.w.ax = 0x4402;
    r.w.bx = protman_fd;
    r.w.cx = sizeof(req);
    r.w.dx = FP_OFF((void far*)(&req));
    r.w.ds = FP_SEG((void far*)(&req));
    intr(0x21,&r);

    /* a driver that fails the IOCTL without setting the status */
    if ((r.w.flags & 1/*CF*/) && (req.status == 0 || req.status == 0xFFFFU)) req.status = 0xFF;
    return req.status;
}

static int protman_open(void) {
    union REGPACK r;
    int fd;

    if (_dos_open("PROTMAN$",O_RDWR | SH_DENYNO | O_NOINHERIT,&fd) != 0)
        return 0;

    /* make sure this is a device, and not a file with that name */
    memset(&r,0,sizeof(r));
    r.w.ax = 0x4400;
    r.w.bx = fd;
    intr(0x21,&r);
    if ((r.w.flags & 1/*CF*/) || !(r.w.dx & 0x80)) {
        _dos_close(fd);
        return 0;
    }

    protman_fd = fd;
    return 1;
}

/*------------------------------------------------------------------------------------------------*/

/* name of the DOS character device in the given segment. NDIS device drivers usually have their
 * device header, code and data in one segment. returns "" if not found. */
static const char *device_from_segment(uint16_t seg) {
    static struct dos_device_enum en;

    if (dos_device_first(&en)) {
        do {
            if (FP_SEG(en.raw) == seg && (en.attr & 0x8000) && en.count > 1) {
                unsigned int i = 8;

                while (i > 0 && en.name[i-1] == ' ') i--;
                en.name[i] = 0;
                return en.name;
            }
        } while (dos_device_next(&en));
    }

    return "";
}

/* name of the program that owns the memory at the linear address, or "" */
static const char *program_from_linear(uint32_t addr) {
    static struct dos_mcb_enum en;
    uint32_t base;

    if (dos_mcb_first(&en)) {
        do {
            base = (uint32_t)(en.cur_segment + 1U) << 4UL;
            if (addr >= base && addr < (base + ((uint32_t)en.size << 4UL))) {
                if (en.psp < 0x80) return ""; /* DOS itself or CONFIG.SYS */

                /* the name is in the MCB of the program itself, not in what it has allocated */
                if (en.psp != (en.cur_segment + 1U)) {
                    _fmemcpy(en.name,MK_FP(en.psp-1U,8),8);
                    en.name[8] = 0;
                }
                mcb_filter_name(&en);
                return en.name;
            }
        } while (dos_mcb_next(&en));
    }

    return "";
}

/*------------------------------------------------------------------------------------------------*/

static int valid_module_name(const char far *s) {
    unsigned int i;

    for (i=0;i < 16 && s[i] != 0;i++) {
        if ((unsigned char)s[i] <= 32 || (unsigned char)s[i] >= 127) return 0;
    }

    return i != 0;
}

static int valid_cct(const struct ndis_cct far *c) {
    if (c->size != sizeof(struct ndis_cct)) return 0;
    if (c->ndis_major > 9) return 0; /* NTS: do not require reserved == 0, Microsoft's NE2000 driver has 1 there */
    if (c->function_flags & ~7UL) return 0;
    if (c->upper_level == 0 || (c->upper_level > 5 && c->upper_level != 0xFF)) return 0;
    if (c->lower_level > 5 && c->lower_level != 0xFF) return 0;
    if (c->module_id == 0 || c->module_id > 255) return 0;
    if (c->module_ds == 0 || c->system_request == NULL) return 0;
    return valid_module_name(c->name);
}

static int is_mac(const struct ndis_cct far *c) {
    return c->upper_level == 1/*MAC*/;
}

/* the Protocol Manager puts itself between a MAC and the protocols if more than one protocol binds to it.
 * it does that with a module of its own that repeats the characteristics of the MAC. */
static int is_vector(const struct ndis_cct far *c) {
    return is_mac(c) && !_fmemcmp(c->name,"VECTOR",7);
}

/* dispatch tables begin with a pointer back to the common characteristics table */
static int is_original(const struct ndis_cct far *c) {
    void far* far *d = (void far* far*)(is_mac(c) ? c->upper_dispatch : c->lower_dispatch);

    return d != NULL && far_linear(*d) == far_linear(c);
}

static void add_module(struct ndis_cct far *c) {
    unsigned int i,j;

    for (i=0;i < module_count;i++) {
        struct ndis_cct far *m = modules[i];

        if (far_linear(m) == far_linear(c)) return;

        /* some protocol drivers keep a copy of the table of the module they are bound to */
        if (m->module_id == c->module_id && m->module_ds == c->module_ds &&
            m->system_request == c->system_request && !_fmemcmp(m->name,c->name,16)) {
            if (is_original(c) && !is_original(m)) modules[i] = c;
            return;
        }
    }

    if (module_count >= MAX_MODULES) return;

    /* keep them in the order of registration */
    for (i=0;i < module_count && modules[i]->module_id <= c->module_id;) i++;
    for (j=module_count;j > i;j--) modules[j] = modules[j-1];
    modules[i] = c;
    module_count++;
}

/* search [seg,seg_end) for characteristics tables */
static void scan_memory(uint16_t seg,uint16_t seg_end) {
    struct ndis_cct far *c;
    unsigned char far *p;
    unsigned char far *base;
    unsigned int ofs,len;
    uint16_t paras;

    /* a table can begin at any byte. each step looks for a table that begins in it, though the
     * end of the table may be in the next step. */
    while (seg < seg_end) {
        paras = seg_end - seg;
        if (paras > 0x800) paras = 0x800;
        len = (unsigned int)paras << 4U;
        base = (unsigned char far*)MK_FP(seg,0);

        for (ofs=0;ofs < len;ofs++) {
            p = (unsigned char far*)_fmemchr(base+ofs,sizeof(struct ndis_cct),len-ofs);
            if (p == NULL) break;
            ofs = (unsigned int)(p - base);
            c = (struct ndis_cct far*)p;
            if (valid_cct(c)) add_module(c);
        }

        seg += paras;
    }
}

/* scan, but not the memory of this program */
static void scan_block(uint16_t seg,uint16_t seg_end) {
    uint16_t my_end = *((uint16_t far*)MK_FP(_psp,2));

    if (seg < _psp && seg_end > _psp) {
        scan_memory(seg,_psp);
        seg = my_end;
    }
    else if (seg >= _psp && seg < my_end) {
        seg = my_end;
    }

    if (seg < seg_end) scan_memory(seg,seg_end);
}

static void scan_all_memory(void) {
    struct dos_mcb_enum en;
    union REGPACK r;
    uint8_t old_link = 0xFF;
    uint16_t conv_end;

#if defined(TARGET_PC98)
    /* INT 12h is a hardware interrupt on PC-98, the BIOS data area has the size in units of 128KB, minus 1 */
    conv_end = ((*((uint8_t far*)MK_FP(0x0000,0x0501)) & 7U) + 1U) * 0x2000U;
    if (conv_end > 0xA000U) conv_end = 0xA000U;
#else
    memset(&r,0,sizeof(r));
    intr(0x12,&r);
    conv_end = (r.w.ax >= 64 && r.w.ax <= 640) ? (r.w.ax << 6U) : 0xA000U;
#endif
    scan_block(0x50,conv_end);

    /* drivers loaded high. only look at UMBs that DOS knows about, reading elsewhere in adapter
     * memory might disturb the hardware */
    if (dos_version >= 0x500) {
        memset(&r,0,sizeof(r));
        r.w.ax = 0x5802;
        intr(0x21,&r);
        if (!(r.w.flags & 1/*CF*/) && r.h.al <= 1) {
            old_link = r.h.al;

            memset(&r,0,sizeof(r));
            r.w.ax = 0x5803;
            r.w.bx = 1;
            intr(0x21,&r);
            if (r.w.flags & 1/*CF*/) old_link = 0xFF; /* no DOS=UMB */
        }
    }

    if (old_link != 0xFF) {
        if (dos_mcb_first(&en)) {
            do {
                if (en.cur_segment < (conv_end - 1U)) continue;
                if (en.psp == 0) continue; /* free */
                if (en.psp < 0x80 && !memcmp(en.name,"SC",2)) continue; /* a hole, such as video memory */
                scan_block(en.cur_segment+1U,en.cur_segment+1U+en.size);
            } while (dos_mcb_next(&en));
        }

        memset(&r,0,sizeof(r));
        r.w.ax = 0x5803;
        r.w.bx = old_link;
        intr(0x21,&r);
    }
}

/*------------------------------------------------------------------------------------------------*/

static unsigned int bindnode_total = 0;

static void walk_bind_tree(struct ndis_bindnode far *n,unsigned int depth) {
    /* the limits guard against a damaged or circular list */
    while (n != NULL && depth < 12 && bindnode_total < 128) {
        unsigned int nd = depth;

        bindnode_total++;
        if (n->cct != NULL) {
            printf("  %*s",(int)(depth * 4U),"");
            if (depth != 0) printf("-> ");
            print_str(n->cct->name,16);
            printf("\n");
            add_module(n->cct);
            nd++;
        }

        if (n->down != NULL) walk_bind_tree(n->down,nd);
        n = n->right;
    }
}

static void print_protman(void) {
    uint16_t st;

    printf("Protocol Manager (PROTMAN$):\n");

    memset(&req,0,sizeof(req));
    st = protman_request(PM_GETPROTOCOLMANAGERLINKAGE);
    if (st == 0)
        printf("  Entry point:         %Fp, data segment %04X\n",req.pointer1,req.word1);
    else
        printf("  Entry point:         not available, status %02X (%s)\n",st,ndis_status_str(st));

    /* only a Protocol Manager in dynamic mode supports this */
    memset(&req,0,sizeof(req));
    req.pointer1 = (void far*)protocol_ini_path;
    req.word1 = sizeof(protocol_ini_path) - 1;
    st = protman_request(PM_GETPROTOCOLINIPATH);
    protocol_ini_path[sizeof(protocol_ini_path)-1] = 0;
    if (st != 0) protocol_ini_path[0] = 0;
    printf("  Binding mode:        %s\n",st == 0 ? "dynamic" : "static");
}

static int any_mac_bound(void) {
    unsigned int i;

    for (i=0;i < module_count;i++) {
        const struct ndis_mac_status far *ms = (const struct ndis_mac_status far*)modules[i]->status;

        if (is_mac(modules[i]) && ms != NULL && (ms->mac_status & 0x08UL)) return 1;
    }

    return 0;
}

static void print_bindings(void) {
    uint16_t st;

    printf("\nBindings:\n");

    /* NTS: Do not issue BindStatus before NETBIND has bound the modules. The table Microsoft's PROTMAN 2.1 makes the
     *      tree from is still empty then, and it writes through an uninitialized pointer, which crashes the system. */
    if (!any_mac_bound()) {
        printf("  Nothing is bound. NETBIND (or NET START) has not been run, or it failed.\n");
        return;
    }

    /* NTS: Microsoft's PROTMAN 2.1 returns the tree, but does not set the status on success */
    memset(&req,0,sizeof(req));
    st = protman_request(PM_BINDSTATUS);
    if ((st == 0 || st == 0xFFFFU) && req.pointer1 != NULL)
        walk_bind_tree((struct ndis_bindnode far*)req.pointer1,0);
    else if (st == 0 || st == 0xFFFFU)
        printf("  Nothing is bound\n");
    else
        printf("  The Protocol Manager does not report bindings, status %02X (%s).\n"
            "  To enable, put BINDSTATUS=YES in the PROTMAN$ section of PROTOCOL.INI\n",
            st,ndis_status_str(st));
}

/*------------------------------------------------------------------------------------------------*/

static const struct flagname mac_service_flags[] = {
    {0x00000001UL,"broadcast"},
    {0x00000002UL,"multicast"},
    {0x00000004UL,"functional/group addressing"},
    {0x00000008UL,"promiscuous"},
    {0x00000010UL,"settable address"},
    {0x00000020UL,"statistics always current"},
    {0x00000040UL,"diagnostics"},
    {0x00000080UL,"loopback"},
    {0x00000100UL,"ReceiveChain"},
    {0x00000200UL,"source routing"},
    {0x00000400UL,"reset"},
    {0x00000800UL,"open/close"},
    {0x00001000UL,"interrupt request"},
    {0x00002000UL,"source routing bridge"},
    {0x00004000UL,"GDT addresses"},
    {0x00008000UL,"multiple TransferData"},
    {0x00010000UL,"unknown frame size in lookahead"},
    {0,NULL}
};

static const struct flagname mac_filter_flags[] = {
    {0x0001UL,"directed/multicast"},
    {0x0002UL,"broadcast"},
    {0x0004UL,"promiscuous"},
    {0x0008UL,"source routing"},
    {0,NULL}
};

static const struct flagname module_function_flags[] = {
    {0x0001UL,"binds at upper boundary"},
    {0x0002UL,"binds at lower boundary"},
    {0x0004UL,"dynamic"},
    {0,NULL}
};

/* NULL = obsolete
 * NTS: Microsoft's NE2000 driver has a bug, it adds the length of the frame plus 1 to "broadcast frames received" */
static const char *mac_counters[20] = {
    "Frames received",
    "Frames with CRC error",
    "Bytes received",
    "Frames discarded, no buffer",
    "Multicast frames received",
    "Broadcast frames received",
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    "Frames discarded, hw error",
    "Frames transmitted",
    "Bytes transmitted",
    "Multicast frames transmitted",
    "Broadcast frames transmitted",
    NULL,
    NULL,
    "Transmit timeouts",
    "Transmit hardware errors"
};

static const char *mac_state_str(uint32_t s) {
    static const char *names[8] = {
        "hardware not installed",
        "hardware failed startup diagnostics",
        "hardware failed, configuration problem",
        "hardware fault",
        "marginal, soft faults",
        "?",
        "?",
        "operational"
    };

    return names[(unsigned int)(s & 7UL)];
}

static void print_mac(const struct ndis_cct far *cct) {
    static struct ndis_mac_char mc;
    static struct ndis_mac_status ms;
    unsigned int i,len;

    if (cct->characteristics != NULL) {
        /* older drivers have a shorter table */
        len = *((uint16_t far*)cct->characteristics);
        if (len > sizeof(mc)) len = sizeof(mc);
        memset(&mc,0,sizeof(mc));
        _disable();
        _fmemcpy(&mc,cct->characteristics,len);
        _enable();

        if (len >= 0x5A) {
            printf("    Adapter:           ");
            print_line(mc.vendor_description,80);
            printf("\n");
        }
        printf("    Media type:        ");
        print_str(mc.type_name,16);
        printf("\n");
        printf("    Station address:   ");
        print_address(mc.current_address,mc.address_length);
        printf(" (permanent ");
        print_address(mc.permanent_address,mc.address_length);
        printf(")\n");
        if (len >= 0x5C)
            printf("    IRQ:               %u\n",mc.irq);
        printf("    Link speed:        %lu bits/sec\n",(unsigned long)mc.link_speed);
        printf("    Max frame size:    %u bytes\n",mc.max_frame_size);
        printf("    Transmit buffers:  %lu bytes, in blocks of %u\n",(unsigned long)mc.tx_buffer_total,mc.tx_buffer_block);
        printf("    Receive buffers:   %lu bytes, in blocks of %u\n",(unsigned long)mc.rx_buffer_total,mc.rx_buffer_block);
        if (len >= 0x60)
            printf("    Transmit queue:    %u, max data blocks %u\n",mc.tx_queue_depth,mc.max_data_blocks);
        if (len >= 0x56)
            printf("    Vendor code:       %02X%02X%02X, adapter %02X\n",
                mc.vendor_code[0],mc.vendor_code[1],mc.vendor_code[2],mc.vendor_adapter);
        if (mc.functional_address != 0)
            printf("    Functional addr:   %08lX\n",(unsigned long)mc.functional_address);
        printf("    Services:          ");
        print_flags(mc.service_flags,mac_service_flags);
        printf("\n");

        if (mc.multicast_list != NULL) {
            uint16_t far *ml = mc.multicast_list;

            printf("    Multicast list:    %u of %u\n",ml[1],ml[0]);
            for (i=0;i < ml[1] && i < ml[0] && i < 64;i++) {
                printf("                       ");
                print_address((uint8_t far*)(ml+2) + (i * 16U),mc.address_length);
                printf("\n");
            }
        }
    }

    if (cct->status != NULL) {
        len = *((uint16_t far*)cct->status);
        if (len > sizeof(ms)) len = sizeof(ms);
        memset(&ms,0xFF,sizeof(ms)); /* 0xFFFFFFFF = counter not supported */

        /* the driver updates this from its interrupt handler */
        _disable();
        _fmemcpy(&ms,cct->status,len);
        _enable();

        printf("    Status:            %s, %s, %s%s\n",
            mac_state_str(ms.mac_status),
            (ms.mac_status & 0x08UL) ? "bound" : "not bound",
            (ms.mac_status & 0x10UL) ? "open" : "not open",
            (ms.mac_status & 0x20UL) ? ", diagnostics in progress" : "");
        printf("    Packet filter:     ");
        print_flags(ms.packet_filter,mac_filter_flags);
        printf("\n");

        for (i=0;i < 20;i++) {
            if (mac_counters[i] != NULL && ms.counter[i] != 0xFFFFFFFFUL)
                printf("    %-29s%lu\n",mac_counters[i],(unsigned long)ms.counter[i]);
        }
    }
}

static void print_protocol(const struct ndis_cct far *cct) {
    const struct ndis_protocol_char far *pc = (const struct ndis_protocol_char far*)cct->characteristics;

    if (pc != NULL && pc->size >= 0x12 && valid_module_name(pc->type_name)) {
        printf("    Protocol type:     ");
        print_str(pc->type_name,16);
        if (pc->size >= 0x14) printf(", code %u",pc->type_code);
        printf("\n");
    }
}

/* address of the table, relative to the data segment of the module if it is in there */
static void far *table_address(const struct ndis_cct far *cct) {
    uint32_t l = far_linear(cct);
    uint32_t ds = (uint32_t)cct->module_ds << 4UL;

    if (l >= ds && (l - ds) < 0x10000UL) return MK_FP(cct->module_ds,(unsigned int)(l - ds));
    return MK_FP((unsigned int)(l >> 4UL),(unsigned int)(l & 0xFUL));
}

static void print_module(const struct ndis_cct far *cct) {
    const char *s;

    printf("  Module %u: ",cct->module_id);
    print_str(cct->name,16);
    printf("\n");

    printf("    Versions:          module %x.%02x, NDIS %x.%02x\n",
        cct->module_major,cct->module_minor,
        cct->ndis_major,cct->ndis_minor);

    s = device_from_segment(cct->module_ds);
    if (*s == 0) s = device_from_segment(FP_SEG(cct->system_request));
    if (*s != 0) {
        printf("    DOS device:        %s\n",s);
    }
    else {
        s = program_from_linear(far_linear(cct));
        if (*s != 0) printf("    Program:           %s\n",s);
    }

    printf("    Memory:            table %Fp, data segment %04X\n",table_address(cct),cct->module_ds);
    printf("    Interface:         upper %s%s, lower %s%s\n",
        level_str(cct->upper_level),
        (cct->upper_level == 5 && cct->upper_type == 1) ? " (NetBIOS)" : "",
        level_str(cct->lower_level),
        (cct->lower_level == 5 && cct->lower_type == 1) ? " (NetBIOS)" : "");
    printf("    Flags:             ");
    print_flags(cct->function_flags,module_function_flags);
    printf("\n");

    if (is_mac(cct))
        print_mac(cct);
    else
        print_protocol(cct);
}

static void print_vector(const struct ndis_cct far *cct) {
    const struct ndis_mac_char far *mc = (const struct ndis_mac_char far*)cct->characteristics;

    printf("  Module %u: ",cct->module_id);
    if (mc != NULL && mc->size >= 0x5A) print_line(mc->vendor_description,80);
    printf(", table %Fp\n",table_address(cct));
}

static void print_modules(void) {
    unsigned int i;

    for (i=0;i < module_count;i++) {
        if (is_vector(modules[i])) vector_count++;
        else if (is_mac(modules[i])) mac_count++;
        else protocol_count++;
    }

    printf("\nNetwork cards (MAC drivers): %u\n",mac_count);
    for (i=0;i < module_count;i++) {
        if (is_mac(modules[i]) && !is_vector(modules[i])) print_module(modules[i]);
    }

    if (vector_count != 0) {
        printf("\nCards shared between protocols by the Protocol Manager (VECTOR): %u\n",vector_count);
        for (i=0;i < module_count;i++) {
            if (is_vector(modules[i])) print_vector(modules[i]);
        }
    }

    printf("\nProtocol drivers: %u\n",protocol_count);
    for (i=0;i < module_count;i++) {
        if (!is_mac(modules[i])) print_module(modules[i]);
    }
}

/*------------------------------------------------------------------------------------------------*/

static void print_config_image(struct ndis_config_module far *m) {
    struct ndis_config_keyword far *k;
    unsigned char far *p;
    unsigned int mc,kc,i;

    for (mc=0;m != NULL && mc < 64;mc++,m = m->next) {
        printf("  [");
        print_str(m->name,16);
        printf("]\n");

        k = &m->keyword;
        for (kc=0;k != NULL && kc < 128;kc++,k = k->next) {
            if (k->name[0] == 0) continue;
            printf("    ");
            print_str(k->name,16);

            p = (unsigned char far*)(k+1);
            for (i=0;i < k->count && i < 64;i++) {
                uint16_t type = ((uint16_t far*)p)[0];
                uint16_t len = ((uint16_t far*)p)[1];

                p += 4;
                printf("%s",i != 0 ? "," : " = ");
                if (type == 0 && len >= 4)
                    printf("%lu (0x%lX)",(unsigned long)(*((uint32_t far*)p)),(unsigned long)(*((uint32_t far*)p)));
                else
                    print_str((const char far*)p,len);
                p += len;
            }
            printf("\n");
        }
    }
}

static int try_ini(const char *dir) {
    size_t l = strlen(dir);

    if (l == 0 || (l + 14) > sizeof(protocol_ini_path)) return 0;
    strcpy(protocol_ini_path,dir);
    if (protocol_ini_path[l-1] != '\\' && protocol_ini_path[l-1] != ':') strcat(protocol_ini_path,"\\");
    strcat(protocol_ini_path,"PROTOCOL.INI");
    return access(protocol_ini_path,R_OK) == 0;
}

static char boot_drive(void) {
    union REGPACK r;

    if (dos_version >= 0x400) {
        memset(&r,0,sizeof(r));
        r.w.ax = 0x3305;
        intr(0x21,&r);
        if (r.h.dl >= 1 && r.h.dl <= 26) return (char)('A' + r.h.dl - 1);
    }

    return 'C';
}

/* PROTMAN.DOS is told where PROTOCOL.INI is with /I:path in CONFIG.SYS */
static int find_ini_from_config_sys(char drive) {
    char path[] = "C:\\CONFIG.SYS";
    char dir[100];
    int found = 0;
    char *s,*d;
    FILE *fp;

    path[0] = drive;
    fp = fopen(path,"r");
    if (fp == NULL) return 0;

    while (!found && fgets(line,sizeof(line),fp) != NULL) {
        strupr(line);
        s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (strncmp(s,"DEVICE",6) != 0) continue; /* DEVICE= and DEVICEHIGH= */
        s = strstr(s,"PROTMAN");
        if (s == NULL) continue;
        s = strstr(s,"/I:");
        if (s == NULL) continue;
        s += 3;

        d = dir;
        if (s[0] != 0 && s[1] != ':') { /* no drive letter */
            *d++ = drive;
            *d++ = ':';
        }
        while ((unsigned char)(*s) > 32 && d < (dir+sizeof(dir)-1)) *d++ = *s++;
        *d = 0;
        found = try_ini(dir);
    }

    fclose(fp);
    return found;
}

static int find_protocol_ini(void) {
    static const char *dirs[] = {"C:\\LANMAN","C:\\LANMAN.DOS","C:\\NET","C:\\WINDOWS",NULL};
    char drive = boot_drive();
    char dir[16];
    unsigned int i;

    /* already known from the Protocol Manager? */
    if (protocol_ini_path[0] != 0 && access(protocol_ini_path,R_OK) == 0) return 1;
    if (find_ini_from_config_sys(drive)) return 1;

    for (i=0;dirs[i] != NULL;i++) {
        strcpy(dir,dirs[i]);
        dir[0] = drive;
        if (try_ini(dir)) return 1;
    }

    protocol_ini_path[0] = 0;
    return 0;
}

static void print_config(void) {
    uint16_t st = 0xFF;
    char *s,*e;
    FILE *fp;

    if (protman_fd >= 0) {
        memset(&req,0,sizeof(req));
        st = protman_request(PM_GETPROTOCOLMANAGERINFO);
    }

    if (st == 0 && req.pointer1 != NULL) {
        printf("\nConfiguration, from the Protocol Manager (NDIS %x.%02x):\n",req.word1 & 0xFF,req.word1 >> 8);
        print_config_image((struct ndis_config_module far*)req.pointer1);
    }
    else if (find_protocol_ini() && (fp=fopen(protocol_ini_path,"r")) != NULL) {
        printf("\nConfiguration, from %s:\n",protocol_ini_path);
        while (fgets(line,sizeof(line),fp) != NULL) {
            s = line;
            while (*s == ' ' || *s == '\t') s++;
            e = s + strlen(s);
            while (e > s && (unsigned char)e[-1] <= 32) e--;
            *e = 0;
            if (*s == 0 || *s == ';') continue;
            printf("  %s%s\n",*s == '[' ? "" : "  ",s);
        }
        fclose(fp);
    }
    else {
        printf("\nConfiguration: PROTOCOL.INI not found\n");
    }
}

/*------------------------------------------------------------------------------------------------*/

/* is there something other than nothing or the BIOS on this interrupt? */
static unsigned char far *int_handler(uint8_t n) {
    unsigned char far *p = *((unsigned char far* far*)MK_FP(0,(unsigned int)n * 4U));

    if (p == NULL || FP_SEG(p) >= 0xF000U) return NULL;
    if (*p == 0xCF/*IRET*/) return NULL;
    return p;
}

static uint8_t netbios_call(struct netbios_ncb *ncb) {
    union REGPACK r;

    memset(&r,0,sizeof(r));
    r.w.bx = FP_OFF((void far*)ncb);
    r.w.es = FP_SEG((void far*)ncb);
    intr(0x5C,&r);
    return ncb->retcode;
}

static void print_netbios(void) {
    static struct netbios_ncb ncb;
    static uint8_t ast[60 + (18 * 24)];
    unsigned int lana,i,names,found = 0;
    uint8_t rc;

    printf("  NetBIOS:             ");
    if (int_handler(0x5C) == NULL) {
        printf("no\n");
        return;
    }
    printf("INT 5Ch handler at %Fp\n",(void far*)int_handler(0x5C));

    for (lana=0;lana < 8;lana++) {
        /* an invalid command returns error 3 if there is a NetBIOS for this LANA. The first one is not always 0,
         * and a driver may pass a call for a LANA it does not have to a handler that does nothing. */
        memset(&ncb,0,sizeof(ncb));
        ncb.command = 0x7F;
        ncb.lana_num = lana;
        if (netbios_call(&ncb) != 0x03) continue;

        memset(&ncb,0,sizeof(ncb));
        memset(ast,0,sizeof(ast));
        ncb.command = 0x33; /* adapter status, wait */
        ncb.lana_num = lana;
        ncb.buffer = (void far*)ast;
        ncb.length = sizeof(ast);
        memset(ncb.callname,' ',16);
        ncb.callname[0] = '*'; /* this computer */
        rc = netbios_call(&ncb);
        if (rc != 0x00 && rc != 0x06/*incomplete, more names than room*/) continue;

        found++;
        printf("    LANA %u:            address ",lana);
        print_address(ast,6);
        printf(", max sessions %u\n",*((uint16_t*)(ast+54)));

        names = *((uint16_t*)(ast+58));
        if (names > 24) names = 24;
        for (i=0;i < names;i++) {
            const uint8_t *n = ast + 60 + (i * 18U);
            unsigned int j = 15;

            /* the last byte is the type, by the convention Microsoft uses */
            while (j > 0 && n[j-1] == ' ') j--;
            printf("      ");
            print_str((const char far*)n,j);
            printf("%*s <%02X>%s\n",(int)(16 - j),"",n[15],(n[17] & 0x80) ? " group" : "");
        }
    }

    if (found == 0) printf("    No LANA answered\n");
}

static void print_packet_drivers(void) {
    unsigned char far *p;
    union REGPACK r;
    unsigned int i;

    /* DIS_PKT and others provide the packet driver interface on top of NDIS */
    for (i=0x60;i <= 0x80;i++) {
        p = *((unsigned char far* far*)MK_FP(0,i * 4U));
        if (p == NULL || FP_OFF(p) > 0xFFF0U) continue;
        if (_fmemcmp(p+3,"PKT DRVR",8) != 0) continue;

        printf("  Packet driver:       INT %02Xh",i);

        memset(&r,0,sizeof(r));
        r.w.ax = 0x01FF; /* driver_info */
        intr(i,&r);
        if (!(r.w.flags & 1/*CF*/)) {
            printf(", class %u, \"",r.h.ch);
            print_str((const char far*)MK_FP(r.w.ds,r.w.si),40);
            printf("\"");
        }
        printf("\n");
    }
}

static const struct flagname network_flags[] = {
    {0x0008UL,"redirector"},
    {0x0080UL,"receiver"},
    {0x0004UL,"messenger"},
    {0x0040UL,"server"},
    {0,NULL}
};

static void print_upper(void) {
    union REGPACK r;

    printf("\nOther network software:\n");

    memset(&r,0,sizeof(r));
    r.w.ax = 0x1100;
    intr(0x2F,&r);
    printf("  Network redirector:  %s\n",r.h.al == 0xFF ? "yes" : "no");

    memset(&r,0,sizeof(r));
    r.w.ax = 0xB800;
    intr(0x2F,&r);
    if (r.h.al != 0) {
        printf("  Microsoft network:   ");
        print_flags(r.w.bx,network_flags);
        printf("\n");
    }

    memset(&r,0,sizeof(r));
    r.w.ax = 0x7A00;
    intr(0x2F,&r);
    printf("  IPX:                 %s\n",r.h.al == 0xFF ? "yes" : "no");

    print_netbios();
    print_packet_drivers();
}

/*------------------------------------------------------------------------------------------------*/

int main(int argc,char **argv) {
    (void)argv;

    if (argc > 1) {
        printf("NDIS\nDetect the NDIS 2.x network stack and print what is there. No options.\n");
        return 1;
    }

    probe_dos();
    dos_list_of_lists();

    if (*((uint32_t far*)MK_FP(0,0x2F*4)) == 0UL) {
        printf("No INT 2Fh handler, this version of DOS is too old\n");
        return 1;
    }

    if (!protman_open()) {
        printf("NDIS Protocol Manager not found\n");
        print_upper();
        return 1;
    }

    print_protman();
    scan_all_memory();
    print_bindings();
    print_modules();
    print_config();
    _dos_close(protman_fd);
    protman_fd = -1;
    print_upper();
    return 0;
}
