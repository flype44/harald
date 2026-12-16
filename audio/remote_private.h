/* SPDX-License-Identifier: MPL-2.0 */
/*
 * remote_private.h - the map of the remote control.
 *
 *     remote.c         the device table, the channel's life, the timers
 *     remote_avctp.c   AVCTP: packets, reassembly, the profile ID, the outbox
 *     remote_target.c  what the device sends us: AV/C commands, PASS THROUGH, the AVRCP PDUs of a target
 *     remote_volume.c  what we send the device: the volume's registration and SetAbsoluteVolume
 *     remote_record.c  the two service records
 *     remote_wire.c    the writer that frames are built with, and small helpers
 *
 * Frames are read with the core's reader (core/reader.h) and built with the
 * writer of remote_wire.c, which both stop at the end of their buffer.
 */

#ifndef HARALD_AUDIO_REMOTE_PRIVATE_H
#define HARALD_AUDIO_REMOTE_PRIVATE_H

#include "audio/remote.h"
#include "core/reader.h"

#define AVCTP_LABEL_SHIFT 4u          /* the transaction label sits above the packet type in the header octet */
#define AVCTP_LABELS 16u              /* transaction labels: 4 bits */
#define AVCTP_TYPE_SHIFT 2u           /* the packet type sits above the C/R bit */
#define AVCTP_TYPE_MASK 0x03u         /* the packet type, once shifted down */
#define AVCTP_RESPONSE_BIT 0x02       /* C/R: the message is a response */
#define AVCTP_INVALID_BIT 0x01        /* IPID: the profile ID of the command was not registered */
#define AVCTP_HEADER_SIZE 3u          /* a single packet's header: octet, profile ID */
#define AVCTP_START_COUNT_MIN 2u      /* the fewest packets a fragmented message has (AVCTP 6.1.2) */

#define AVC_TYPE_MASK 0x0Fu           /* the ctype or response code of an AV/C frame's first octet */
#define AVC_HEADER_SIZE 3u            /* ctype, address, opcode */
#define AVC_ADDRESS_UNIT 0xFFu        /* subunit type Unit (0x1F), subunit ID Ignore (7) */
#define AVC_ADDRESS_PANEL 0x48u       /* subunit type Panel (9), subunit ID 0 */
#define AVC_PANEL_TYPE 0x48u          /* the Panel subunit type in the top five bits of an info octet, ID 0 below */
#define AVC_UNIT_INFO_OPERAND 0x07u   /* the first operand of UNIT INFO's response */
#define AVC_PAGE_SHIFT 4u             /* SUBUNIT INFO: the page sits above the extension code */
#define AVC_PAGE_MASK 0x07u           /* the page, once shifted down */
#define AVC_UNUSED 0xFFu              /* an unused octet of an info response */
#define AVC_COMPANY_NONE 0xFFFFFFu    /* the company ID of a unit without an IEEE number (AVRCP 4.2.1) */
#define AVC_STATE_RELEASE 0x80u       /* PASS THROUGH: the state flag, set for a release */
#define AVC_OPERATION_MASK 0x7Fu      /* PASS THROUGH: the operation ID */
#define AVC_PASS_OPERANDS 2u          /* PASS THROUGH's operands without data: operation ID, data length */

#define AVRCP_PDU_HEADER 4u           /* PDU ID, packet type, parameter length */
#define AVRCP_PACKET_TYPE_MASK 0x03u  /* the packet type in the PDU's second octet */
#define AVRCP_COMPANY_SIZE 3u         /* a company ID in octets */
#define AVRCP_NOTIFY_PARAMETERS 5u    /* RegisterNotification: the event ID and the playback interval */
#define AVRCP_UNKNOWN 0xFFFFFFFFu     /* a length or position that is not known (6.7.1) */
#define AVRCP_NO_TRACK_OCTETS 8u      /* the identifier of "no track selected": eight 0xFF (6.7.2) */
#define AVRCP_CHARSET_UTF8 0x006Au    /* the IANA MIBenum of UTF-8 */
#define AVRCP_ATTRIBUTE_SIZE 4u       /* an attribute ID in a request, in octets */
#define AVRCP_TITLE_ATTRIBUTE 0x01u   /* the attribute ID of the title (Appendix E) */
#define AVRCP_VOLUME_MASK 0x7Fu       /* an absolute volume: bit 7 is reserved (6.13.1) */

#define AVRCP_FRAME_MAX (REMOTE_SEND_MAX - AVCTP_HEADER_SIZE) /* the longest AV/C frame sent: one packet */
#define AVRCP_CAPABILITY_EVENTS_COUNT 2u /* events a target lists: playback status and track changed */

/* The packet type, the two bits above C/R (AVCTP 6.1). */
enum AvctpType : UBYTE
{
    AVCTP_SINGLE = 0,   /* the message is one packet */
    AVCTP_START = 1,    /* its first of several */
    AVCTP_CONTINUE = 2, /* one after the first, not the last */
    AVCTP_END = 3,      /* the last */
};

/* The command type of an AV/C command frame, and the response code of its answer (AV/C General). */
enum AvcCode : UBYTE
{
    AVC_CONTROL = 0x0,         /* command: do something */
    AVC_STATUS = 0x1,          /* command: tell the state */
    AVC_NOTIFY = 0x3,          /* command: tell when it changes */
    AVC_NOT_IMPLEMENTED = 0x8, /* response: the command is not implemented */
    AVC_ACCEPTED = 0x9,        /* response: done */
    AVC_REJECTED = 0xA,        /* response: refused */
    AVC_STABLE = 0xC,          /* response: the state, to a STATUS */
    AVC_CHANGED = 0xD,         /* response: it changed, to a NOTIFY */
    AVC_INTERIM = 0xF,         /* response: not final; the state now, to a NOTIFY */
};

/* The opcodes of an AV/C frame. */
enum AvcOpcode : UBYTE
{
    AVC_VENDOR_DEPENDENT = 0x00, /* a command of a vendor: AVRCP's PDUs, by company ID */
    AVC_UNIT_INFO = 0x30,        /* tell about the unit */
    AVC_SUBUNIT_INFO = 0x31,     /* tell about its subunits */
    AVC_PASS_THROUGH = 0x7C,     /* a user operation, for the Panel subunit */
};

/* The AVRCP PDUs the remote handles (AVRCP 4.5). */
enum AvrcpPdu : UBYTE
{
    AVRCP_GET_CAPABILITIES = 0x10,       /* STATUS */
    AVRCP_GET_ELEMENT_ATTRIBUTES = 0x20, /* STATUS */
    AVRCP_GET_PLAY_STATUS = 0x30,        /* STATUS */
    AVRCP_REGISTER_NOTIFICATION = 0x31,  /* NOTIFY */
    AVRCP_SET_ABSOLUTE_VOLUME = 0x50,    /* CONTROL */
};

/* GetCapabilities' capability IDs (AVRCP 6.4.1). */
enum AvrcpCapability : UBYTE
{
    AVRCP_CAPABILITY_COMPANY = 0x02, /* the company IDs */
    AVRCP_CAPABILITY_EVENTS = 0x03,  /* the events */
};

/* Notification events (AVRCP 27). */
enum AvrcpEvent : UBYTE
{
    AVRCP_EVENT_PLAYBACK_STATUS = 0x01, /* the playback status changed */
    AVRCP_EVENT_TRACK_CHANGED = 0x02,   /* the track changed */
    AVRCP_EVENT_VOLUME = 0x0D,          /* the volume changed on the target */
};

/* The error codes of a REJECTED response (AVRCP 6.15.3). */
enum AvrcpError : UBYTE
{
    AVRCP_ERROR_INVALID_COMMAND = 0x00,   /* a PDU that is not understood */
    AVRCP_ERROR_INVALID_PARAMETER = 0x01, /* an identifier that is not understood */
    AVRCP_ERROR_PARAMETER_CONTENT = 0x02, /* a parameter that is wrong or corrupted */
};

/* The timers of a device. */
enum RemoteTimer : UBYTE
{
    REMOTE_TIMER_OPEN,     /* the channel is to be opened: the device did not, or both did */
    REMOTE_TIMER_REGISTER, /* the answer to the volume's registration */
    REMOTE_TIMER_SET,      /* the answer to SetAbsoluteVolume */
    REMOTE_TIMER_PRESS,    /* the held button's release or repeat */
    REMOTE_TIMER_COUNT,    /* how many */
};

/* A frame being written, or a record. */
struct RemoteWriter
{
    UBYTE *data;     /* the buffer */
    ULONG  capacity; /* its size in octets */
    ULONG  length;   /* what is written */
    BOOL   failed;   /* a write did not fit */
};

/* One device. */
struct RemoteDevice
{
    ULONG id;                                 /* the platform's name for it */
    ULONG channel;                            /* the control channel, REMOTE_CHANNEL_NONE for none */
    ULONG mtu;                                /* the largest packet to send on it */
    ULONG deadline[REMOTE_TIMER_COUNT];       /* when each armed timer expires */
    ULONG assemblyPacket;                     /* the length of the start packet of the message being assembled */
    ULONG assemblyLength;                     /* the octets of AV/C frame it has so far */
    ULONG outLength[REMOTE_OUTBOX];           /* the length of each message kept */
    UBYTE armed;                              /* the armed timers: bit enum RemoteTimer */
    UBYTE state;                              /* enum RemoteState */
    UBYTE volumeState;                        /* enum RemoteVolumeState */
    UBYTE level;                              /* the volume last known */
    UBYTE registerLabel;                      /* the label of the volume's registration, while it is outstanding */
    UBYTE setLabel;                           /* the label of SetAbsoluteVolume, while it is outstanding */
    UBYTE wanted;                             /* the volume to set when the one under way is answered */
    UBYTE nextLabel;                          /* the label last used for a command of ours */
    UBYTE playLabel;                          /* the label of the playback status registration */
    UBYTE trackLabel;                         /* the label of the track registration */
    UBYTE held;                               /* the operation held down, 0 for none */
    UBYTE assemblyLabel;                      /* the label of the message being assembled */
    UBYTE assemblyCount;                      /* the packets it will have */
    UBYTE assemblyReceived;                   /* the packets it has */
    UBYTE outHead;                            /* the oldest message kept */
    UBYTE outCount;                           /* how many are kept */
    BOOL  used;                               /* the slot holds a device */
    BOOL  central;                            /* we are the Central of the connection: we retry at once */
    BOOL  ready;                              /* READY was told and ENDED was not */
    BOOL  levelKnown;                         /* level is a volume the device has given or we set */
    BOOL  registerBusy;                       /* the registration is outstanding: its label is taken */
    BOOL  awaitInterim;                       /* it has not been answered yet */
    BOOL  setBusy;                            /* SetAbsoluteVolume is outstanding */
    BOOL  wantedPending;                      /* a volume waits for the one under way */
    BOOL  absoluteTold;                       /* absolute() was called in this channel */
    BOOL  absoluteValue;                      /* and what it said */
    BOOL  playRegistered;                     /* the device waits for the playback status to change */
    BOOL  trackRegistered;                    /* the device waits for the track to change */
    BOOL  assembling;                         /* a fragmented message is being assembled */
    BOOL  assemblyResponse;                   /* it is a response */
    UBYTE assembly[REMOTE_FRAME_MAX];         /* its AV/C frame so far */
    UBYTE out[REMOTE_OUTBOX][REMOTE_SEND_MAX]; /* the messages kept, in a ring */
};

/* The remote. */
struct Remote
{
    const struct RemoteOps *ops;                /* what it calls */
    APTR   context;                             /* the argument of those calls */
    ULONG  now;                                 /* the time last told */
    ULONG  random;                              /* the state of the random numbers of the retry time */
    UBYTE  playback;                            /* enum RemotePlayback */
    struct RemoteDevice devices[REMOTE_DEVICES]; /* the devices */
};

/* An AV/C command from the device, taken apart. */
struct RemoteCommand
{
    const UBYTE *frame;     /* the whole frame */
    ULONG        length;    /* its length in octets */
    struct Reader operands; /* what follows the three header octets */
    UBYTE        label;     /* its AVCTP transaction label */
    UBYTE        type;      /* its ctype: enum AvcCode */
    UBYTE        address;   /* its subunit type and ID */
    UBYTE        opcode;    /* enum AvcOpcode */
};

/* remote.c */
struct RemoteDevice *remote_find(struct Remote *remote, ULONG device);
void remote_arm(struct Remote *remote, struct RemoteDevice *device, UBYTE timer, ULONG delay);
void remote_disarm(struct RemoteDevice *device, UBYTE timer);

/* remote_avctp.c */
void remote_avctp_receive(struct Remote *remote, struct RemoteDevice *device, const UBYTE *data, ULONG length);
BOOL remote_avctp_send(struct Remote *remote, struct RemoteDevice *device, UBYTE label, BOOL response,
                       const UBYTE *frame, ULONG length);
void remote_avctp_flush(struct Remote *remote, struct RemoteDevice *device);
void remote_avctp_reset(struct RemoteDevice *device);

/* remote_target.c */
void remote_target_command(struct Remote *remote, struct RemoteDevice *device, UBYTE label, const UBYTE *frame,
                           ULONG length);
void remote_target_release(struct Remote *remote, struct RemoteDevice *device);
void remote_target_reset(struct RemoteDevice *device);

/* remote_volume.c */
void remote_volume_start(struct Remote *remote, struct RemoteDevice *device);
void remote_volume_reset(struct RemoteDevice *device);
void remote_volume_response(struct Remote *remote, struct RemoteDevice *device, UBYTE label, const UBYTE *frame,
                            ULONG length);
void remote_volume_timeout(struct Remote *remote, struct RemoteDevice *device);

/* remote_wire.c */
void remote_clear(APTR memory, ULONG length);
void remote_copy(UBYTE *to, const UBYTE *from, ULONG length);
void remote_writer_init(struct RemoteWriter *writer, UBYTE *data, ULONG capacity);
void remote_put_u8(struct RemoteWriter *writer, UBYTE value);
void remote_put_be16(struct RemoteWriter *writer, UWORD value);
void remote_put_be24(struct RemoteWriter *writer, ULONG value);
void remote_put_be32(struct RemoteWriter *writer, ULONG value);
void remote_put_bytes(struct RemoteWriter *writer, const UBYTE *data, ULONG length);
ULONG remote_read_be24(struct Reader *reader);

#endif /* HARALD_AUDIO_REMOTE_PRIVATE_H */
