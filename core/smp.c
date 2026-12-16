/* SPDX-License-Identifier: MPL-2.0 */
/*
 * smp.c - the security manager on an LE link (Volume 3 Part H): LE legacy
 * pairing with the core as the initiator, the keys the device gives, and
 * encryption with a stored key. The core is always the Central.
 *
 * A bonded device's link is encrypted with its stored key as soon as it is
 * up. A pairing goes
 *
 *   GATHERING -> FEATURES [-> ANSWER] -> CONFIRM -> RANDOM -> ENCRYPTING
 *             -> LTK -> CENTRAL [-> IDENTITY -> ADDRESS]
 *
 * and ends with the device's keys stored as its bond: the core pairs to
 * bond, so a device that will not give its long-term key is refused at the
 * feature exchange. The random values come from the controller (LE Rand)
 * before the first PDU. A PDU is taken only in the state that waits for
 * it; one out of order ends the pairing. Every step is timed: after the
 * protocol's timeout nothing more may be sent on the channel, so the link
 * is dropped. The secrets live in the session, which is wiped however a
 * pairing ends.
 */

#include "core/core_private.h"
#include "core/l2cap.h"
#include "core/smp_pdu.h"

#define RANDOM_ANSWERS 3u        /* LE Rand answers a pairing takes: two for its random value, one for a passkey */
#define RANDOM_VALUE_ANSWERS 2u  /* of which the random value's */
#define PASSKEY_OCTETS 4u        /* octets a passkey is made from, and of a passkey in the temporary key */
#define OCTET_BITS 8u            /* bits in an octet */
#define C1_PUBLIC 0u             /* c1's address type of a public address */
#define C1_RANDOM 1u             /* and of a random one */
#define ADDRESS_TOP (CORE_ADDRESS_SIZE - 1u) /* the most significant octet of an address as HCI carries it */
#define STATIC_MASK 0xC0u        /* its two top bits */
#define STATIC_BITS 0xC0u        /* their value in a static random address */
#define KEYS_WANTED (SMP_KEYS_ENCRYPTION | SMP_KEYS_IDENTITY) /* what the device is asked to give */
#define SMP_ANY 0xFFu            /* a row's state: the PDU is taken in any state */
#define NO_REASON 0u             /* smp_response_reason(): nothing to refuse */

/* What takes a PDU, its length checked. */
typedef void (*SmpHandler)(struct Core *core, struct Link *link, const UBYTE *data);

/* One kind of PDU. */
struct SmpRow
{
    UBYTE      code;    /* an enum SmpCode */
    UBYTE      state;   /* the enum SmpState that waits for it, or SMP_ANY */
    UBYTE      length;  /* its length, code included */
    SmpHandler handler; /* what takes it */
};

/* A Pairing Failed reason and the HCI status the layers above are told. */
struct SmpOutcome
{
    UBYTE reason; /* an enum SmpReason */
    UBYTE status; /* an enum HciStatus */
};

static void smp_timed_out(APTR context);
static void smp_question_expired(APTR context);

/**
 * smp_status() - The HCI status a Pairing Failed reason is reported as.
 * @reason: an enum SmpReason, either side's
 *
 * Return: an enum HciStatus.
 */
static UBYTE smp_status(UBYTE reason)
{
    static const struct SmpOutcome outcomes[] = {
        {SMP_PASSKEY_ENTRY_FAILED, HCI_AUTHENTICATION_FAILURE},
        {SMP_CONFIRM_VALUE_FAILED, HCI_AUTHENTICATION_FAILURE},
        {SMP_PAIRING_NOT_SUPPORTED, HCI_PAIRING_NOT_ALLOWED},
        {SMP_AUTHENTICATION_REQUIREMENTS, HCI_PAIRING_NOT_ALLOWED},
        {SMP_OOB_NOT_AVAILABLE, HCI_PAIRING_NOT_ALLOWED},
        {SMP_ENCRYPTION_KEY_SIZE, HCI_REJECTED_SECURITY},
        {SMP_REPEATED_ATTEMPTS, HCI_REPEATED_ATTEMPTS},
    };

    for (ULONG index = 0; index < sizeof(outcomes) / sizeof(outcomes[0]); index++)
    {
        if (outcomes[index].reason == reason)
        {
            return outcomes[index].status;
        }
    }

    return HCI_UNSPECIFIED_ERROR;
}

/**
 * smp_pairing() - Tell whether a pairing is under way on a link.
 * @link: the link
 *
 * Return: TRUE from the start of a pairing to its end.
 */
static BOOL smp_pairing(const struct Link *link)
{
    return (BOOL)(link->smp.state >= SMP_GATHERING);
}

/**
 * smp_send() - Send a PDU on the security manager channel.
 * @core: the core
 * @link: the link
 * @data: the PDU, code first
 * @length: its length in octets
 *
 * After the protocol timed out on the link nothing is sent. Without a free
 * buffer the PDU is lost; the step's timeout covers it.
 */
static void smp_send(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    if (!link->smp.dead)
    {
        (void)l2cap_fixed_send(core, link, L2CAP_CID_SECURITY, data, length);
    }
}

/**
 * smp_send_value() - Send a PDU of one 128-bit value.
 * @core: the core
 * @link: the link
 * @code: an enum SmpCode
 * @value: the value, SMP_KEY_SIZE octets
 */
static void smp_send_value(struct Core *core, struct Link *link, UBYTE code, const UBYTE *value)
{
    struct SmpValue pdu;

    pdu.code = code;
    core_copy(pdu.value, value, SMP_KEY_SIZE);
    smp_send(core, link, (const UBYTE *)&pdu, sizeof(pdu));
}

/**
 * smp_send_failed() - Send Pairing Failed.
 * @core: the core
 * @link: the link
 * @reason: an enum SmpReason
 */
static void smp_send_failed(struct Core *core, struct Link *link, UBYTE reason)
{
    struct SmpOctet pdu;

    pdu.code = SMP_PAIRING_FAILED;
    pdu.value = reason;
    smp_send(core, link, (const UBYTE *)&pdu, sizeof(pdu));
}

/**
 * smp_wait() - Wait in a state for the device, timed from now.
 * @core: the core
 * @link: the link
 * @state: an enum SmpState
 */
static void smp_wait(struct Core *core, struct Link *link, UBYTE state)
{
    link->smp.state = state;
    timer_arm(&core->timers, &link->smp.timer, CORE_SMP_RESPONSE_TIME, smp_timed_out, link);
}

/**
 * smp_finish() - End what was under way on a link: a pairing, or encryption with a stored key.
 * @core: the core
 * @link: the link, not idle
 * @status: an HCI status, 0 for success
 *
 * A question still shown is withdrawn and the session wiped. The end of a
 * pairing is told whoever started it; of encryption with a stored key when
 * core_pair() waits, or when it failed.
 */
static void smp_finish(struct Core *core, struct Link *link, UBYTE status)
{
    struct SmpLink *smp = &link->smp;
    BOOL told = (BOOL)(smp_pairing(link) || link->pairing || status != HCI_SUCCESS);
    BOOL requested = smp->requested;

    timer_cancel(&core->timers, &smp->timer);
    if (link->question != CORE_QUESTION_NONE)
    {
        security_ask(core, link, CORE_QUESTION_NONE, 0, NULL);
    }
    core_clear(&smp->session, sizeof(smp->session));
    smp->state = SMP_IDLE;
    smp->requested = FALSE;
    if (told)
    {
        link->pairing = FALSE;
        core_post(core, CORE_EVENT_PAIRED, status, link_number(link));
    }
    link_used(core, link);
    if (requested)
    {
        l2cap_security_done(core, link, (BOOL)(status == HCI_SUCCESS));
    }
}

/**
 * smp_fail() - Send Pairing Failed; a pairing under way ends with it.
 * @core: the core
 * @link: the link
 * @reason: an enum SmpReason
 */
static void smp_fail(struct Core *core, struct Link *link, UBYTE reason)
{
    smp_send_failed(core, link, reason);
    if (smp_pairing(link))
    {
        smp_finish(core, link, smp_status(reason));
    }
}

/**
 * smp_timed_out() - A step took too long: the protocol is over on this link.
 * @context: the link
 *
 * Nothing more may be sent on the channel, so the link is dropped.
 */
static void smp_timed_out(APTR context)
{
    struct Link *link = context;
    struct Core *core = link->core;

    link->smp.dead = TRUE;
    smp_finish(core, link, HCI_RESPONSE_TIMEOUT);
    link_drop(core, link, HCI_AUTHENTICATION_FAILURE);
}

/**
 * smp_refuse() - The user refused a question, or did not answer it: the pairing fails.
 * @core: the core
 * @link: the link
 * @kind: the enum CoreQuestionKind that was asked
 */
static void smp_refuse(struct Core *core, struct Link *link, UBYTE kind)
{
    smp_fail(core, link, kind == CORE_QUESTION_PASSKEY ? SMP_PASSKEY_ENTRY_FAILED : SMP_PAIRING_NOT_SUPPORTED);
}

/**
 * smp_question_expired() - Nobody answered the question in time: that is a refusal.
 * @context: the link
 */
static void smp_question_expired(APTR context)
{
    struct Link *link = context;

    smp_refuse(link->core, link, link->question);
}

/**
 * smp_encrypt_sent() - LE Enable Encryption ended: the controller encrypts, or refused.
 * @core: the core
 * @context: the link
 * @result: how it ended; on success an encryption event follows
 */
static void smp_encrypt_sent(struct Core *core, APTR context, const struct CommandResult *result)
{
    struct Link *link = context;
    UBYTE state = link->smp.state;

    if (result->status == HCI_SUCCESS || link->state != CORE_LINK_UP || (state != SMP_STORED && state != SMP_ENCRYPTING))
    {
        return;
    }
    if (state == SMP_ENCRYPTING)
    {
        smp_send_failed(core, link, SMP_UNSPECIFIED_REASON);
    }
    smp_finish(core, link, (UBYTE)(result->status == COMMAND_TIMEOUT ? HCI_UNSPECIFIED_ERROR : result->status));
}

/**
 * smp_encrypt() - Ask the controller to encrypt a link with a key.
 * @core: the core
 * @link: the link
 * @key: the key, HCI_LE_KEY_SIZE octets
 * @random: its Rand, HCI_LE_RANDOM_SIZE octets; NULL for zero
 * @diversifier: its EDIV
 *
 * Return: FALSE when the command queue is full.
 */
static BOOL smp_encrypt(struct Core *core, struct Link *link, const UBYTE *key, const UBYTE *random, UWORD diversifier)
{
    struct HciLeEnableEncryption *command = command_new(core, HCI_LE_ENABLE_ENCRYPTION, sizeof(*command));

    if (command == NULL)
    {
        return FALSE;
    }
    command->handle = le16(link->handle);
    if (random != NULL)
    {
        core_copy(command->random, random, HCI_LE_RANDOM_SIZE);
    }
    command->diversifier = le16(diversifier);
    core_copy(command->key, key, HCI_LE_KEY_SIZE);
    command_send(core, smp_encrypt_sent, link);

    return TRUE;
}

/**
 * smp_encrypt_stored() - Encrypt a link with the long-term key of the device's bond.
 * @core: the core
 * @link: the link, idle
 * @slot: the bond
 *
 * Return: FALSE when the command queue is full.
 */
static BOOL smp_encrypt_stored(struct Core *core, struct Link *link, const struct BondSlot *slot)
{
    if (!smp_encrypt(core, link, slot->bond.key, slot->bond.random, slot->bond.diversifier))
    {
        return FALSE;
    }
    link->smp.authenticated = (BOOL)((slot->bond.flags & CORE_BOND_AUTHENTICATED) != 0);
    smp_wait(core, link, SMP_STORED);

    return TRUE;
}

/**
 * smp_secure_stored() - Encrypt a link with its bond's key, unless it is encrypted already.
 * @core: the core
 * @link: the link, idle
 * @slot: the bond
 *
 * Return: FALSE when it could not be started.
 */
static BOOL smp_secure_stored(struct Core *core, struct Link *link, const struct BondSlot *slot)
{
    return (BOOL)(link->encrypted || smp_encrypt_stored(core, link, slot));
}

/**
 * smp_send_request() - The random values are in: send Pairing Request.
 * @core: the core
 * @link: the link
 *
 * With somebody to answer questions we can show and type a passkey and ask
 * for protection against a man in the middle; without, we can do neither.
 * We bond, give no keys, and ask for the device's long-term key and identity.
 */
static void smp_send_request(struct Core *core, struct Link *link)
{
    struct SmpPairing *request = (struct SmpPairing *)link->smp.session.request;

    request->code = SMP_PAIRING_REQUEST;
    request->io = core->agent ? SMP_IO_KEYBOARD_DISPLAY : SMP_IO_NONE;
    request->oob = SMP_OOB_ABSENT;
    request->authentication = (UBYTE)(SMP_AUTH_BONDING | (core->agent ? SMP_AUTH_MITM : 0));
    request->keySize = SMP_KEY_SIZE_LONGEST;
    request->initiatorKeys = 0;
    request->responderKeys = KEYS_WANTED;
    smp_send(core, link, link->smp.session.request, SMP_PAIRING_SIZE);
    smp_wait(core, link, SMP_FEATURES);
}

/**
 * smp_take_random() - Take one LE Rand answer: part of our random value, or the passkey to show.
 * @session: the pairing
 * @octets: the controller's HCI_LE_RANDOM_SIZE random octets
 */
static void smp_take_random(struct SmpSession *session, const UBYTE *octets)
{
    ULONG index = session->gathered++;
    ULONG value = 0;

    if (index < RANDOM_VALUE_ANSWERS)
    {
        core_copy(session->localRandom + index * HCI_LE_RANDOM_SIZE, octets, HCI_LE_RANDOM_SIZE);
        return;
    }
    for (ULONG octet = 0; octet < PASSKEY_OCTETS; octet++)
    {
        value |= (ULONG)octets[octet] << (octet * OCTET_BITS);
    }
    session->passkey = value % SMP_PASSKEY_LIMIT;
}

/**
 * smp_gather_failed() - The controller gave no random number: the pairing cannot start.
 * @core: the core
 * @link: the link
 * @status: the command's status, or an enum CommandStatus
 *
 * A device that asked for the pairing is told that it cannot be had.
 */
static void smp_gather_failed(struct Core *core, struct Link *link, UWORD status)
{
    if (link->smp.session.incoming)
    {
        smp_send_failed(core, link, SMP_PAIRING_NOT_SUPPORTED);
    }
    smp_finish(core, link, (UBYTE)(status == HCI_SUCCESS || status == COMMAND_TIMEOUT ? HCI_UNSPECIFIED_ERROR : status));
}

/**
 * smp_random_done() - LE Rand ended.
 * @core: the core
 * @context: the link
 * @result: how it ended; a success returns struct HciLeRandom
 *
 * The last answer starts the feature exchange.
 */
static void smp_random_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    struct Link *link = context;
    const struct HciLeRandom *answer = (const struct HciLeRandom *)result->parameters;

    if (link->state != CORE_LINK_UP || link->smp.state != SMP_GATHERING)
    {
        return;
    }
    if (result->status != HCI_SUCCESS || result->length < sizeof(*answer))
    {
        smp_gather_failed(core, link, result->status);
        return;
    }
    smp_take_random(&link->smp.session, answer->random);
    if (link->smp.session.gathered == RANDOM_ANSWERS)
    {
        smp_send_request(core, link);
    }
}

/**
 * smp_start_pairing() - Start a pairing: ask the controller for its random numbers first.
 * @core: the core
 * @link: the link, idle
 * @incoming: the device asked for it
 *
 * Return: FALSE when the command queue is full.
 */
static BOOL smp_start_pairing(struct Core *core, struct Link *link, BOOL incoming)
{
    struct SmpLink *smp = &link->smp;

    core_clear(&smp->session, sizeof(smp->session));
    smp->session.incoming = incoming;
    smp->state = SMP_GATHERING;
    for (ULONG index = 0; index < RANDOM_ANSWERS; index++)
    {
        if (command_new(core, HCI_LE_RAND, 0) == NULL)
        {
            smp->state = SMP_IDLE;
            return FALSE;
        }
        command_send(core, smp_random_done, link);
    }
    smp_wait(core, link, SMP_GATHERING);

    return TRUE;
}

/**
 * smp_response_valid() - Check a Pairing Response's values against their ranges and our request.
 * @request: the Pairing Request we sent
 * @response: the device's Pairing Response
 *
 * The device may not give or ask for keys we did not name; bits we do not
 * know are ignored.
 *
 * Return: TRUE when every value is in its range.
 */
static BOOL smp_response_valid(const struct SmpPairing *request, const struct SmpPairing *response)
{
    BOOL ranges = (BOOL)(response->io <= SMP_IO_KEYBOARD_DISPLAY && response->oob <= SMP_OOB_PRESENT &&
                         response->keySize <= SMP_KEY_SIZE_LONGEST);
    BOOL keys = (BOOL)((response->initiatorKeys & ~request->initiatorKeys & KEYS_WANTED) == 0 &&
                       (response->responderKeys & ~request->responderKeys & KEYS_WANTED) == 0);

    return (BOOL)(ranges && keys);
}

/**
 * smp_response_reason() - Why a Pairing Response cannot be taken, if it cannot.
 * @request: the Pairing Request we sent
 * @response: the device's Pairing Response
 *
 * A device that will not give its long-term key is paired with all the
 * same: for this connection only.
 *
 * Return: an enum SmpReason, or NO_REASON.
 */
static UBYTE smp_response_reason(const struct SmpPairing *request, const struct SmpPairing *response)
{
    if (!smp_response_valid(request, response))
    {
        return SMP_INVALID_PARAMETERS;
    }
    if (response->keySize < CORE_KEY_SIZE_MINIMUM)
    {
        return SMP_ENCRYPTION_KEY_SIZE;
    }

    return NO_REASON;
}

/**
 * smp_method() - The way the temporary key is made, by both sides' IO capabilities and requirements.
 * @request: the Pairing Request we sent
 * @response: the device's Pairing Response
 *
 * Without either side asking for protection against a man in the middle,
 * or with either side unable to show or type, it is Just Works. Otherwise
 * we are KeyboardDisplay: we type what a DisplayOnly device shows, and show
 * a passkey for any other device to type.
 *
 * Return: an enum SmpMethod.
 */
static UBYTE smp_method(const struct SmpPairing *request, const struct SmpPairing *response)
{
    BOOL protection = (BOOL)(((request->authentication | response->authentication) & SMP_AUTH_MITM) != 0);

    if (!protection || request->io == SMP_IO_NONE || response->io == SMP_IO_NONE)
    {
        return SMP_JUST_WORKS;
    }

    return response->io == SMP_IO_DISPLAY_ONLY ? SMP_PASSKEY_TYPED : SMP_PASSKEY_SHOWN;
}

/**
 * smp_set_passkey() - Make the temporary key from a passkey.
 * @session: the pairing, its temporary key zero
 * @passkey: the passkey, below SMP_PASSKEY_LIMIT
 */
static void smp_set_passkey(struct SmpSession *session, ULONG passkey)
{
    session->passkey = passkey;
    for (ULONG octet = 0; octet < PASSKEY_OCTETS; octet++)
    {
        session->temporary[octet] = (UBYTE)(passkey >> (octet * OCTET_BITS));
    }
}

/**
 * smp_confirm_value() - Compute a confirm value of this pairing with c1.
 * @core: the core
 * @link: the link
 * @random: the random value confirmed
 * @confirm: where the value goes
 *
 * We are the initiator with the controller's public address; the device's
 * address is the one it was connected with.
 */
static void smp_confirm_value(struct Core *core, struct Link *link, const UBYTE *random, UBYTE *confirm)
{
    struct SmpSession *session = &link->smp.session;

    smp_c1(session->temporary, random, session->request, session->response, C1_PUBLIC, core->adapter.address.octets,
           (UBYTE)(link->peerKind == CORE_ADDRESS_LE_RANDOM ? C1_RANDOM : C1_PUBLIC), link->peer.octets, confirm);
}

/**
 * smp_send_confirm() - The temporary key is known: send our confirm value.
 * @core: the core
 * @link: the link
 */
static void smp_send_confirm(struct Core *core, struct Link *link)
{
    struct SmpSession *session = &link->smp.session;

    smp_confirm_value(core, link, session->localRandom, session->localConfirm);
    smp_send_value(core, link, SMP_PAIRING_CONFIRM, session->localConfirm);
    smp_wait(core, link, SMP_CONFIRM);
}

/**
 * smp_proceed() - The method is chosen: ask the user what it needs, or go on.
 * @core: the core
 * @link: the link
 *
 * A passkey the device shows is asked for; a pairing the device asked for
 * without a passkey needs the user's consent. A passkey to type on the
 * device is shown, and stays shown until the pairing ends.
 */
static void smp_proceed(struct Core *core, struct Link *link)
{
    struct SmpSession *session = &link->smp.session;

    if (session->method == SMP_PASSKEY_TYPED || (session->method == SMP_JUST_WORKS && session->incoming))
    {
        link->smp.state = SMP_ANSWER;
        security_ask(core, link, session->method == SMP_PASSKEY_TYPED ? CORE_QUESTION_PASSKEY : CORE_QUESTION_CONSENT,
                     0, smp_question_expired);
        return;
    }
    if (session->method == SMP_PASSKEY_SHOWN)
    {
        smp_set_passkey(session, session->passkey);
        security_ask(core, link, CORE_QUESTION_SHOW, session->passkey, NULL);
    }
    smp_send_confirm(core, link);
}

/**
 * smp_pairing_response() - Pairing Response: the device's capabilities and the keys it gives.
 * @core: the core
 * @link: the link, waiting for it
 * @data: struct SmpPairing
 */
static void smp_pairing_response(struct Core *core, struct Link *link, const UBYTE *data)
{
    struct SmpSession *session = &link->smp.session;
    const struct SmpPairing *request = (const struct SmpPairing *)session->request;
    const struct SmpPairing *response = (const struct SmpPairing *)data;
    UBYTE reason = smp_response_reason(request, response);

    if (reason != NO_REASON)
    {
        smp_fail(core, link, reason);
        return;
    }
    core_copy(session->response, data, SMP_PAIRING_SIZE);
    session->keySize = response->keySize;
    session->method = smp_method(request, response);
    smp_proceed(core, link);
}

/**
 * smp_pairing_confirm() - Pairing Confirm: the device's confirm value; reveal our random value.
 * @core: the core
 * @link: the link, waiting for it
 * @data: struct SmpValue
 *
 * Our own value sent back is refused.
 */
static void smp_pairing_confirm(struct Core *core, struct Link *link, const UBYTE *data)
{
    struct SmpSession *session = &link->smp.session;
    const struct SmpValue *confirm = (const struct SmpValue *)data;

    if (core_same_octets(confirm->value, session->localConfirm, SMP_KEY_SIZE))
    {
        smp_fail(core, link, SMP_CONFIRM_VALUE_FAILED);
        return;
    }
    core_copy(session->remoteConfirm, confirm->value, SMP_KEY_SIZE);
    smp_send_value(core, link, SMP_PAIRING_RANDOM, session->localRandom);
    smp_wait(core, link, SMP_RANDOM);
}

/**
 * smp_mask() - Cut a key to its size: the octets past it, the most significant, become zero.
 * @key: the key, SMP_KEY_SIZE octets, least significant first
 * @size: the size in octets
 */
static void smp_mask(UBYTE *key, ULONG size)
{
    for (ULONG index = size; index < SMP_KEY_SIZE; index++)
    {
        key[index] = 0;
    }
}

/**
 * smp_pairing_random() - Pairing Random: check the device's confirm value, then encrypt with the short term key.
 * @core: the core
 * @link: the link, waiting for it
 * @data: struct SmpValue
 */
static void smp_pairing_random(struct Core *core, struct Link *link, const UBYTE *data)
{
    struct SmpSession *session = &link->smp.session;
    const struct SmpValue *random = (const struct SmpValue *)data;
    UBYTE value[SMP_KEY_SIZE];

    smp_confirm_value(core, link, random->value, value);
    if (!core_same_octets(value, session->remoteConfirm, SMP_KEY_SIZE))
    {
        smp_fail(core, link, SMP_CONFIRM_VALUE_FAILED);
        return;
    }
    smp_s1(session->temporary, random->value, session->localRandom, value);
    smp_mask(value, session->keySize);

    BOOL started = smp_encrypt(core, link, value, NULL, 0);

    core_clear(value, sizeof(value));
    if (!started)
    {
        smp_fail(core, link, SMP_UNSPECIFIED_REASON);
        return;
    }
    link->smp.state = SMP_ENCRYPTING;
}

/**
 * smp_encrypted() - A link's encryption is on: tell the platform.
 * @core: the core
 * @link: the link
 * @authenticated: the key is proof against a man in the middle
 */
static void smp_encrypted(struct Core *core, struct Link *link, BOOL authenticated)
{
    link->encrypted = TRUE;
    link->authenticated = authenticated;
    core_post(core, CORE_EVENT_LINK_CHANGED, 0, link_number(link));
}

/**
 * smp_stored_done() - Encryption with a stored key ended.
 * @core: the core
 * @link: the link
 * @outcome: an HCI status, 0 when the link is encrypted
 *
 * A device that refuses its key has forgotten us. Its bond is kept, as
 * only the user removes bonds, and marked: it is no longer connected
 * whenever it advertises. The link, which the controller ends anyway, is
 * dropped. A key that is taken after all takes the mark away.
 */
static void smp_stored_done(struct Core *core, struct Link *link, UBYTE outcome)
{
    struct BondSlot *slot = bond_find(core, link->address.octets, link->kind);

    security_key_tried(core, link, outcome);
    if (outcome == HCI_SUCCESS)
    {
        smp_encrypted(core, link, link->smp.authenticated);
        smp_finish(core, link, HCI_SUCCESS);
        return;
    }
    if (slot != NULL)
    {
        slot->bond.flags &= (UBYTE)~CORE_BOND_RECONNECT;
    }
    smp_finish(core, link, outcome);
    link_drop(core, link, HCI_AUTHENTICATION_FAILURE);
}

/**
 * smp_zero() - Tell whether octets are all zero.
 * @data: the octets
 * @length: how many
 *
 * Return: TRUE when every one is.
 */
static BOOL smp_zero(const UBYTE *data, ULONG length)
{
    UBYTE any = 0;

    for (ULONG index = 0; index < length; index++)
    {
        any |= data[index];
    }

    return (BOOL)(any == 0);
}

/**
 * smp_fill_bond() - Put what a pairing made into a bond.
 * @bond: the bond, of the device's identity
 * @session: the pairing
 *
 * The long-term key is cut to the key size agreed. Whether the device is
 * connected whenever it advertises stays as it was.
 */
static void smp_fill_bond(struct CoreBond *bond, const struct SmpSession *session)
{
    bond->flags = (UBYTE)((bond->flags & CORE_BOND_RECONNECT) | (session->identified ? CORE_BOND_IDENTITY : 0) |
                          (session->method != SMP_JUST_WORKS ? CORE_BOND_AUTHENTICATED : 0));
    core_copy(bond->key, session->key, CORE_KEY_SIZE);
    smp_mask(bond->key, session->keySize);
    bond->keyType = 0;
    bond->pinLength = 0;
    bond->keySize = session->keySize;
    bond->diversifier = session->diversifier;
    core_copy(bond->random, session->random, CORE_RANDOM_SIZE);
    core_clear(bond->identity, CORE_KEY_SIZE);
    if (session->identified)
    {
        core_copy(bond->identity, session->identityKey, CORE_KEY_SIZE);
    }
}

/**
 * smp_refile() - File a link under the identity of its new bond.
 * @core: the core
 * @link: the link
 * @slot: the bond
 *
 * A bond under the address the link was filed under is of no use any more.
 */
static void smp_refile(struct Core *core, struct Link *link, const struct BondSlot *slot)
{
    if (slot->bond.kind == link->kind && core_same_address(slot->bond.address.octets, link->address.octets))
    {
        return;
    }

    struct BondSlot *stale = bond_find(core, link->address.octets, link->kind);

    if (stale != NULL)
    {
        core_clear(stale, sizeof(*stale));
        core_post(core, CORE_EVENT_BOND_CHANGED, 0, (UWORD)(stale - core->bonds));
        le_scan_update(core);
    }
    link->address = slot->bond.address;
    link->kind = slot->bond.kind;
}

/**
 * smp_keys_done() - The device gave every key it was to give: store its bond.
 * @core: the core
 * @link: the link
 *
 * The bond is filed under the identity the device gave, else under the
 * address it was connected under. With every slot taken nothing is kept
 * and the pairing failed. A device that gave no long-term key has no
 * bond: the pairing holds for this connection.
 */
static void smp_keys_done(struct Core *core, struct Link *link)
{
    struct SmpSession *session = &link->smp.session;

    if ((((const struct SmpPairing *)session->response)->responderKeys & SMP_KEYS_ENCRYPTION) == 0)
    {
        smp_finish(core, link, HCI_SUCCESS);
        return;
    }

    const UBYTE *address = session->identified ? session->identity.octets : link->address.octets;
    struct BondSlot *slot = bond_new(core, address, session->identified ? session->identityKind : link->kind);

    if (slot == NULL)
    {
        smp_finish(core, link, HCI_UNSPECIFIED_ERROR);
        return;
    }
    smp_fill_bond(&slot->bond, session);
    smp_refile(core, link, slot);
    core_post(core, CORE_EVENT_BOND_CHANGED, 0, (UWORD)(slot - core->bonds));
    core_post(core, CORE_EVENT_LINK_CHANGED, 0, link_number(link));
    smp_finish(core, link, HCI_SUCCESS);
}

/**
 * smp_await_keys() - Wait for the next key the device is to give, or end the pairing with none left.
 * @core: the core
 * @link: the link
 * @keys: the keys still to come, SMP_KEYS_* flags
 */
static void smp_await_keys(struct Core *core, struct Link *link, UBYTE keys)
{
    if (keys & SMP_KEYS_ENCRYPTION)
    {
        link->smp.state = SMP_LTK;
    }
    else if (keys & SMP_KEYS_IDENTITY)
    {
        link->smp.state = SMP_IDENTITY;
    }
    else
    {
        smp_keys_done(core, link);
    }
}

/**
 * smp_short_term_done() - Encryption with the short term key ended: the device gives its keys next.
 * @core: the core
 * @link: the link
 * @outcome: an HCI status, 0 when the link is encrypted
 */
static void smp_short_term_done(struct Core *core, struct Link *link, UBYTE outcome)
{
    if (outcome != HCI_SUCCESS)
    {
        smp_finish(core, link, outcome);
        link_drop(core, link, HCI_AUTHENTICATION_FAILURE);
        return;
    }
    smp_encrypted(core, link, (BOOL)(link->smp.session.method != SMP_JUST_WORKS));
    smp_await_keys(core, link, ((const struct SmpPairing *)link->smp.session.response)->responderKeys);
}

/**
 * smp_encryption_information() - Encryption Information: the device's long-term key.
 * @core: the core
 * @link: the link, waiting for it
 * @data: struct SmpValue
 */
static void smp_encryption_information(struct Core *core, struct Link *link, const UBYTE *data)
{
    (void)core;
    core_copy(link->smp.session.key, ((const struct SmpValue *)data)->value, SMP_KEY_SIZE);
    link->smp.state = SMP_CENTRAL;
}

/**
 * smp_central_identification() - Central Identification: what names the long-term key.
 * @core: the core
 * @link: the link, waiting for it
 * @data: struct SmpCentralIdentification
 */
static void smp_central_identification(struct Core *core, struct Link *link, const UBYTE *data)
{
    struct SmpSession *session = &link->smp.session;
    const struct SmpCentralIdentification *identification = (const struct SmpCentralIdentification *)data;

    session->diversifier = le16(identification->diversifier);
    core_copy(session->random, identification->random, SMP_RANDOM_SIZE);
    smp_await_keys(core, link,
                   (UBYTE)(((const struct SmpPairing *)session->response)->responderKeys & ~SMP_KEYS_ENCRYPTION));
}

/**
 * smp_identity_information() - Identity Information: the device's identity resolving key.
 * @core: the core
 * @link: the link, waiting for it
 * @data: struct SmpValue
 */
static void smp_identity_information(struct Core *core, struct Link *link, const UBYTE *data)
{
    (void)core;
    core_copy(link->smp.session.identityKey, ((const struct SmpValue *)data)->value, SMP_KEY_SIZE);
    link->smp.state = SMP_ADDRESS;
}

/**
 * smp_identity_address() - Identity Address Information: the device's public or static address.
 * @core: the core
 * @link: the link, waiting for it
 * @data: struct SmpIdentityAddress
 *
 * It is the device's identity when it also gave a key to resolve its
 * private addresses with; with a key of zeros it has none.
 */
static void smp_identity_address(struct Core *core, struct Link *link, const UBYTE *data)
{
    struct SmpSession *session = &link->smp.session;
    const struct SmpIdentityAddress *identity = (const struct SmpIdentityAddress *)data;
    BOOL random = (BOOL)(identity->type == SMP_ADDRESS_STATIC);

    if (identity->type > SMP_ADDRESS_STATIC || (random && (identity->address[ADDRESS_TOP] & STATIC_MASK) != STATIC_BITS))
    {
        smp_fail(core, link, SMP_INVALID_PARAMETERS);
        return;
    }
    session->identityKind = random ? CORE_ADDRESS_LE_RANDOM : CORE_ADDRESS_LE_PUBLIC;
    core_copy(session->identity.octets, identity->address, CORE_ADDRESS_SIZE);
    session->identified = (BOOL)(!smp_zero(session->identityKey, SMP_KEY_SIZE) &&
                                 !smp_zero(identity->address, CORE_ADDRESS_SIZE));
    smp_keys_done(core, link);
}

/**
 * smp_pairing_failed() - Pairing Failed: the device ended the pairing.
 * @core: the core
 * @link: the link
 * @data: struct SmpOctet: the reason
 */
static void smp_pairing_failed(struct Core *core, struct Link *link, const UBYTE *data)
{
    if (smp_pairing(link))
    {
        smp_finish(core, link, smp_status(((const struct SmpOctet *)data)->value));
    }
}

/**
 * smp_bond_sufficient() - Tell whether a bond's key has what a Security Request asks for.
 * @slot: the bond, or NULL
 * @wanted: the request's AuthReq
 *
 * Return: TRUE when there is a bond and it is authenticated or need not be.
 */
static BOOL smp_bond_sufficient(const struct BondSlot *slot, UBYTE wanted)
{
    return (BOOL)(slot != NULL && ((wanted & SMP_AUTH_MITM) == 0 || (slot->bond.flags & CORE_BOND_AUTHENTICATED)));
}

/**
 * smp_security_request() - Security Request: the device wants the link secured.
 * @core: the core
 * @link: the link
 * @data: struct SmpOctet: the AuthReq it wants
 *
 * While anything is under way it is ignored. A bond that has what is asked
 * for encrypts the link; without one, the user is there to pair, and a
 * device we cannot pair with is told so. Nobody there, a bond is the best
 * we have.
 */
static void smp_security_request(struct Core *core, struct Link *link, const UBYTE *data)
{
    const struct BondSlot *slot = bond_find(core, link->address.octets, link->kind);
    BOOL started;

    if (link->smp.state != SMP_IDLE)
    {
        return;
    }
    if (smp_bond_sufficient(slot, ((const struct SmpOctet *)data)->value) || (slot != NULL && !core->agent))
    {
        started = smp_secure_stored(core, link, slot);
    }
    else
    {
        started = (BOOL)(core->agent && smp_start_pairing(core, link, TRUE));
    }
    if (!started)
    {
        smp_send_failed(core, link, SMP_PAIRING_NOT_SUPPORTED);
    }
}

/**
 * smp_not_supported() - A command we do not take: the responder's, or LE Secure Connections'.
 * @core: the core
 * @link: the link
 * @data: the PDU
 */
static void smp_not_supported(struct Core *core, struct Link *link, const UBYTE *data)
{
    (void)data;
    smp_fail(core, link, SMP_COMMAND_NOT_SUPPORTED);
}

/**
 * smp_ignore() - A notification that asks for nothing: Keypress Notification.
 * @core: the core
 * @link: the link
 * @data: the PDU
 */
static void smp_ignore(struct Core *core, struct Link *link, const UBYTE *data)
{
    (void)core;
    (void)link;
    (void)data;
}

/**
 * smp_row() - Find the row of a command code.
 * @code: the PDU's first octet
 *
 * Return: the row, NULL for a reserved code.
 */
static const struct SmpRow *smp_row(UBYTE code)
{
    static const struct SmpRow rows[] = {
        {SMP_PAIRING_REQUEST, SMP_ANY, sizeof(struct SmpPairing), smp_not_supported},
        {SMP_PAIRING_RESPONSE, SMP_FEATURES, sizeof(struct SmpPairing), smp_pairing_response},
        {SMP_PAIRING_CONFIRM, SMP_CONFIRM, sizeof(struct SmpValue), smp_pairing_confirm},
        {SMP_PAIRING_RANDOM, SMP_RANDOM, sizeof(struct SmpValue), smp_pairing_random},
        {SMP_PAIRING_FAILED, SMP_ANY, sizeof(struct SmpOctet), smp_pairing_failed},
        {SMP_ENCRYPTION_INFORMATION, SMP_LTK, sizeof(struct SmpValue), smp_encryption_information},
        {SMP_CENTRAL_IDENTIFICATION, SMP_CENTRAL, sizeof(struct SmpCentralIdentification), smp_central_identification},
        {SMP_IDENTITY_INFORMATION, SMP_IDENTITY, sizeof(struct SmpValue), smp_identity_information},
        {SMP_IDENTITY_ADDRESS, SMP_ADDRESS, sizeof(struct SmpIdentityAddress), smp_identity_address},
        {SMP_SECURITY_REQUEST, SMP_ANY, sizeof(struct SmpOctet), smp_security_request},
        {SMP_PUBLIC_KEY, SMP_ANY, SMP_PUBLIC_KEY_LENGTH, smp_not_supported},
        {SMP_DHKEY_CHECK, SMP_ANY, sizeof(struct SmpValue), smp_not_supported},
        {SMP_KEYPRESS, SMP_ANY, sizeof(struct SmpOctet), smp_ignore},
    };

    for (ULONG index = 0; index < sizeof(rows) / sizeof(rows[0]); index++)
    {
        if (rows[index].code == code)
        {
            return &rows[index];
        }
    }

    return NULL;
}

/**
 * smp_malformed() - A PDU of the wrong length: Invalid Parameters.
 * @core: the core
 * @link: the link
 * @code: its code
 *
 * A Pairing Failed is never answered; a broken one still ends a pairing.
 */
static void smp_malformed(struct Core *core, struct Link *link, UBYTE code)
{
    if (code != SMP_PAIRING_FAILED)
    {
        smp_fail(core, link, SMP_INVALID_PARAMETERS);
    }
    else if (smp_pairing(link))
    {
        smp_finish(core, link, HCI_UNSPECIFIED_ERROR);
    }
}

/**
 * smp_receive() - Take a PDU of the security manager channel.
 * @core: the core
 * @link: the link
 * @data: the PDU
 * @length: its length in octets
 *
 * A reserved code is ignored, as is everything once the protocol timed
 * out. A PDU out of order ends a pairing; with nothing under way it is
 * ignored.
 */
void smp_receive(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    const struct SmpRow *row = length > 0 ? smp_row(data[0]) : NULL;

    if (row == NULL || link->smp.dead || link->state != CORE_LINK_UP)
    {
        return;
    }
    if (length != row->length)
    {
        smp_malformed(core, link, row->code);
    }
    else if (row->state == SMP_ANY || row->state == link->smp.state)
    {
        row->handler(core, link, data);
    }
    else if (smp_pairing(link))
    {
        smp_fail(core, link, SMP_UNSPECIFIED_REASON);
    }
}

/**
 * smp_link_up() - An LE link is up: encrypt it at once when the device has a bond.
 * @core: the core
 * @link: the link, filed under the device's identity when it has a bond
 *
 * With the command queue full it stays unencrypted.
 */
void smp_link_up(struct Core *core, struct Link *link)
{
    const struct BondSlot *slot = bond_find(core, link->address.octets, link->kind);

    if (slot != NULL)
    {
        (void)smp_encrypt_stored(core, link, slot);
    }
}

/**
 * smp_link_down() - An LE link is gone: what was under way on it is over.
 * @core: the core
 * @link: the link
 *
 * A question still shown is withdrawn; core_pair() was told already.
 */
void smp_link_down(struct Core *core, struct Link *link)
{
    struct SmpLink *smp = &link->smp;

    timer_cancel(&core->timers, &smp->timer);
    if (smp_pairing(link) && link->question != CORE_QUESTION_NONE)
    {
        security_ask(core, link, CORE_QUESTION_NONE, 0, NULL);
    }
    core_clear(&smp->session, sizeof(smp->session));
    smp->state = SMP_IDLE;
    smp->requested = FALSE;
}

/**
 * smp_busy() - Tell whether a pairing or the start of encryption is under way on a link.
 * @link: the link
 *
 * Return: TRUE while one is.
 */
BOOL smp_busy(const struct Link *link)
{
    return (BOOL)(link->smp.state != SMP_IDLE);
}

/**
 * smp_satisfied() - Tell whether an LE link has what a security level needs.
 * @link: the link
 * @level: an enum CoreSecurity
 *
 * Return: TRUE for no security; else when it is encrypted, for the high
 * level with a key that is proof against a man in the middle.
 */
static BOOL smp_satisfied(const struct Link *link, UBYTE level)
{
    return (BOOL)(level == CORE_SECURITY_NONE ||
                  (link->encrypted && (level != CORE_SECURITY_HIGH || link->authenticated)));
}

/**
 * smp_encrypt_for() - Start encryption with the stored key, when it gives a level.
 * @core: the core
 * @link: the link, idle
 * @level: an enum CoreSecurity
 *
 * Return: FALSE when there is no bond, the link is encrypted already, the
 * key is too weak for the level, or the command queue is full.
 */
static BOOL smp_encrypt_for(struct Core *core, struct Link *link, UBYTE level)
{
    const struct BondSlot *slot = bond_find(core, link->address.octets, link->kind);

    if (slot == NULL || link->encrypted ||
        (level == CORE_SECURITY_HIGH && (slot->bond.flags & CORE_BOND_AUTHENTICATED) == 0))
    {
        return FALSE;
    }

    return smp_encrypt_stored(core, link, slot);
}

/**
 * smp_request() - Ask for an LE link to have what a security level needs.
 * @core: the core
 * @link: the link
 * @level: an enum CoreSecurity
 *
 * Only a stored key is used: a pairing is the user's to start.
 *
 * Return: an enum SecurityAnswer; after SECURITY_PENDING, l2cap_security_done() follows.
 */
UBYTE smp_request(struct Core *core, struct Link *link, UBYTE level)
{
    if (smp_satisfied(link, level))
    {
        return SECURITY_READY;
    }
    if (link->smp.state == SMP_IDLE && !smp_encrypt_for(core, link, level))
    {
        return SECURITY_REFUSED;
    }
    link->smp.requested = TRUE;

    return SECURITY_PENDING;
}

/**
 * smp_pair() - Pair with a connected LE device, to bond with it.
 * @core: the core
 * @link: the link, up
 *
 * What is under way already ends the wait: a pairing the device asked
 * for, or encryption with the stored key. A device with a bond is not
 * paired again: its stored key is tried, and a link it encrypts is paired.
 *
 * Return: an enum CoreResult.
 */
LONG smp_pair(struct Core *core, struct Link *link)
{
    if (link->pairing || link->smp.dead)
    {
        return CORE_ERROR_BUSY;
    }
    if (link->smp.state != SMP_IDLE)
    {
        link->pairing = TRUE;
        return CORE_OK;
    }

    const struct BondSlot *slot = bond_find(core, link->address.octets, link->kind);

    if (slot != NULL && link->encrypted)
    {
        core_post(core, CORE_EVENT_PAIRED, HCI_SUCCESS, link_number(link));
        return CORE_OK;
    }
    if (!(slot != NULL ? smp_encrypt_stored(core, link, slot) : smp_start_pairing(core, link, FALSE)))
    {
        return CORE_ERROR_FULL;
    }
    link->pairing = TRUE;

    return CORE_OK;
}

/**
 * smp_answer() - Answer the pairing question asked on an LE link.
 * @core: the core
 * @link: the link
 * @accept: the user agrees, or typed the passkey
 * @number: the passkey typed, 0 to 999999
 *
 * Return: an enum CoreResult; CORE_ERROR_BUSY when the link asks nothing
 * that takes an answer, CORE_ERROR_ARGUMENT for a passkey out of range.
 */
LONG smp_answer(struct Core *core, struct Link *link, BOOL accept, ULONG number)
{
    UBYTE kind = link->question;

    if (link->smp.state != SMP_ANSWER)
    {
        return CORE_ERROR_BUSY;
    }
    if (accept && kind == CORE_QUESTION_PASSKEY && number >= SMP_PASSKEY_LIMIT)
    {
        return CORE_ERROR_ARGUMENT;
    }
    timer_cancel(&core->timers, &link->questionTimer);
    link->question = CORE_QUESTION_NONE;
    if (!accept)
    {
        smp_refuse(core, link, kind);
        return CORE_OK;
    }
    if (kind == CORE_QUESTION_PASSKEY)
    {
        smp_set_passkey(&link->smp.session, number);
    }
    smp_send_confirm(core, link);

    return CORE_OK;
}

/**
 * smp_encryption_changed() - An LE link's encryption was switched or refreshed, or could not be.
 * @core: the core
 * @link: the link
 * @status: an HCI status
 * @enabled: encryption is on
 *
 * Only what waits for it takes it: a refresh of an encrypted link is no error.
 */
void smp_encryption_changed(struct Core *core, struct Link *link, UBYTE status, BOOL enabled)
{
    UBYTE outcome = (UBYTE)(status == HCI_SUCCESS && !enabled ? HCI_AUTHENTICATION_FAILURE : status);

    if (link->smp.state == SMP_STORED)
    {
        smp_stored_done(core, link, outcome);
    }
    else if (link->smp.state == SMP_ENCRYPTING)
    {
        smp_short_term_done(core, link, outcome);
    }
}
