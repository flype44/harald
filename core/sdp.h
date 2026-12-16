/* SPDX-License-Identifier: MPL-2.0 */
/*
 * sdp.h - the Service Discovery Protocol (Core Specification, Volume 3
 * Part B): its PDUs, and the data elements a service record is made of.
 * All numbers are big-endian.
 *
 * A search's result (core_sdp_result()) is a sequence of attribute lists,
 * one a record; an attribute list is a sequence of attribute ID and value
 * in turn. Their shape is the device's to decide, so they are walked with
 * the reader (core/reader.h) through the functions here.
 */

#ifndef HARALD_CORE_SDP_H
#define HARALD_CORE_SDP_H

#include <byteorder.h>
#include <types.h>

#include "core/reader.h"

#define SDP_PACKED __attribute__((packed))
#define SDP_PSM 0x0001u /* the PSM of the service discovery server */

/* The header of every PDU. */
struct SdpHeader
{
    UBYTE  pdu;         /* enum SdpPdu */
    __be16 transaction; /* a response carries its request's */
    __be16 length;      /* of the parameters that follow */
} SDP_PACKED;

/* PDU IDs (4.2). */
enum SdpPdu : UBYTE
{
    SDP_ERROR_RESPONSE = 0x01,                    /* an error code, 16 bits */
    SDP_SERVICE_SEARCH_REQUEST = 0x02,            /* a search pattern, the most handles wanted, a continuation state */
    SDP_SERVICE_SEARCH_RESPONSE = 0x03,           /* the handle counts in all and here, the handles, a continuation state */
    SDP_SERVICE_ATTRIBUTE_REQUEST = 0x04,         /* a record handle, the most octets wanted, an attribute ID list, a continuation state */
    SDP_SERVICE_ATTRIBUTE_RESPONSE = 0x05,        /* a byte count, that many octets of an attribute list, a continuation state */
    SDP_SERVICE_SEARCH_ATTRIBUTE_REQUEST = 0x06,  /* a search pattern, the most octets wanted, an attribute ID list, a continuation state */
    SDP_SERVICE_SEARCH_ATTRIBUTE_RESPONSE = 0x07, /* a byte count, that many octets of attribute lists, a continuation state */
};

/* Error codes of an SDP_ErrorResponse (4.4.1). */
enum SdpErrorCode : UWORD
{
    SDP_ERROR_VERSION = 0x0001,      /* invalid or unsupported SDP version */
    SDP_ERROR_HANDLE = 0x0002,       /* invalid service record handle */
    SDP_ERROR_SYNTAX = 0x0003,       /* invalid request syntax */
    SDP_ERROR_PDU_SIZE = 0x0004,     /* invalid PDU size */
    SDP_ERROR_CONTINUATION = 0x0005, /* invalid continuation state */
    SDP_ERROR_RESOURCES = 0x0006,    /* insufficient resources to satisfy the request */
};

/* The type of a data element: the top five bits of its header octet. */
enum SdpType : UBYTE
{
    SDP_NIL = 0,         /* no value */
    SDP_UNSIGNED = 1,    /* unsigned integer */
    SDP_SIGNED = 2,      /* signed integer */
    SDP_UUID = 3,        /* UUID of 16, 32 or 128 bits */
    SDP_TEXT = 4,        /* text string */
    SDP_BOOLEAN = 5,     /* boolean */
    SDP_SEQUENCE = 6,    /* data element sequence */
    SDP_ALTERNATIVE = 7, /* data element alternative */
    SDP_URL = 8,         /* URL */
};

#define SDP_TYPE_SHIFT 3u /* the type sits above the size index in a header octet */
#define SDP_UUID_SIZE 16u /* a UUID in its 128-bit form */

/* The size index of a data element: the low three bits of its header octet (3.3). */
enum SdpSizeIndex : UBYTE
{
    SDP_SIZE_1 = 0,     /* one octet; none for nil */
    SDP_SIZE_2 = 1,     /* two octets */
    SDP_SIZE_4 = 2,     /* four */
    SDP_SIZE_8 = 3,     /* eight */
    SDP_SIZE_16 = 4,    /* sixteen */
    SDP_SIZE_IN_8 = 5,  /* the size follows in one octet */
    SDP_SIZE_IN_16 = 6, /* in two */
    SDP_SIZE_IN_32 = 7, /* in four */
};

/* Attribute IDs every record may have. */
enum SdpAttribute : UWORD
{
    SDP_ATTRIBUTE_RECORD_HANDLE = 0x0000,        /* ServiceRecordHandle */
    SDP_ATTRIBUTE_CLASS_LIST = 0x0001,           /* ServiceClassIDList */
    SDP_ATTRIBUTE_PROTOCOL_LIST = 0x0004,        /* ProtocolDescriptorList */
    SDP_ATTRIBUTE_BROWSE_LIST = 0x0005,          /* BrowseGroupList */
    SDP_ATTRIBUTE_PROFILE_LIST = 0x0009,         /* BluetoothProfileDescriptorList */
    SDP_ATTRIBUTE_MORE_PROTOCOL_LISTS = 0x000D,  /* AdditionalProtocolDescriptorLists */
    SDP_ATTRIBUTE_VERSION_LIST = 0x0200,         /* the server's record: VersionNumberList */
};

/* 16-bit UUIDs of the service discovery server's own (Assigned Numbers). */
enum SdpUuid : UWORD
{
    SDP_CLASS_SERVER = 0x1000,      /* ServiceDiscoveryServerServiceClassID */
    SDP_PUBLIC_BROWSE_ROOT = 0x1002, /* PublicBrowseRoot, the top browse group */
};

#define SDP_VERSION_1_0 0x0100u /* a VersionNumberList entry: major version 1, minor 0 */

/* One data element, found in a buffer. */
struct SdpElement
{
    const UBYTE *value;  /* its value */
    ULONG        length; /* the value's length in octets */
    UBYTE        type;   /* enum SdpType */
    UBYTE        index;  /* enum SdpSizeIndex */
};

_Static_assert(sizeof(struct SdpHeader) == 5, "SdpHeader");

BOOL sdp_element(struct Reader *reader, struct SdpElement *element);
ULONG sdp_number(const struct SdpElement *element);
BOOL sdp_enter(const struct SdpElement *element, struct Reader *inside);
BOOL sdp_record(const UBYTE *lists, ULONG length, ULONG index, struct Reader *record);
BOOL sdp_attribute(const struct Reader *record, UWORD attribute, struct SdpElement *value);
BOOL sdp_proper(const struct SdpElement *element);
BOOL sdp_well_formed(const UBYTE *data, ULONG length);
BOOL sdp_uuid128(const struct SdpElement *element, UBYTE *uuid);

#endif /* HARALD_CORE_SDP_H */
