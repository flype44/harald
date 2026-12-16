/* SPDX-License-Identifier: MPL-2.0 */
/*
 * host.h - the Bluetooth HID host (Human Interface Device Profile 1.1.1,
 * and HID over GATT Profile 1.2 for LE devices), as its platform sees it.
 *
 * The host is the portable part of the HID service: the protocol's state
 * machine for up to HID_HOST_DEVICES devices, the reading of a device's
 * service record or HID Service, the block kept with its bond, and the
 * translation of its input reports into key, button and motion events.
 * BR/EDR and LE devices share the device table and the input path; only
 * how their reports travel differs. It makes no
 * operating-system calls and allocates nothing: the platform gives it its
 * memory (hid_host_size(), hid_host_init()), tells it what the stack
 * reports and the time, and takes what it wants done (struct HidHostOps).
 * One context runs a host; nothing here locks. The memory must not move
 * once it is initialised.
 *
 * The platform with harald.library (libraries/harald.h):
 *
 *     at start       HaraldWatchService() of HID_HOST_SERVICE and of
 *                    HID_HOST_LE_SERVICE, and HaraldListen() on
 *                    HID_HOST_PSM_CONTROL and HID_HOST_PSM_INTERRUPT
 *                    with HID_HOST_SECURITY
 *     SERVICE_PRESENT of HID_HOST_SERVICE   HaraldGetDeviceData() with that
 *                                tag, then hid_host_present()
 *     SERVICE_PRESENT of HID_HOST_LE_SERVICE   HaraldGetDeviceData() with
 *                                that tag, then hid_host_gatt_present()
 *     DEVICE_CHANGED, the device no longer connected   hid_host_gone()
 *     REQUEST_COMPLETE of a query   HaraldGetServices(), then
 *                                   hid_host_services(); with no answer
 *                                   when the query failed
 *     REQUEST_COMPLETE of another request   hid_host_gatt_done(), with
 *                                   the event's data before it is replied;
 *                                   requests the host did not make are
 *                                   ignored, so every one may go there
 *     GATT_VALUE                    hid_host_gatt_value()
 *     CHANNEL_OPEN with a listener  hid_host_present() first when the
 *                                   device is new to the host (it is told
 *                                   twice without harm), then
 *                                   hid_host_channel_incoming()
 *     CHANNEL_OPEN without one      hid_host_channel_opened()
 *     CHANNEL_CLOSED                hid_host_channel_closed()
 *     CHANNEL_DATA                  hid_host_channel_data()
 *     CHANNEL_WRITABLE              hid_host_channel_writable()
 *     the lock keys change          hid_host_leds()
 *     after every wait              hid_host_time(); wait at most
 *                                   hid_host_wait() milliseconds
 *     at the end                    hid_host_stop()
 *
 * What crosses the boundary as input is HID usages, not Amiga codes: a
 * key is its usage ID on the Keyboard/Keypad page (the modifiers, 0xE0 to
 * 0xE7, are keys like the rest), a consumer key its usage ID on the
 * Consumer page. hid/amiga_keys.h maps them.
 *
 * Decided here:
 *
 * - Key repeat is not the host's: a key goes down once and up once. The
 *   keyboard does not repeat either (the profile leaves repeat to the
 *   host's software), so the platform repeats, as input.device does.
 * - Low power: the host asks for no sniff mode and sets no supervision
 *   timeout, because the client interface has no call for either yet.
 *   A device that asks for sniff mode is the controller's to answer.
 * - A device is used in Report Protocol Mode only. One whose descriptor is
 *   missing, broken or larger than the capacities below is refused.
 *
 * Decided here for LE devices (HID over GATT):
 *
 * - The host is a Report Host. It reads the first HID Service of a device
 *   (the one with the lowest handles): a device that splits its reports
 *   over several instances is served with those of the first only.
 * - Out of scope: the Battery, Scan Parameters and Device Information
 *   services, the Boot Protocol Mode and its characteristics, the HID
 *   Control Point (the host never suspends), External Report Reference
 *   descriptors and included services. A device's changed database is
 *   noticed by its error answers, not by Service Changed.
 * - One GATT request of a device is under way at a time. The host times
 *   nothing for an LE device: the stack completes every request, with
 *   HID_HOST_GATT_FAILED or HID_HOST_GATT_LINK_LOST at worst. A request
 *   that ends with the link lost is as hid_host_gone().
 * - Discovery: the HID Service, its characteristics, HID Information
 *   (defaults when the device has none), each Report characteristic's
 *   descriptors and Report Reference, Protocol Mode set to Report
 *   Protocol when it is there, every Input Report's notifications
 *   switched on, and the Report Map last. Then the block is stored, the
 *   notifications of the HID Service's handles are taken, and the device
 *   is ready. A Report characteristic without a usable Report Reference,
 *   and a Feature Report, are not used. An "attribute not found" answer
 *   to a search is a search that found nothing.
 * - A device whose block reads is ready at once. Its notifications are
 *   switched on again all the same, after the lights: the profile wants
 *   them on, a bonded device keeps them, so the write changes nothing,
 *   and an error answer to it or to the lights shows the block to be
 *   stale. The block is then removed and the device discovered again,
 *   once; errors after that are a new device's.
 * - The lights go out by Write Without Response (the profile's Data
 *   Output) when the Output Report's properties allow it, else by Write.
 *   An error answer of a device that was discovered in this connection
 *   is ignored.
 */

#ifndef HARALD_HID_HOST_H
#define HARALD_HID_HOST_H

#include <exec/types.h>

struct HidHost;

#define HID_HOST_SERVICE 0x1124u            /* the HID service's identifier: what to watch, the bond block's tag */
#define HID_HOST_LE_SERVICE 0x1812u         /* the HID Service of LE devices: what to watch, the LE bond block's tag */
#define HID_HOST_DEVICES 8u                 /* devices served at once */
#define HID_HOST_DESCRIPTOR_MAX 2048u       /* the longest report descriptor taken, in octets */
#define HID_HOST_FIELDS 64u                 /* fields of a descriptor: Input, Output and Feature items with usages */
#define HID_HOST_USAGES 96u                 /* usage runs of a descriptor: Usage items, Usage Minimum/Maximum pairs */
#define HID_HOST_COLLECTIONS 32u            /* collections of a descriptor */
#define HID_HOST_REPORTS 32u                /* reports of a descriptor, counted by kind and ID */
#define HID_HOST_CONSUMER_KEYS 8u           /* consumer keys of one device held down at once; more are not reported */
#define HID_HOST_BUTTONS 32u                /* mouse buttons: bit n - 1 of a button mask is button n */
#define HID_HOST_LE_REPORTS 32u             /* Report characteristics of an LE device's HID Service */
#define HID_HOST_BLOCK_MAX 1024u            /* the largest block kept with a bond: HARALD_DEVICE_DATA_SIZE */
#define HID_HOST_CHANNEL_NONE 0u            /* no channel: HARALD_HANDLE_NONE */
#define HID_HOST_WAIT_FOREVER 0xFFFFFFFFu   /* hid_host_wait(): nothing is timed */
#define HID_HOST_REQUEST_NONE 0u            /* no GATT request: struct HidHostOps.gatt could not ask */
#define HID_HOST_UUID_SIZE 16u              /* a UUID: HARALD_UUID_SIZE */

/* The two channels of a HID connection, by their PSM. */
enum HidHostPsm : UWORD
{
    HID_HOST_PSM_CONTROL = 0x0011,   /* requests, handshakes, virtual cable unplug */
    HID_HOST_PSM_INTERRUPT = 0x0013, /* input and output reports */
};

/*
 * What a channel needs of its connection: the numbers of enum
 * HaraldSecurity. The host's devices are paired, so both channels ask for
 * authentication and encryption, and the platform listens with the same.
 */
enum HidHostSecurity : UBYTE
{
    HID_HOST_SECURITY = 2, /* HARALD_SECURITY_MEDIUM */
};

/* What struct HidHostOps.send says. */
enum HidHostSend : UBYTE
{
    HID_HOST_SEND_DONE,   /* handed on */
    HID_HOST_SEND_FULL,   /* no room now (HARALD_ERROR_FULL): hid_host_channel_writable() follows */
    HID_HOST_SEND_FAILED, /* refused for good */
};

/* What the host tells the platform of a device (struct HidHostOps.notify). */
enum HidHostNotice : UBYTE
{
    HID_HOST_NOTICE_READY,     /* both channels are open, or its HID Service is read (LE): input follows */
    HID_HOST_NOTICE_ENDED,     /* its connection ended, or its block proved stale (LE); what it held was released */
    HID_HOST_NOTICE_REFUSED,   /* it cannot be used: no record or HID Service, no usable descriptor, a failed request */
    HID_HOST_NOTICE_UNPLUGGED, /* it sent a virtual cable unplug: the platform forgets its bond (HaraldForget()) */
};

/* The lock-key lights, hid_host_leds(): the bits of the keyboard LED report (USB HID 1.11, B.1). */
enum HidHostLed : UBYTE
{
    HID_HOST_LED_NUM_LOCK = 1u << 0,    /* Num Lock */
    HID_HOST_LED_CAPS_LOCK = 1u << 1,   /* Caps Lock */
    HID_HOST_LED_SCROLL_LOCK = 1u << 2, /* Scroll Lock */
    HID_HOST_LED_COMPOSE = 1u << 3,     /* Compose */
    HID_HOST_LED_KANA = 1u << 4,        /* Kana */
};

/* Where a device stands, hid_host_device(). */
enum HidHostState : UBYTE
{
    HID_HOST_STATE_QUERY,      /* its service record is being asked for, or its HID Service read */
    HID_HOST_STATE_WAITING,    /* known; no channel is open or opening */
    HID_HOST_STATE_CONNECTING, /* a channel is open or opening, the connection is not complete */
    HID_HOST_STATE_RUNNING,    /* connected: input is delivered */
    HID_HOST_STATE_REFUSED,    /* not usable; kept until hid_host_gone() so that it is not asked again */
};

/* What a device's service record says of it, hid_host_device(). */
enum HidHostFlag : UBYTE
{
    HID_HOST_FLAG_VIRTUAL_CABLE = 1u << 0,        /* HIDVirtualCable */
    HID_HOST_FLAG_RECONNECT_INITIATE = 1u << 1,   /* HIDReconnectInitiate: the device reconnects by itself */
    HID_HOST_FLAG_NORMALLY_CONNECTABLE = 1u << 2, /* HIDNormallyConnectable: the host may page it */
    HID_HOST_FLAG_BOOT_DEVICE = 1u << 3,          /* HIDBootDevice: it knows the boot protocol and Set_Protocol */
    HID_HOST_FLAG_LE = 1u << 4,                   /* an LE device, served over GATT: it has no channels */
};

/* What an LE device's attribute server is asked: the numbers of enum HaraldGattKind. */
enum HidHostGattKind : UBYTE
{
    HID_HOST_GATT_SERVICES,        /* the primary services of uuid in first..last: struct HidHostGattService each */
    HID_HOST_GATT_CHARACTERISTICS, /* the characteristics in first..last: struct HidHostGattCharacteristic each */
    HID_HOST_GATT_DESCRIPTORS,     /* the descriptors in first..last: struct HidHostGattDescriptor each */
    HID_HOST_GATT_READ,            /* the whole value of the attribute first */
    HID_HOST_GATT_WRITE,           /* write data to the attribute first, and wait for the answer */
    HID_HOST_GATT_COMMAND,         /* write data to the attribute first without an answer */
};

/* How a GATT request ended, hid_host_gatt_done(). */
enum HidHostGattStatus : UBYTE
{
    HID_HOST_GATT_OK,        /* done: the result follows */
    HID_HOST_GATT_ERROR,     /* the device answered with an error: the code is the attribute protocol's */
    HID_HOST_GATT_FAILED,    /* no usable answer: none in time, a malformed or too large one, or the stack's refusal */
    HID_HOST_GATT_LINK_LOST, /* the connection went down, or never came up */
};

/* One request to an LE device's attribute server (struct HidHostOps.gatt). */
struct HidHostGattRequest
{
    const UBYTE *data;   /* a write's value; the host's only until the call returns */
    ULONG        length; /* its length in octets, 1 or more */
    UWORD        first;  /* the first attribute handle of the range, or the attribute */
    UWORD        last;   /* the last attribute handle of the range */
    UWORD        uuid;   /* HID_HOST_GATT_SERVICES: the 16-bit identifier of the services wanted */
    UBYTE        kind;   /* enum HidHostGattKind */
};

/* A primary service found: the layout of struct HaraldGattService, host-endian. */
struct HidHostGattService
{
    UWORD first;                    /* its first attribute handle */
    UWORD last;                     /* its last */
    UBYTE uuid[HID_HOST_UUID_SIZE]; /* what it is, most significant octet first */
};

/* A characteristic found: the layout of struct HaraldGattCharacteristic, host-endian. */
struct HidHostGattCharacteristic
{
    UWORD handle;                   /* its declaration's attribute handle */
    UWORD value;                    /* its value's */
    UBYTE properties;               /* its properties: the bits of enum HaraldGattProperty */
    UBYTE reserved;                 /* 0 */
    UBYTE uuid[HID_HOST_UUID_SIZE]; /* what it is, most significant octet first */
};

/* A descriptor found: the layout of struct HaraldGattDescriptor, host-endian. */
struct HidHostGattDescriptor
{
    UWORD handle;                   /* its attribute handle */
    UBYTE uuid[HID_HOST_UUID_SIZE]; /* what it is, most significant octet first */
};

/* One device, hid_host_device(). */
struct HidHostDeviceInfo
{
    ULONG device;        /* the platform's name for it */
    ULONG control;       /* its control channel, HID_HOST_CHANNEL_NONE for none */
    ULONG interrupt;     /* its interrupt channel */
    UWORD parserVersion; /* HIDParserVersion (LE: bcdHID), 0x0100 when the device does not say */
    UBYTE state;         /* enum HidHostState */
    UBYTE flags;         /* enum HidHostFlag bits; valid once the device is known */
    UBYTE subclass;      /* HIDDeviceSubclass: the minor device class; 0 for an LE device */
    UBYTE country;       /* HIDCountryCode (LE: bCountryCode) */
};

/*
 * What the host calls. A device is named by the platform's number for it
 * (a HaraldHandle), a channel by the one open() or
 * hid_host_channel_incoming() gave. Every function is called from inside
 * one of the host's own functions, and must not call the host back.
 */
struct HidHostOps
{
    /* Ask the device for its HID service records (HaraldQueryServices() of
     * HID_HOST_SERVICE). hid_host_services() follows. FALSE: not asked. */
    BOOL (*query)(APTR context, ULONG device);
    /* Open a channel to the device (HaraldOpenChannel()). Returns the
     * channel, HID_HOST_CHANNEL_NONE when it cannot be opened;
     * hid_host_channel_opened() or hid_host_channel_closed() follows. */
    ULONG (*open)(APTR context, ULONG device, UWORD psm, UBYTE security);
    /* Close a channel, open or opening (HaraldCloseChannel()). The host
     * forgets it at once: no hid_host_channel_closed() is wanted for it,
     * and one that comes is ignored. */
    void (*close)(APTR context, ULONG channel);
    /* Send one message on a channel (HaraldSend()). Returns an enum HidHostSend. */
    UBYTE (*send)(APTR context, ULONG channel, const UBYTE *data, ULONG length);
    /* Keep a block with the device's bond (HaraldSetDeviceData() with the
     * tag HID_HOST_SERVICE, HID_HOST_LE_SERVICE for an LE device); a
     * length of 0 removes it. The block is the host's only until the call
     * returns. */
    void (*store)(APTR context, ULONG device, const UBYTE *block, ULONG length);
    /* Something happened to a device: an enum HidHostNotice. */
    void (*notify)(APTR context, ULONG device, UBYTE notice);
    /* A key went down or up: its usage ID on the Keyboard/Keypad page. */
    void (*key)(APTR context, ULONG device, UWORD usage, BOOL down);
    /* A consumer key went down or up: its usage ID on the Consumer page. */
    void (*consumer)(APTR context, ULONG device, UWORD usage, BOOL down);
    /* The device's mouse buttons changed: all of them, bit n - 1 for
     * button n (1 left, 2 right, 3 middle). */
    void (*buttons)(APTR context, ULONG device, ULONG buttons);
    /* The pointer or a wheel moved: one call a report. dx grows to the
     * right, dy towards the user (down the screen), wheel away from the
     * user (up the page), pan to the right. Each is within 16 bits. */
    void (*motion)(APTR context, ULONG device, LONG dx, LONG dy, LONG wheel, LONG pan);
    /* Ask an LE device's attribute server (HaraldGattRequest(); a
     * HID_HOST_GATT_SERVICES request asks for the services of its uuid
     * only). Returns the request's number, which hid_host_gatt_done()
     * names; HID_HOST_REQUEST_NONE when the device cannot be asked. */
    ULONG (*gatt)(APTR context, ULONG device, const struct HidHostGattRequest *request);
    /* Take the notifications an LE device sends from the attribute
     * handles first..last (HaraldGattNotify()); a first of 0 ends that.
     * They come as hid_host_gatt_value(). */
    void (*subscribe)(APTR context, ULONG device, UWORD first, UWORD last);
};

ULONG hid_host_size(void);
void hid_host_init(struct HidHost *host, const struct HidHostOps *ops, APTR context, ULONG now);
void hid_host_stop(struct HidHost *host);

void hid_host_present(struct HidHost *host, ULONG device, const UBYTE *block, ULONG length);
void hid_host_gone(struct HidHost *host, ULONG device);
void hid_host_services(struct HidHost *host, ULONG device, const UBYTE *answer, ULONG length);
void hid_host_unplug(struct HidHost *host, ULONG device);

void hid_host_gatt_present(struct HidHost *host, ULONG device, const UBYTE *block, ULONG length);
void hid_host_gatt_done(struct HidHost *host, ULONG request, UBYTE status, UBYTE code, const UBYTE *data,
                        ULONG length);
void hid_host_gatt_value(struct HidHost *host, ULONG device, UWORD handle, const UBYTE *data, ULONG length);

void hid_host_channel_opened(struct HidHost *host, ULONG channel, ULONG mtu);
void hid_host_channel_incoming(struct HidHost *host, ULONG device, UWORD psm, ULONG channel, ULONG mtu);
void hid_host_channel_closed(struct HidHost *host, ULONG channel);
void hid_host_channel_data(struct HidHost *host, ULONG channel, const UBYTE *data, ULONG length);
void hid_host_channel_writable(struct HidHost *host, ULONG channel);

void hid_host_leds(struct HidHost *host, UBYTE leds);
void hid_host_time(struct HidHost *host, ULONG now);
ULONG hid_host_wait(const struct HidHost *host);

BOOL hid_host_device(const struct HidHost *host, ULONG index, struct HidHostDeviceInfo *info);

#endif /* HARALD_HID_HOST_H */
