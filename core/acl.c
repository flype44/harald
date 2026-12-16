/* SPDX-License-Identifier: MPL-2.0 */
/*
 * acl.c - the data path: L2CAP PDUs to and from HCI ACL data packets.
 *
 * Outgoing PDUs queue per link and are cut into fragments of the
 * controller's packet length. Each fragment costs one credit of the
 * controller's pool; Number Of Completed Packets returns them, and a link
 * that goes down returns what it had outstanding. Among links with data
 * waiting, the one with the fewest fragments outstanding sends next, so a
 * slow link never blocks another.
 *
 * Incoming fragments are put together per link. Buffers come from one
 * pool, fixed at start; nothing is allocated here.
 */

#include "core/core_private.h"

#define L2CAP_LENGTH_SIZE 2u /* the PDU's first field: the payload's length */
#define L2CAP_HEADER_SIZE 4u /* that and the channel ID */
#define OCTET_BITS 8u        /* bits in an octet */

/**
 * acl_reset() - Make the pool whole and give the controller's credits back.
 * @core: the core, with every link down
 */
void acl_reset(struct Core *core)
{
    core->freeBuffers = NULL;
    for (ULONG index = 0; index < CORE_BUFFERS; index++)
    {
        core->buffers[index].next = core->freeBuffers;
        core->freeBuffers = &core->buffers[index];
    }
    core->aclCredits = core->adapter.aclPackets;
    core->leCredits = core->adapter.lePackets;
}

/**
 * acl_own_pool() - Tell whether a link's packets go into the controller's LE buffers.
 * @core: the core
 * @link: the link
 *
 * Return: TRUE for an LE link on a controller with LE buffers of their
 * own; FALSE when the link uses the BR/EDR buffers.
 */
static BOOL acl_own_pool(const struct Core *core, const struct Link *link)
{
    return (BOOL)(link->kind != CORE_ADDRESS_CLASSIC && core->adapter.leLength != 0);
}

/**
 * acl_credits() - The credits a link's packets are counted against.
 * @core: the core
 * @link: the link
 *
 * Return: the count of packets the controller has room for.
 */
static UWORD *acl_credits(struct Core *core, const struct Link *link)
{
    return acl_own_pool(core, link) ? &core->leCredits : &core->aclCredits;
}

/**
 * acl_total() - How many packets the controller buffers for links like this one.
 * @core: the core
 * @link: the link
 *
 * Return: the size of the link's credit pool.
 */
static UWORD acl_total(const struct Core *core, const struct Link *link)
{
    return acl_own_pool(core, link) ? core->adapter.lePackets : core->adapter.aclPackets;
}

/**
 * acl_fragment_room() - The largest data packet the controller takes for a link.
 * @core: the core
 * @link: the link
 *
 * Return: the length in octets, at most what the core cuts PDUs into.
 */
static ULONG acl_fragment_room(const struct Core *core, const struct Link *link)
{
    ULONG room = acl_own_pool(core, link) ? core->adapter.leLength : core->adapter.aclLength;

    return room < CORE_FRAGMENT_MAX ? room : CORE_FRAGMENT_MAX;
}

/**
 * acl_buffer() - Take a buffer from the pool.
 * @core: the core
 *
 * Return: the buffer, empty; NULL when the pool is used up.
 */
struct Buffer *acl_buffer(struct Core *core)
{
    struct Buffer *buffer = core->freeBuffers;

    if (buffer != NULL)
    {
        core->freeBuffers = buffer->next;
        buffer->next = NULL;
        buffer->length = 0;
        buffer->sent = 0;
    }

    return buffer;
}

/**
 * acl_release() - Give a buffer back to the pool.
 * @core: the core
 * @buffer: the buffer, in no queue
 */
void acl_release(struct Core *core, struct Buffer *buffer)
{
    buffer->next = core->freeBuffers;
    core->freeBuffers = buffer;
}

/**
 * acl_send() - Queue a PDU on a link and send what the controller has room for.
 * @core: the core
 * @link: the link, up
 * @buffer: the PDU; the data path owns it from here
 */
void acl_send(struct Core *core, struct Link *link, struct Buffer *buffer)
{
    buffer->next = NULL;
    if (link->sending.first == NULL)
    {
        link->sending.first = buffer;
    }
    else
    {
        link->sending.last->next = buffer;
    }
    link->sending.last = buffer;
    acl_pump(core);
}

/**
 * acl_next_link() - Choose the link that sends the next fragment.
 * @core: the core
 *
 * Return: the link with data waiting and room in the controller that has
 * the fewest fragments outstanding, NULL when there is none.
 */
static struct Link *acl_next_link(struct Core *core)
{
    struct Link *best = NULL;

    for (ULONG index = 0; index < CORE_LINKS_MAX; index++)
    {
        struct Link *link = &core->links[index];

        if (link->state == CORE_LINK_UP && link->sending.first != NULL && *acl_credits(core, link) > 0 &&
            (best == NULL || link->outstanding < best->outstanding))
        {
            best = link;
        }
    }

    return best;
}

/**
 * acl_send_fragment() - Hand the next fragment of a link's oldest PDU to the transport.
 * @core: the core
 * @link: the link, with a PDU waiting
 *
 * The first fragment of a PDU is marked non-flushable when the controller
 * can, as nothing here is ever to be flushed; on an LE link that is the
 * only marking there is.
 *
 * Return: FALSE when the transport has no room.
 */
static BOOL acl_send_fragment(struct Core *core, struct Link *link)
{
    struct Buffer *buffer = link->sending.first;
    struct HciAclHeader *header = (struct HciAclHeader *)(core->fragment + 1);
    ULONG room = acl_fragment_room(core, link);
    ULONG left = (ULONG)buffer->length - buffer->sent;
    ULONG size = left < room ? left : room;
    UWORD boundary = HCI_ACL_CONTINUE;

    if (buffer->sent == 0)
    {
        BOOL noFlush = (BOOL)(link->kind != CORE_ADDRESS_CLASSIC || core_has_feature(core, HCI_FEATURE_NO_FLUSH));

        boundary = noFlush ? HCI_ACL_START_NO_FLUSH : HCI_ACL_START;
    }
    core->fragment[0] = HCI_PACKET_ACL;
    header->handle = le16((UWORD)(link->handle | (boundary << HCI_ACL_BOUNDARY_SHIFT)));
    header->length = le16((UWORD)size);
    core_copy(header + 1, buffer->data + buffer->sent, size);
    if (!core->ops->send(core->context, core->fragment, 1u + (ULONG)sizeof(*header) + size))
    {
        return FALSE;
    }
    buffer->sent = (UWORD)(buffer->sent + size);
    link->outstanding++;
    (*acl_credits(core, link))--;
    if (buffer->sent == buffer->length)
    {
        link->sending.first = buffer->next;
        acl_release(core, buffer);
        l2cap_room(core);
    }

    return TRUE;
}

/**
 * acl_pump() - Send fragments while the controller and the transport have room.
 * @core: the core
 */
void acl_pump(struct Core *core)
{
    for (;;)
    {
        struct Link *link = acl_next_link(core);

        if (link == NULL || !acl_send_fragment(core, link))
        {
            return;
        }
    }
}

/**
 * acl_link_down() - A link is gone: free its buffers and take back its credits.
 * @core: the core
 * @link: the link
 *
 * The controller does not report the packets it still held for the link.
 * With no link left that shares its credits the pool is whole again by
 * definition.
 */
void acl_link_down(struct Core *core, struct Link *link)
{
    UWORD *credits = acl_credits(core, link);
    UWORD total = acl_total(core, link);
    BOOL others = FALSE;

    while (link->sending.first != NULL)
    {
        struct Buffer *buffer = link->sending.first;

        link->sending.first = buffer->next;
        acl_release(core, buffer);
    }
    if (link->receiving != NULL)
    {
        acl_release(core, link->receiving);
        link->receiving = NULL;
    }
    for (ULONG index = 0; index < CORE_LINKS_MAX; index++)
    {
        const struct Link *other = &core->links[index];

        others = (BOOL)(others || (other != link && other->state == CORE_LINK_UP && acl_credits(core, other) == credits));
    }
    *credits = (UWORD)(*credits + link->outstanding);
    if (!others || *credits > total)
    {
        *credits = total;
    }
    link->outstanding = 0;
    link->dropping = FALSE;
    acl_pump(core);
}

/**
 * acl_give_back() - Credits of a link's pool come back.
 * @core: the core
 * @link: the link
 * @count: how many
 */
static void acl_give_back(struct Core *core, const struct Link *link, UWORD count)
{
    UWORD *credits = acl_credits(core, link);
    UWORD total = acl_total(core, link);

    *credits = (UWORD)(*credits + count);
    if (*credits > total)
    {
        *credits = total;
    }
}

/**
 * acl_event_completed_packets() - Number Of Completed Packets event: credits come back.
 * @core: the core
 * @parameters: the count, then struct HciCompletedPackets each
 * @length: their length in octets
 *
 * A count larger than what the link has outstanding is cut to that, and
 * the pool never grows past the controller's total: both happen with real
 * controllers. An unknown handle is ignored.
 */
void acl_event_completed_packets(struct Core *core, const UBYTE *parameters, ULONG length)
{
    const struct HciCompletedPackets *entries = (const struct HciCompletedPackets *)(parameters + 1);
    ULONG count = parameters[0];

    if (length < 1 + count * sizeof(*entries))
    {
        return;
    }
    for (ULONG index = 0; index < count; index++)
    {
        struct Link *link = link_by_handle(core, (UWORD)(le16(entries[index].handle) & HCI_HANDLE_MASK));
        UWORD completed = le16(entries[index].count);

        if (link != NULL)
        {
            if (completed > link->outstanding)
            {
                completed = link->outstanding;
            }
            link->outstanding = (UWORD)(link->outstanding - completed);
            acl_give_back(core, link, completed);
        }
    }
    acl_pump(core);
}

/**
 * acl_wanted() - The length of the PDU a link is putting together.
 * @buffer: the PDU so far
 *
 * Return: the whole PDU's length, 0 while its length field is not in yet.
 */
static ULONG acl_wanted(const struct Buffer *buffer)
{
    if (buffer->length < L2CAP_LENGTH_SIZE)
    {
        return 0;
    }

    return L2CAP_HEADER_SIZE + (ULONG)(buffer->data[0] | (buffer->data[1] << OCTET_BITS));
}

/**
 * acl_start() - A first fragment arrived: start a new PDU on the link.
 * @core: the core
 * @link: the link
 *
 * A PDU that was still incomplete is thrown away. Without a free buffer
 * the new PDU is thrown away as it comes.
 */
static void acl_start(struct Core *core, struct Link *link)
{
    if (link->receiving != NULL)
    {
        acl_release(core, link->receiving);
    }
    link->receiving = acl_buffer(core);
    link->dropping = (BOOL)(link->receiving == NULL);
}

/**
 * acl_append() - Add a fragment's data to the PDU a link is putting together.
 * @core: the core
 * @link: the link, with a PDU started
 * @data: the fragment's data
 * @length: its length in octets
 *
 * A PDU longer than a buffer, or a fragment that runs past the PDU's
 * stated length when that came in an earlier fragment, throws the PDU
 * away. A first fragment longer than its own stated length is cut to it.
 * A whole PDU goes to L2CAP, which owns the buffer from then on.
 */
static void acl_append(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    struct Buffer *buffer = link->receiving;
    ULONG before = acl_wanted(buffer);

    if (length > CORE_PDU_MAX - buffer->length || (before != 0 && buffer->length + length > before))
    {
        acl_release(core, buffer);
        link->receiving = NULL;
        link->dropping = TRUE;
        return;
    }
    core_copy(buffer->data + buffer->length, data, length);
    buffer->length = (UWORD)(buffer->length + length);

    ULONG wanted = acl_wanted(buffer);

    if (wanted != 0 && buffer->length >= wanted)
    {
        buffer->length = (UWORD)wanted;
        link->receiving = NULL;
        l2cap_receive(core, link, buffer);
    }
}

/**
 * acl_receive() - Take one HCI ACL data packet from the controller.
 * @core: the core
 * @packet: the packet, header first
 * @length: its length in octets
 *
 * A packet shorter than it says, a broadcast, or one for a handle that is
 * no link, is dropped; so is a continuing fragment with nothing to
 * continue.
 */
void acl_receive(struct Core *core, const UBYTE *packet, ULONG length)
{
    const struct HciAclHeader *header = (const struct HciAclHeader *)packet;

    if (length < sizeof(*header) || le16(header->length) > length - sizeof(*header))
    {
        return;
    }

    UWORD handle = le16(header->handle);
    struct Link *link = link_by_handle(core, (UWORD)(handle & HCI_HANDLE_MASK));
    UBYTE boundary = (UBYTE)((handle >> HCI_ACL_BOUNDARY_SHIFT) & HCI_ACL_BOUNDARY_MASK);

    if (link == NULL || (handle >> HCI_ACL_BROADCAST_SHIFT) != 0)
    {
        return;
    }
    if (boundary != HCI_ACL_CONTINUE)
    {
        acl_start(core, link);
    }
    if (link->receiving != NULL && !link->dropping)
    {
        acl_append(core, link, (const UBYTE *)(header + 1), le16(header->length));
    }
}
