/* SPDX-License-Identifier: MPL-2.0 */
/*
 * rfcomm_private.h - the map of the multiplexer.
 *
 *     rfcomm.c          sessions and ports, the platform's calls, the timers
 *     rfcomm_link.c     the frames of a session: SABM, UA, DM, DISC, UIH, and sending
 *     rfcomm_control.c  the control messages on DLCI 0: PN, MSC, RPN, RLS, Test, FCon, FCoff, NSC
 *     rfcomm_frame.c    the FCS, reading and building frames
 *
 * Frames are read and built in place: the core's reader (core/reader.h)
 * reads the control messages.
 */

#ifndef HARALD_HFP_RFCOMM_PRIVATE_H
#define HARALD_HFP_RFCOMM_PRIVATE_H

#include "core/reader.h"
#include "hfp/rfcomm.h"

#define RFCOMM_EA 0x01u               /* the extension bit: set in the last octet of a field (TS 07.10 5.2.1) */
#define RFCOMM_CR 0x02u               /* the command/response bit of an address or a message type */
#define RFCOMM_DLCI_SHIFT 2u          /* the DLCI sits above EA and C/R in the address */
#define RFCOMM_DLCI_MASK 0x3Fu        /* the DLCI, once shifted down */
#define RFCOMM_DIRECTION 0x01u        /* the direction bit: the low bit of a DLCI (RFCOMM 5.4) */
#define RFCOMM_SERVER_SHIFT 1u        /* the server channel sits above the direction bit */
#define RFCOMM_POLL 0x10u             /* the P/F bit of the control field */
#define RFCOMM_LENGTH_SHIFT 1u        /* the length sits above EA in a length octet */
#define RFCOMM_LENGTH_SHORT 0x7Fu     /* the longest length one octet holds */
#define RFCOMM_LENGTH_HIGH_SHIFT 7u   /* the second length octet holds the bits from 7 up */
#define RFCOMM_FCS_INITIAL 0xFFu      /* the FCS register at the start (TS 07.10 Annex B.3) */
#define RFCOMM_FCS_POLYNOMIAL 0xE0u   /* x^8 + x^2 + x + 1, its bits reversed */
#define RFCOMM_FCS_GOOD 0xCFu         /* the register after a frame and its own FCS (Annex B.3.2) */
#define RFCOMM_OCTET_BITS 8u          /* bits in an octet */
#define RFCOMM_UIH_COVERED 2u        /* the octets a UIH frame's FCS covers: address and control */
#define RFCOMM_HEADER_MAX 4u          /* address, control, two length octets */
#define RFCOMM_MESSAGE_HEADER 2u      /* a control message's type and length octets */
#define RFCOMM_MESSAGE_VALUES_MAX 64u /* the most values a control message sent has; a longer Test is not answered */
#define RFCOMM_CREDITS_MAX 255u       /* the most credits a port holds: what a credit octet counts */
#define RFCOMM_PN_SIZE 8u             /* the values of PN */
#define RFCOMM_RPN_SIZE 8u            /* the values of RPN with its settings */
#define RFCOMM_MSC_SIZE 2u            /* the values of MSC without a break octet */
#define RFCOMM_RLS_SIZE 2u            /* the values of RLS */
#define RFCOMM_CL_SHIFT 4u            /* the convergence layer field sits in the high nibble of PN's second octet */
#define RFCOMM_CL_CREDITS 0xFu        /* a PN request: credit-based flow control is offered (RFCOMM 5.5.3) */
#define RFCOMM_CL_CREDITS_TAKEN 0xEu  /* its response: it is taken */
#define RFCOMM_K_MASK 0x07u           /* PN's K: the initial credits */
#define RFCOMM_PRIORITY_STEP 0x07u    /* a DLCI's default priority: the top of its group of eight (TS 07.10 5.6) */
#define RFCOMM_PRIORITY_MAX 61u       /* the highest priority */
#define RFCOMM_FRAME_SIZE_DEFAULT 127u /* N1 without PN (RFCOMM 5.3) */
#define RFCOMM_CREDITS_GIVEN 7u       /* the credits the device is topped up to */

#define RFCOMM_SIGNALS_READY 0x8Du    /* MSC: EA, RTC, RTR and DV; FC clear (RFCOMM 6.5.3) */
#define RFCOMM_RPN_BAUD_9600 0x03u    /* RPN's default settings (TS 07.10 5.4.6.3.9): 9600 bit/s */
#define RFCOMM_RPN_FORMAT_8N1 0x03u   /* eight data bits, one stop bit, no parity */
#define RFCOMM_RPN_FLOW_NONE 0x00u    /* no flow control */
#define RFCOMM_RPN_XON 0x11u          /* DC1 */
#define RFCOMM_RPN_XOFF 0x13u         /* DC3 */
#define RFCOMM_RPN_MASK_ALL 0xFFu     /* every parameter, in both mask octets */

#define RFCOMM_SESSION_NONE 0xFFu     /* no session */

/* The control field without its P/F bit (TS 07.10 5.2.1.3, Table 2). */
enum RfcommControl : UBYTE
{
    RFCOMM_SABM = 0x2F, /* set asynchronous balanced mode: open */
    RFCOMM_UA = 0x63,   /* unnumbered acknowledgement */
    RFCOMM_DM = 0x0F,   /* disconnected mode: refused, or not open */
    RFCOMM_DISC = 0x43, /* disconnect */
    RFCOMM_UIH = 0xEF,  /* unnumbered information with header check */
};

/* The type of a control message without its EA and C/R bits (TS 07.10 5.4.6.3). */
enum RfcommType : UBYTE
{
    RFCOMM_TYPE_PN = 0x80,    /* DLC parameter negotiation */
    RFCOMM_TYPE_TEST = 0x20,  /* test */
    RFCOMM_TYPE_FCON = 0xA0,  /* flow control on */
    RFCOMM_TYPE_FCOFF = 0x60, /* flow control off */
    RFCOMM_TYPE_MSC = 0xE0,   /* modem status */
    RFCOMM_TYPE_NSC = 0x10,   /* non supported command response */
    RFCOMM_TYPE_RPN = 0x90,   /* remote port negotiation */
    RFCOMM_TYPE_RLS = 0x50,   /* remote line status */
};

#define RFCOMM_TYPE_MASK 0xFCu        /* the type of a message octet, without EA and C/R */

/* Where a session stands. */
enum RfcommSessionState : UBYTE
{
    RFCOMM_SESSION_FREE,       /* the slot is free */
    RFCOMM_SESSION_CONNECTING, /* our L2CAP channel is being opened */
    RFCOMM_SESSION_STARTING,   /* our SABM on DLCI 0 is sent */
    RFCOMM_SESSION_ACCEPTING,  /* the device's channel is open; its SABM on DLCI 0 is awaited */
    RFCOMM_SESSION_OPEN,       /* the multiplexer runs */
};

/* A session: the L2CAP channel to one device. */
struct RfcommSession
{
    ULONG device;      /* the device */
    ULONG channel;     /* the L2CAP channel */
    ULONG mtu;         /* the largest packet to send on it */
    ULONG deadline;    /* when the timer runs out */
    UBYTE state;       /* enum RfcommSessionState */
    BOOL  initiator;   /* we started it: the direction bit is 1 */
    BOOL  creditBased; /* credit-based flow control was agreed */
    BOOL  timed;       /* deadline is set */
    BOOL  full;        /* the channel had no room: wait for writable */
};

/* A port: one data link connection. */
struct RfcommPort
{
    ULONG device;      /* the device */
    ULONG frameSize;   /* N1 */
    ULONG deadline;    /* when the timer runs out */
    ULONG outLength;   /* octets waiting in outbox */
    UBYTE session;     /* its session's index */
    UBYTE dlci;        /* its DLCI, once its session is up */
    UBYTE server;      /* the server channel */
    UBYTE state;       /* enum RfcommPortState */
    UBYTE credits;     /* frames we may send */
    UBYTE granted;     /* frames the device may send */
    BOOL  used;        /* the slot is in use */
    BOOL  initiator;   /* we opened it */
    BOOL  timed;       /* deadline is set */
    UBYTE outbox[RFCOMM_OUTBOX]; /* what waits to be sent */
};

/* The multiplexer. */
struct Rfcomm
{
    const struct RfcommOps *ops;   /* the platform */
    APTR  context;                 /* its context */
    ULONG now;                     /* the time last told */
    UBYTE servers[RFCOMM_SERVERS]; /* the server channels served, 0 for a free slot */
    struct RfcommSession sessions[RFCOMM_SESSIONS]; /* the sessions */
    struct RfcommPort ports[RFCOMM_PORTS];          /* the ports */
};

/* A frame taken apart. */
struct RfcommFrame
{
    const UBYTE *info;   /* its information */
    ULONG length;        /* the information's length */
    UBYTE dlci;          /* the DLCI */
    UBYTE control;       /* enum RfcommControl */
    UBYTE credits;       /* the credit octet, 0 without one */
    BOOL  poll;          /* the P/F bit */
};

UBYTE rfcomm_fcs(const UBYTE *data, ULONG length);
BOOL rfcomm_frame_read(const UBYTE *data, ULONG length, BOOL creditBased, struct RfcommFrame *frame);
ULONG rfcomm_frame_build(UBYTE *out, UBYTE address, UBYTE control, const UBYTE *info, ULONG length, const UBYTE *credit);
UBYTE rfcomm_address(UBYTE dlci, BOOL cr);

void rfcomm_send_frame(struct Rfcomm *rfcomm, struct RfcommSession *session, UBYTE dlci, UBYTE control, BOOL command);
void rfcomm_send_message(struct Rfcomm *rfcomm, struct RfcommSession *session, UBYTE type, BOOL command,
                         const UBYTE *values, ULONG length);
void rfcomm_link_frame(struct Rfcomm *rfcomm, struct RfcommSession *session, const struct RfcommFrame *frame);
void rfcomm_flush(struct Rfcomm *rfcomm, struct RfcommPort *port);
void rfcomm_control(struct Rfcomm *rfcomm, struct RfcommSession *session, const UBYTE *data, ULONG length);

struct RfcommPort *rfcomm_port_of(struct Rfcomm *rfcomm, const struct RfcommSession *session, UBYTE dlci);
struct RfcommPort *rfcomm_port_new(struct Rfcomm *rfcomm, ULONG device, UBYTE server, BOOL initiator);
void rfcomm_port_end(struct Rfcomm *rfcomm, struct RfcommPort *port);
void rfcomm_port_opened(struct Rfcomm *rfcomm, struct RfcommPort *port);
void rfcomm_port_negotiate(struct Rfcomm *rfcomm, struct RfcommSession *session, struct RfcommPort *port);
void rfcomm_session_up(struct Rfcomm *rfcomm, struct RfcommSession *session);
void rfcomm_session_end(struct Rfcomm *rfcomm, struct RfcommSession *session, BOOL closeChannel);
ULONG rfcomm_port_number(const struct Rfcomm *rfcomm, const struct RfcommPort *port);
UBYTE rfcomm_session_index(const struct Rfcomm *rfcomm, const struct RfcommSession *session);
BOOL rfcomm_serves(const struct Rfcomm *rfcomm, UBYTE server);
ULONG rfcomm_frame_size(const struct RfcommSession *session);
void rfcomm_arm(const struct Rfcomm *rfcomm, ULONG *deadline, BOOL *timed, ULONG delay);

#endif /* HARALD_HFP_RFCOMM_PRIVATE_H */
