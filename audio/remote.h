/* SPDX-License-Identifier: MPL-2.0 */
/*
 * remote.h - the remote control of the audio service: AVCTP 1.4 on its
 * control channel and the part of AVRCP 1.6.3 that an A2DP source needs, as
 * its platform sees it.
 *
 * The remote is the portable part of the audio service's control side: the
 * AVCTP channel of up to REMOTE_DEVICES devices, the messages on it, the
 * volume of the device (we hold the controller's role for it), the buttons
 * it sends (we hold the target's role for them), and the service records
 * that make both known. It makes no operating-system calls and allocates
 * nothing: the platform gives it its memory (remote_size(), remote_init()),
 * tells it what the stack reports and the time, and takes what it wants done
 * (struct RemoteOps). One context runs a remote; nothing here locks. The
 * memory must not move once it is initialised.
 *
 * The platform with harald.library (libraries/harald.h):
 *
 *     at start       HaraldListen() on REMOTE_PSM_CONTROL with
 *                    REMOTE_SECURITY (never on the browsing channel's PSM);
 *                    the stack's SDP server is given remote_record_target()
 *                    and remote_record_controller() as two records
 *     the audio connection to a device is up   remote_audio_up()
 *     the audio connection ended   remote_release(): the connection stays,
 *                    so the channel is closed
 *     DEVICE_CHANGED, the device no longer connected   remote_gone()
 *     CHANNEL_OPEN with a listener  remote_channel_incoming(); a channel of
 *                    another PSM is closed there
 *     CHANNEL_OPEN without one      remote_channel_opened()
 *     CHANNEL_CLOSED                remote_channel_closed()
 *     CHANNEL_DATA                  remote_channel_data(), copied before it
 *                                   returns
 *     CHANNEL_WRITABLE              remote_channel_writable()
 *     the player starts, pauses or stops   remote_playback()
 *     the volume is moved on this side     remote_set_volume()
 *     after every wait              remote_time(); wait at most
 *                                   remote_wait() milliseconds
 *     at the end                    remote_stop()
 *
 * Volume is 0 to 127 as in AVRCP (6.13.1): 0 is 0 %, 127 is 100 %, the
 * platform maps it to its own scale. The device holds the volume. The
 * remote registers for its volume-changed event as soon as the channel is
 * open (struct RemoteOps.absolute says whether that worked: TRUE when the
 * device answered, FALSE when it refused, does not implement it or does
 * not answer, and then the platform scales the samples itself and
 * remote_set_volume() refuses), reports every volume the device tells
 * (struct RemoteOps.volume) and sets one on request.
 *
 * Buttons are the device's PASS THROUGH commands (AVRCP 4.4.1): every one
 * of enum RemoteOperation is accepted and reported as it goes down and up
 * (struct RemoteOps.button). Nothing is done with them here; the platform
 * wires them up.
 *
 * Decided here:
 *
 * - Records (AVRCP 8). A source that sets the sink's volume and receives
 *   its buttons publishes both roles. The target record (class 0x110C) has
 *   Supported Features 0x0001: Category 1, a player, which is what the
 *   buttons are for. The controller record (classes 0x110E and 0x110F, in
 *   that order) has 0x0002: Category 2, the amplifier whose volume we set;
 *   a sink that looks for the controller record before it offers absolute
 *   volume finds it. Both give the profile version 1.4 (0x0104), the first
 *   with absolute volume and the newest this remote implements: it has no
 *   browsing, no player application settings and no group navigation, so
 *   those bits are clear and there is no additional protocol descriptor
 *   list. AVRCP 8.2 asks for one when Category 1 is set; a device that
 *   wants to browse is answered at its first browsing command, which never
 *   comes without the channel. No service or provider name is given.
 * - The target answers GetCapabilities (the company ID of the Bluetooth
 *   SIG, 0x001958, and two events: playback status changed and track
 *   changed, the least AVRCP 6.4.1 expects), GetPlayStatus (position and
 *   length unknown, 0xFFFFFFFF, and the status remote_playback() gave),
 *   GetElementAttributes (a title of no length: the one attribute AVRCP 6.6.1
 *   demands, no track is selected) and RegisterNotification for those two
 *   events (the track-changed event never completes). Every other PDU is
 *   REJECTED with the error code 0x00, invalid command (6.15.1); an event
 *   not listed with 0x01; a PDU whose length is wrong with 0x02.
 *   Inform Displayable Character Set and Inform Battery Status are
 *   among them. A PDU the device fragments (AVRCP packet type other than
 *   0) is rejected the same way.
 * - UNIT INFO and SUBUNIT INFO are answered STABLE, the first with unit type
 *   Panel and the company ID 0xFFFFFF (AVRCP 4.2.1 allows it to a vendor
 *   without an IEEE number), the second with the Panel subunit, maximum
 *   subunit ID 0, and 0xFF for the other three entries. A SUBUNIT INFO page
 *   other than 0 is REJECTED. A command of a type the opcode does not take
 *   is REJECTED, an unknown opcode, a company ID other than the SIG's, an
 *   address that is not the one the command takes, and an operation ID
 *   that is not in enum RemoteOperation is NOT IMPLEMENTED, with the
 *   command's operands as far as one packet carries them.
 * - PASS THROUGH: the operations of enum RemoteOperation are ACCEPTED with
 *   the command's own operands, the press and the release alike, and the
 *   platform is told. A repeated press of the one held down tells it
 *   nothing; a press of another releases the first; a release of an
 *   operation not held is accepted and not reported; a press that is not
 *   released or repeated within REMOTE_PRESS_MS is released here (the AV/C
 *   panel's rule), and every one held when the channel closes. Group
 *   navigation (vendor unique operation 0x7E) is NOT IMPLEMENTED.
 * - AVCTP fragmentation: messages that arrive in fragments are reassembled
 *   up to REMOTE_FRAME_MAX octets of AV/C frame, which is the 512 octets
 *   AVRCP 29.1.2 allows, and checked as AVCTP 6.1.2 asks: the packet count,
 *   one message at a time, the same transaction label and kind, start and
 *   continue packets of equal length and an end packet no longer; what does
 *   not hold is dropped. A message the remote sends is always one packet:
 *   the largest is under REMOTE_SEND_MAX, the 48 octets every L2CAP channel
 *   carries, so none is fragmented; one the channel's MTU does not carry
 *   is not sent.
 * - A command whose profile ID is not 0x110E is answered at once with the
 *   three-octet header of AVCTP 7.2 and the IPID bit; so is the start
 *   packet of a fragmented one. A response with another profile ID is
 *   dropped; one with the IPID bit, to a command of ours, ends that
 *   command as a refusal.
 * - The channel (AVCTP 5.1, AVRCP 4.1.1). Either side may open it.
 *   remote_audio_up() says whether we made the audio connection: we then
 *   open it at once; otherwise the device is given REMOTE_DELAY_MS to open
 *   it first (so that both do not at the same moment) and we open it when
 *   it has not. One channel a device: a second, whoever opens it, is closed.
 *   When the device's channel arrives while ours is being opened both are
 *   closed (AVRCP 4.1.1) and each side tries again after a random time of
 *   REMOTE_RETRY_MIN_MS to REMOTE_RETRY_MAX_MS, the Central at once (the
 *   platform says which we are in remote_audio_up()). The random numbers
 *   come from the seed remote_init() was given: the platform should make it
 *   differ from the device's. A channel that arrives while ours is open
 *   is closed alone. A channel that did not open ends it: nothing is tried
 *   again here but the collision, the platform is told
 *   (REMOTE_NOTICE_FAILED).
 * - Our commands (the volume's registration and SetAbsoluteVolume) are
 *   given REMOTE_RESPONSE_MS. A device that does not answer within it, or
 *   refuses, or does not implement the command, or answers one of them
 *   with a PDU that is no answer, has no usable absolute volume on this
 *   channel: absolute() says FALSE and the remote asks no more until the
 *   channel is opened again. An INTERIM response to SetAbsoluteVolume is
 *   waited on for another REMOTE_RESPONSE_MS. Transaction labels are the
 *   next one in turn that no command still outstanding holds, the volume's
 *   registration holding its own until it completes.
 * - Memory: a device that cannot send (HARALD_ERROR_FULL) has what the
 *   remote sends kept, up to REMOTE_OUTBOX messages in order, and sent when
 *   remote_channel_writable() says so; a message beyond that is dropped.
 *
 * Not implemented: the browsing channel (a channel on its PSM is closed),
 * AVRCP's own continuation and fragmentation, the other events, the player
 * application settings, group navigation, vendor unique operations, cover
 * art.
 */

#ifndef HARALD_AUDIO_REMOTE_H
#define HARALD_AUDIO_REMOTE_H

#include <exec/types.h>

struct Remote;

#define REMOTE_DEVICES 4u                /* devices served at once */
#define REMOTE_CHANNEL_NONE 0u           /* no channel: HARALD_HANDLE_NONE */
#define REMOTE_WAIT_FOREVER 0xFFFFFFFFu  /* remote_wait(): nothing is timed */
#define REMOTE_VOLUME_MAX 127u           /* the largest volume: 100 % (AVRCP 6.13.1) */
#define REMOTE_FRAME_MAX 512u            /* the longest AV/C frame taken, reassembled, in octets (AVRCP 29.1.2) */
#define REMOTE_SEND_MAX 48u              /* the longest packet sent: the smallest MTU an L2CAP channel has */
#define REMOTE_OUTBOX 4u                 /* messages of a device kept while it cannot be sent to */
#define REMOTE_RECORD_MAX 64u            /* room for either service record, in octets */
#define REMOTE_DELAY_MS 2000u            /* how long a device that made the audio connection has to open the channel first; a working value */
#define REMOTE_RETRY_MIN_MS 100u         /* the shortest wait after both sides opened the channel (AVRCP 4.1.1) */
#define REMOTE_RETRY_MAX_MS 1000u        /* the longest */
#define REMOTE_RESPONSE_MS 3000u         /* how long a command of ours is waited for: three times T_MTP (AVRCP 15); a working value */
#define REMOTE_PRESS_MS 2000u            /* how long a button stays down without a release or a repeat (AV/C panel) */
#define REMOTE_COMPANY_ID 0x001958u      /* the Bluetooth SIG's company ID, which marks every AVRCP PDU (AVRCP 4.3.1) */
#define REMOTE_PROFILE_ID 0x110Eu        /* the profile ID of AVCTP messages: A/V Remote Control */
#define REMOTE_VERSION_AVRCP 0x0104u     /* the AVRCP version the records give: 1.4 */
#define REMOTE_VERSION_AVCTP 0x0104u     /* the AVCTP version the records give: 1.4 */
#define REMOTE_FEATURE_CATEGORY_1 0x0001u /* Supported Features: player or recorder */
#define REMOTE_FEATURE_CATEGORY_2 0x0002u /* Supported Features: monitor or amplifier */

/* The PSM of the control channel: AVCTP. */
enum RemotePsm : UWORD
{
    REMOTE_PSM_CONTROL = 0x0017, /* AVCTP control channel */
};

/*
 * What a channel needs of its connection: the numbers of enum
 * HaraldSecurity. The control channel asks for authentication and
 * encryption, and the platform listens with the same.
 */
enum RemoteSecurity : UBYTE
{
    REMOTE_SECURITY = 2, /* HARALD_SECURITY_MEDIUM */
};

/* What struct RemoteOps.send says. */
enum RemoteSend : UBYTE
{
    REMOTE_SEND_DONE,   /* handed on */
    REMOTE_SEND_FULL,   /* no room now (HARALD_ERROR_FULL): remote_channel_writable() follows */
    REMOTE_SEND_FAILED, /* refused for good */
};

/* What the remote tells the platform of a device (struct RemoteOps.notify). */
enum RemoteNotice : UBYTE
{
    REMOTE_NOTICE_READY,  /* the control channel is open: buttons and volume are served */
    REMOTE_NOTICE_ENDED,  /* it closed, after READY; every button held was released first */
    REMOTE_NOTICE_FAILED, /* a channel we opened did not come up, or was closed while it came up */
};

/* The operations of a PASS THROUGH command that are accepted (AVRCP 4.6.1, operation_id of AV/C Panel). */
enum RemoteOperation : UBYTE
{
    REMOTE_OPERATION_VOLUME_UP = 0x41,   /* volume up */
    REMOTE_OPERATION_VOLUME_DOWN = 0x42, /* volume down */
    REMOTE_OPERATION_MUTE = 0x43,        /* mute */
    REMOTE_OPERATION_PLAY = 0x44,        /* play */
    REMOTE_OPERATION_STOP = 0x45,        /* stop */
    REMOTE_OPERATION_PAUSE = 0x46,       /* pause */
    REMOTE_OPERATION_REWIND = 0x48,      /* rewind */
    REMOTE_OPERATION_FAST_FORWARD = 0x49, /* fast forward */
    REMOTE_OPERATION_FORWARD = 0x4B,     /* forward: the next track */
    REMOTE_OPERATION_BACKWARD = 0x4C,    /* backward: the previous track */
};

/* What the player is doing, remote_playback() (AVRCP 6.7.2, PlayStatus). */
enum RemotePlayback : UBYTE
{
    REMOTE_PLAYBACK_STOPPED = 0x00, /* stopped */
    REMOTE_PLAYBACK_PLAYING = 0x01, /* playing */
    REMOTE_PLAYBACK_PAUSED = 0x02,  /* paused */
};

/* Where a device's control channel stands, remote_device(). */
enum RemoteState : UBYTE
{
    REMOTE_STATE_WAITING, /* known; no channel is open or opening */
    REMOTE_STATE_OPENING, /* we are opening it */
    REMOTE_STATE_OPEN,    /* it carries messages */
};

/* Where a device's absolute volume stands, remote_device(). */
enum RemoteVolumeState : UBYTE
{
    REMOTE_VOLUME_IDLE,        /* no channel, or nothing asked yet */
    REMOTE_VOLUME_TRYING,      /* the registration is made; no answer yet */
    REMOTE_VOLUME_ACTIVE,      /* the device answered: its volume is followed and can be set */
    REMOTE_VOLUME_UNSUPPORTED, /* it refused, does not implement it, or does not answer: the platform scales */
};

/* One device, remote_device(). */
struct RemoteDeviceInfo
{
    ULONG device;   /* the platform's name for it */
    ULONG channel;  /* its control channel, REMOTE_CHANNEL_NONE for none */
    ULONG mtu;      /* the largest packet to send on it; 0 without a channel */
    UBYTE state;    /* enum RemoteState */
    UBYTE volume;   /* enum RemoteVolumeState */
    UBYTE level;    /* the volume last known, 0 to REMOTE_VOLUME_MAX; 0 while unknown */
    UBYTE held;     /* the operation held down, 0 for none */
};

/*
 * What the remote calls. A device is named by the platform's number for it
 * (a HaraldHandle), a channel by the one open() or
 * remote_channel_incoming() gave. Every function is called from inside one
 * of the remote's own functions, and must not call the remote back.
 */
struct RemoteOps
{
    /* Open a control channel to the device (HaraldOpenChannel()). Returns
     * the channel, REMOTE_CHANNEL_NONE when it cannot be opened;
     * remote_channel_opened() or remote_channel_closed() follows. */
    ULONG (*open)(APTR context, ULONG device, UWORD psm, UBYTE security);
    /* Close a channel, open or opening (HaraldCloseChannel()). The remote
     * forgets it at once: no remote_channel_closed() is wanted for it, and
     * one that comes is ignored. */
    void (*close)(APTR context, ULONG channel);
    /* Send one message on a channel (HaraldSend()). Returns an enum RemoteSend. */
    UBYTE (*send)(APTR context, ULONG channel, const UBYTE *data, ULONG length);
    /* Something happened to a device's channel: an enum RemoteNotice. */
    void (*notify)(APTR context, ULONG device, UBYTE notice);
    /* A button of the device went down or up: an enum RemoteOperation. */
    void (*button)(APTR context, ULONG device, UBYTE operation, BOOL down);
    /* The device's volume is now this, 0 to REMOTE_VOLUME_MAX: it said so,
     * or it set another than the one asked for. Not told for the volume the
     * platform set and the device took as it was. */
    void (*volume)(APTR context, ULONG device, UBYTE volume);
    /* Whether the device's volume is the remote's to set (TRUE, with the
     * volume call that follows for its current value) or the platform's own
     * samples are (FALSE). Told once a channel, and again when it turns out
     * not to work after all. */
    void (*absolute)(APTR context, ULONG device, BOOL supported);
};

ULONG remote_size(void);
void remote_init(struct Remote *remote, const struct RemoteOps *ops, APTR context, ULONG now, ULONG seed);
void remote_stop(struct Remote *remote);

BOOL remote_audio_up(struct Remote *remote, ULONG device, BOOL initiated, BOOL central);
void remote_release(struct Remote *remote, ULONG device);
void remote_gone(struct Remote *remote, ULONG device);

void remote_channel_opened(struct Remote *remote, ULONG channel, ULONG mtu);
void remote_channel_incoming(struct Remote *remote, ULONG device, UWORD psm, ULONG channel, ULONG mtu);
void remote_channel_closed(struct Remote *remote, ULONG channel);
void remote_channel_data(struct Remote *remote, ULONG channel, const UBYTE *data, ULONG length);
void remote_channel_writable(struct Remote *remote, ULONG channel);

BOOL remote_set_volume(struct Remote *remote, ULONG device, UBYTE volume);
void remote_playback(struct Remote *remote, UBYTE status);

void remote_time(struct Remote *remote, ULONG now);
ULONG remote_wait(const struct Remote *remote);

BOOL remote_device(const struct Remote *remote, ULONG index, struct RemoteDeviceInfo *info);

ULONG remote_record_target(UBYTE *buffer, ULONG capacity);
ULONG remote_record_controller(UBYTE *buffer, ULONG capacity);

#endif /* HARALD_AUDIO_REMOTE_H */
