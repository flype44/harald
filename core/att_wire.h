/* SPDX-License-Identifier: MPL-2.0 */
/*
 * att_wire.h - attribute protocol wire formats (Volume 3 Part F, 3.4) and
 * the GATT numbers the client uses (Volume 3 Part G, 3). Multi-octet fields
 * are little-endian; a UUID travels least significant octet first.
 */

#ifndef HARALD_CORE_ATT_WIRE_H
#define HARALD_CORE_ATT_WIRE_H

#include <byteorder.h>
#include <types.h>

#define ATT_PACKED __attribute__((packed))

#define ATT_MTU_DEFAULT 23u     /* ATT_MTU on an LE link until an exchange changes it */
#define ATT_COMMAND_FLAG 0x40u  /* in an opcode: a command, never answered */
#define ATT_UUID16_SIZE 2u      /* a 16-bit Bluetooth UUID */
#define ATT_UUID128_SIZE 16u    /* a 128-bit UUID */
#define ATT_HANDLE_MAX 0xFFFFu  /* the maximum attribute handle */

/* Attribute opcodes (Table 3.42). */
enum AttOpcode : UBYTE
{
    ATT_ERROR_RESPONSE = 0x01,                     /* struct AttErrorResponse */
    ATT_EXCHANGE_MTU_REQUEST = 0x02,               /* struct AttExchangeMtu: Client Rx MTU */
    ATT_EXCHANGE_MTU_RESPONSE = 0x03,              /* struct AttExchangeMtu: Server Rx MTU */
    ATT_FIND_INFORMATION_REQUEST = 0x04,           /* struct AttRange */
    ATT_FIND_INFORMATION_RESPONSE = 0x05,          /* a format, then handle and UUID pairs */
    ATT_FIND_BY_TYPE_VALUE_REQUEST = 0x06,         /* struct AttTypedRange, then the value */
    ATT_FIND_BY_TYPE_VALUE_RESPONSE = 0x07,        /* struct AttGroup each */
    ATT_READ_BY_TYPE_REQUEST = 0x08,               /* struct AttRange, then a UUID of 2 or 16 octets */
    ATT_READ_BY_TYPE_RESPONSE = 0x09,              /* an entry length, then handle and value pairs */
    ATT_READ_REQUEST = 0x0A,                       /* struct AttHandle */
    ATT_READ_RESPONSE = 0x0B,                      /* the value */
    ATT_READ_BLOB_REQUEST = 0x0C,                  /* struct AttReadBlob */
    ATT_READ_BLOB_RESPONSE = 0x0D,                 /* a part of the value */
    ATT_READ_MULTIPLE_REQUEST = 0x0E,              /* a set of handles */
    ATT_READ_MULTIPLE_RESPONSE = 0x0F,             /* a set of values */
    ATT_READ_BY_GROUP_TYPE_REQUEST = 0x10,         /* struct AttRange, then a UUID of 2 or 16 octets */
    ATT_READ_BY_GROUP_TYPE_RESPONSE = 0x11,        /* an entry length, then struct AttGroup and a value each */
    ATT_WRITE_REQUEST = 0x12,                      /* struct AttHandle, then the value */
    ATT_WRITE_RESPONSE = 0x13,                     /* nothing */
    ATT_PREPARE_WRITE_REQUEST = 0x16,              /* a handle, an offset, a part */
    ATT_PREPARE_WRITE_RESPONSE = 0x17,             /* the same, echoed */
    ATT_EXECUTE_WRITE_REQUEST = 0x18,              /* flags */
    ATT_EXECUTE_WRITE_RESPONSE = 0x19,             /* nothing */
    ATT_HANDLE_VALUE_NOTIFICATION = 0x1B,          /* struct AttHandle, then the value */
    ATT_HANDLE_VALUE_INDICATION = 0x1D,            /* struct AttHandle, then the value */
    ATT_HANDLE_VALUE_CONFIRMATION = 0x1E,          /* nothing */
    ATT_READ_MULTIPLE_VARIABLE_REQUEST = 0x20,     /* a set of handles */
    ATT_READ_MULTIPLE_VARIABLE_RESPONSE = 0x21,    /* length and value tuples */
    ATT_MULTIPLE_HANDLE_VALUE_NOTIFICATION = 0x23, /* handle, length and value tuples */
    ATT_WRITE_COMMAND = 0x52,                      /* struct AttHandle, then the value */
};

/* Error codes of an Error Response (Table 3.4). */
enum AttError : UBYTE
{
    ATT_INVALID_HANDLE = 0x01,        /* no such handle, or a range that is no range */
    ATT_INVALID_PDU = 0x04,           /* the request does not hold together */
    ATT_REQUEST_NOT_SUPPORTED = 0x06, /* the server does not do this request */
    ATT_INVALID_OFFSET = 0x07,        /* a blob read past the end of the value */
    ATT_ATTRIBUTE_NOT_FOUND = 0x0A,   /* nothing in the range */
    ATT_ATTRIBUTE_NOT_LONG = 0x0B,    /* the value is read whole by a Read Request */
};

/* The Format of a Find Information Response. */
enum AttInformationFormat : UBYTE
{
    ATT_FORMAT_UUID16 = 0x01,  /* handles with 16-bit UUIDs */
    ATT_FORMAT_UUID128 = 0x02, /* handles with 128-bit UUIDs */
};

/* The attribute types of the GATT declarations the client looks for (Volume 3 Part G, 3.4). */
enum GattType : UWORD
{
    GATT_PRIMARY_SERVICE = 0x2800, /* «Primary Service» */
    GATT_CHARACTERISTIC = 0x2803,  /* «Characteristic» */
};

/* Error Response. */
struct AttErrorResponse
{
    UBYTE  opcode;  /* ATT_ERROR_RESPONSE */
    UBYTE  request; /* the opcode of the request it refuses */
    __le16 handle;  /* the handle in error, 0 when the request names none */
    UBYTE  error;   /* enum AttError */
} ATT_PACKED;

/* Exchange MTU Request and Response. */
struct AttExchangeMtu
{
    UBYTE  opcode; /* ATT_EXCHANGE_MTU_REQUEST or ATT_EXCHANGE_MTU_RESPONSE */
    __le16 mtu;    /* the largest PDU the sender takes */
} ATT_PACKED;

/* A request over a handle range: Find Information, and the start of the other searches. */
struct AttRange
{
    UBYTE  opcode; /* the request */
    __le16 first;  /* Starting Handle */
    __le16 last;   /* Ending Handle */
} ATT_PACKED;

/* A search with a 16-bit type: Find By Type Value before its value, Read By (Group) Type with a short UUID. */
struct AttTypedRange
{
    UBYTE  opcode; /* the request */
    __le16 first;  /* Starting Handle */
    __le16 last;   /* Ending Handle */
    __le16 type;   /* the attribute type, enum GattType */
} ATT_PACKED;

/* A PDU that names one attribute: Read Request, and the start of writes, notifications and indications. */
struct AttHandle
{
    UBYTE  opcode; /* the PDU */
    __le16 handle; /* the attribute */
} ATT_PACKED;

/* Read Blob Request. */
struct AttReadBlob
{
    UBYTE  opcode; /* ATT_READ_BLOB_REQUEST */
    __le16 handle; /* the attribute */
    __le16 offset; /* the first octet of the value wanted */
} ATT_PACKED;

/* A group in a response: Handles Information of Find By Type Value, the start of Read By Group Type data. */
struct AttGroup
{
    __le16 handle; /* the declaration */
    __le16 end;    /* the group's last attribute */
} ATT_PACKED;

/* The start of a «Characteristic» declaration in a Read By Type Response; its UUID follows. */
struct AttCharacteristic
{
    __le16 handle;     /* the declaration */
    UBYTE  properties; /* enum CoreGattProperty flags */
    __le16 value;      /* the value's handle */
} ATT_PACKED;

_Static_assert(sizeof(struct AttErrorResponse) == 5, "AttErrorResponse");
_Static_assert(sizeof(struct AttExchangeMtu) == 3, "AttExchangeMtu");
_Static_assert(sizeof(struct AttRange) == 5, "AttRange");
_Static_assert(sizeof(struct AttTypedRange) == 7, "AttTypedRange");
_Static_assert(sizeof(struct AttHandle) == 3, "AttHandle");
_Static_assert(sizeof(struct AttReadBlob) == 5, "AttReadBlob");
_Static_assert(sizeof(struct AttGroup) == 4, "AttGroup");
_Static_assert(sizeof(struct AttCharacteristic) == 5, "AttCharacteristic");

#endif /* HARALD_CORE_ATT_WIRE_H */
