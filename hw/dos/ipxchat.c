/* ipxchat.c
 *
 * Test program: Simple chat over IPX, with everyone on the network or with one IPX address.
 * (C) 2026 Jonathan Campbell.
 * Hackipedia DOS library.
 *
 * This code is licensed under the LGPL.
 * <insert LGPL legal text here>
 *
 * How this works:
 *
 *  - Every message is one IPX packet. Without an address on the command line it is sent to the broadcast node
 *    FFFFFFFFFFFF, which reaches this network only, routers do not pass it on.
 *
 *  - IPX does not guarantee delivery. A message can be lost and the sender is not told.
 *
 *  - IPX keeps pointers to our packet buffers while the socket is open. The program must not terminate without
 *    closing it, or IPX will write to memory that belongs to something else. Therefore the console is only used
 *    through INT 21h AH=06h, which does not check for CTRL+C, as long as the socket is open.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <ctype.h>
#include <i86.h>
#include <dos.h>

#include <hw/dos/dos.h>

/* any number from 4000h to 7FFFh is free to use, 8000h and up are assigned by Novell */
#define CHAT_SOCKET         0x6D43U

#define CHAT_SIG            "IPXCHAT1"      /* start of the packet, to ignore anything else on this socket */
#define CHAT_SIG_LEN        8

#define MAX_TEXT            240             /* longest message */
#define INPUT_COLUMNS       70              /* how much of it is visible while typing */
#define LISTEN_COUNT        8

#define SEND_TIMEOUT        36              /* timer ticks, 2 seconds */

/* IPX functions (BX) */
#define IPX_OPEN_SOCKET     0x0000
#define IPX_CLOSE_SOCKET    0x0001
#define IPX_LOCAL_TARGET    0x0002
#define IPX_SEND            0x0003
#define IPX_LISTEN          0x0004
#define IPX_CANCEL          0x0006
#define IPX_INTERVAL        0x0008
#define IPX_GET_ADDRESS     0x0009
#define IPX_RELINQUISH      0x000A

#pragma pack(push,1)
struct ipx_addr {
    uint8_t                 net[4];
    uint8_t                 node[6];
};

struct ipx_header {                         /* all numbers are big endian */
    uint16_t                checksum;       /* +0x00 */
    uint16_t                length;         /* +0x02 including this header */
    uint8_t                 hops;           /* +0x04 */
    uint8_t                 type;           /* +0x05 */
    struct ipx_addr         dst;            /* +0x06 */
    uint16_t                dst_socket;     /* +0x10 */
    struct ipx_addr         src;            /* +0x12 */
    uint16_t                src_socket;     /* +0x1C */
};                                          /* =0x1E */

struct ipx_ecb {                            /* Event Control Block */
    void far*               link;           /* +0x00 */
    void far*               esr;            /* +0x04 function to call when done, NULL = none */
    volatile uint8_t        in_use;         /* +0x08 0 = done */
    volatile uint8_t        completion;     /* +0x09 0 = OK */
    uint16_t                socket;         /* +0x0A big endian */
    uint8_t                 workspace[16];  /* +0x0C */
    uint8_t                 immediate[6];   /* +0x1C node to send to, on this network */
    uint16_t                fragments;      /* +0x22 */
    void far*               frag_ptr;       /* +0x24 */
    uint16_t                frag_len;       /* +0x28 */
};                                          /* =0x2A */

struct chat_packet {
    struct ipx_header       h;
    char                    sig[CHAT_SIG_LEN];
    char                    text[MAX_TEXT];
};
#pragma pack(pop)

#define CHAT_OVERHEAD       (sizeof(struct ipx_header) + CHAT_SIG_LEN)

static void far*            ipx_entry = NULL;

static struct ipx_ecb       rx_ecb[LISTEN_COUNT];
static struct chat_packet   rx_pkt[LISTEN_COUNT];
static struct ipx_ecb       tx_ecb;
static struct chat_packet   tx_pkt;

static struct ipx_addr      my_addr;
static struct ipx_addr      peer_addr;      /* where to send to */
static uint8_t              peer_immediate[6];
static uint8_t              peer_only = 0;  /* chat with peer_addr only */

static char                 input[MAX_TEXT];
static unsigned int         input_len = 0;

static uint16_t be16(uint16_t v) {
    return (uint16_t)((v << 8U) | (v >> 8U));
}

/*------------------------------------------------------------------------------------------------*/

/* Call IPX. The documentation does not promise that any registers are preserved.
 * es_si and es_di must have the same segment, if both are used. Returns AX. */
static uint16_t ipx_call(uint16_t func,uint16_t r_ax,uint16_t r_dx,void far *es_si,void far *es_di) {
    uint16_t r_es = FP_SEG(es_si),r_si = FP_OFF(es_si),r_di = FP_OFF(es_di);
    void far *entry = ipx_entry;

    __asm {
        push    ds
        push    es
        push    si
        push    di
        push    bx
        push    cx
        push    dx
        push    bp
        mov     ax,r_ax
        mov     bx,func
        mov     dx,r_dx
        mov     si,r_si
        mov     di,r_di
        mov     es,r_es
        cld
        call    dword ptr [entry]
        cld
        pop     bp
        mov     r_ax,ax
        pop     dx
        pop     cx
        pop     bx
        pop     di
        pop     si
        pop     es
        pop     ds
    }

    return r_ax;
}

static int ipx_detect(void) {
    union REGPACK r;

    if (*((uint32_t far*)MK_FP(0,0x2F*4)) == 0UL) return 0; /* DOS 2.x */

    memset(&r,0,sizeof(r));
    r.w.ax = 0x7A00;
    intr(0x2F,&r);
    if (r.h.al != 0xFF) return 0;

    ipx_entry = MK_FP(r.w.es,r.w.di);
    return 1;
}

static void ipx_listen(unsigned int i) {
    struct ipx_ecb *e = &rx_ecb[i];

    memset(e,0,sizeof(*e));
    e->socket = be16(CHAT_SOCKET);
    e->fragments = 1;
    e->frag_ptr = (void far*)(&rx_pkt[i]);
    e->frag_len = sizeof(rx_pkt[i]);
    ipx_call(IPX_LISTEN,0,0,(void far*)e,NULL);
}

static void ipx_cancel(struct ipx_ecb *e) {
    if (e->in_use != 0) ipx_call(IPX_CANCEL,0,0,(void far*)e,NULL);
}

static void chat_close(void) {
    unsigned int i;

    ipx_cancel(&tx_ecb);
    for (i=0;i < LISTEN_COUNT;i++) ipx_cancel(&rx_ecb[i]);
    ipx_call(IPX_CLOSE_SOCKET,0,be16(CHAT_SOCKET),NULL,NULL);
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
    intr(0x21,&r);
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

static char *addr_str(const struct ipx_addr *a) {
    static char tmp[24];

    sprintf(tmp,"%02X%02X%02X%02X:%02X%02X%02X%02X%02X%02X",
        a->net[0],a->net[1],a->net[2],a->net[3],
        a->node[0],a->node[1],a->node[2],a->node[3],a->node[4],a->node[5]);
    return tmp;
}

/* call with the input line erased */
static void print_message(const struct ipx_addr *from,const char *text,unsigned int len) {
    con_str(addr_str(from));
    con_str(": ");
    while (len-- > 0) con_char(text_char(*text++));
    con_str("\r\n");
}

/*------------------------------------------------------------------------------------------------*/

static int net_is_zero(const struct ipx_addr *a) {
    return (a->net[0] | a->net[1] | a->net[2] | a->net[3]) == 0;
}

/* network 0 means "this network", it is used as long as the real number is not known (no server or router) */
static int same_addr(const struct ipx_addr *a,const struct ipx_addr *b) {
    if (memcmp(a->node,b->node,6)) return 0;
    return net_is_zero(a) || net_is_zero(b) || !memcmp(a->net,b->net,4);
}

/* NNNNNNNN:AABBCCDDEEFF (network and node) or AABBCCDDEEFF (node on this network).
 * Separators can be anywhere, AA:BB:CC:DD:EE:FF is fine too. */
static int parse_addr(struct ipx_addr *a,const char *s) {
    uint8_t digits[20];
    unsigned int n = 0,i;
    uint8_t *d;

    for (;*s != 0;s++) {
        const int c = toupper((unsigned char)(*s));

        if (c == ':' || c == '-' || c == '.') continue;
        if (!isxdigit(c) || n >= 20) return 0;
        digits[n++] = (uint8_t)(c >= 'A' ? (c + 10 - 'A') : (c - '0'));
    }

    memset(a,0,sizeof(*a));
    if (n == 20) d = a->net;
    else if (n == 12) d = a->node;
    else return 0;

    for (i=0;i < n;i += 2) *d++ = (uint8_t)((digits[i] << 4U) | digits[i+1]);
    return 1;
}

static void chat_receive(void) {
    unsigned int i,len;

    for (i=0;i < LISTEN_COUNT;i++) {
        const struct chat_packet *p = &rx_pkt[i];

        if (rx_ecb[i].in_use != 0) continue;

        len = be16(p->h.length);
        if (rx_ecb[i].completion == 0 && len > CHAT_OVERHEAD && len <= sizeof(*p) &&
            !memcmp(p->sig,CHAT_SIG,CHAT_SIG_LEN) &&
            !same_addr(&p->h.src,&my_addr) && /* some drivers let us hear our own broadcast */
            (!peer_only || same_addr(&p->h.src,&peer_addr))) {
            input_erase();
            print_message(&p->h.src,p->text,len - CHAT_OVERHEAD);
            input_draw();
        }

        ipx_listen(i);
    }
}

/* returns the completion code, 0 = sent */
static uint8_t chat_send(const char *text,unsigned int len) {
    uint16_t start;

    memset(&tx_pkt.h,0,sizeof(tx_pkt.h));
    tx_pkt.h.type = 4; /* packet exchange. IPX fills in the checksum, length, and source */
    tx_pkt.h.dst = peer_addr;
    tx_pkt.h.dst_socket = be16(CHAT_SOCKET);
    memcpy(tx_pkt.sig,CHAT_SIG,CHAT_SIG_LEN);
    memcpy(tx_pkt.text,text,len);

    memset(&tx_ecb,0,sizeof(tx_ecb));
    tx_ecb.socket = be16(CHAT_SOCKET);
    memcpy(tx_ecb.immediate,peer_immediate,6);
    tx_ecb.fragments = 1;
    tx_ecb.frag_ptr = (void far*)(&tx_pkt);
    tx_ecb.frag_len = CHAT_OVERHEAD + len;
    ipx_call(IPX_SEND,0,0,(void far*)(&tx_ecb),NULL);

    start = ipx_call(IPX_INTERVAL,0,0,NULL,NULL);
    while (tx_ecb.in_use != 0) {
        ipx_call(IPX_RELINQUISH,0,0,NULL,NULL);
        if ((uint16_t)(ipx_call(IPX_INTERVAL,0,0,NULL,NULL) - start) >= SEND_TIMEOUT) {
            ipx_cancel(&tx_ecb);
            return 0xFC; /* same as canceled */
        }
    }

    return tx_ecb.completion;
}

static void input_enter(void) {
    uint8_t err;

    if (input_len == 0) return;

    err = chat_send(input,input_len);
    input_erase();
    print_message(&my_addr,input,input_len);
    if (err != 0) {
        char tmp[48];

        sprintf(tmp,"* Not sent, IPX error %02Xh\r\n",err);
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
            ipx_call(IPX_RELINQUISH,0,0,NULL,NULL); /* nothing to do, some drivers need this to work */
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
    printf("IPXCHAT [address]\n");
    printf("Chat with everyone on the IPX network, or only with the IPX address given.\n");
    printf("\n");
    printf("  address     network and node NNNNNNNN:AABBCCDDEEFF, or\n");
    printf("              node only AABBCCDDEEFF, for this network\n");
    printf("\n");
    printf("Type a message and hit ENTER to send it. ESC exits the program.\n");
}

int main(int argc,char **argv) {
    unsigned int i;
    uint8_t err;

    if (argc > 2 || (argc == 2 && (argv[1][0] == '/' || argv[1][0] == '-'))) {
        help();
        return 1;
    }

    if (argc == 2) {
        if (!parse_addr(&peer_addr,argv[1])) {
            printf("Not a valid IPX address: %s\n\n",argv[1]);
            help();
            return 1;
        }
        peer_only = 1;
    }
    else {
        memset(peer_addr.node,0xFF,6);
    }

    probe_dos();

    if (!ipx_detect()) {
        printf("IPX is not installed\n");
        return 1;
    }

    ipx_call(IPX_GET_ADDRESS,0,0,(void far*)(&my_addr),NULL);
    if (net_is_zero(&peer_addr)) memcpy(peer_addr.net,my_addr.net,4);

    if (peer_only && same_addr(&peer_addr,&my_addr)) {
        printf("%s is the address of this computer\n",addr_str(&my_addr));
        return 1;
    }

    /* the node to send to is the router, if the address is on another network */
    tx_pkt.h.dst = peer_addr;
    tx_pkt.h.dst_socket = be16(CHAT_SOCKET);
    err = (uint8_t)ipx_call(IPX_LOCAL_TARGET,0,0,(void far*)(&tx_pkt.h.dst),(void far*)peer_immediate);
    if (err != 0) {
        printf("No route to %s\n",addr_str(&peer_addr));
        return 1;
    }

    printf("Your IPX address is %s\n",addr_str(&my_addr));
    if (peer_only) printf("Chat with %s only.",addr_str(&peer_addr));
    else printf("Chat with everyone on this network.");
    printf(" ENTER sends the message, ESC exits.\n\n");
    fflush(stdout);

    err = (uint8_t)ipx_call(IPX_OPEN_SOCKET,0/*close when the program ends*/,be16(CHAT_SOCKET),NULL,NULL);
    if (err != 0) {
        printf("Cannot open IPX socket %04Xh, error %02Xh%s\n",CHAT_SOCKET,err,
            err == 0xFF ? " (already open)" : (err == 0xFE ? " (too many open sockets)" : ""));
        return 1;
    }

    for (i=0;i < LISTEN_COUNT;i++) ipx_listen(i);
    chat_loop();
    chat_close();
    return 0;
}
