/* SPDX-License-Identifier: MPL-2.0 */
/*
 * security.c - the security of a link: authentication, pairing, link keys
 * and encryption.
 *
 * A channel asks for a level (security_request()); the link is raised to
 * it in steps, each with the controller's event as its end:
 *
 *   IDLE -> AUTHENTICATING -> ENCRYPTING -> KEY_SIZE -> IDLE
 *
 * Authentication makes the controller ask for the link key. Without one,
 * or with one too weak for the level, the controller pairs: Secure Simple
 * Pairing with a device that can, a PIN code with one that cannot. What
 * the user must decide goes to the platform as a question; a question
 * nobody answers in time is a refusal, and so is every question while
 * nobody is there to answer.
 *
 * The device may start any of this itself, at any time and in any state;
 * every event is taken whenever it comes. A pairing the device starts is
 * never accepted without the user's consent.
 *
 * Link keys are kept here while the core runs. The platform loads them at
 * start and stores them when CORE_EVENT_BOND_CHANGED says one changed.
 */

#include "core/core_private.h"

#define HOST_SIMPLE_PAIRING_BIT 0x01u /* feature page 1, first octet: Secure Simple Pairing (Host Support) */
#define BONDING_MASK (HCI_AUTHENTICATION_DEDICATED | HCI_AUTHENTICATION_GENERAL)

/**
 * bond_find() - Find the keys of a device.
 * @core: the core
 * @address: the device's address
 * @kind: its enum CoreAddressKind
 *
 * Return: the slot that holds them, NULL when there is none.
 */
struct BondSlot *bond_find(struct Core *core, const UBYTE *address, UBYTE kind)
{
    for (ULONG index = 0; index < CORE_BONDS_MAX; index++)
    {
        struct BondSlot *slot = &core->bonds[index];

        if (slot->used && slot->bond.kind == kind && core_same_address(slot->bond.address.octets, address))
        {
            return slot;
        }
    }

    return NULL;
}

/**
 * bond_new() - Find the slot for a device's keys: the one it has, or a free one.
 * @core: the core
 * @address: the device's address
 * @kind: its enum CoreAddressKind
 *
 * Return: the slot, marked used and named, its keys the old ones or
 * cleared; NULL when every slot is taken.
 */
struct BondSlot *bond_new(struct Core *core, const UBYTE *address, UBYTE kind)
{
    struct BondSlot *slot = bond_find(core, address, kind);

    for (ULONG index = 0; index < CORE_BONDS_MAX && slot == NULL; index++)
    {
        if (!core->bonds[index].used)
        {
            slot = &core->bonds[index];
            core_clear(slot, sizeof(*slot));
        }
    }
    if (slot != NULL)
    {
        slot->used = TRUE;
        slot->bond.kind = kind;
        core_copy(slot->bond.address.octets, address, HCI_ADDRESS_SIZE);
    }

    return slot;
}

/**
 * security_key_tried() - Note with a device's bond whether the device took its stored key.
 * @core: the core
 * @link: the link the key was tried on
 * @status: an HCI status: how the try ended
 *
 * A device that says it has no key has forgotten us: its bond is marked,
 * for the user to remove. A key that is taken takes the mark away.
 */
void security_key_tried(struct Core *core, const struct Link *link, UBYTE status)
{
    struct BondSlot *slot = bond_find(core, link->address.octets, link->kind);
    UBYTE refused = (UBYTE)(status == HCI_KEY_MISSING ? CORE_BOND_REFUSED : 0);

    if (slot == NULL || (status != HCI_SUCCESS && status != HCI_KEY_MISSING) ||
        (slot->bond.flags & CORE_BOND_REFUSED) == refused)
    {
        return;
    }
    slot->bond.flags = (UBYTE)((slot->bond.flags & ~CORE_BOND_REFUSED) | refused);
    core_post(core, CORE_EVENT_BOND_CHANGED, 0, (UWORD)(slot - core->bonds));
}

/**
 * security_bond() - Find the link key of a BR/EDR device.
 * @core: the core
 * @address: the device's address
 *
 * Return: the slot that holds it, NULL when there is none.
 */
static struct BondSlot *security_bond(struct Core *core, const UBYTE *address)
{
    return bond_find(core, address, CORE_ADDRESS_CLASSIC);
}

/**
 * security_key_authenticated() - Whether a link key is proof against a man in the middle.
 * @type: the key's HCI Key_Type
 * @pinLength: for a key from a PIN, the PIN's length
 *
 * Return: TRUE for an authenticated key, and for one from a PIN of the full 16 octets.
 */
static BOOL security_key_authenticated(UBYTE type, UBYTE pinLength)
{
    return (BOOL)(type == HCI_KEY_AUTHENTICATED_P192 || type == HCI_KEY_AUTHENTICATED_P256 ||
                  (type == HCI_KEY_COMBINATION && pinLength == CORE_PIN_SIZE));
}

/**
 * core_bond_authenticated() - Tell whether a bond's key is proof against a man in the middle.
 * @bond: the bond
 *
 * Return: TRUE for an LE key marked so, and for a BR/EDR key of an authenticated type or from a full PIN.
 */
BOOL core_bond_authenticated(const struct CoreBond *bond)
{
    if (bond->kind != CORE_ADDRESS_CLASSIC)
    {
        return (BOOL)((bond->flags & CORE_BOND_AUTHENTICATED) != 0);
    }

    return security_key_authenticated(bond->keyType, bond->pinLength);
}

/**
 * security_simple() - Whether a link pairs with Secure Simple Pairing.
 * @core: the core
 * @link: the link
 *
 * Return: TRUE when the controller can and the device's host says it can, or has done so.
 */
static BOOL security_simple(const struct Core *core, const struct Link *link)
{
    return (BOOL)(core_has_feature(core, HCI_FEATURE_SIMPLE_PAIRING) &&
                  (link->simple || (link->features[1][0] & HOST_SIMPLE_PAIRING_BIT)));
}

/**
 * security_satisfied() - Whether a link has what a security level needs.
 * @core: the core
 * @link: the link
 * @level: an enum CoreSecurity
 *
 * The low level asks nothing of a device that cannot pair simply; of one
 * that can, encryption.
 *
 * Return: TRUE when it has.
 */
static BOOL security_satisfied(const struct Core *core, const struct Link *link, UBYTE level)
{
    if (level == CORE_SECURITY_NONE || (level == CORE_SECURITY_LOW && !security_simple(core, link)))
    {
        return TRUE;
    }
    if (!link->encrypted)
    {
        return FALSE;
    }

    return (BOOL)(level != CORE_SECURITY_HIGH || security_key_authenticated(link->keyType, link->pinLength));
}

/**
 * security_ask() - Put a question to the user, or withdraw the one asked.
 * @core: the core
 * @link: the link
 * @kind: an enum CoreQuestionKind
 * @number: the number to compare or to show
 * @expired: what runs when nobody answers in time, NULL for a question without an answer
 */
void security_ask(struct Core *core, struct Link *link, UBYTE kind, ULONG number, TimerHandler expired)
{
    timer_cancel(&core->timers, &link->questionTimer);
    link->question = kind;
    link->questionNumber = number;
    if (expired != NULL)
    {
        timer_arm(&core->timers, &link->questionTimer, CORE_QUESTION_TIMEOUT, expired, link);
    }
    core_post(core, CORE_EVENT_PAIRING_QUESTION, kind, link_number(link));
}

/**
 * security_finish() - The raising of a link's security ended.
 * @core: the core
 * @link: the link
 * @status: an HCI status, 0 when every step succeeded
 *
 * The channels that waited go on, or close. Success of the steps is not
 * enough: the link must have what was asked for.
 */
static void security_finish(struct Core *core, struct Link *link, UBYTE status)
{
    BOOL granted = (BOOL)(status == HCI_SUCCESS && security_satisfied(core, link, link->wanted));

    timer_cancel(&core->timers, &link->securityTimer);
    link->security = SECURITY_IDLE;
    link->initiated = FALSE;
    link->wanted = CORE_SECURITY_NONE;
    if (link->pairing)
    {
        link->pairing = FALSE;
        core_post(core, CORE_EVENT_PAIRED, granted ? HCI_SUCCESS : (status != HCI_SUCCESS ? status
                                                                                           : HCI_AUTHENTICATION_FAILURE),
                  link_number(link));
    }
    link_used(core, link);
    l2cap_security_done(core, link, granted);
}

/**
 * security_withdraw() - Take back a question nobody answered: it counts as a refusal.
 * @core: the core
 * @link: the link
 *
 * The platform is told that the question is gone.
 */
static void security_withdraw(struct Core *core, struct Link *link)
{
    if (link->question == CORE_QUESTION_NONE)
    {
        return;
    }
    if (link->question != CORE_QUESTION_SHOW)
    {
        (void)core_answer(core, link_number(link), FALSE, 0, NULL);
    }
    security_ask(core, link, CORE_QUESTION_NONE, 0, NULL);
}

/**
 * security_timed_out() - Raising a link's security took too long.
 * @context: the link
 *
 * A question still shown is withdrawn.
 */
static void security_timed_out(APTR context)
{
    struct Link *link = context;

    security_withdraw(link->core, link);
    security_finish(link->core, link, HCI_AUTHENTICATION_FAILURE);
}

/**
 * security_command_done() - A command that starts a security step ended.
 * @core: the core
 * @context: the link
 * @result: how it ended; on success an event follows
 */
static void security_command_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    struct Link *link = context;

    if (result->status != HCI_SUCCESS && link->state == CORE_LINK_UP && link->security != SECURITY_IDLE)
    {
        security_finish(core, link, (UBYTE)(result->status == COMMAND_TIMEOUT ? HCI_UNSPECIFIED_ERROR
                                                                              : result->status));
    }
}

/**
 * security_encrypt() - Switch a link's encryption on.
 * @core: the core
 * @link: the link, authenticated
 *
 * Return: FALSE when the command queue is full.
 */
static BOOL security_encrypt(struct Core *core, struct Link *link)
{
    struct HciSetConnectionEncryption *encryption =
        command_new(core, HCI_SET_CONNECTION_ENCRYPTION, sizeof(*encryption));

    if (encryption == NULL)
    {
        return FALSE;
    }
    encryption->handle = le16(link->handle);
    encryption->enable = 1;
    command_send(core, security_command_done, link);
    link->security = SECURITY_ENCRYPTING;

    return TRUE;
}

/**
 * security_start() - Take the next step towards the level a link is being raised to.
 * @core: the core
 * @link: the link, with nothing under way
 *
 * A link that is not authenticated, or whose key is too weak for the
 * level, is authenticated; an authenticated one is encrypted.
 *
 * Return: FALSE when the command queue is full.
 */
static BOOL security_start(struct Core *core, struct Link *link)
{
    BOOL weak = (BOOL)(link->wanted == CORE_SECURITY_HIGH &&
                       !security_key_authenticated(link->keyType, link->pinLength));
    BOOL started;

    if (!link->authenticated || weak || link->pairing)
    {
        started = command_send_handle(core, HCI_AUTHENTICATION_REQUESTED, link->handle, security_command_done, link);
        link->security = SECURITY_AUTHENTICATING;
        link->initiated = TRUE;
    }
    else
    {
        started = security_encrypt(core, link);
    }
    if (!started)
    {
        link->security = SECURITY_IDLE;
        link->initiated = FALSE;
        return FALSE;
    }
    timer_arm(&core->timers, &link->securityTimer, CORE_SECURITY_TIMEOUT, security_timed_out, link);

    return TRUE;
}

/**
 * security_request() - Ask for a link to have what a security level needs.
 * @core: the core
 * @link: the link
 * @level: an enum CoreSecurity
 *
 * Return: an enum SecurityAnswer. When it is SECURITY_PENDING,
 * l2cap_security_done() follows.
 */
UBYTE security_request(struct Core *core, struct Link *link, UBYTE level)
{
    if (link->kind != CORE_ADDRESS_CLASSIC)
    {
        return smp_request(core, link, level);
    }
    if (security_satisfied(core, link, level))
    {
        return SECURITY_READY;
    }
    if (link->security != SECURITY_IDLE)
    {
        if (level > link->wanted)
        {
            link->wanted = level;
        }
        return SECURITY_PENDING;
    }
    link->wanted = level;
    if (!security_start(core, link))
    {
        link->wanted = CORE_SECURITY_NONE;
        return SECURITY_REFUSED;
    }

    return SECURITY_PENDING;
}

/**
 * security_link_up() - A link's slot was taken: nothing is known of the device's pairing abilities yet.
 * @link: the link, cleared
 */
void security_link_up(struct Link *link)
{
    link->remoteIo = SECURITY_UNKNOWN;
    link->remoteRequirements = SECURITY_UNKNOWN;
}

/**
 * security_busy() - Tell whether a pairing or the raising of a link's security is under way.
 * @link: the link
 *
 * Return: TRUE while it is.
 */
BOOL security_busy(const struct Link *link)
{
    return (BOOL)(link->security != SECURITY_IDLE || link->pairing || link->question != CORE_QUESTION_NONE ||
                  (link->kind != CORE_ADDRESS_CLASSIC && smp_busy(link)));
}

/**
 * security_link_down() - A link is gone: what was under way on it is over.
 * @core: the core
 * @link: the link
 */
void security_link_down(struct Core *core, struct Link *link)
{
    timer_cancel(&core->timers, &link->securityTimer);
    timer_cancel(&core->timers, &link->questionTimer);
    if (link->pairing)
    {
        link->pairing = FALSE;
        core_post(core, CORE_EVENT_PAIRED, HCI_AUTHENTICATION_FAILURE, link_number(link));
    }
}

/**
 * security_event_link_key_request() - Link Key Request event: give the controller the device's key.
 * @core: the core
 * @parameters: the device's address
 * @length: its length in octets
 *
 * Without a key, or with one that is not proof against a man in the
 * middle when the level being raised to needs that, the answer is "none":
 * the controller then pairs.
 */
void security_event_link_key_request(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct BondSlot *slot = security_bond(core, parameters);
    struct Link *link = link_by_address(core, parameters);
    struct HciLinkKeyReply *reply = NULL;
    BOOL weak = (BOOL)(slot != NULL && link != NULL && link->wanted == CORE_SECURITY_HIGH &&
                       !security_key_authenticated(slot->bond.keyType, slot->bond.pinLength));

    (void)length;
    if (slot != NULL && !weak)
    {
        reply = command_new(core, HCI_LINK_KEY_REQUEST_REPLY, sizeof(*reply));
    }
    if (reply == NULL)
    {
        (void)command_send_address(core, HCI_LINK_KEY_REQUEST_NEGATIVE_REPLY, parameters);
        return;
    }
    core_copy(reply->address, parameters, HCI_ADDRESS_SIZE);
    core_copy(reply->key, slot->bond.key, HCI_KEY_SIZE);
    command_send(core, NULL, NULL);
    if (link != NULL)
    {
        link->keyType = slot->bond.keyType;
        link->pinLength = slot->bond.pinLength;
    }
}

/**
 * security_keep() - Whether a new link key is stored.
 * @link: the link it was made on, or NULL
 * @type: its HCI Key_Type
 *
 * A key from a PIN always is; a debug key never. A key from Secure Simple
 * Pairing is when neither side asked for no bonding.
 *
 * Return: TRUE when the key becomes a bond.
 */
static BOOL security_keep(const struct Link *link, UBYTE type)
{
    if (type == HCI_KEY_COMBINATION)
    {
        return TRUE;
    }
    if (type == HCI_KEY_DEBUG || link == NULL)
    {
        return FALSE;
    }

    return (BOOL)((link->localRequirements & BONDING_MASK) != 0 &&
                  (link->remoteRequirements == SECURITY_UNKNOWN || (link->remoteRequirements & BONDING_MASK) != 0));
}

/**
 * security_store() - Put a link key into the bond table.
 * @core: the core
 * @notification: the Link Key Notification event
 * @type: the key's type
 * @pinLength: for a key from a PIN, the PIN's length
 *
 * The device's old key is replaced. With every slot taken the key is not kept.
 */
static void security_store(struct Core *core, const struct HciLinkKeyNotification *notification, UBYTE type,
                           UBYTE pinLength)
{
    struct BondSlot *slot = bond_new(core, notification->address, CORE_ADDRESS_CLASSIC);

    if (slot == NULL)
    {
        return;
    }
    core_copy(slot->bond.key, notification->key, HCI_KEY_SIZE);
    slot->bond.flags = 0;
    slot->bond.keyType = type;
    slot->bond.pinLength = pinLength;
    core_post(core, CORE_EVENT_BOND_CHANGED, 0, (UWORD)(slot - core->bonds));
}

/**
 * security_event_link_key_notification() - Link Key Notification event: a pairing made a key.
 * @core: the core
 * @parameters: struct HciLinkKeyNotification
 * @length: its length in octets
 *
 * A key of all zeros is refused and the link dropped. A "changed" key
 * keeps the type of the key it replaces; some controllers report it for a
 * first pairing with a PIN, where it is a plain combination key. The new
 * key of a device that has a bond always replaces the stored one: the old
 * key is of no use any more.
 */
void security_event_link_key_notification(struct Core *core, const UBYTE *parameters, ULONG length)
{
    static const UBYTE zero[HCI_KEY_SIZE];
    const struct HciLinkKeyNotification *notification = (const struct HciLinkKeyNotification *)parameters;
    struct Link *link = link_by_address(core, notification->address);
    const struct BondSlot *old = security_bond(core, notification->address);
    UBYTE type = notification->type;

    (void)length;
    if (core_same_octets(notification->key, zero, HCI_KEY_SIZE))
    {
        if (link != NULL)
        {
            link_drop(core, link, HCI_AUTHENTICATION_FAILURE);
        }
        return;
    }
    if (type == HCI_KEY_CHANGED)
    {
        type = old != NULL ? old->bond.keyType : HCI_KEY_COMBINATION;
    }
    if (link != NULL)
    {
        link->keyType = type;
    }
    if (old != NULL || security_keep(link, type))
    {
        security_store(core, notification, type,
                       (UBYTE)(link != NULL && type == HCI_KEY_COMBINATION ? link->pinLength : 0));
    }
}

/**
 * security_question_expired() - Nobody answered a pairing question in time: that is a refusal.
 * @context: the link
 */
static void security_question_expired(APTR context)
{
    struct Link *link = context;

    security_withdraw(link->core, link);
}

/**
 * security_event_pin_code_request() - PIN Code Request event: a device that cannot pair simply wants its PIN.
 * @core: the core
 * @parameters: the device's address
 * @length: its length in octets
 */
void security_event_pin_code_request(struct Core *core, const UBYTE *parameters, ULONG length)
{
    struct Link *link = link_by_address(core, parameters);

    (void)length;
    if (link == NULL || !core->agent)
    {
        (void)command_send_address(core, HCI_PIN_CODE_REQUEST_NEGATIVE_REPLY, parameters);
        return;
    }
    security_ask(core, link, CORE_QUESTION_PIN, 0, security_question_expired);
}

/**
 * security_requirements() - The Authentication_Requirements to state in a pairing.
 * @core: the core
 * @link: the link
 *
 * When we started it: dedicated bonding for a pairing asked for as such,
 * general bonding for a channel that needs authentication, none for less;
 * with protection against a man in the middle whenever we can tell the
 * user something, and always for the high level. When the device started
 * it: its own kind of bonding, with that protection when both sides can
 * tell their users something.
 *
 * Return: HciAuthentication flags.
 */
static UBYTE security_requirements(const struct Core *core, const struct Link *link)
{
    UBYTE bonding = 0;
    BOOL protection;

    if (link->initiated)
    {
        if (link->pairing)
        {
            bonding = HCI_AUTHENTICATION_DEDICATED;
        }
        else if (link->wanted >= CORE_SECURITY_MEDIUM)
        {
            bonding = HCI_AUTHENTICATION_GENERAL;
        }
        protection = (BOOL)((core->agent && bonding != 0) || link->wanted == CORE_SECURITY_HIGH);
    }
    else
    {
        bonding = link->remoteRequirements == SECURITY_UNKNOWN ? 0 : (UBYTE)(link->remoteRequirements & BONDING_MASK);
        protection = (BOOL)(bonding != 0 && core->agent && link->remoteIo != HCI_IO_NONE);
    }

    return (UBYTE)(bonding | (protection ? HCI_AUTHENTICATION_MITM : 0));
}

/**
 * security_event_io_capability_request() - IO Capability Request event: say what this end can show and ask.
 * @core: the core
 * @parameters: the device's address
 * @length: its length in octets
 *
 * A pairing the device started is refused while nobody is there to give
 * the user's consent.
 */
void security_event_io_capability_request(struct Core *core, const UBYTE *parameters, ULONG length)
{
    struct Link *link = link_by_address(core, parameters);
    struct HciIoCapabilityReply *reply = NULL;

    (void)length;
    if (link != NULL && (link->initiated || core->agent))
    {
        reply = command_new(core, HCI_IO_CAPABILITY_REQUEST_REPLY, sizeof(*reply));
    }
    if (reply == NULL)
    {
        struct HciRejectConnectionRequest *refusal =
            command_new(core, HCI_IO_CAPABILITY_REQUEST_NEGATIVE_REPLY, sizeof(*refusal));

        if (refusal != NULL)
        {
            core_copy(refusal->address, parameters, HCI_ADDRESS_SIZE);
            refusal->reason = HCI_PAIRING_NOT_ALLOWED;
            command_send(core, NULL, NULL);
        }
        return;
    }
    link->simple = TRUE;
    link->localRequirements = security_requirements(core, link);
    core_copy(reply->address, parameters, HCI_ADDRESS_SIZE);
    reply->ioCapability = core->agent ? HCI_IO_DISPLAY_YES_NO : HCI_IO_NONE;
    reply->requirements = link->localRequirements;
    command_send(core, NULL, NULL);
}

/**
 * security_event_io_capability_response() - IO Capability Response event: what the device can show and ask.
 * @core: the core
 * @parameters: struct HciIoCapabilityReply
 * @length: its length in octets
 */
void security_event_io_capability_response(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciIoCapabilityReply *response = (const struct HciIoCapabilityReply *)parameters;
    struct Link *link = link_by_address(core, response->address);

    (void)length;
    if (link != NULL)
    {
        link->simple = TRUE;
        link->remoteIo = response->ioCapability;
        link->remoteRequirements = response->requirements;
    }
}

/**
 * security_just_works() - Whether a pairing has no number to compare.
 * @core: the core
 * @link: the link
 *
 * Return: TRUE when neither side's wish for protection against a man in
 * the middle can be met: each either did not ask, or the other has
 * nothing to show.
 */
static BOOL security_just_works(const struct Core *core, const struct Link *link)
{
    BOOL localWish = (BOOL)((link->localRequirements & HCI_AUTHENTICATION_MITM) && link->remoteIo != HCI_IO_NONE);
    BOOL remoteWish = (BOOL)(link->remoteRequirements != SECURITY_UNKNOWN &&
                             (link->remoteRequirements & HCI_AUTHENTICATION_MITM) && core->agent);

    return (BOOL)(!localWish && !remoteWish);
}

/**
 * security_event_user_confirmation_request() - User Confirmation Request event.
 * @core: the core
 * @parameters: struct HciPasskeyReply: the device's address and the number
 * @length: its length in octets
 *
 * With a number to compare the user is asked whether the device shows it.
 * Without: a pairing we started with a device that has no key yet is
 * accepted at once; one the device started, or one that replaces a key,
 * needs the user's consent. The high level cannot be had from a device
 * with nothing to show.
 */
void security_event_user_confirmation_request(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciPasskeyReply *request = (const struct HciPasskeyReply *)parameters;
    struct Link *link = link_by_address(core, request->address);
    BOOL refused = (BOOL)(link == NULL || (link->wanted == CORE_SECURITY_HIGH && link->remoteIo == HCI_IO_NONE));

    (void)length;
    if (!refused && security_just_works(core, link))
    {
        if (link->initiated && security_bond(core, request->address) == NULL)
        {
            (void)command_send_address(core, HCI_USER_CONFIRMATION_REQUEST_REPLY, request->address);
            return;
        }
        refused = (BOOL)!core->agent;
        if (!refused)
        {
            security_ask(core, link, CORE_QUESTION_CONSENT, 0, security_question_expired);
            return;
        }
    }
    if (refused || !core->agent)
    {
        (void)command_send_address(core, HCI_USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY, request->address);
        return;
    }
    security_ask(core, link, CORE_QUESTION_CONFIRM, le32(request->number), security_question_expired);
}

/**
 * security_event_user_passkey_request() - User Passkey Request event: the device shows a number to type here.
 * @core: the core
 * @parameters: the device's address
 * @length: its length in octets
 */
void security_event_user_passkey_request(struct Core *core, const UBYTE *parameters, ULONG length)
{
    struct Link *link = link_by_address(core, parameters);

    (void)length;
    if (link == NULL || !core->agent)
    {
        (void)command_send_address(core, HCI_USER_PASSKEY_REQUEST_NEGATIVE_REPLY, parameters);
        return;
    }
    security_ask(core, link, CORE_QUESTION_PASSKEY, 0, security_question_expired);
}

/**
 * security_event_user_passkey_notification() - User Passkey Notification event: a number to type on the device.
 * @core: the core
 * @parameters: struct HciPasskeyReply: the device's address and the passkey
 * @length: its length in octets
 */
void security_event_user_passkey_notification(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciPasskeyReply *notification = (const struct HciPasskeyReply *)parameters;
    struct Link *link = link_by_address(core, notification->address);

    (void)length;
    if (link != NULL)
    {
        security_ask(core, link, CORE_QUESTION_SHOW, le32(notification->number), NULL);
    }
}

/**
 * security_event_simple_pairing_complete() - Simple Pairing Complete event.
 * @core: the core
 * @parameters: struct HciSimplePairingComplete
 * @length: its length in octets
 *
 * A question still shown is withdrawn. The outcome of a pairing the device
 * started is told here; of one we started, when the authentication ends.
 */
void security_event_simple_pairing_complete(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciSimplePairingComplete *complete = (const struct HciSimplePairingComplete *)parameters;
    struct Link *link = link_by_address(core, complete->address);

    (void)length;
    if (link == NULL)
    {
        return;
    }
    if (link->question != CORE_QUESTION_NONE)
    {
        security_ask(core, link, CORE_QUESTION_NONE, 0, NULL);
    }
    if (!link->initiated)
    {
        core_post(core, CORE_EVENT_PAIRED, complete->status, link_number(link));
    }
}

/**
 * security_event_authentication_complete() - Authentication Complete event.
 * @core: the core
 * @parameters: struct HciAuthenticationComplete
 * @length: its length in octets
 *
 * An authenticated link is encrypted next. A device that has forgotten
 * its key has its bond marked.
 */
void security_event_authentication_complete(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciAuthenticationComplete *complete = (const struct HciAuthenticationComplete *)parameters;
    struct Link *link = link_by_handle(core, le16(complete->handle));

    (void)length;
    if (link == NULL || link->security != SECURITY_AUTHENTICATING)
    {
        return;
    }
    security_key_tried(core, link, complete->status);
    if (complete->status != HCI_SUCCESS)
    {
        security_finish(core, link, complete->status);
        return;
    }
    link->authenticated = TRUE;
    if (link->encrypted)
    {
        security_finish(core, link, HCI_SUCCESS);
    }
    else if (!security_encrypt(core, link))
    {
        security_finish(core, link, HCI_UNSPECIFIED_ERROR);
    }
}

/**
 * security_key_size_done() - Read Encryption Key Size ended: a key too short is no encryption.
 * @core: the core
 * @context: the link
 * @result: how it ended; a success returns struct HciEncryptionKeySize
 */
static void security_key_size_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    struct Link *link = context;
    const struct HciEncryptionKeySize *size = (const struct HciEncryptionKeySize *)result->parameters;

    if (link->state != CORE_LINK_UP || link->security != SECURITY_KEY_SIZE)
    {
        return;
    }
    if (result->status == HCI_SUCCESS && result->length >= sizeof(*size) && size->size >= CORE_KEY_SIZE_MINIMUM)
    {
        security_finish(core, link, HCI_SUCCESS);
        return;
    }
    link->encrypted = FALSE;
    security_finish(core, link, HCI_AUTHENTICATION_FAILURE);
    link_drop(core, link, HCI_AUTHENTICATION_FAILURE);
}

/**
 * security_encrypted() - A link's encryption is on: check the key's size, where the controller can tell.
 * @core: the core
 * @link: the link
 */
static void security_encrypted(struct Core *core, struct Link *link)
{
    if (core_has_command(core, HCI_SUPPORTED_READ_ENCRYPTION_KEY_SIZE) &&
        command_send_handle(core, HCI_READ_ENCRYPTION_KEY_SIZE, link->handle, security_key_size_done, link))
    {
        link->security = SECURITY_KEY_SIZE;
        return;
    }
    security_finish(core, link, HCI_SUCCESS);
}

/**
 * security_event_encryption_change() - Encryption Change event.
 * @core: the core
 * @parameters: struct HciEncryptionChange
 * @length: its length in octets
 *
 * Encryption that is on means the device is authenticated, whoever asked
 * for it. A failure on a link in use drops the link.
 */
void security_event_encryption_change(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciEncryptionChange *change = (const struct HciEncryptionChange *)parameters;
    struct Link *link = link_by_handle(core, le16(change->handle));

    (void)length;
    if (link == NULL || link->state != CORE_LINK_UP)
    {
        return;
    }
    if (link->kind != CORE_ADDRESS_CLASSIC)
    {
        smp_encryption_changed(core, link, change->status, (BOOL)(change->enabled != 0));
        return;
    }
    if (change->status != HCI_SUCCESS)
    {
        security_finish(core, link, change->status);
        link_drop(core, link, HCI_AUTHENTICATION_FAILURE);
        return;
    }
    link->encrypted = (BOOL)(change->enabled != 0);
    link->authenticated = (BOOL)(link->authenticated || link->encrypted);
    core_post(core, CORE_EVENT_LINK_CHANGED, 0, link_number(link));
    if (link->encrypted)
    {
        security_encrypted(core, link);
    }
    else if (link->security != SECURITY_IDLE)
    {
        security_finish(core, link, HCI_AUTHENTICATION_FAILURE);
    }
}

/**
 * security_event_key_refresh() - Encryption Key Refresh Complete event: an LE link's encryption was started again.
 * @core: the core
 * @parameters: struct HciEncryptionKeyRefreshComplete
 * @length: its length in octets
 */
void security_event_key_refresh(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciEncryptionKeyRefreshComplete *complete = (const struct HciEncryptionKeyRefreshComplete *)parameters;
    struct Link *link = link_by_handle(core, le16(complete->handle));

    (void)length;
    if (link != NULL && link->state == CORE_LINK_UP && link->kind != CORE_ADDRESS_CLASSIC)
    {
        smp_encryption_changed(core, link, complete->status, TRUE);
    }
}

/**
 * security_event_remote_host_features() - Remote Host Supported Features Notification event.
 * @core: the core
 * @parameters: struct HciRemoteHostFeatures
 * @length: its length in octets
 */
void security_event_remote_host_features(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciRemoteHostFeatures *notification = (const struct HciRemoteHostFeatures *)parameters;
    struct Link *link = link_by_address(core, notification->address);

    (void)length;
    if (link != NULL)
    {
        core_copy(link->features[1], notification->features, HCI_FEATURES_SIZE);
    }
}

/**
 * core_set_agent() - Say whether somebody answers pairing questions.
 * @core: the core
 * @present: somebody does
 *
 * Without, every question is a refusal, and a device cannot start a pairing.
 */
void core_set_agent(struct Core *core, BOOL present)
{
    core->agent = present;
}

/**
 * core_pair() - Pair with a connected device, to bond with it.
 * @core: the core
 * @link: the link's number
 *
 * CORE_EVENT_PAIRED follows, with questions for the user before it where
 * the pairing needs them.
 *
 * Return: an enum CoreResult.
 */
LONG core_pair(struct Core *core, ULONG link)
{
    struct Link *found = link < CORE_LINKS_MAX ? &core->links[link] : NULL;

    if (found == NULL || found->state != CORE_LINK_UP)
    {
        return CORE_ERROR_UNKNOWN;
    }
    if (found->kind != CORE_ADDRESS_CLASSIC)
    {
        return smp_pair(core, found);
    }
    if (found->security != SECURITY_IDLE || found->pairing)
    {
        return CORE_ERROR_BUSY;
    }
    found->pairing = TRUE;
    found->wanted = CORE_SECURITY_MEDIUM;
    if (!security_start(core, found))
    {
        found->pairing = FALSE;
        found->wanted = CORE_SECURITY_NONE;
        return CORE_ERROR_FULL;
    }

    return CORE_OK;
}

/**
 * core_question() - Copy out the pairing question a link asks.
 * @core: the core
 * @link: the link's number
 * @question: where to
 *
 * Return: FALSE when there is no such link.
 */
BOOL core_question(const struct Core *core, ULONG link, struct CoreQuestion *question)
{
    if (link >= CORE_LINKS_MAX)
    {
        return FALSE;
    }
    question->kind = core->links[link].question;
    question->number = core->links[link].questionNumber;

    return TRUE;
}

/**
 * security_answer_pin() - Answer the question for the device's PIN.
 * @core: the core
 * @link: the link
 * @pin: the PIN, 1 to 16 characters; NULL or anything else refuses
 */
static void security_answer_pin(struct Core *core, struct Link *link, const char *pin)
{
    struct HciPinCodeReply *reply = NULL;
    ULONG length = 0;

    while (pin != NULL && pin[length] != '\0' && length <= CORE_PIN_SIZE)
    {
        length++;
    }
    if (length >= 1 && length <= CORE_PIN_SIZE)
    {
        reply = command_new(core, HCI_PIN_CODE_REQUEST_REPLY, sizeof(*reply));
    }
    if (reply == NULL)
    {
        (void)command_send_address(core, HCI_PIN_CODE_REQUEST_NEGATIVE_REPLY, link->address.octets);
        return;
    }
    core_copy(reply->address, link->address.octets, HCI_ADDRESS_SIZE);
    reply->length = (UBYTE)length;
    core_copy(reply->pin, pin, length);
    command_send(core, NULL, NULL);
    link->pinLength = (UBYTE)length;
}

/**
 * security_answer_passkey() - Answer the question for the number the device shows.
 * @core: the core
 * @link: the link
 * @accept: the user typed a number
 * @number: the number
 */
static void security_answer_passkey(struct Core *core, struct Link *link, BOOL accept, ULONG number)
{
    struct HciPasskeyReply *reply = accept ? command_new(core, HCI_USER_PASSKEY_REQUEST_REPLY, sizeof(*reply)) : NULL;

    if (reply == NULL)
    {
        (void)command_send_address(core, HCI_USER_PASSKEY_REQUEST_NEGATIVE_REPLY, link->address.octets);
        return;
    }
    core_copy(reply->address, link->address.octets, HCI_ADDRESS_SIZE);
    reply->number = le32(number);
    command_send(core, NULL, NULL);
}

/**
 * security_link() - The link a platform call names.
 * @core: the core
 * @number: the link's number
 *
 * Return: the link, NULL when there is no such link.
 */
static struct Link *security_link(struct Core *core, ULONG number)
{
    if (number >= CORE_LINKS_MAX || core->links[number].state == CORE_LINK_FREE)
    {
        return NULL;
    }

    return &core->links[number];
}

/**
 * core_answer() - Answer the pairing question a link asks.
 * @core: the core
 * @link: the link's number
 * @accept: the user said yes, or typed what was asked for
 * @number: for CORE_QUESTION_PASSKEY: the number typed
 * @pin: for CORE_QUESTION_PIN: the PIN typed, 1 to 16 characters
 *
 * Return: an enum CoreResult; CORE_ERROR_BUSY when the link asks nothing that takes an answer.
 */
LONG core_answer(struct Core *core, ULONG link, BOOL accept, ULONG number, const char *pin)
{
    struct Link *found = security_link(core, link);

    if (found == NULL)
    {
        return CORE_ERROR_UNKNOWN;
    }
    if (found->kind != CORE_ADDRESS_CLASSIC)
    {
        return smp_answer(core, found, accept, number);
    }

    UBYTE kind = found->question;

    if (kind == CORE_QUESTION_NONE || kind == CORE_QUESTION_SHOW)
    {
        return CORE_ERROR_BUSY;
    }
    timer_cancel(&core->timers, &found->questionTimer);
    found->question = CORE_QUESTION_NONE;
    if (kind == CORE_QUESTION_PIN)
    {
        security_answer_pin(core, found, accept ? pin : NULL);
    }
    else if (kind == CORE_QUESTION_PASSKEY)
    {
        security_answer_passkey(core, found, accept, number);
    }
    else
    {
        (void)command_send_address(core, accept ? HCI_USER_CONFIRMATION_REQUEST_REPLY
                                                : HCI_USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY,
                                   found->address.octets);
    }

    return CORE_OK;
}

/**
 * core_bond_add() - Give the core a device's stored keys.
 * @core: the core
 * @bond: the keys; the device's old ones are replaced
 *
 * Return: an enum CoreResult; CORE_ERROR_FULL when every slot is taken.
 */
LONG core_bond_add(struct Core *core, const struct CoreBond *bond)
{
    struct BondSlot *slot = bond_new(core, bond->address.octets, bond->kind);

    if (slot == NULL)
    {
        return CORE_ERROR_FULL;
    }
    slot->bond = *bond;
    slot->bond.flags &= (UBYTE)~CORE_BOND_RECONNECT;

    return CORE_OK;
}

/**
 * core_bond_remove() - Forget a device's keys.
 * @core: the core
 * @address: the device
 * @kind: its enum CoreAddressKind
 *
 * CORE_EVENT_BOND_CHANGED follows for the slot, which core_bond() then reports empty.
 *
 * Return: an enum CoreResult; CORE_ERROR_UNKNOWN when the device has no key.
 */
LONG core_bond_remove(struct Core *core, const struct CoreAddress *address, UBYTE kind)
{
    struct BondSlot *slot = bond_find(core, address->octets, kind);

    if (slot == NULL)
    {
        return CORE_ERROR_UNKNOWN;
    }
    core_clear(slot, sizeof(*slot));
    core_post(core, CORE_EVENT_BOND_CHANGED, 0, (UWORD)(slot - core->bonds));
    le_scan_update(core);

    return CORE_OK;
}

/**
 * core_bond() - Copy out the link key in a slot.
 * @core: the core
 * @slot: the slot's number, from an event or counting from 0
 * @bond: where to
 *
 * Return: FALSE when the slot holds no key, or there is no such slot.
 */
BOOL core_bond(const struct Core *core, ULONG slot, struct CoreBond *bond)
{
    if (slot >= CORE_BONDS_MAX || !core->bonds[slot].used)
    {
        return FALSE;
    }
    *bond = core->bonds[slot].bond;

    return TRUE;
}
