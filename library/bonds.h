/* SPDX-License-Identifier: MPL-2.0 */
/*
 * bonds.h - the bond file: the devices the user paired with, and their keys.
 *
 * The file is versioned tagged records, never a structure dump:
 *
 *   "HBND"  version (16 bits)  record count (16 bits)
 *   records: each a length (16 bits) and fields; a field is a tag (8 bits),
 *            a length (16 bits) and a value
 *   checksum (32 bits, Adler-32 of everything before it)
 *
 * All numbers are big-endian. A reader passes over fields it does not
 * know, so a later version can add some. A file is taken whole or not at
 * all: bonds_decode() checks all of it before it touches the table.
 *
 * Nothing here calls the operating system.
 */

#ifndef HARALD_BONDS_H
#define HARALD_BONDS_H

#include <exec/types.h>

#include "core/core.h"

#define BOND_NAME_SIZE 249u    /* a device name with its NUL */
#define BOND_SERVICES_MAX 8u   /* services a bond remembers the device to have, or not to have */
#define BOND_DATA_MAX 2u       /* blocks of data services keep with a bond */
#define BOND_DATA_SIZE 1024u   /* the largest such block, in octets */

/* The fields of a record. */
enum BondField : UBYTE
{
    BOND_FIELD_ADDRESS = 1,    /* the device's address, 6 octets, as HCI carries it */
    BOND_FIELD_KEY = 2,        /* the Classic link key, 16 octets */
    BOND_FIELD_KEY_TYPE = 3,   /* its HCI Key_Type, 1 octet */
    BOND_FIELD_PIN_LENGTH = 4, /* for a key from a PIN: the PIN's length, 1 octet */
    BOND_FIELD_ADAPTER = 5,    /* the address of the adapter the key belongs to, 6 octets */
    BOND_FIELD_NAME = 6,       /* the device's name in UTF-8, not terminated */
    BOND_FIELD_CLASS = 7,      /* its class of device, 3 octets, as HCI carries it */
    BOND_FIELD_SERVICE = 8,    /* a service looked for on the device: its 16-bit UUID, then 1 when it is there, 0 when not */
    BOND_FIELD_DATA = 9,       /* what a service keeps with the bond: a 16-bit tag, then 1 to 1024 octets */
    BOND_FIELD_LE = 10,        /* an LE device, whose key field is its long-term key: the kind of address (1 public,
                                  2 random), the bond flags, the key size, the diversifier (16 bits), the random number
                                  (8 octets), the identity resolving key (16 octets), the appearance (16 bits) */
};

/* A service the device was asked for. */
struct BondService
{
    UWORD uuid;    /* the service's 16-bit UUID */
    BOOL  present; /* the device has it */
    BOOL  used;    /* the slot holds an answer */
};

/* What a service keeps with a bond. */
struct BondData
{
    UWORD tag;                    /* whose it is: by convention the service's 16-bit UUID */
    UWORD length;                 /* its length in octets, 0 for a free slot */
    UBYTE octets[BOND_DATA_SIZE]; /* the data */
};

/* One bonded device. */
struct Bond
{
    struct CoreBond    key;                            /* the device and its keys */
    struct CoreAddress adapter;                        /* the adapter the key was made with */
    UBYTE              classOfDevice[CORE_CLASS_SIZE]; /* the device's class */
    char               name[BOND_NAME_SIZE];           /* its name, "" when unknown */
    UWORD              appearance;                     /* LE: its appearance, 0 when unknown */
    struct BondService services[BOND_SERVICES_MAX];    /* the services it was asked for */
    struct BondData    data[BOND_DATA_MAX];            /* what services keep with it */
    BOOL               used;                           /* the slot holds a bond */
};

ULONG bonds_size(const struct Bond *bonds, ULONG count);
ULONG bonds_encode(const struct Bond *bonds, ULONG count, UBYTE *file, ULONG size);
BOOL bonds_decode(const UBYTE *file, ULONG length, struct Bond *bonds, ULONG count);
struct BondService *bonds_service(struct Bond *bond, UWORD uuid, BOOL make);
struct BondData *bonds_data(struct Bond *bond, UWORD tag, BOOL make);

#endif /* HARALD_BONDS_H */
