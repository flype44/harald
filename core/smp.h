/* SPDX-License-Identifier: MPL-2.0 */
/*
 * smp.h - the security manager on an LE link (smp.c): pairing, the keys a
 * device gives, encryption with a stored key. What the rest of the core
 * sees of it, and its state on a link.
 */

#ifndef HARALD_CORE_SMP_H
#define HARALD_CORE_SMP_H

#include <exec/types.h>

#include "core/core.h"
#include "core/smp_crypto.h"
#include "core/timer.h"

struct Core;
struct Link;

/* What the security manager waits for on a link. */
enum SmpState : UBYTE
{
    SMP_IDLE,       /* nothing */
    SMP_STORED,     /* the controller, to encrypt the link with a stored key */
    SMP_GATHERING,  /* a pairing: the controller's random numbers (LE Rand) */
    SMP_FEATURES,   /* Pairing Request sent: the device's Pairing Response */
    SMP_ANSWER,     /* the user's answer */
    SMP_CONFIRM,    /* Pairing Confirm sent: the device's */
    SMP_RANDOM,     /* Pairing Random sent: the device's */
    SMP_ENCRYPTING, /* the controller, to encrypt the link with the short term key */
    SMP_LTK,        /* the device's Encryption Information */
    SMP_CENTRAL,    /* its Central Identification */
    SMP_IDENTITY,   /* its Identity Information */
    SMP_ADDRESS,    /* its Identity Address Information */
};

/* How a pairing's temporary key is made. */
enum SmpMethod : UBYTE
{
    SMP_JUST_WORKS,    /* it is zero */
    SMP_PASSKEY_TYPED, /* the device shows a passkey, the user types it here */
    SMP_PASSKEY_SHOWN, /* we show a passkey, the user types it on the device */
};

/* One pairing: all of it is wiped when the pairing ends. */
struct SmpSession
{
    UBYTE              method;                          /* enum SmpMethod */
    UBYTE              keySize;                         /* the encryption key size agreed, in octets */
    UBYTE              gathered;                        /* LE Rand answers taken */
    UBYTE              identityKind;                    /* enum CoreAddressKind of identity */
    BOOL               incoming;                        /* the device asked for it: Just Works needs the user's consent */
    BOOL               identified;                      /* the device gave a non-zero identity key and its identity */
    UWORD              diversifier;                     /* the EDIV the device gave */
    ULONG              passkey;                         /* the passkey shown or typed */
    struct CoreAddress identity;                        /* the identity address the device gave */
    UBYTE              request[SMP_PAIRING_SIZE];       /* the Pairing Request as sent */
    UBYTE              response[SMP_PAIRING_SIZE];      /* the Pairing Response as received */
    UBYTE              temporary[SMP_KEY_SIZE];         /* TK */
    UBYTE              localRandom[SMP_KEY_SIZE];       /* our random value */
    UBYTE              localConfirm[SMP_KEY_SIZE];      /* our confirm value */
    UBYTE              remoteConfirm[SMP_KEY_SIZE];     /* the device's confirm value */
    UBYTE              key[SMP_KEY_SIZE];               /* the long-term key the device gave */
    UBYTE              random[CORE_RANDOM_SIZE];        /* the Rand it gave */
    UBYTE              identityKey[SMP_KEY_SIZE];       /* the identity resolving key it gave */
};

/* The security manager's state on one link. */
struct SmpLink
{
    struct Timer      timer;         /* the step under way takes too long */
    struct SmpSession session;       /* the pairing under way */
    UBYTE             state;         /* enum SmpState */
    BOOL              authenticated; /* SMP_STORED: the stored key is proof against a man in the middle */
    BOOL              requested;     /* smp_request() waits: l2cap_security_done() follows */
    BOOL              dead;          /* the protocol timed out: nothing more is sent on this link */
};

void smp_link_up(struct Core *core, struct Link *link);
void smp_link_down(struct Core *core, struct Link *link);
void smp_receive(struct Core *core, struct Link *link, const UBYTE *data, ULONG length);
BOOL smp_busy(const struct Link *link);
UBYTE smp_request(struct Core *core, struct Link *link, UBYTE level);
LONG smp_pair(struct Core *core, struct Link *link);
LONG smp_answer(struct Core *core, struct Link *link, BOOL accept, ULONG number);
void smp_encryption_changed(struct Core *core, struct Link *link, UBYTE status, BOOL enabled);

#endif /* HARALD_CORE_SMP_H */
