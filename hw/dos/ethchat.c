/* ethchat.c
 *
 * Test program: Simple chat with raw Ethernet frames, with everyone on the network or with one Ethernet address.
 *               The same as IPXCHAT, but using a packet driver. Also a good test of the packet driver.
 * (C) 2026 Jonathan Campbell.
 * Hackipedia DOS library.
 *
 * This code is licensed under the LGPL.
 * <insert LGPL legal text here>
 *
 * Reference: PC/TCP Packet Driver Specification, revision 1.09 (FTP Software)
 *
 * How this works:
 *
 *  - The packet driver is a software interrupt from 60h to 80h, with the signature "PKT DRVR" 3 bytes after the
 *    entry point. Only the basic functions are used, every packet driver has them.
 *
 *  - Every message is one Ethernet II frame of type 88B5h, which IEEE 802 set aside for local experiments. Without an
 *    address on the command line it is sent to the broadcast address FF:FF:FF:FF:FF:FF.
 *
 *  - Ethernet frames have at least 60 bytes (without the checksum), shorter ones are padded. The receiver can not see
 *    how much of it is padding, therefore the length of the text is in the frame.
 *
 *  - Ethernet does not guarantee delivery. A message can be lost and the sender is not told.
 *
 *  - The packet driver calls our receiver function from the interrupt of the network card, until the packet type is
 *    released. The program must not terminate without doing that, or the driver will call into memory that belongs to
 *    something else. Therefore the console is only used through INT 21h AH=06h, which does not check for CTRL+C, as
 *    long as the packet type is open.
 *
 *  - The packet driver is real mode code. The 32-bit version calls it through DPMI, and everything the driver reads or
 *    writes is in memory below 1MB. So is the receiver function, which is real mode code in both versions. It only puts
 *    the frame in a ring buffer, there is no switch to protected mode in the interrupt.
 */

#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <ctype.h>
#include <i86.h>
#include <dos.h>

#include <hw/dos/dos.h>
#include <hw/dos/rmcall.h>

#define CHAT_ETHERTYPE      0x88B5U         /* IEEE 802 local experimental EtherType 1 */

#define CHAT_SIG            "ETHCHAT1"      /* start of the data, to ignore anything else using this type */
#define CHAT_SIG_LEN        8

#define MAX_TEXT            240             /* longest message */
#define INPUT_COLUMNS       70              /* how much of it is visible while typing */

#define MIN_FRAME           60              /* without the checksum */

/* packet driver functions (AH) */
#define PKT_DRIVER_INFO     0x01
#define PKT_ACCESS_TYPE     0x02
#define PKT_RELEASE_TYPE    0x03
#define PKT_SEND            0x04
#define PKT_GET_ADDRESS     0x06

#define PKT_CLASS_ETHERNET  1               /* Ethernet II */

#pragma pack(push,1)
struct chat_frame {
    uint8_t                 dst[6];         /* +0x00 */
    uint8_t                 src[6];         /* +0x06 */
    uint16_t                type;           /* +0x0C big endian */
    char                    sig[CHAT_SIG_LEN];/* +0x0E */
    uint16_t                text_len;       /* +0x16 big endian */
    char                    text[MAX_TEXT]; /* +0x18 */
};
#pragma pack(pop)

#define CHAT_OVERHEAD       (sizeof(struct chat_frame) - MAX_TEXT)

/* Received frames, a ring buffer. The receiver function fills it, chat_receive() empties it.
 * The extra space is for drivers that copy more than they say (whole words, or the checksum). */
#define RX_COUNT            16

struct rx_slot { /* NTS: pkt_receiver() depends on the offsets */
    volatile uint8_t        ready;          /* +0x00 set by pkt_receiver(), cleared by chat_receive() */
    uint8_t                 reserved;
    uint16_t                len;            /* +0x02 */
    struct chat_frame       f;              /* +0x04 */
    uint8_t                 extra[16];      /* see rx_max_len */
};

static unsigned int         rx_out = 0;     /* used by chat_receive() only */

#if TARGET_MSDOS == 32
/* The receiver function, its variables, and the ring buffer. One segment, the function finds the rest through CS. */
# define RX_CODE_SIZE       0x50

# pragma pack(push,1)
struct rx_low {
    uint8_t                 code[RX_CODE_SIZE];/* +0x00 */
    uint32_t                in;             /* +0x50 real mode pointer to the struct rx_slot to fill next */
    uint16_t                first;          /* +0x54 offset of the first one */
    uint16_t                end;            /* +0x56 offset after the last one */
    uint16_t                slot_size;      /* +0x58 */
    uint16_t                max_len;        /* +0x5A */
    volatile uint16_t       lost;           /* +0x5C no free buffer */
    uint16_t                reserved;       /* +0x5E */
    struct rx_slot          slots[RX_COUNT];/* +0x60 */
};
# pragma pack(pop)

static struct rx_low*       rx_low = NULL;  /* below 1MB */
# define rx                 (rx_low->slots)
# define rx_lost            (rx_low->lost)
#else
static struct rx_slot       rx[RX_COUNT];

/* for the receiver function */
static void far*            rx_in = NULL;   /* struct rx_slot to fill next */
static uint16_t             rx_first = 0;   /* offset of the first one */
static uint16_t             rx_end = 0;     /* offset after the last one */
static uint16_t             rx_slot_size = sizeof(struct rx_slot);
static uint16_t             rx_max_len = sizeof(struct chat_frame) + 16;
static volatile uint16_t    rx_lost = 0;    /* no free buffer */
#endif
static uint16_t             rx_lost_shown = 0;

/* everything that the packet driver gets a pointer to */
struct pkt_low {
    struct chat_frame       tx;
    uint8_t                 my_addr[6];
    uint16_t                type;           /* big endian */
};

#if TARGET_MSDOS == 32
static struct pkt_low*      low = NULL;     /* below 1MB */
#else
static struct pkt_low       low_data;
# define low                (&low_data)
#endif

static uint8_t              pkt_int = 0;
static uint16_t             pkt_handle = 0;

static uint8_t              peer_addr[6];   /* where to send to */
static uint8_t              peer_only = 0;  /* chat with peer_addr only */

static char                 input[MAX_TEXT];
static unsigned int         input_len = 0;

static uint16_t be16(uint16_t v) {
    return (uint16_t)((v << 8U) | (v >> 8U));
}

/*------------------------------------------------------------------------------------------------*/

/* The packet driver calls this function twice for every frame, in an interrupt:
 *
 *   AX=0  CX=length    we return a buffer in ES:DI, or 0000:0000 to throw the frame away
 *   AX=1  DS:SI        the frame is in the buffer
 *
 * NTS: This is assembly language because SS and DS are those of the driver, or of whatever was interrupted. In C that
 *      goes wrong in some memory models: With __loadds, Open Watcom does not restore DS in the compact and large
 *      models, and in the huge model it ignores __loadds and uses SS to access static variables. */
#if TARGET_MSDOS == 16
static void __declspec(naked) __far pkt_receiver(void) {
    __asm {
        push    ds
        push    ax
        mov     ax,seg rx_in
        mov     ds,ax
        pop     ax
        push    ax

        or      ax,ax
        jnz     rx_done

        cmp     cx,rx_max_len       ; too long, not ours
        ja      rx_drop
        les     di,rx_in
        cmp     byte ptr es:[di],0  ; struct rx_slot ready
        jnz     rx_full
        mov     es:[di+2],cx        ; struct rx_slot len
        add     di,4                ; struct rx_slot f
        jmp     short rx_exit

rx_full:
        inc     word ptr rx_lost
rx_drop:
        xor     di,di
        mov     es,di
        jmp     short rx_exit

rx_done:
        push    es
        push    di
        les     di,rx_in
        mov     byte ptr es:[di],1
        add     di,rx_slot_size
        cmp     di,rx_end
        jb      rx_next
        mov     di,rx_first
rx_next:
        mov     word ptr rx_in,di
        pop     di
        pop     es

rx_exit:
        pop     ax
        pop     ds
        retf
    }
}

#else
/* The same as machine code, because the compiler makes 32-bit code only. The variables are in struct rx_low. */
static const uint8_t pkt_receiver_code[] = {
    0x09,0xC0,                    /* 00  or ax,ax */
    0x75,0x24,                    /* 02  jnz rx_done */
    0x2E,0x3B,0x0E,0x5A,0x00,     /* 04  cmp cx,cs:[max_len] */
    0x77,0x18,                    /* 09  ja rx_drop */
    0x2E,0xC4,0x3E,0x50,0x00,     /* 0B  les di,cs:[in] */
    0x26,0x80,0x3D,0x00,          /* 10  cmp byte es:[di],0        ready */
    0x75,0x08,                    /* 14  jnz rx_full */
    0x26,0x89,0x4D,0x02,          /* 16  mov es:[di+2],cx          len */
    0x83,0xC7,0x04,               /* 1A  add di,4                  f */
    0xCB,                         /* 1D  retf */
    0x2E,0xFF,0x06,0x5C,0x00,     /* 1E  rx_full: inc word cs:[lost] */
    0x31,0xFF,                    /* 23  rx_drop: xor di,di */
    0x8E,0xC7,                    /* 25  mov es,di */
    0xCB,                         /* 27  retf */
    0x06,                         /* 28  rx_done: push es */
    0x57,                         /* 29  push di */
    0x2E,0xC4,0x3E,0x50,0x00,     /* 2A  les di,cs:[in] */
    0x26,0xC6,0x05,0x01,          /* 2F  mov byte es:[di],1        ready */
    0x2E,0x03,0x3E,0x58,0x00,     /* 33  add di,cs:[slot_size] */
    0x2E,0x3B,0x3E,0x56,0x00,     /* 38  cmp di,cs:[end] */
    0x72,0x05,                    /* 3D  jb rx_next */
    0x2E,0x8B,0x3E,0x54,0x00,     /* 3F  mov di,cs:[first] */
    0x2E,0x89,0x3E,0x50,0x00,     /* 44  rx_next: mov cs:[in],di */
    0x5F,                         /* 49  pop di */
    0x07,                         /* 4A  pop es */
    0xCB                          /* 4B  retf */
};
#endif

/* Returns the error code, 0 = OK. The registers are in r. */
static uint8_t pkt_call(union REGPACK *r) {
    rm_intr(pkt_int,r);
    if (!(r->w.flags & 1/*CF*/)) return 0;
    return r->h.dh != 0 ? r->h.dh : 0xFF;
}

static const char *pkt_error(uint8_t err) {
    switch (err) {
        case 1:  return "invalid handle";
        case 2:  return "not Ethernet";
        case 3:  return "no such interface type";
        case 4:  return "no such interface number";
        case 5:  return "bad packet type";
        case 9:  return "no space";
        case 10: return "packet type already in use";
        case 11: return "function not supported";
        case 12: return "cannot send";
    };

    return "unknown error";
}

static int pkt_is_driver(unsigned int i) {
    const uint32_t v = RM_VECTOR(i);

    if (v == 0 || RM_OFF(v) > 0xFFF0U) return 0;
    return rm_memcmp(RM_PTR(unsigned char,v)+3,"PKT DRVR",8) == 0;
}

static uint8_t pkt_open(void) {
    uint32_t receiver,type;
    union REGPACK r;
    uint8_t err;

#if TARGET_MSDOS == 32
    memcpy(rx_low->code,pkt_receiver_code,sizeof(pkt_receiver_code));
    receiver = RM_FROM_PTR(rx_low);         /* offset is 0 */
    rx_low->first = offsetof(struct rx_low,slots);
    rx_low->end = rx_low->first + sizeof(rx_low->slots);
    rx_low->slot_size = sizeof(struct rx_slot);
    rx_low->max_len = sizeof(struct chat_frame) + 16;
    rx_low->in = RM_MK(RM_SEG(receiver),rx_low->first);
#else
    receiver = (uint32_t)pkt_receiver;
    rx_in = (void far*)(&rx[0]);
    rx_first = FP_OFF(rx_in);
    rx_end = rx_first + sizeof(rx);
#endif

    low->type = be16(CHAT_ETHERTYPE);
    type = RM_FROM_PTR(&low->type);

    memset(&r,0,sizeof(r));
    r.h.ah = PKT_ACCESS_TYPE;
    r.h.al = PKT_CLASS_ETHERNET;
    r.w.bx = 0xFFFF;                        /* any interface type */
    r.h.dl = 0;                             /* first interface */
    r.w.cx = sizeof(low->type);
    r.w.ds = RM_SEG(type);
    r.w.si = RM_OFF(type);
    r.w.es = RM_SEG(receiver);
    r.w.di = RM_OFF(receiver);
    err = pkt_call(&r);
    if (err == 0) pkt_handle = r.w.ax;
    return err;
}

static uint8_t pkt_close(void) {
    union REGPACK r;

    memset(&r,0,sizeof(r));
    r.h.ah = PKT_RELEASE_TYPE;
    r.w.bx = pkt_handle;
    return pkt_call(&r);
}

static uint8_t pkt_get_address(void) {
    const uint32_t addr = RM_FROM_PTR(low->my_addr);
    union REGPACK r;
    uint8_t err;

    memset(&r,0,sizeof(r));
    r.h.ah = PKT_GET_ADDRESS;
    r.w.bx = pkt_handle;
    r.w.cx = sizeof(low->my_addr);
    r.w.es = RM_SEG(addr);
    r.w.di = RM_OFF(addr);
    err = pkt_call(&r);
    if (err == 0 && r.w.cx != sizeof(low->my_addr)) err = 0xFF;
    return err;
}

/* send low->tx */
static uint8_t pkt_send(unsigned int len) {
    const uint32_t frame = RM_FROM_PTR(&low->tx);
    union REGPACK r;

    memset(&r,0,sizeof(r));
    r.h.ah = PKT_SEND;
    r.w.cx = len;
    r.w.ds = RM_SEG(frame);
    r.w.si = RM_OFF(frame);
    return pkt_call(&r);
}

static void print_driver(void) {
    const char RMFAR *name;
    union REGPACK r;
    unsigned int i;

    printf("Packet driver at INT %02Xh",pkt_int);

    memset(&r,0,sizeof(r));
    r.h.ah = PKT_DRIVER_INFO;
    r.h.al = 0xFF;
    r.w.bx = pkt_handle;                    /* older drivers want one */
    if (pkt_call(&r) == 0) {
        name = RM_PTR(const char,RM_MK(r.w.ds,r.w.si));
        printf(": ");
        for (i=0;i < 40 && name[i] != 0;i++) printf("%c",(name[i] >= 0x20 && name[i] < 0x7F) ? name[i] : '.');
    }
    printf("\n");
}

/*------------------------------------------------------------------------------------------------*/

/* does not check for CTRL+C, see the top of this file. c must not be 0xFF, which means input. */
static void con_char(char c) {
    union REGS r;

    r.h.ah = 0x06;
    r.h.dl = (unsigned char)c;
    intdos(&r,&r);
}

static void con_str(const char *s) {
    while (*s != 0) con_char(*s++);
}

/* returns -1 if no key was pressed. ZF is not in union REGS, therefore intr() */
static int con_key(void) {
    union REGPACK r;

    memset(&r,0,sizeof(r));
    r.h.ah = 0x06;
    r.h.dl = 0xFF;
    rm_intr(0x21,&r);
    return (r.w.flags & 0x40/*ZF*/) ? -1 : (int)r.h.al;
}

/* No control characters. The text comes from the network, it must not be able to send escape codes to ANSI.SYS */
static char text_char(char c) {
    const unsigned char b = (unsigned char)c;

    return (b < 0x20 || b == 0x7F || b == 0xFF) ? '.' : c;
}

static void input_erase(void) {
    unsigned int i;

    con_char('\r');
    for (i=0;i < (INPUT_COLUMNS+3);i++) con_char(' ');
    con_char('\r');
}

static void input_draw(void) {
    unsigned int i = (input_len > INPUT_COLUMNS) ? (input_len - INPUT_COLUMNS) : 0;

    con_str("> ");
    while (i < input_len) con_char(input[i++]);
}

static char *addr_str(const uint8_t *a) {
    static char tmp[24];

    sprintf(tmp,"%02X:%02X:%02X:%02X:%02X:%02X",a[0],a[1],a[2],a[3],a[4],a[5]);
    return tmp;
}

/* call with the input line erased */
static void print_message(const uint8_t *from,const char *text,unsigned int len) {
    con_str(addr_str(from));
    con_str(": ");
    while (len-- > 0) con_char(text_char(*text++));
    con_str("\r\n");
}

/*------------------------------------------------------------------------------------------------*/

/* AA:BB:CC:DD:EE:FF, the separators can be left out */
static int parse_addr(uint8_t *a,const char *s) {
    unsigned int n = 0;

    memset(a,0,6);
    for (;*s != 0;s++) {
        const int c = toupper((unsigned char)(*s));

        if (c == ':' || c == '-' || c == '.') continue;
        if (!isxdigit(c) || n >= 12) return 0;
        a[n >> 1U] = (uint8_t)((a[n >> 1U] << 4U) | (c >= 'A' ? (c + 10 - 'A') : (c - '0')));
        n++;
    }

    return n == 12 && !(a[0] & 1); /* bit 0 is set for broadcast and multicast, which is not one computer */
}

static void chat_receive(void) {
    char tmp[48];

    while (rx[rx_out].ready) {
        struct rx_slot *s = &rx[rx_out];
        const struct chat_frame *f = &s->f;
        const unsigned int len = be16(f->text_len);

        if (s->len >= CHAT_OVERHEAD && f->type == be16(CHAT_ETHERTYPE) &&
            !memcmp(f->sig,CHAT_SIG,CHAT_SIG_LEN) &&
            len != 0 && len <= MAX_TEXT && len <= (s->len - CHAT_OVERHEAD) &&
            memcmp(f->src,low->my_addr,6) != 0 && /* some drivers let us hear our own broadcast */
            (!peer_only || !memcmp(f->src,peer_addr,6))) {
            input_erase();
            print_message(f->src,f->text,len);
            input_draw();
        }

        s->ready = 0; /* the receiver function can use it again */
        if (++rx_out >= RX_COUNT) rx_out = 0;
    }

    if (rx_lost_shown != rx_lost) {
        const uint16_t lost = rx_lost;

        sprintf(tmp,"* %u frames lost, no buffer\r\n",(uint16_t)(lost - rx_lost_shown));
        rx_lost_shown = lost;
        input_erase();
        con_str(tmp);
        input_draw();
    }
}

/* returns the packet driver error code, 0 = sent */
static uint8_t chat_send(const char *text,unsigned int len) {
    unsigned int total = CHAT_OVERHEAD + len;

    memset(&low->tx,0,sizeof(low->tx));
    memcpy(low->tx.dst,peer_addr,6);
    memcpy(low->tx.src,low->my_addr,6);
    low->tx.type = be16(CHAT_ETHERTYPE);
    memcpy(low->tx.sig,CHAT_SIG,CHAT_SIG_LEN);
    low->tx.text_len = be16(len);
    memcpy(low->tx.text,text,len);

    if (total < MIN_FRAME) total = MIN_FRAME; /* not all drivers do it */
    return pkt_send(total);
}

static void input_enter(void) {
    uint8_t err;

    if (input_len == 0) return;

    err = chat_send(input,input_len);
    input_erase();
    print_message(low->my_addr,input,input_len);
    if (err != 0) {
        char tmp[80];

        sprintf(tmp,"* Not sent, packet driver error %u (%s)\r\n",err,pkt_error(err));
        con_str(tmp);
    }

    input_len = 0;
    input_draw();
}

static void chat_loop(void) {
    int c;

    input_draw();
    for (;;) {
        chat_receive();

        c = con_key();
#if defined(TARGET_PC98)
        /* function keys are ESC and one more character, which is there immediately */
        if (c == 27 && con_key() >= 0x20) continue;
#endif
        if (c < 0) {
            /* nothing to do */
        }
        else if (c == 27/*ESC*/ || c == 3/*CTRL+C*/) {
            break;
        }
        else if (c == 0) {
            con_key(); /* function or arrow key, the second byte is the scan code */
        }
        else if (c == 13) {
            input_enter();
        }
        else if (c == 8) {
            if (input_len > 0) {
                input_len--;
                if (input_len < INPUT_COLUMNS) {
                    con_str("\b \b");
                }
                else {
                    input_erase();
                    input_draw();
                }
            }
        }
        else if (text_char((char)c) == (char)c && input_len < MAX_TEXT) {
            input[input_len++] = (char)c;
            if (input_len <= INPUT_COLUMNS) {
                con_char((char)c);
            }
            else {
                input_erase();
                input_draw();
            }
        }
    }

    input_erase();
}

static void help(void) {
    printf("ETHCHAT [address]\n");
    printf("Chat with everyone on the Ethernet network, or only with the Ethernet address\n");
    printf("given. Needs a packet driver.\n");
    printf("\n");
    printf("  address     Ethernet (MAC) address AA:BB:CC:DD:EE:FF\n");
    printf("\n");
    printf("Type a message and hit ENTER to send it. ESC exits the program.\n");
}

int main(int argc,char **argv) {
    unsigned int i,found = 0;
    uint8_t err = 0;

    if (argc > 2 || (argc == 2 && (argv[1][0] == '/' || argv[1][0] == '-'))) {
        help();
        return 1;
    }

    if (argc == 2) {
        if (!parse_addr(peer_addr,argv[1])) {
            printf("Not a valid Ethernet address: %s\n\n",argv[1]);
            help();
            return 1;
        }
        peer_only = 1;
    }
    else {
        memset(peer_addr,0xFF,6);
    }

    probe_dos();

#if TARGET_MSDOS == 32
    low = (struct pkt_low*)rm_alloc(sizeof(*low));
    rx_low = (struct rx_low*)rm_alloc(sizeof(*rx_low));
    if (low == NULL || rx_low == NULL) {
        printf("Not enough memory below 1MB\n");
        return 1;
    }
#endif

    /* use the first one that is Ethernet and lets us have our packet type */
    for (i=0x60;i <= 0x80;i++) {
        if (!pkt_is_driver(i)) continue;

        found++;
        pkt_int = (uint8_t)i;
        err = pkt_open();
        if (err == 0) break;
        printf("Cannot use the packet driver at INT %02Xh, error %u (%s)\n",i,err,pkt_error(err));
    }
    if (found == 0) printf("No packet driver found\n");
    if (found == 0 || err != 0) return 1;

    /* from here on there must be no way out without pkt_close() */
    err = pkt_get_address();
    if (err != 0 || (peer_only && !memcmp(peer_addr,low->my_addr,6))) {
        pkt_close();
        if (err != 0) printf("Cannot get the Ethernet address, packet driver error %u (%s)\n",err,pkt_error(err));
        else printf("%s is the address of this computer\n",addr_str(low->my_addr));
        return 1;
    }

    print_driver();
    printf("Your Ethernet address is %s\n",addr_str(low->my_addr));
    if (peer_only) printf("Chat with %s only.",addr_str(peer_addr));
    else printf("Chat with everyone on this network.");
    printf(" ENTER sends the message, ESC exits.\n\n");
    fflush(stdout);

    chat_loop();

    err = pkt_close();
    if (err != 0) printf("Cannot release the packet type, packet driver error %u (%s)\n",err,pkt_error(err));
    return 0;
}
