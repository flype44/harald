/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ag.h - the Audio Gateway of the Hands-Free Profile 1.10, as far as a
 * gateway without telephony goes: the Service Level Connection with a
 * hands-free device and the HF indicators it reports, the battery level
 * among them. Its platform sees it here.
 *
 * The gateway is portable: it makes no operating-system calls and
 * allocates nothing. It speaks AT commands on ports the platform opens
 * (RFCOMM, hfp/rfcomm.h): the platform tells it a port opened
 * (ag_open()), what arrives on it (ag_data()) and that it closed
 * (ag_closed()); it writes its answers through struct AgOps.write.
 *
 * Decided here:
 *
 * - Lines (HFP 5.1): a command ends at its CR; LF and leading blanks are
 *   dropped, "AT" is matched in either case, nothing is echoed, every
 *   result is framed by CR LF. A line longer than AG_LINE_MAX is dropped
 *   and answered ERROR. Every line is told to the platform (struct
 *   AgOps.line), with whether it was known.
 * - Features (HFP 4.2.1.1, 5.3): +BRSF gives only HF Indicators
 *   (AG_FEATURE_HF_INDICATORS); the HF's bit map is told to the platform.
 * - Indicators (HFP 4.2.1.3, 5.2; 3GPP TS 27.007 8.9): service, call,
 *   callsetup, callheld, signal, roam and battchg, in that order, with
 *   constant values: service, full signal and battery, no call, no call
 *   set up or held, not roaming. Nothing changes, so +CIEV is never sent.
 * - HF indicators (HFP 4.35; Assigned Numbers 6.10.1): only the battery
 *   level (AG_INDICATOR_BATTERY), enabled. A value of 0 to
 *   AG_BATTERY_MAX is acknowledged and told to the platform; any other
 *   value, or another indicator, is answered ERROR.
 * - Apple's battery report (Apple's Accessory Design Guidelines 31.1,
 *   32.1), which hands-free devices send whatever +BRSF says: AT+XAPL is
 *   answered +XAPL=iPhone with the features of the device we take (battery
 *   reporting, dock state); AT+IPHONEACCEV's battery level, 0 to
 *   AG_VENDOR_BATTERY_MAX, is told to the platform as a percentage, rounded
 *   to the nearest; other keys are acknowledged. A level out of range, or a
 *   report that does not read, is answered ERROR.
 * - The connection is established at AT+CMER when one of the two sides
 *   has no HF indicators, and at the answer to AT+BIND? otherwise
 *   (4.2.1.5).
 * - Acknowledged and otherwise ignored: AT+BIA, +NREC, +VGS, +VGM, +CMEE,
 *   +CLIP, +CCWA, +BAC, +COPS=, +BIND=; +CLCC and +CNUM list nothing.
 *   Every other command (dialling, answering, hanging up, voice
 *   recognition, vendors' commands) is answered ERROR.
 *
 * Not implemented: calls and audio connections, three-way calling, codec
 * negotiation, in-band ringing, +CIEV, the vendors' other commands (Siri,
 * noise reduction).
 */

#ifndef HARALD_HFP_AG_H
#define HARALD_HFP_AG_H

#include <exec/types.h>

struct Ag;

#define AG_PORTS 2u               /* ports served at once */
#define AG_LINE_MAX 160u          /* the longest command line taken */
#define AG_RECORD_MAX 96u         /* room for the service record, in octets */
#define AG_SERVER_CHANNEL 1u      /* our RFCOMM server channel */
#define AG_VERSION 0x0109u        /* the profile version the record gives: the value of HFP 1.10's Table 6.5 */
#define AG_BATTERY_MAX 100u       /* the highest battery level (Assigned Numbers 6.10.1) */
#define AG_VENDOR_BATTERY_MAX 9u  /* the highest battery level of AT+IPHONEACCEV (Apple 32.1) */
#define AG_VENDOR_PAIRS_MAX 8u    /* the most key/value pairs of AT+IPHONEACCEV taken */

/* The UUIDs of the profile (Assigned Numbers 5.1.15). */
enum AgUuid : UWORD
{
    AG_UUID_HANDS_FREE = 0x111E,    /* Hands-Free: the HF's service class, and the profile */
    AG_UUID_GATEWAY = 0x111F,       /* AG Hands-Free: ours */
    AG_UUID_GENERIC_AUDIO = 0x1203, /* Generic Audio */
};

/* The bits of the HF's features in AT+BRSF (HFP 5.3) that are named in the log. */
enum AgHfFeature : ULONG
{
    AG_HF_FEATURE_INDICATORS = 1u << 8, /* HF Indicators */
};

/* Our features in +BRSF (HFP 5.3). */
enum AgFeature : ULONG
{
    AG_FEATURE_HF_INDICATORS = 1u << 10, /* HF Indicators */
};

/* The features of AT+XAPL that we take (Apple 31.1). */
enum AgVendorFeature : ULONG
{
    AG_VENDOR_FEATURE_BATTERY = 1u << 1, /* the accessory reports its battery level */
    AG_VENDOR_FEATURE_DOCK = 1u << 2,    /* it reports whether it is docked or powered */
};

/* The keys of AT+IPHONEACCEV (Apple 32.1). */
enum AgVendorKey : ULONG
{
    AG_VENDOR_KEY_BATTERY = 1, /* the battery level, 0 to 9 */
    AG_VENDOR_KEY_DOCK = 2,    /* 0 undocked, 1 docked */
};

/* The HF indicators (Assigned Numbers 6.10.1). */
enum AgIndicator : UWORD
{
    AG_INDICATOR_SAFETY = 0x0001,  /* Enhanced Safety */
    AG_INDICATOR_BATTERY = 0x0002, /* Remaining level of battery, 0 to 100 */
};

/* Where a port's Service Level Connection stands (HFP 4.2.1). */
enum AgState : UBYTE
{
    AG_STATE_FEATURES,      /* AT+BRSF is awaited */
    AG_STATE_INDICATORS,    /* the indicators are being asked, up to AT+CMER */
    AG_STATE_HF_INDICATORS, /* the HF indicators are being agreed */
    AG_STATE_ESTABLISHED,   /* the connection is established */
};

/* What the gateway tells the platform of a port (struct AgOps.notify). */
enum AgNotice : UBYTE
{
    AG_NOTICE_ESTABLISHED, /* the Service Level Connection is established */
    AG_NOTICE_ENDED,       /* the port closed after it was */
};

/* One port, ag_port(). */
struct AgPortInfo
{
    ULONG port;          /* the platform's number for it */
    ULONG device;        /* the device */
    ULONG features;      /* the HF's features, from AT+BRSF */
    UBYTE state;         /* enum AgState */
    UBYTE battery;       /* the battery level last told, in percent */
    BOOL  featuresKnown; /* features is valid */
    BOOL  batteryKnown;  /* battery is valid */
};

/*
 * What the gateway calls. Every function is called from inside ag_data(),
 * and must not call the gateway back.
 */
struct AgOps
{
    /* Write octets on a port. Returns FALSE when they cannot be sent. */
    BOOL (*write)(APTR context, ULONG port, const UBYTE *data, ULONG length);
    /* Something happened to a port: an enum AgNotice. */
    void (*notify)(APTR context, ULONG port, UBYTE notice);
    /* The HF told its features (AT+BRSF). */
    void (*features)(APTR context, ULONG port, ULONG features);
    /* The HF told an indicator's value (AT+BIEV): an enum AgIndicator. */
    void (*indicator)(APTR context, ULONG port, UWORD number, ULONG value);
    /* The HF told its battery level, in percent: by AT+BIEV or by Apple's AT+IPHONEACCEV. */
    void (*battery)(APTR context, ULONG port, UBYTE percent);
    /* A command line arrived, without its CR; known is FALSE for one answered ERROR. */
    void (*line)(APTR context, ULONG port, const char *line, BOOL known);
};

ULONG ag_size(void);
void ag_init(struct Ag *ag, const struct AgOps *ops, APTR context);
BOOL ag_open(struct Ag *ag, ULONG port, ULONG device);
void ag_closed(struct Ag *ag, ULONG port);
void ag_data(struct Ag *ag, ULONG port, const UBYTE *data, ULONG length);
BOOL ag_port(const struct Ag *ag, ULONG index, struct AgPortInfo *info);

ULONG ag_record(UBYTE *buffer, ULONG capacity, UBYTE server);
UBYTE ag_record_channel(const UBYTE *answer, ULONG length);

#endif /* HARALD_HFP_AG_H */
