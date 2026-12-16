/* SPDX-License-Identifier: MPL-2.0 */
/*
 * libraries/harald.h - the client interface of harald.library.
 *
 * Rules of the interface:
 *
 * - Everything is named by a handle, never by a pointer. A handle that is
 *   stale (its object is gone) is refused with HARALD_ERROR_HANDLE.
 * - A client opens a session with a message port of its own. Closing the
 *   session releases everything the client made through it.
 * - Nothing is shared: properties are copied into a structure the caller
 *   supplies, with its size as the version.
 * - A call returns at once. It fails with a negative HaraldError, or it
 *   returns 0 or a positive request number; the outcome of a request
 *   arrives as a HARALD_EVENT_REQUEST_COMPLETE message.
 * - Pairing: HaraldPair() pairs with a device and stores its key. What the
 *   user must decide during a pairing goes to the one session that
 *   registered as the agent (HaraldRegisterAgent()); it answers with
 *   HaraldAnswerPairing(). Without an agent no device can start a pairing,
 *   and a question is a refusal. Keys cannot be read through this interface.
 * - Services: a client that offers something for a kind of device watches
 *   its service (HaraldWatchService()) and is told when a paired device
 *   that has it is connected. It then opens channels to the device
 *   (HaraldOpenChannel(), which connects first when need be) or takes the
 *   channels the device opens (HaraldListen()). A connection that carries
 *   no channel is ended after a few seconds.
 * - Services offered: a client that offers a service to other devices
 *   publishes its service record (HaraldPublishService()), and the stack's
 *   service discovery server answers for it the devices that look, on every
 *   adapter, also on one that starts later. The record is given as its
 *   attribute list: one data element sequence of attribute ID (a 16-bit
 *   unsigned integer) and value in turn, the IDs ascending, the
 *   ServiceClassIDList first, at most HARALD_SERVICE_RECORD_SIZE octets. The
 *   ServiceRecordHandle is left out: the server gives each record its own.
 *   A record is offered until HaraldWithdrawService() or until its session
 *   closes.
 * - LE devices have no channels. A service asks such a device's attribute
 *   server with HaraldGattRequest(): the requests to one device run one
 *   after the other, a device that is not connected is connected first, and
 *   the result comes with the request's HARALD_EVENT_REQUEST_COMPLETE. The
 *   values a device sends on its own arrive as HARALD_EVENT_GATT_VALUE once
 *   the session has named the attribute handles it wants them from
 *   (HaraldGattNotify()); while a session does, the connection is kept.
 * - Data: what a channel receives arrives as HARALD_EVENT_CHANNEL_DATA
 *   messages; the payload is valid until the message is replied, and a
 *   client that does not reply holds the channel's data back. HaraldSend()
 *   is refused with HARALD_ERROR_FULL when there is no room;
 *   HARALD_EVENT_CHANNEL_WRITABLE follows.
 * - What happens arrives as struct HaraldEvent messages on the session's
 *   port. Reply each one; a client drains and replies what is left on its
 *   port after HaraldCloseSession() and before it deletes the port.
 *
 * The stack itself is started with HaraldStartStack() (the HaraldStart
 * command does that) and runs until HaraldStopStack(). It does not stop
 * while a session is open: every session is sent
 * HARALD_EVENT_STACK_STOPPING instead, and a program that serves in the
 * background closes its session then.
 */

#ifndef LIBRARIES_HARALD_H
#define LIBRARIES_HARALD_H

#include <exec/types.h>
#include <exec/ports.h>

#define HARALD_NAME "harald.library"

/* A handle to a session, an adapter, a device, a channel, a listener or a published service. Never 0. */
typedef ULONG HaraldHandle;

#define HARALD_HANDLE_NONE 0u   /* no handle */
#define HARALD_ADDRESS_SIZE 6u  /* a device address */
#define HARALD_CLASS_SIZE 3u    /* a class of device */
#define HARALD_NAME_SIZE 249u   /* a device name in UTF-8 with its NUL */
#define HARALD_TEXT_SIZE 32u    /* a short name with its NUL */

/* What a call returns when it fails. */
enum HaraldError : LONG
{
    HARALD_OK = 0,                 /* done, or under way */
    HARALD_ERROR_NOT_RUNNING = -1, /* the stack is not started */
    HARALD_ERROR_HANDLE = -2,      /* the handle names nothing, or the wrong kind of thing */
    HARALD_ERROR_MEMORY = -3,      /* out of memory, or a table is full */
    HARALD_ERROR_BUSY = -4,        /* that is already under way, or nothing is to stop */
    HARALD_ERROR_ARGUMENT = -5,    /* an argument is not usable */
    HARALD_ERROR_ADAPTER = -6,     /* the adapter is not running */
    HARALD_ERROR_FILE = -7,        /* a file could not be opened or written */
    HARALD_ERROR_CONTROLLER = -8,  /* the controller refused or failed; an event's status says how */
    HARALD_ERROR_RUNNING = -9,     /* the stack is started already */
    HARALD_ERROR_FULL = -10,       /* no room to send now; HARALD_EVENT_CHANNEL_WRITABLE follows */
    HARALD_ERROR_DEVICE = -11,     /* the device refused, failed or did not answer; an event's status says how */
    HARALD_ERROR_NOT_PAIRED = -12, /* that needs a paired device */
};

/* An adapter's state. */
enum HaraldAdapterState : UBYTE
{
    HARALD_ADAPTER_DOWN,     /* not started */
    HARALD_ADAPTER_STARTING, /* being brought up */
    HARALD_ADAPTER_RUNNING,  /* usable; see the flags */
    HARALD_ADAPTER_FAILED,   /* could not be brought up */
    HARALD_ADAPTER_STOPPING, /* being taken down */
};

/* Why a running adapter is not what it should be. */
enum HaraldAdapterFlag : UBYTE
{
    HARALD_ADAPTER_NO_FIRMWARE = 1u << 0, /* it runs without its firmware file: expect less of it */
    HARALD_ADAPTER_NO_ADDRESS = 1u << 1,  /* it has no address of its own */
};

/* HaraldGetAdapterInfo(). */
struct HaraldAdapterInfo
{
    UBYTE state;                         /* enum HaraldAdapterState */
    UBYTE flags;                         /* enum HaraldAdapterFlag */
    UBYTE address[HARALD_ADDRESS_SIZE];  /* its address, most significant octet first */
    UBYTE hciVersion;                    /* the HCI version number it reports */
    UBYTE lmpVersion;                    /* the LMP version number */
    UWORD hciRevision;                   /* its HCI revision */
    UWORD lmpSubversion;                 /* its LMP subversion */
    UWORD manufacturer;                  /* its maker's company identifier */
    UWORD usbVendor;                     /* USB vendor ID, 0 when it is not on USB */
    UWORD usbProduct;                    /* USB product ID */
    ULONG unit;                          /* the transport's unit */
    char  transport[HARALD_TEXT_SIZE];   /* the transport device's name */
    char  setup[HARALD_TEXT_SIZE];       /* the chipset setup used, "" when none */
};

/* What kinds of device HaraldStartDiscovery() looks for. */
enum HaraldDiscover : ULONG
{
    HARALD_DISCOVER_CLASSIC = 1u << 0, /* BR/EDR devices */
    HARALD_DISCOVER_LE = 1u << 1,      /* LE devices that advertise as discoverable; ignored by an adapter without LE */
    HARALD_DISCOVER_ALL = HARALD_DISCOVER_CLASSIC | HARALD_DISCOVER_LE, /* both */
};

/* Flags of a device. */
enum HaraldDeviceFlag : UBYTE
{
    HARALD_DEVICE_RSSI = 1u << 0,          /* rssi is valid */
    HARALD_DEVICE_NAME = 1u << 1,          /* name holds something */
    HARALD_DEVICE_NAME_COMPLETE = 1u << 2, /* and it is the whole name */
    HARALD_DEVICE_BONDED = 1u << 3,        /* it is paired: its key is stored */
    HARALD_DEVICE_CONNECTED = 1u << 4,     /* a connection to it is up */
    HARALD_DEVICE_LE = 1u << 5,            /* it is an LE device: served through HaraldGattRequest(), not channels */
    HARALD_DEVICE_RANDOM = 1u << 6,        /* LE: its address is a random one */
    HARALD_DEVICE_KEY_REFUSED = 1u << 7,   /* paired, but it refused the stored key: forget it and pair again */
};

#define HARALD_DEVICE_SERVICES 8u       /* the most services HaraldGetDeviceInfo() names */
#define HARALD_NOT_HEARD 0xFFFFFFFFu    /* heard: the device was not heard since the stack started */

/* How a device's stored key was made. */
enum HaraldDeviceKey : UBYTE
{
    HARALD_KEY_NONE,            /* it is not paired */
    HARALD_KEY_UNAUTHENTICATED, /* paired without a check by the user: no proof against a man in the middle */
    HARALD_KEY_AUTHENTICATED,   /* paired with a number compared or typed, or a full PIN */
};

/*
 * How well a device is received: from the last search for one that is not
 * connected, and read from the controller every few seconds for one that
 * is. rssi has the figure in dBm when HARALD_DEVICE_RSSI is set; a
 * connected BR/EDR device has a level only.
 */
enum HaraldSignal : UBYTE
{
    HARALD_SIGNAL_UNKNOWN, /* not heard and not connected */
    HARALD_SIGNAL_WEAK,    /* weak */
    HARALD_SIGNAL_GOOD,    /* good */
    HARALD_SIGNAL_STRONG,  /* strong */
};

/* HaraldGetDeviceInfo(). */
struct HaraldDeviceInfo
{
    HaraldHandle adapter;                            /* the adapter that saw it */
    UBYTE        address[HARALD_ADDRESS_SIZE];       /* its address, most significant octet first */
    UBYTE        classOfDevice[HARALD_CLASS_SIZE];   /* its class of device, most significant octet first */
    UBYTE        flags;                              /* enum HaraldDeviceFlag */
    BYTE         rssi;                               /* signal strength in dBm */
    char         name[HARALD_NAME_SIZE];             /* its name in UTF-8, "" when unknown */
    UWORD        appearance;                         /* LE: what it says it is (Assigned Numbers), 0 when unknown */
    UBYTE        key;                                /* enum HaraldDeviceKey: how well its stored key was made */
    UBYTE        serviceCount;                       /* how many of services are valid */
    UBYTE        connecting;                         /* a connection to it is being made */
    UBYTE        apart;                              /* HaraldDisconnect() set it apart: nothing connects to it by itself */
    UWORD        services[HARALD_DEVICE_SERVICES];   /* paired: the watched services it has, as 16-bit UUIDs */
    ULONG        heard;                              /* seconds since it was last heard, HARALD_NOT_HEARD if never */
    UBYTE        signal;                             /* enum HaraldSignal: how well it is received */
    UBYTE        reserved[3];                        /* 0 */
};

#define HARALD_UUID_SIZE 16u /* a UUID */

/* A service's or protocol's identifier: a UUID, most significant octet first. */
struct HaraldUUID
{
    UBYTE octets[HARALD_UUID_SIZE]; /* the UUID */
};

/* The UUID of a 16-bit Bluetooth identifier, as an initialiser of a struct HaraldUUID. */
#define HARALD_UUID16(value)                                                                           \
    {                                                                                                  \
        {                                                                                              \
            0x00, 0x00, (UBYTE)((value) >> 8), (UBYTE)(value), 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, \
                0x80, 0x5F, 0x9B, 0x34, 0xFB                                                           \
        }                                                                                              \
    }

/* What a channel needs of its connection before it carries data. */
enum HaraldSecurity : UBYTE
{
    HARALD_SECURITY_NONE,   /* nothing */
    HARALD_SECURITY_LOW,    /* encryption when the device can pair simply; no pairing forced on an old device */
    HARALD_SECURITY_MEDIUM, /* authentication and encryption */
    HARALD_SECURITY_HIGH,   /* and a key that is proof against a man in the middle */
};

/* HaraldOpenChannel(), HaraldListen(): which channel. */
struct HaraldChannelSpec
{
    UWORD psm;      /* the L2CAP protocol/service multiplexer */
    UBYTE security; /* enum HaraldSecurity */
    UBYTE reserved; /* 0 */
};

/* Why a channel closed (HARALD_EVENT_CHANNEL_CLOSED). */
enum HaraldChannelReason : ULONG
{
    HARALD_CHANNEL_CLOSED_LOCAL,  /* this side closed it */
    HARALD_CHANNEL_CLOSED_REMOTE, /* the device closed it */
    HARALD_CHANNEL_REFUSED,       /* the device has no such service, or refused the channel */
    HARALD_CHANNEL_SECURITY,      /* the connection's security could not be raised, or the device demanded more */
    HARALD_CHANNEL_CONFIGURATION, /* the two sides could not agree on the channel's parameters */
    HARALD_CHANNEL_TIMEOUT,       /* the device did not answer */
    HARALD_CHANNEL_LINK_LOST,     /* the connection went down, or never came up */
};

/* How a service query ended (HARALD_EVENT_REQUEST_COMPLETE with HARALD_ERROR_DEVICE). */
enum HaraldQueryStatus : ULONG
{
    HARALD_QUERY_OK,        /* HaraldGetServices() has the answer */
    HARALD_QUERY_CHANNEL,   /* the device's service database could not be reached, or the connection was lost */
    HARALD_QUERY_ERROR,     /* the device answered with an error */
    HARALD_QUERY_MALFORMED, /* the device's answer does not hold together */
    HARALD_QUERY_TIMEOUT,   /* the device did not answer */
    HARALD_QUERY_TOO_LARGE, /* the answer is larger than the stack keeps */
};

#define HARALD_DEVICE_DATA_SIZE 1024u /* the most a service can keep with a paired device, in octets */
#define HARALD_GATT_VALUE_SIZE 512u   /* the longest attribute value there is, in octets */
#define HARALD_SERVICE_RECORD_SIZE 512u /* the longest service record HaraldPublishService() takes, in octets */

/* What a HaraldGattRequest() does. */
enum HaraldGattKind : UBYTE
{
    HARALD_GATT_SERVICES,        /* find the primary services in first..last: all, or with filtered those of uuid;
                                    result: struct HaraldGattService each */
    HARALD_GATT_CHARACTERISTICS, /* find the characteristics in first..last; result: struct HaraldGattCharacteristic each */
    HARALD_GATT_DESCRIPTORS,     /* find the attributes in first..last, as for a characteristic's descriptors;
                                    result: struct HaraldGattDescriptor each */
    HARALD_GATT_READ,            /* read the value of the attribute first, however long; result: the value */
    HARALD_GATT_WRITE,           /* write data to the attribute first and wait for the device's answer */
    HARALD_GATT_COMMAND,         /* write data to the attribute first without an answer */
};

/* HaraldGattRequest(): what to ask. */
struct HaraldGattRequest
{
    UBYTE             kind;     /* enum HaraldGattKind */
    UBYTE             filtered; /* HARALD_GATT_SERVICES: 1 for the services of uuid only */
    UWORD             first;    /* the first attribute handle of the range, or the attribute; never 0 */
    UWORD             last;     /* the last attribute handle of the range */
    UWORD             reserved; /* 0 */
    struct HaraldUUID uuid;     /* HARALD_GATT_SERVICES with filtered: the service */
    const UBYTE      *data;     /* a write: the value, copied by the call */
    ULONG             length;   /* its length in octets, 1 to what the connection carries at once */
};

/* How a HaraldGattRequest() ended (HARALD_EVENT_REQUEST_COMPLETE with HARALD_ERROR_DEVICE). */
enum HaraldGattStatus : ULONG
{
    HARALD_GATT_OK,        /* the event's data is what the device answered */
    HARALD_GATT_ERROR,     /* the device answered with an error: the event's value is the attribute protocol's code */
    HARALD_GATT_MALFORMED, /* the device's answer does not hold together */
    HARALD_GATT_TIMEOUT,   /* the device did not answer */
    HARALD_GATT_TOO_LARGE, /* the answer is larger than the stack keeps */
    HARALD_GATT_LINK_LOST, /* the connection went down, or never came up */
};

/* A primary service of a device. */
struct HaraldGattService
{
    UWORD             first; /* its first attribute handle */
    UWORD             last;  /* its last */
    struct HaraldUUID uuid;  /* what it is */
};

/* Properties of a characteristic. */
enum HaraldGattProperty : UBYTE
{
    HARALD_GATT_BROADCAST = 1u << 0,   /* its value may be broadcast */
    HARALD_GATT_READABLE = 1u << 1,    /* it can be read */
    HARALD_GATT_COMMANDABLE = 1u << 2, /* it can be written without an answer */
    HARALD_GATT_WRITABLE = 1u << 3,    /* it can be written */
    HARALD_GATT_NOTIFIES = 1u << 4,    /* it can notify */
    HARALD_GATT_INDICATES = 1u << 5,   /* it can indicate */
    HARALD_GATT_SIGNED = 1u << 6,      /* it takes signed writes */
    HARALD_GATT_EXTENDED = 1u << 7,    /* more properties are in a descriptor */
};

/* A characteristic of a service. */
struct HaraldGattCharacteristic
{
    UWORD             handle;     /* its declaration's attribute handle */
    UWORD             value;      /* its value's attribute handle */
    UBYTE             properties; /* enum HaraldGattProperty flags */
    UBYTE             reserved;   /* 0 */
    struct HaraldUUID uuid;       /* what it is */
};

/* An attribute found by its handle: a characteristic's descriptor. */
struct HaraldGattDescriptor
{
    UWORD             handle; /* its attribute handle */
    struct HaraldUUID uuid;   /* what it is */
};

/* What the user is asked during a pairing (HARALD_EVENT_PAIRING_QUESTION). */
enum HaraldQuestion : ULONG
{
    HARALD_QUESTION_NONE,    /* nothing any more: take the question away */
    HARALD_QUESTION_CONSENT, /* pair with this device? yes or no */
    HARALD_QUESTION_CONFIRM, /* does the device show the number in value? yes or no */
    HARALD_QUESTION_PASSKEY, /* type the number the device shows */
    HARALD_QUESTION_PIN,     /* type the device's PIN code */
    HARALD_QUESTION_SHOW,    /* no answer: tell the user to type the number in value on the device */
};

/* What a struct HaraldEvent tells. */
enum HaraldEventKind : ULONG
{
    HARALD_EVENT_ADAPTER_ADDED = 1, /* an adapter appeared: adapter */
    HARALD_EVENT_ADAPTER_REMOVED,   /* it is gone and its handle with it: adapter */
    HARALD_EVENT_ADAPTER_CHANGED,   /* its state or flags changed: adapter */
    HARALD_EVENT_DEVICE_FOUND,      /* discovery found a device: adapter, device */
    HARALD_EVENT_DEVICE_CHANGED,    /* more is known about it: adapter, device */
    HARALD_EVENT_REQUEST_COMPLETE,  /* a request of this session ended: request, error, status; for a
                                       HaraldGattRequest() also data and length, valid until replied */
    HARALD_EVENT_PAIRING_QUESTION,  /* to the agent: device, status = an enum HaraldQuestion, value */
    HARALD_EVENT_SERVICE_PRESENT,   /* a paired device with a watched service is connected: device, value = the 16-bit identifier */
    HARALD_EVENT_CHANNEL_OPEN,      /* a channel is open: channel, device, value = the largest payload to send; listener for one the device opened */
    HARALD_EVENT_CHANNEL_CLOSED,    /* it closed or never opened, its handle is gone: channel, device, status = an enum HaraldChannelReason */
    HARALD_EVENT_CHANNEL_DATA,      /* a payload arrived: channel, data, length; valid until replied */
    HARALD_EVENT_CHANNEL_WRITABLE,  /* HaraldSend() was refused; there is room now: channel */
    HARALD_EVENT_STACK_STOPPING,    /* the stack is asked to stop and waits for the sessions: close this one */
    HARALD_EVENT_GATT_VALUE,        /* an LE device sent a value on its own: device, value = the attribute handle,
                                       data, length; valid until replied */
};

/* An event: a message on the session's port. Reply it. */
struct HaraldEvent
{
    struct Message message; /* reply it when done with it */
    ULONG          kind;    /* enum HaraldEventKind */
    HaraldHandle   adapter; /* by kind */
    HaraldHandle   device;  /* by kind */
    LONG           request; /* the request number a call returned */
    LONG           error;   /* HARALD_OK, or an enum HaraldError */
    ULONG          status;  /* with HARALD_ERROR_CONTROLLER: the controller's status code; by kind */
    ULONG          value;   /* by kind */
    HaraldHandle   channel;  /* by kind */
    HaraldHandle   listener; /* by kind */
    const UBYTE   *data;     /* by kind */
    ULONG          length;   /* by kind */
};

#endif /* LIBRARIES_HARALD_H */
