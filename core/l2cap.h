/* SPDX-License-Identifier: MPL-2.0 */
/*
 * l2cap.h - L2CAP wire formats (Core Specification, Volume 3 Part A): the
 * PDU header, the signalling commands of a BR/EDR link and the
 * configuration options. All fields are little-endian.
 */

#ifndef HARALD_CORE_L2CAP_H
#define HARALD_CORE_L2CAP_H

#include <byteorder.h>
#include <types.h>

#define L2CAP_PACKED __attribute__((packed))

/* The header of every PDU. */
struct L2capHeader
{
    __le16 length; /* the payload's length */
    __le16 cid;    /* the channel it is for */
} L2CAP_PACKED;

/* Channel identifiers. */
enum L2capCid : UWORD
{
    L2CAP_CID_SIGNALLING = 0x0001,    /* the signalling channel of a BR/EDR link */
    L2CAP_CID_ATTRIBUTE = 0x0004,     /* the attribute protocol of an LE link */
    L2CAP_CID_LE_SIGNALLING = 0x0005, /* the signalling channel of an LE link */
    L2CAP_CID_SECURITY = 0x0006,      /* the security manager of an LE link */
    L2CAP_CID_DYNAMIC_FIRST = 0x0040, /* the first dynamically allocated channel */
};

#define L2CAP_MTU_DEFAULT 672u   /* a channel's MTU when no option names one */
#define L2CAP_MTU_MINIMUM 48u    /* the smallest MTU a channel may have */
#define L2CAP_SIGNALLING_MTU 48u /* the largest signalling payload a device must take */

/* The header of every signalling command. */
struct L2capCommand
{
    UBYTE  code;       /* enum L2capCode */
    UBYTE  identifier; /* matches a response to its request; never 0 */
    __le16 length;     /* the data's length */
} L2CAP_PACKED;

/* Signalling command codes. */
enum L2capCode : UBYTE
{
    L2CAP_COMMAND_REJECT = 0x01,         /* struct L2capReject, then data by reason */
    L2CAP_CONNECTION_REQUEST = 0x02,     /* struct L2capConnectionRequest */
    L2CAP_CONNECTION_RESPONSE = 0x03,    /* struct L2capConnectionResponse */
    L2CAP_CONFIGURATION_REQUEST = 0x04,  /* struct L2capConfigurationRequest, then options */
    L2CAP_CONFIGURATION_RESPONSE = 0x05, /* struct L2capConfigurationResponse, then options */
    L2CAP_DISCONNECTION_REQUEST = 0x06,  /* struct L2capDisconnection */
    L2CAP_DISCONNECTION_RESPONSE = 0x07, /* struct L2capDisconnection */
    L2CAP_ECHO_REQUEST = 0x08,           /* any data */
    L2CAP_ECHO_RESPONSE = 0x09,          /* any data */
    L2CAP_INFORMATION_REQUEST = 0x0A,    /* a 16-bit enum L2capInformation */
    L2CAP_INFORMATION_RESPONSE = 0x0B,   /* struct L2capInformationResponse, then data by type */
    L2CAP_PARAMETER_UPDATE_REQUEST = 0x12,  /* LE: struct L2capParameterUpdate */
    L2CAP_PARAMETER_UPDATE_RESPONSE = 0x13, /* LE: a 16-bit enum L2capParameterResult */
    L2CAP_LE_CONNECTION_REQUEST = 0x14,     /* LE: struct L2capLeConnectionRequest */
    L2CAP_LE_CONNECTION_RESPONSE = 0x15,    /* LE: struct L2capLeConnectionResponse */
};

#define L2CAP_CODE_RESPONSE 0x01u /* a command with an odd code is a response, or a reject */

/* Command Reject. */
struct L2capReject
{
    __le16 reason; /* enum L2capRejectReason */
} L2CAP_PACKED;

/* Why a command is rejected. */
enum L2capRejectReason : UWORD
{
    L2CAP_REJECT_NOT_UNDERSTOOD = 0, /* no data */
    L2CAP_REJECT_MTU_EXCEEDED = 1,   /* data: the signalling MTU, 16 bits */
    L2CAP_REJECT_INVALID_CID = 2,    /* data: struct L2capDisconnection naming the channel */
};

/* Connection Request. */
struct L2capConnectionRequest
{
    __le16 psm;       /* the protocol or service wanted */
    __le16 sourceCid; /* the sender's end of the channel */
} L2CAP_PACKED;

/* Connection Response. */
struct L2capConnectionResponse
{
    __le16 destinationCid; /* the sender's end of the channel */
    __le16 sourceCid;      /* the requester's end, as in the request */
    __le16 result;         /* enum L2capConnectionResult */
    __le16 status;         /* enum L2capConnectionStatus, with a pending result */
} L2CAP_PACKED;

/* Connection Response results. */
enum L2capConnectionResult : UWORD
{
    L2CAP_CONNECTION_SUCCESS = 0,       /* the channel exists */
    L2CAP_CONNECTION_PENDING = 1,       /* a final response follows */
    L2CAP_CONNECTION_BAD_PSM = 2,       /* PSM not supported */
    L2CAP_CONNECTION_SECURITY = 3,      /* security block */
    L2CAP_CONNECTION_NO_RESOURCES = 4,  /* no resources available */
    L2CAP_CONNECTION_INVALID_CID = 6,   /* invalid Source CID */
    L2CAP_CONNECTION_CID_IN_USE = 7,    /* Source CID already allocated */
};

/* Connection Response status, with a pending result. */
enum L2capConnectionStatus : UWORD
{
    L2CAP_STATUS_NONE = 0,           /* no further information */
    L2CAP_STATUS_AUTHENTICATION = 1, /* authentication pending */
};

/* Configuration Request, before the options. */
struct L2capConfigurationRequest
{
    __le16 destinationCid; /* the receiver's end of the channel */
    __le16 flags;          /* bit 0: more options follow in another request */
} L2CAP_PACKED;

/* Configuration Response, before the options. */
struct L2capConfigurationResponse
{
    __le16 sourceCid; /* the receiver's end of the channel */
    __le16 flags;     /* bit 0: more options follow in another response */
    __le16 result;    /* enum L2capConfigurationResult */
} L2CAP_PACKED;

#define L2CAP_CONFIGURATION_CONTINUES 0x0001u /* the flags' continuation bit */

/* Configuration Response results. */
enum L2capConfigurationResult : UWORD
{
    L2CAP_CONFIGURATION_SUCCESS = 0,      /* accepted */
    L2CAP_CONFIGURATION_UNACCEPTABLE = 1, /* unacceptable parameters: the options say what would do */
    L2CAP_CONFIGURATION_REJECTED = 2,     /* rejected, no reason given */
    L2CAP_CONFIGURATION_UNKNOWN = 3,      /* unknown options: their types are listed */
    L2CAP_CONFIGURATION_PENDING = 4,      /* a final response follows */
};

/* The header of a configuration option. */
struct L2capOption
{
    UBYTE type;   /* enum L2capOptionType; bit 7 set: a hint, to skip when not known */
    UBYTE length; /* the value's length */
} L2CAP_PACKED;

#define L2CAP_OPTION_HINT 0x80u /* in an option's type */

/* Configuration option types. */
enum L2capOptionType : UBYTE
{
    L2CAP_OPTION_MTU = 0x01,           /* 2 octets: the largest payload the sender takes */
    L2CAP_OPTION_FLUSH_TIMEOUT = 0x02, /* 2 octets */
    L2CAP_OPTION_QOS = 0x03,           /* 22 octets */
    L2CAP_OPTION_MODE = 0x04,          /* 9 octets: retransmission and flow control; the first is the mode */
    L2CAP_OPTION_FCS = 0x05,           /* 1 octet */
    L2CAP_OPTION_FLOW_SPEC = 0x06,     /* 16 octets */
    L2CAP_OPTION_WINDOW = 0x07,        /* 2 octets */
};

#define L2CAP_OPTION_MODE_SIZE 9u /* the retransmission and flow control option's value */
#define L2CAP_MODE_BASIC 0u       /* its mode octet for basic L2CAP mode */

/* Disconnection Request and Response, and the data of an invalid-CID reject. */
struct L2capDisconnection
{
    __le16 destinationCid; /* the end of the channel at the request's receiver */
    __le16 sourceCid;      /* the end at its sender */
} L2CAP_PACKED;

/* Information Request types. */
enum L2capInformation : UWORD
{
    L2CAP_INFORMATION_CONNECTIONLESS_MTU = 1, /* answered with 2 octets */
    L2CAP_INFORMATION_FEATURES = 2,           /* answered with the 4-octet extended feature mask */
    L2CAP_INFORMATION_FIXED_CHANNELS = 3,     /* answered with the 8-octet fixed channel map */
};

/* Information Response, before the data. */
struct L2capInformationResponse
{
    __le16 type;   /* the request's type */
    __le16 result; /* 0: success, data follows; 1: not supported */
} L2CAP_PACKED;

#define L2CAP_INFORMATION_NOT_SUPPORTED 1u    /* an Information Response's result */
#define L2CAP_FEATURE_FIXED_CHANNELS 0x80u    /* extended feature mask bit 7: fixed channels */
#define L2CAP_FIXED_SIGNALLING 0x02u          /* fixed channel map bit 1: the signalling channel */
#define L2CAP_FEATURES_SIZE 4u                /* the extended feature mask */
#define L2CAP_FIXED_CHANNELS_SIZE 8u          /* the fixed channel map */

/* Connection Parameter Update Request. */
struct L2capParameterUpdate
{
    __le16 intervalMinimum; /* the shortest connection interval, in 1.25 ms */
    __le16 intervalMaximum; /* the longest */
    __le16 latency;         /* connection events the peripheral may skip */
    __le16 supervision;     /* the supervision timeout, in 10 ms */
} L2CAP_PACKED;

/* Result of a Connection Parameter Update Response. */
enum L2capParameterResult : UWORD
{
    L2CAP_PARAMETERS_ACCEPTED = 0, /* the parameters will be used */
    L2CAP_PARAMETERS_REJECTED = 1, /* they will not */
};

/* The ranges connection parameters must be in (Volume 3 Part A, 4.20; Volume 4 Part E, 7.8.18). */
#define L2CAP_INTERVAL_MINIMUM 0x0006u    /* the shortest connection interval */
#define L2CAP_INTERVAL_MAXIMUM 0x0C80u    /* the longest */
#define L2CAP_LATENCY_MAXIMUM 0x01F3u     /* the most events to skip */
#define L2CAP_SUPERVISION_MINIMUM 0x000Au /* the shortest supervision timeout */
#define L2CAP_SUPERVISION_MAXIMUM 0x0C80u /* the longest */

/* LE Credit Based Connection Request. */
struct L2capLeConnectionRequest
{
    __le16 psm;     /* the simplified protocol/service multiplexer */
    __le16 source;  /* the sender's end of the channel */
    __le16 mtu;     /* the largest SDU it takes */
    __le16 mps;     /* the largest PDU payload it takes */
    __le16 credits; /* PDUs it takes to begin with */
} L2CAP_PACKED;

/* LE Credit Based Connection Response. */
struct L2capLeConnectionResponse
{
    __le16 destination; /* the sender's end of the channel */
    __le16 mtu;         /* the largest SDU it takes */
    __le16 mps;         /* the largest PDU payload it takes */
    __le16 credits;     /* PDUs it takes to begin with */
    __le16 result;      /* 0 when the channel is made */
} L2CAP_PACKED;

#define L2CAP_LE_PSM_NOT_SUPPORTED 0x0002u /* an LE Credit Based Connection Response's result: no such service */

_Static_assert(sizeof(struct L2capParameterUpdate) == 8, "L2capParameterUpdate");
_Static_assert(sizeof(struct L2capLeConnectionRequest) == 10, "L2capLeConnectionRequest");
_Static_assert(sizeof(struct L2capLeConnectionResponse) == 10, "L2capLeConnectionResponse");
_Static_assert(sizeof(struct L2capHeader) == 4, "L2capHeader");
_Static_assert(sizeof(struct L2capCommand) == 4, "L2capCommand");
_Static_assert(sizeof(struct L2capConnectionRequest) == 4, "L2capConnectionRequest");
_Static_assert(sizeof(struct L2capConnectionResponse) == 8, "L2capConnectionResponse");
_Static_assert(sizeof(struct L2capConfigurationRequest) == 4, "L2capConfigurationRequest");
_Static_assert(sizeof(struct L2capConfigurationResponse) == 6, "L2capConfigurationResponse");
_Static_assert(sizeof(struct L2capDisconnection) == 4, "L2capDisconnection");
_Static_assert(sizeof(struct L2capInformationResponse) == 4, "L2capInformationResponse");

#endif /* HARALD_CORE_L2CAP_H */
