/* SPDX-License-Identifier: MPL-2.0 */
/*
 * smp_pdu.h - Security Manager Protocol wire formats (Volume 3 Part H, 3):
 * command codes, Pairing Failed reasons, and the commands of LE legacy
 * pairing and its key distribution. Every command starts with its code;
 * multi-octet numbers are little-endian, keys and values are octet arrays
 * in wire order.
 */

#ifndef HARALD_CORE_SMP_PDU_H
#define HARALD_CORE_SMP_PDU_H

#include <byteorder.h>
#include <types.h>

#include "core/smp_crypto.h"

#define SMP_PACKED __attribute__((packed))

#define SMP_RANDOM_SIZE 8u            /* the Rand of Central Identification */
#define SMP_PUBLIC_KEY_SIZE 64u       /* Pairing Public Key: the X and Y coordinates */
#define SMP_PUBLIC_KEY_LENGTH (sizeof(UBYTE) + SMP_PUBLIC_KEY_SIZE) /* the whole PDU, code included */
#define SMP_KEY_SIZE_LONGEST 16u      /* the longest encryption key, in octets */
#define SMP_PASSKEY_LIMIT 1000000u    /* passkeys run from 0 to one less than this */
#define SMP_BONDING_MASK 0x03u        /* AuthReq: the Bonding_Flags */

/* Command codes. */
enum SmpCode : UBYTE
{
    SMP_PAIRING_REQUEST = 0x01,        /* struct SmpPairing */
    SMP_PAIRING_RESPONSE = 0x02,       /* struct SmpPairing */
    SMP_PAIRING_CONFIRM = 0x03,        /* struct SmpValue: a confirm value */
    SMP_PAIRING_RANDOM = 0x04,         /* struct SmpValue: a random value */
    SMP_PAIRING_FAILED = 0x05,         /* struct SmpOctet: an enum SmpReason */
    SMP_ENCRYPTION_INFORMATION = 0x06, /* struct SmpValue: the long-term key */
    SMP_CENTRAL_IDENTIFICATION = 0x07, /* struct SmpCentralIdentification */
    SMP_IDENTITY_INFORMATION = 0x08,   /* struct SmpValue: the identity resolving key */
    SMP_IDENTITY_ADDRESS = 0x09,       /* struct SmpIdentityAddress */
    SMP_SECURITY_REQUEST = 0x0B,       /* struct SmpOctet: AuthReq */
    SMP_PUBLIC_KEY = 0x0C,             /* the code and SMP_PUBLIC_KEY_SIZE octets: LE Secure Connections */
    SMP_DHKEY_CHECK = 0x0D,            /* struct SmpValue: LE Secure Connections */
    SMP_KEYPRESS = 0x0E,               /* struct SmpOctet: a notification type */
};

/* Pairing Failed reasons. */
enum SmpReason : UBYTE
{
    SMP_PASSKEY_ENTRY_FAILED = 0x01,        /* the user did not enter the passkey */
    SMP_OOB_NOT_AVAILABLE = 0x02,           /* out of band data is missing */
    SMP_AUTHENTICATION_REQUIREMENTS = 0x03, /* the requirements cannot be met */
    SMP_CONFIRM_VALUE_FAILED = 0x04,        /* a confirm value does not match */
    SMP_PAIRING_NOT_SUPPORTED = 0x05,       /* pairing is not supported, or not now */
    SMP_ENCRYPTION_KEY_SIZE = 0x06,         /* the key would be too short */
    SMP_COMMAND_NOT_SUPPORTED = 0x07,       /* the command is not supported */
    SMP_UNSPECIFIED_REASON = 0x08,          /* anything else */
    SMP_REPEATED_ATTEMPTS = 0x09,           /* too soon after a failure */
    SMP_INVALID_PARAMETERS = 0x0A,          /* a wrong length, or a value out of range */
};

/* IO capabilities. */
enum SmpIo : UBYTE
{
    SMP_IO_DISPLAY_ONLY = 0x00,     /* shows a number */
    SMP_IO_DISPLAY_YES_NO = 0x01,   /* shows a number, takes yes or no */
    SMP_IO_KEYBOARD_ONLY = 0x02,    /* takes a number */
    SMP_IO_NONE = 0x03,             /* NoInputNoOutput */
    SMP_IO_KEYBOARD_DISPLAY = 0x04, /* shows and takes a number; the highest value */
};

/* The OOB data flag. */
enum SmpOob : UBYTE
{
    SMP_OOB_ABSENT = 0x00,  /* no out of band data of the peer */
    SMP_OOB_PRESENT = 0x01, /* the peer's out of band data is there; the highest value */
};

/* AuthReq bits. */
enum SmpAuthentication : UBYTE
{
    SMP_AUTH_BONDING = 0x01,  /* Bonding_Flags: Bonding */
    SMP_AUTH_MITM = 0x04,     /* protection against a man in the middle */
    SMP_AUTH_SECURE = 0x08,   /* LE Secure Connections */
    SMP_AUTH_KEYPRESS = 0x10, /* keypress notifications */
    SMP_AUTH_CT2 = 0x20,      /* the h7 function */
};

/* Key Distribution bits. */
enum SmpKeys : UBYTE
{
    SMP_KEYS_ENCRYPTION = 0x01, /* EncKey: Encryption Information and Central Identification */
    SMP_KEYS_IDENTITY = 0x02,   /* IdKey: Identity Information and Identity Address Information */
    SMP_KEYS_LINK = 0x08,       /* LinkKey: LE Secure Connections only */
};

/* Address types of Identity Address Information. */
enum SmpAddressType : UBYTE
{
    SMP_ADDRESS_PUBLIC = 0x00, /* a public device address */
    SMP_ADDRESS_STATIC = 0x01, /* a static random address; the highest value */
};

/* Pairing Request and Pairing Response. */
struct SmpPairing
{
    UBYTE code;           /* SMP_PAIRING_REQUEST or SMP_PAIRING_RESPONSE */
    UBYTE io;             /* IO Capability: an enum SmpIo */
    UBYTE oob;            /* OOB data flag: an enum SmpOob */
    UBYTE authentication; /* AuthReq: enum SmpAuthentication bits */
    UBYTE keySize;        /* Maximum Encryption Key Size, in octets */
    UBYTE initiatorKeys;  /* Initiator Key Distribution: enum SmpKeys bits */
    UBYTE responderKeys;  /* Responder Key Distribution: enum SmpKeys bits */
} SMP_PACKED;

/* A command of one 128-bit value. */
struct SmpValue
{
    UBYTE code;                /* an enum SmpCode */
    UBYTE value[SMP_KEY_SIZE]; /* the value, least significant octet first */
} SMP_PACKED;

/* A command of one octet. */
struct SmpOctet
{
    UBYTE code;  /* an enum SmpCode */
    UBYTE value; /* by code */
} SMP_PACKED;

/* Central Identification. */
struct SmpCentralIdentification
{
    UBYTE  code;                    /* SMP_CENTRAL_IDENTIFICATION */
    __le16 diversifier;             /* EDIV */
    UBYTE  random[SMP_RANDOM_SIZE]; /* Rand */
} SMP_PACKED;

/* Identity Address Information. */
struct SmpIdentityAddress
{
    UBYTE code;                      /* SMP_IDENTITY_ADDRESS */
    UBYTE type;                      /* AddrType: an enum SmpAddressType */
    UBYTE address[SMP_ADDRESS_SIZE]; /* BD_ADDR, as HCI carries it */
} SMP_PACKED;

_Static_assert(sizeof(struct SmpPairing) == SMP_PAIRING_SIZE, "SmpPairing");
_Static_assert(sizeof(struct SmpValue) == 17, "SmpValue");
_Static_assert(sizeof(struct SmpOctet) == 2, "SmpOctet");
_Static_assert(sizeof(struct SmpCentralIdentification) == 11, "SmpCentralIdentification");
_Static_assert(sizeof(struct SmpIdentityAddress) == 8, "SmpIdentityAddress");

#endif /* HARALD_CORE_SMP_PDU_H */
