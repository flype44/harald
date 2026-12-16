/* SPDX-License-Identifier: MPL-2.0 */
/*
 * host_private.h - the map of the HID host.
 *
 *     host.c      the device table, what the platform tells of a device, the time
 *     session.c   the HID protocol: the two channels, their messages, the lights
 *     record.c    reading a device's HID service record
 *     cache.c     the blocks kept with a device's bond, BR/EDR and LE
 *     gatt.c      an LE device: HID over GATT, its HID Service and its reports
 *     input.c     input reports into events, and the report that sets the lights
 *
 * input.c knows nothing of channels, of GATT or of the HID protocol's
 * messages: it is given a report's ID and data, and builds a report as it
 * is transferred. session.c and gatt.c frame them, each its own way.
 */

#ifndef HARALD_HID_HOST_PRIVATE_H
#define HARALD_HID_HOST_PRIVATE_H

#include <hid/parser.h>
#include <hid/usages.h>

#include "hid/host.h"

#define HID_KEY_COUNT 256u                         /* the usage IDs of the Keyboard/Keypad page that are followed */
#define HID_OCTET_BITS 8u                          /* bits in an octet */
#define HID_KEY_OCTETS (HID_KEY_COUNT / HID_OCTET_BITS) /* a bitmap of the keys */
#define HID_LED_COUNT 5u                           /* the lights of enum HidHostLed */
#define HID_CACHE_OVERHEAD 12u                     /* a block's header and checksum */
#define HID_WORK_SIZE (HID_CACHE_OVERHEAD + HID_HOST_DESCRIPTOR_MAX) /* a block with the longest descriptor */
#define HID_OUTPUT_MAX 64u                         /* the longest output report built, with its ID */
#define HID_PARSER_VERSION_DEFAULT 0x0100u         /* HIDParserVersion of a record without one */
#define HID_CACHE_LE_OVERHEAD 16u                  /* an LE block's header and checksum */
#define HID_CACHE_LE_ENTRY 7u                      /* one Report characteristic in an LE block */

/* The two channels of a device. */
enum HidChannelKind : UBYTE
{
    HID_CHANNEL_CONTROL,   /* PSM 0x0011 */
    HID_CHANNEL_INTERRUPT, /* PSM 0x0013 */
    HID_CHANNEL_COUNT,     /* how many */
};

/* A channel's state. */
enum HidChannelState : UBYTE
{
    HID_CHANNEL_ABSENT,  /* none */
    HID_CHANNEL_OPENING, /* the host asked for it */
    HID_CHANNEL_OPEN,    /* it carries messages */
};

/* What a device's timer waits for. */
enum HidTimer : UBYTE
{
    HID_TIMER_NONE,      /* nothing */
    HID_TIMER_GRACE,     /* the device to open its channels itself */
    HID_TIMER_HANDSHAKE, /* the answer to Set_Protocol */
};

/* One channel of a device. */
struct HidChannel
{
    ULONG id;    /* the platform's name for it */
    ULONG mtu;   /* the largest message to send on it */
    UBYTE state; /* enum HidChannelState */
    BOOL  ours;  /* the host opened it, not the device */
};

/* What a service record says of a device, besides its descriptor. */
struct HidAttributes
{
    UWORD parserVersion; /* HIDParserVersion */
    UBYTE subclass;      /* HIDDeviceSubclass */
    UBYTE country;       /* HIDCountryCode */
    UBYTE flags;         /* enum HidHostFlag */
};

/* What a device holds down. */
struct HidInputState
{
    UBYTE keys[HID_KEY_OCTETS];              /* a bit a key, by usage ID */
    UWORD consumer[HID_HOST_CONSUMER_KEYS];  /* the consumer keys, by usage ID */
    ULONG consumerCount;                     /* how many of them */
    ULONG buttons;                           /* the mouse buttons */
};

/* What an LE device's GATT request under way is for. */
enum HidGattStep : UBYTE
{
    HID_GATT_IDLE,            /* nothing is under way */
    HID_GATT_SERVICES,        /* the HID Service is looked for */
    HID_GATT_CHARACTERISTICS, /* its characteristics */
    HID_GATT_INFORMATION,     /* HID Information is read */
    HID_GATT_DESCRIPTORS,     /* a Report characteristic's descriptors are looked for */
    HID_GATT_REFERENCE,       /* its Report Reference is read */
    HID_GATT_PROTOCOL,        /* Report Protocol is set */
    HID_GATT_CONFIGURE,       /* an Input Report's notifications are switched on */
    HID_GATT_MAP,             /* the Report Map is read */
    HID_GATT_CHECK,           /* a device started from its block: its notifications are switched on again */
    HID_GATT_LEDS,            /* the lights go to an Output Report */
    HID_GATT_STEPS,           /* how many */
};

/* A Report characteristic of an LE device. */
struct HidGattReport
{
    UWORD value;         /* its value's attribute handle */
    UWORD configuration; /* its Client Characteristic Configuration descriptor's, 0 for none */
    UWORD reference;     /* its Report Reference descriptor's while it is discovered, 0 for none */
    UWORD end;           /* the last handle of its definition while it is discovered */
    UBYTE properties;    /* its characteristic properties */
    UBYTE id;            /* its report ID, from its Report Reference */
    UBYTE kind;          /* its report type: enum HidReportKind, 0 while it is not known */
};

/* What the host knows of an LE device's HID Service, and where it stands with it. */
struct HidGatt
{
    ULONG request;            /* the request under way, HID_HOST_REQUEST_NONE for none */
    UWORD first;              /* the HID Service's first attribute handle */
    UWORD last;               /* its last */
    UWORD map;                /* the Report Map's value handle */
    UWORD information;        /* HID Information's, 0 for none */
    UWORD protocol;           /* Protocol Mode's, 0 for none */
    UBYTE protocolProperties; /* Protocol Mode's characteristic properties */
    UBYTE step;               /* enum HidGattStep: what the request under way is for */
    UBYTE cursor;             /* the report a step is at */
    UBYTE nextLed;            /* the next report the lights go to */
    UBYTE reportCount;        /* how many reports */
    BOOL  cached;             /* the device runs on its block: an error answer shows the block stale */
    BOOL  checking;           /* the notifications of a cached device are being switched on again */
    BOOL  subscribed;         /* its notifications are taken */
    struct HidGattReport reports[HID_HOST_LE_REPORTS]; /* its Report characteristics */
};

/* One device. */
struct HidDevice
{
    ULONG id;               /* the platform's name for it */
    ULONG deadline;         /* when the timer expires */
    BOOL  used;             /* the slot holds a device */
    BOOL  known;            /* its record is read and its descriptor parsed */
    BOOL  refused;          /* it cannot be used */
    BOOL  querying;         /* its record is asked for */
    BOOL  wantOpen;         /* the host is to open the channels that are missing */
    BOOL  running;          /* both channels are open: input is delivered */
    BOOL  protocolSent;     /* Set_Protocol went out on this control channel */
    BOOL  protocolPending;  /* Set_Protocol found no room and goes out when there is */
    BOOL  awaitHandshake;   /* the interrupt channel waits for Set_Protocol's answer */
    BOOL  ledsPending;      /* the lights' report found no room (LE: waits for a request) and goes out later */
    BOOL  le;               /* an LE device: served over GATT, with no channels */
    UBYTE timer;            /* enum HidTimer */
    struct HidChannel     channels[HID_CHANNEL_COUNT];       /* by enum HidChannelKind */
    struct HidAttributes  attributes;                        /* from its record or its block */
    struct HidInputState  input;                             /* what it holds down */
    struct HidGatt        gatt;                              /* an LE device's HID Service */
    struct HidDescriptor  parsed;                            /* its descriptor: the tables below */
    struct HidField       fields[HID_HOST_FIELDS];           /* the descriptor's fields */
    struct HidUsageRange  usages[HID_HOST_USAGES];           /* their usages */
    struct HidCollection  collections[HID_HOST_COLLECTIONS]; /* its collections */
    struct HidReport      reports[HID_HOST_REPORTS];         /* its reports */
};

/* The host. */
struct HidHost
{
    const struct HidHostOps *ops;                 /* what it calls */
    APTR             context;                     /* the argument of those calls */
    ULONG            now;                         /* the time last told */
    UBYTE            leds;                        /* the lights wanted: enum HidHostLed */
    struct HidDevice devices[HID_HOST_DEVICES];   /* the devices */
    UBYTE            work[HID_WORK_SIZE];         /* a block being made: its descriptor is mended and parsed here */
};

/* host.c */
void hid_copy(UBYTE *to, const UBYTE *from, ULONG length);
void hid_clear(APTR memory, ULONG length);
struct HidDevice *hid_device_find(struct HidHost *host, ULONG id);
void hid_device_free(struct HidDevice *device);
void hid_device_refuse(struct HidHost *host, struct HidDevice *device);
void hid_timer_start(struct HidHost *host, struct HidDevice *device, UBYTE timer, ULONG delay);
struct HidDevice *hid_device_new(struct HidHost *host, ULONG id);
BOOL hid_device_parse(struct HidDevice *device, const UBYTE *descriptor, ULONG length);
void hid_device_close(struct HidHost *host, struct HidDevice *device);

/* gatt.c */
void hid_gatt_leds(struct HidHost *host, struct HidDevice *device);
void hid_gatt_close(struct HidHost *host, struct HidDevice *device);

/* session.c */
void hid_session_advance(struct HidHost *host, struct HidDevice *device);
void hid_session_end(struct HidHost *host, struct HidDevice *device);
void hid_session_close(struct HidHost *host, struct HidDevice *device);
void hid_session_leds(struct HidHost *host, struct HidDevice *device);
void hid_session_unplug(struct HidHost *host, struct HidDevice *device);
void hid_session_timeout(struct HidHost *host, struct HidDevice *device);

/* record.c */
BOOL hid_record_read(const UBYTE *answer, ULONG length, struct HidAttributes *attributes, const UBYTE **descriptor,
                     ULONG *descriptorLength);
void hid_record_mend(UBYTE *descriptor, ULONG length);

/* cache.c */
UBYTE *hid_cache_start(UBYTE *block, const struct HidAttributes *attributes, ULONG descriptorLength);
ULONG hid_cache_finish(UBYTE *block, ULONG descriptorLength);
BOOL hid_cache_read(const UBYTE *block, ULONG length, struct HidAttributes *attributes, const UBYTE **descriptor,
                    ULONG *descriptorLength);
UBYTE *hid_cache_le_start(UBYTE *block, const struct HidAttributes *attributes, const struct HidGatt *gatt,
                          ULONG mapLength);
ULONG hid_cache_le_finish(UBYTE *block, const struct HidGatt *gatt, ULONG mapLength);
BOOL hid_cache_le_read(const UBYTE *block, ULONG length, struct HidAttributes *attributes, struct HidGatt *gatt,
                       const UBYTE **map, ULONG *mapLength);

/* input.c */
void hid_input_report(const struct HidHost *host, struct HidDevice *device, UBYTE id, const UBYTE *data, ULONG length);
void hid_input_release(const struct HidHost *host, struct HidDevice *device);
ULONG hid_output_leds(const struct HidDescriptor *parsed, const struct HidReport *report, UBYTE leds, UBYTE *buffer,
                      ULONG capacity);

#endif /* HARALD_HID_HOST_PRIVATE_H */
