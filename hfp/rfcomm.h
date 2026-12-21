/* SPDX-License-Identifier: MPL-2.0 */
/*
 * rfcomm.h - RFCOMM 1.2 (the TS 07.10 multiplexer on an L2CAP channel) as
 * its platform sees it: one session a device, data link connections (ports)
 * on it, opened by either side.
 *
 * The multiplexer is portable: it makes no operating-system calls and
 * allocates nothing. The platform gives it its memory (rfcomm_size(),
 * rfcomm_init()), tells it what the stack reports and the time, and takes
 * what it wants done (struct RfcommOps). One context runs it; nothing here
 * locks. The memory must not move once it is initialised.
 *
 * The platform with harald.library (libraries/harald.h):
 *
 *     at start       HaraldListen() on RFCOMM_PSM with RFCOMM_SECURITY;
 *                    rfcomm_serve() for each local server channel
 *     open a port to a device's server channel   rfcomm_connect()
 *     close it                      rfcomm_disconnect()
 *     DEVICE_CHANGED, the device no longer connected   rfcomm_gone()
 *     CHANNEL_OPEN with a listener  rfcomm_channel_incoming()
 *     CHANNEL_OPEN without one      rfcomm_channel_opened()
 *     CHANNEL_CLOSED                rfcomm_channel_closed()
 *     CHANNEL_DATA                  rfcomm_channel_data(), copied before it
 *                                   returns
 *     CHANNEL_WRITABLE              rfcomm_channel_writable()
 *     after every wait              rfcomm_time(); wait at most
 *                                   rfcomm_wait() milliseconds
 *     at the end                    rfcomm_stop()
 *
 * Decided here:
 *
 * - Frames (RFCOMM 4, 5.1; TS 07.10 5.2, 5.3): the basic option without
 *   its flags, one frame an L2CAP packet; SABM, UA, DM, DISC and UIH. The
 *   FCS is TS 07.10's (5.2.1.6, Annex B) over address and control for UIH,
 *   and over address, control and length for the others. A frame whose FCS
 *   is wrong, or that is cut short, is dropped.
 * - A session (RFCOMM 5.2): one a device. The one that opens the L2CAP
 *   channel starts the multiplexer with SABM on DLCI 0 and has the
 *   direction bit 1. A device's channel that arrives while ours is being
 *   opened is closed (RFCOMM 5.2.1 leaves it to us). When the last port of a
 *   session closes on this side, its L2CAP channel is closed (5.2.2).
 * - Parameters (RFCOMM 5.5.3, 6.5): PN before every port we open, with
 *   credit-based flow control offered, RFCOMM_CREDITS_INITIAL credits and a
 *   frame size of RFCOMM_FRAME_SIZE or what the MTU carries; a PN of the
 *   device is answered alike, with the smaller frame size. Without credit
 *   flow control agreed the port runs without credit octets.
 * - Credits: nothing is sent on a port without one; the device is given
 *   credits back when it has RFCOMM_CREDITS_LOW or fewer left, on the next
 *   frame sent or on an empty one.
 * - Modem status (TS 07.10 5.4.6.3.7): each side sends MSC once a port is
 *   open; ours says ready (RTC, RTR, DV) and the device's is answered with
 *   its own values. Data is taken before the exchange ends.
 * - The other control messages: RPN, RLS and Test are answered with the
 *   values they came with (RPN with defaults when it asks), FCon and FCoff
 *   are answered and change nothing (credits are used), anything else
 *   gets NSC (RFCOMM 4.3).
 * - Timers (RFCOMM 5.3): RFCOMM_T1_MS for the multiplexer's SABM,
 *   RFCOMM_T2_MS for PN, RFCOMM_T1_DLC_MS for a port's SABM. A timeout
 *   ends the session; its ports fail.
 * - Memory: what a port cannot send yet (no credit, or no room on the
 *   channel) is kept, up to RFCOMM_OUTBOX octets; rfcomm_write() refuses
 *   more.
 *
 * Not implemented: UI frames, the advanced option, CLD, PSC, SNC, the
 * port settings of RPN (they are echoed), break signals.
 */

#ifndef HARALD_HFP_RFCOMM_H
#define HARALD_HFP_RFCOMM_H

#include <exec/types.h>

struct Rfcomm;

#define RFCOMM_SESSIONS 2u            /* devices served at once */
#define RFCOMM_PORTS 4u               /* ports over all sessions */
#define RFCOMM_SERVERS 2u             /* local server channels */
#define RFCOMM_PORT_NONE 0u           /* no port */
#define RFCOMM_CHANNEL_NONE 0u        /* no L2CAP channel: HARALD_HANDLE_NONE */
#define RFCOMM_SERVER_MAX 30u         /* the highest server channel (RFCOMM 5.4) */
#define RFCOMM_WAIT_FOREVER 0xFFFFFFFFu /* rfcomm_wait(): nothing is timed */
#define RFCOMM_T1_MS 20000u           /* SABM on DLCI 0: the recommended T1 (RFCOMM 5.3) */
#define RFCOMM_T1_DLC_MS 60000u       /* SABM on a port: the least T1 allows (RFCOMM 5.3 note) */
#define RFCOMM_T2_MS 20000u           /* a command on DLCI 0: the recommended T2 */
#define RFCOMM_FRAME_SIZE 256u        /* the frame size (N1) offered and taken at most */
#define RFCOMM_FRAME_OVERHEAD 6u      /* address, control, two length octets, a credit octet, FCS */
#define RFCOMM_CREDITS_INITIAL 7u     /* the credits given in PN: the most its three bits hold */
#define RFCOMM_CREDITS_LOW 2u         /* the device is given credits back when it has this few */
#define RFCOMM_OUTBOX 512u            /* octets kept a port while it cannot send */

/* The PSM of RFCOMM (Assigned Numbers). */
enum RfcommPsm : UWORD
{
    RFCOMM_PSM = 0x0003, /* RFCOMM */
};

/* What the channel needs of its connection: enum HaraldSecurity's numbers. */
enum RfcommSecurity : UBYTE
{
    RFCOMM_SECURITY = 2, /* HARALD_SECURITY_MEDIUM: authentication and encryption */
};

/* What struct RfcommOps.send says. */
enum RfcommSend : UBYTE
{
    RFCOMM_SEND_DONE,   /* handed on */
    RFCOMM_SEND_FULL,   /* no room now: rfcomm_channel_writable() follows */
    RFCOMM_SEND_FAILED, /* refused for good */
};

/* What the multiplexer tells the platform of a port (struct RfcommOps.notify). */
enum RfcommNotice : UBYTE
{
    RFCOMM_NOTICE_OPEN,   /* the port carries data */
    RFCOMM_NOTICE_CLOSED, /* it closed, after OPEN */
    RFCOMM_NOTICE_FAILED, /* it never opened: refused, timed out, or its channel went */
};

/* Where a port stands, rfcomm_port(). */
enum RfcommPortState : UBYTE
{
    RFCOMM_PORT_WAITING,     /* its session is not up yet */
    RFCOMM_PORT_NEGOTIATING, /* PN is sent; no answer yet */
    RFCOMM_PORT_CONNECTING,  /* SABM is sent; no answer yet */
    RFCOMM_PORT_OPEN,        /* it carries data */
};

/* One port, rfcomm_port(). */
struct RfcommPortInfo
{
    ULONG port;        /* its number */
    ULONG device;      /* the device */
    ULONG frameSize;   /* N1: the most data a frame carries */
    UBYTE state;       /* enum RfcommPortState */
    UBYTE dlci;        /* its DLCI, 0 while its session is not up */
    UBYTE server;      /* the server channel: the device's when we opened it, ours when the device did */
    UBYTE credits;     /* frames we may send */
    UBYTE granted;     /* frames the device may send */
    BOOL  initiator;   /* we opened it */
    BOOL  creditBased; /* credit-based flow control is in use */
};

/*
 * What the multiplexer calls. A device is named by the platform's number
 * for it (a HaraldHandle), a channel by the one open() or
 * rfcomm_channel_incoming() gave. Every function is called from inside one
 * of the multiplexer's own, and must not call it back but rfcomm_write()
 * from data().
 */
struct RfcommOps
{
    /* Open an L2CAP channel to the device. Returns it, RFCOMM_CHANNEL_NONE
     * when it cannot be opened; rfcomm_channel_opened() or
     * rfcomm_channel_closed() follows. */
    ULONG (*open)(APTR context, ULONG device, UWORD psm, UBYTE security);
    /* Close a channel, open or opening. It is forgotten at once. */
    void (*close)(APTR context, ULONG channel);
    /* Send one frame on a channel. Returns an enum RfcommSend. */
    UBYTE (*send)(APTR context, ULONG channel, const UBYTE *data, ULONG length);
    /* Something happened to a port: an enum RfcommNotice. */
    void (*notify)(APTR context, ULONG device, ULONG port, UBYTE server, UBYTE notice);
    /* Data arrived on an open port. */
    void (*data)(APTR context, ULONG port, const UBYTE *data, ULONG length);
};

ULONG rfcomm_size(void);
void rfcomm_init(struct Rfcomm *rfcomm, const struct RfcommOps *ops, APTR context, ULONG now);
void rfcomm_stop(struct Rfcomm *rfcomm);

BOOL rfcomm_serve(struct Rfcomm *rfcomm, UBYTE server);
ULONG rfcomm_connect(struct Rfcomm *rfcomm, ULONG device, UBYTE server);
void rfcomm_disconnect(struct Rfcomm *rfcomm, ULONG port);
BOOL rfcomm_write(struct Rfcomm *rfcomm, ULONG port, const UBYTE *data, ULONG length);
BOOL rfcomm_session(const struct Rfcomm *rfcomm, ULONG device);
void rfcomm_gone(struct Rfcomm *rfcomm, ULONG device);

void rfcomm_channel_opened(struct Rfcomm *rfcomm, ULONG channel, ULONG mtu);
void rfcomm_channel_incoming(struct Rfcomm *rfcomm, ULONG device, UWORD psm, ULONG channel, ULONG mtu);
void rfcomm_channel_closed(struct Rfcomm *rfcomm, ULONG channel);
void rfcomm_channel_data(struct Rfcomm *rfcomm, ULONG channel, const UBYTE *data, ULONG length);
void rfcomm_channel_writable(struct Rfcomm *rfcomm, ULONG channel);

void rfcomm_time(struct Rfcomm *rfcomm, ULONG now);
ULONG rfcomm_wait(const struct Rfcomm *rfcomm);

BOOL rfcomm_port(const struct Rfcomm *rfcomm, ULONG index, struct RfcommPortInfo *info);

#endif /* HARALD_HFP_RFCOMM_H */
