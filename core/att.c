/* SPDX-License-Identifier: MPL-2.0 */
/*
 * att.c - the attribute protocol on an LE link: the bearer under the GATT
 * client (gatt.c).
 *
 * One request is out at a time, our Exchange MTU Request first, and each
 * has CORE_ATT_RESPONSE_TIME to be answered. A transaction that times out
 * leaves the bearer with nothing it may carry, so the link is ended. A PDU
 * that finds no free buffer waits in the link's state until att_room()
 * runs, whenever a buffer came free; each waiting PDU's flag is cleared
 * while it is handed over, as that hand-over can free a buffer and come
 * back here. Our server holds no attributes: the device's requests are
 * refused the way the protocol asks, its commands are ignored, and its
 * notifications and indications queue for the platform.
 */

#include "core/att_wire.h"
#include "core/core_private.h"
#include "core/l2cap.h"

_Static_assert(ATT_ANSWER_MAX >= sizeof(struct AttErrorResponse) && ATT_ANSWER_MAX >= sizeof(struct AttExchangeMtu),
               "ATT_ANSWER_MAX");
_Static_assert(CORE_ATT_MTU >= ATT_MTU_DEFAULT && CORE_ATT_MTU <= CORE_L2CAP_MTU, "CORE_ATT_MTU");

/* What a PDU from the device is to us. */
enum AttRole : UBYTE
{
    ATT_ROLE_REQUEST,  /* to our server, answered: every opcode not in attKnown */
    ATT_ROLE_RESPONSE, /* to our client */
    ATT_ROLE_VALUE,    /* a notification or an indication */
    ATT_ROLE_IGNORED,  /* nothing we asked for: a confirmation, a multiple notification */
};

/* A PDU the device may send that is not a request. */
struct AttKnown
{
    UBYTE opcode; /* enum AttOpcode */
    UBYTE role;   /* enum AttRole */
};

/* A request the client sends and the response that answers it (Table 3.43). */
struct AttPair
{
    UBYTE request;  /* enum AttOpcode */
    UBYTE response; /* enum AttOpcode */
};

/* A search our server answers with Attribute Not Found. */
struct AttSearch
{
    UBYTE opcode; /* enum AttOpcode */
    UBYTE fixed;  /* its octets before what varies */
    BOOL  typed;  /* what varies is a UUID of 2 or 16 octets */
};

static const struct AttKnown attKnown[] = {
    {ATT_ERROR_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_EXCHANGE_MTU_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_FIND_INFORMATION_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_FIND_BY_TYPE_VALUE_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_READ_BY_TYPE_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_READ_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_READ_BLOB_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_READ_MULTIPLE_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_READ_BY_GROUP_TYPE_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_WRITE_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_PREPARE_WRITE_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_EXECUTE_WRITE_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_READ_MULTIPLE_VARIABLE_RESPONSE, ATT_ROLE_RESPONSE},
    {ATT_HANDLE_VALUE_NOTIFICATION, ATT_ROLE_VALUE},
    {ATT_HANDLE_VALUE_INDICATION, ATT_ROLE_VALUE},
    {ATT_HANDLE_VALUE_CONFIRMATION, ATT_ROLE_IGNORED},
    {ATT_MULTIPLE_HANDLE_VALUE_NOTIFICATION, ATT_ROLE_IGNORED},
};

static const struct AttPair attPairs[] = {
    {ATT_EXCHANGE_MTU_REQUEST, ATT_EXCHANGE_MTU_RESPONSE},
    {ATT_FIND_INFORMATION_REQUEST, ATT_FIND_INFORMATION_RESPONSE},
    {ATT_FIND_BY_TYPE_VALUE_REQUEST, ATT_FIND_BY_TYPE_VALUE_RESPONSE},
    {ATT_READ_BY_TYPE_REQUEST, ATT_READ_BY_TYPE_RESPONSE},
    {ATT_READ_REQUEST, ATT_READ_RESPONSE},
    {ATT_READ_BLOB_REQUEST, ATT_READ_BLOB_RESPONSE},
    {ATT_READ_BY_GROUP_TYPE_REQUEST, ATT_READ_BY_GROUP_TYPE_RESPONSE},
    {ATT_WRITE_REQUEST, ATT_WRITE_RESPONSE},
};

static const struct AttSearch attSearches[] = {
    {ATT_FIND_INFORMATION_REQUEST, sizeof(struct AttRange), FALSE},
    {ATT_FIND_BY_TYPE_VALUE_REQUEST, sizeof(struct AttTypedRange), FALSE},
    {ATT_READ_BY_TYPE_REQUEST, sizeof(struct AttRange), TRUE},
    {ATT_READ_BY_GROUP_TYPE_REQUEST, sizeof(struct AttRange), TRUE},
};

/**
 * att_role() - What a PDU from the device is to us.
 * @opcode: its opcode, without the command flag
 *
 * Return: an enum AttRole; an opcode we do not know is a request, which
 * our server does not support.
 */
static UBYTE att_role(UBYTE opcode)
{
    for (ULONG index = 0; index < sizeof(attKnown) / sizeof(attKnown[0]); index++)
    {
        if (attKnown[index].opcode == opcode)
        {
            return attKnown[index].role;
        }
    }

    return ATT_ROLE_REQUEST;
}

/**
 * att_response_of() - The opcode of the response that answers a request.
 * @request: the request's opcode
 *
 * Return: the response's opcode, 0 for a PDU nothing answers: a command.
 */
static UBYTE att_response_of(UBYTE request)
{
    for (ULONG index = 0; index < sizeof(attPairs) / sizeof(attPairs[0]); index++)
    {
        if (attPairs[index].request == request)
        {
            return attPairs[index].response;
        }
    }

    return 0;
}

/**
 * att_quiet() - Forget everything a link was going to send, and the request out.
 * @att: the link's attribute state
 */
static void att_quiet(struct AttLink *att)
{
    att->exchanging = FALSE;
    att->outstanding = 0;
    att->sendExchange = FALSE;
    att->sendAnswer = FALSE;
    att->sendRequest = FALSE;
    att->sendConfirmation = FALSE;
}

/**
 * att_timed_out() - A transaction was not answered in time: the bearer is done with.
 * @context: the link
 *
 * Nothing more may be sent on it, and only a new connection makes a new
 * one, so the link is ended; first, so that the end of the request does
 * not start the idle time of a link that is going.
 */
static void att_timed_out(APTR context)
{
    struct Link *link = context;
    struct Core *core = link->core;
    struct AttLink *att = &link->att;

    att->dead = TRUE;
    att_quiet(att);
    link_drop(core, link, HCI_REMOTE_USER_TERMINATED);
    if (att->state != ATT_IDLE)
    {
        att_finish(core, link, CORE_GATT_TIMEOUT);
    }
}

/**
 * att_arm() - Give the device its time to answer, from now.
 * @core: the core
 * @link: the link
 */
static void att_arm(struct Core *core, struct Link *link)
{
    timer_arm(&core->timers, &link->att.timer, CORE_ATT_RESPONSE_TIME, att_timed_out, link);
}

/**
 * att_put_waiting() - Hand a waiting PDU to L2CAP.
 * @core: the core
 * @link: the link
 * @waiting: its flag, clear while it is handed over
 * @data: the PDU
 * @length: its length in octets
 *
 * Return: TRUE when it went; FALSE when no buffer was free, the flag set again.
 */
static BOOL att_put_waiting(struct Core *core, struct Link *link, BOOL *waiting, const UBYTE *data, ULONG length)
{
    *waiting = FALSE;
    if (l2cap_fixed_send(core, link, L2CAP_CID_ATTRIBUTE, data, length))
    {
        return TRUE;
    }
    *waiting = TRUE;

    return FALSE;
}

/**
 * att_flush_exchange() - Send our Exchange MTU Request, which waits.
 * @core: the core
 * @link: the link
 *
 * Return: FALSE when it still waits.
 */
static BOOL att_flush_exchange(struct Core *core, struct Link *link)
{
    struct AttLink *att = &link->att;
    /* Constant, so it is sent from here: a local copy's template would land in .data. */
    static const struct AttExchangeMtu request = {ATT_EXCHANGE_MTU_REQUEST, le16(CORE_ATT_MTU)};

    if (!att_put_waiting(core, link, &att->sendExchange, (const UBYTE *)&request, sizeof(request)))
    {
        return FALSE;
    }
    att->outstanding = ATT_EXCHANGE_MTU_REQUEST;
    att_arm(core, link);

    return TRUE;
}

/**
 * att_flush_request() - Send the client's request, which waits.
 * @core: the core
 * @link: the link
 *
 * A command ends its procedure once it is handed over; a request is
 * answered within CORE_ATT_RESPONSE_TIME from now.
 */
static void att_flush_request(struct Core *core, struct Link *link)
{
    struct AttLink *att = &link->att;

    if (!att_put_waiting(core, link, &att->sendRequest, att->request, att->requestLength))
    {
        return;
    }
    if (att_response_of(att->request[0]) == 0)
    {
        att_finish(core, link, CORE_GATT_OK);
        return;
    }
    att->outstanding = att->request[0];
    att_arm(core, link);
}

/**
 * att_flush() - Send what waits on a link, while there are buffers.
 * @core: the core
 * @link: the link
 */
static void att_flush(struct Core *core, struct Link *link)
{
    static const UBYTE confirmation[] = {ATT_HANDLE_VALUE_CONFIRMATION};
    struct AttLink *att = &link->att;

    if (att->sendExchange && !att_flush_exchange(core, link))
    {
        return;
    }
    if (att->sendAnswer && !att_put_waiting(core, link, &att->sendAnswer, att->answer, att->answerLength))
    {
        return;
    }
    if (att->sendConfirmation &&
        !att_put_waiting(core, link, &att->sendConfirmation, confirmation, sizeof(confirmation)))
    {
        return;
    }
    if (att->sendRequest)
    {
        att_flush_request(core, link);
    }
}

/**
 * att_set_mtu() - Take the largest PDU the device says it takes.
 * @att: the link's attribute state
 * @peer: its Rx MTU
 *
 * ATT_MTU is the smaller of the two sides'; a value below the default
 * changes nothing.
 */
static void att_set_mtu(struct AttLink *att, UWORD peer)
{
    if (peer >= ATT_MTU_DEFAULT)
    {
        att->mtu = (UWORD)(peer < CORE_ATT_MTU ? peer : CORE_ATT_MTU);
    }
}

/**
 * att_answered() - The request out was answered.
 * @core: the core
 * @att: the link's attribute state
 */
static void att_answered(struct Core *core, struct AttLink *att)
{
    att->outstanding = 0;
    timer_cancel(&core->timers, &att->timer);
}

/**
 * att_exchange_done() - Our MTU exchange ended: start the request that waited for it.
 * @core: the core
 * @link: the link
 */
static void att_exchange_done(struct Core *core, struct Link *link)
{
    struct AttLink *att = &link->att;

    att->exchanging = FALSE;
    if (att->state == ATT_QUEUED)
    {
        att->state = ATT_RUNNING;
        gatt_start(core, link);
    }
}

/**
 * att_error_response() - An Error Response: it ends the request out when it names that request.
 * @core: the core
 * @link: the link
 * @data: the PDU
 * @length: its length in octets, at least 1
 *
 * An error to our MTU exchange leaves ATT_MTU as it was. One cut short
 * after naming the request is malformed.
 */
static void att_error_response(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    const struct AttErrorResponse *error = (const struct AttErrorResponse *)data;
    struct AttLink *att = &link->att;

    if (length < sizeof(error->opcode) + sizeof(error->request) || error->request != att->outstanding)
    {
        return;
    }
    att_answered(core, att);
    if (error->request == ATT_EXCHANGE_MTU_REQUEST)
    {
        att_exchange_done(core, link);
    }
    else if (length < sizeof(*error))
    {
        att_finish(core, link, CORE_GATT_MALFORMED);
    }
    else
    {
        gatt_error(core, link, error->error);
    }
}

/**
 * att_response() - A response from the device's server: it goes to the request out, if it answers that.
 * @core: the core
 * @link: the link
 * @data: the PDU
 * @length: its length in octets, at least 1
 */
static void att_response(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    struct AttLink *att = &link->att;
    UBYTE request = att->outstanding;

    if (request == 0)
    {
        return;
    }
    if (data[0] == ATT_ERROR_RESPONSE)
    {
        att_error_response(core, link, data, length);
        return;
    }
    if (data[0] != att_response_of(request))
    {
        return;
    }
    att_answered(core, att);
    if (request != ATT_EXCHANGE_MTU_REQUEST)
    {
        gatt_response(core, link, data, length);
        return;
    }

    const struct AttExchangeMtu *response = (const struct AttExchangeMtu *)data;

    if (length >= sizeof(*response))
    {
        att_set_mtu(att, le16(response->mtu));
    }
    att_exchange_done(core, link);
}

/**
 * att_answer() - Send the answer to the device's request that is in the link's state.
 * @core: the core
 * @link: the link
 * @length: its length in octets
 *
 * An answer still waiting for a buffer is replaced: the device was not to
 * ask again before it had one.
 */
static void att_answer(struct Core *core, struct Link *link, ULONG length)
{
    link->att.answerLength = (UBYTE)length;
    link->att.sendAnswer = TRUE;
    att_flush(core, link);
}

/**
 * att_refuse() - Answer a request of the device's with an Error Response.
 * @core: the core
 * @link: the link
 * @request: the request's opcode
 * @handle: the handle in error, 0 for none
 * @code: an enum AttError
 */
static void att_refuse(struct Core *core, struct Link *link, UBYTE request, UWORD handle, UBYTE code)
{
    struct AttErrorResponse *answer = (struct AttErrorResponse *)link->att.answer;

    answer->opcode = ATT_ERROR_RESPONSE;
    answer->request = request;
    answer->handle = le16(handle);
    answer->error = code;
    att_answer(core, link, sizeof(*answer));
}

/**
 * att_serve_mtu() - The device's Exchange MTU Request: answer with ours, and take the smaller.
 * @core: the core
 * @link: the link
 * @data: the PDU
 * @length: its length in octets
 */
static void att_serve_mtu(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    const struct AttExchangeMtu *request = (const struct AttExchangeMtu *)data;
    struct AttExchangeMtu *answer = (struct AttExchangeMtu *)link->att.answer;

    if (length < sizeof(*request))
    {
        att_refuse(core, link, ATT_EXCHANGE_MTU_REQUEST, 0, ATT_INVALID_PDU);
        return;
    }
    answer->opcode = ATT_EXCHANGE_MTU_RESPONSE;
    answer->mtu = le16(CORE_ATT_MTU);
    att_set_mtu(&link->att, le16(request->mtu));
    att_answer(core, link, sizeof(*answer));
}

/**
 * att_search() - The search a request is, for our server.
 * @opcode: the request's opcode
 *
 * Return: its row, NULL when it is no search.
 */
static const struct AttSearch *att_search(UBYTE opcode)
{
    for (ULONG index = 0; index < sizeof(attSearches) / sizeof(attSearches[0]); index++)
    {
        if (attSearches[index].opcode == opcode)
        {
            return &attSearches[index];
        }
    }

    return NULL;
}

/**
 * att_serve_search() - A search over a handle range: our server holds no attributes.
 * @core: the core
 * @link: the link
 * @search: what the request is
 * @data: the PDU
 * @length: its length in octets
 *
 * A request that does not hold together is an Invalid PDU, a range that
 * is none an Invalid Handle; any other finds nothing. The handle in error
 * is the Starting Handle.
 */
static void att_serve_search(struct Core *core, struct Link *link, const struct AttSearch *search, const UBYTE *data,
                             ULONG length)
{
    const struct AttRange *range = (const struct AttRange *)data;
    ULONG rest = length >= search->fixed ? length - search->fixed : 0;
    BOOL whole = (BOOL)(length >= search->fixed &&
                        (!search->typed || rest == ATT_UUID16_SIZE || rest == ATT_UUID128_SIZE));

    if (!whole)
    {
        att_refuse(core, link, search->opcode, 0, ATT_INVALID_PDU);
        return;
    }

    UWORD first = le16(range->first);
    BOOL empty = (BOOL)(first == 0 || first > le16(range->last));

    att_refuse(core, link, search->opcode, first, empty ? ATT_INVALID_HANDLE : ATT_ATTRIBUTE_NOT_FOUND);
}

/**
 * att_serve() - A request to our server, which holds no attributes.
 * @core: the core
 * @link: the link
 * @data: the PDU
 * @length: its length in octets, at least 1
 *
 * A server must take Read Requests, so one is answered for the handle it
 * names; every other request but the MTU exchange and the searches is not
 * supported.
 */
static void att_serve(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    const struct AttSearch *search = att_search(data[0]);
    const struct AttHandle *read = (const struct AttHandle *)data;

    if (data[0] == ATT_EXCHANGE_MTU_REQUEST)
    {
        att_serve_mtu(core, link, data, length);
    }
    else if (search != NULL)
    {
        att_serve_search(core, link, search, data, length);
    }
    else if (data[0] == ATT_READ_REQUEST && length < sizeof(*read))
    {
        att_refuse(core, link, ATT_READ_REQUEST, 0, ATT_INVALID_PDU);
    }
    else if (data[0] == ATT_READ_REQUEST)
    {
        att_refuse(core, link, ATT_READ_REQUEST, le16(read->handle), ATT_INVALID_HANDLE);
    }
    else
    {
        att_refuse(core, link, data[0], 0, ATT_REQUEST_NOT_SUPPORTED);
    }
}

/**
 * att_take_value() - Take the oldest notification or indication out of a link's queue.
 * @att: the link's attribute state
 *
 * Return: its buffer, which holds the PDU; NULL when none waits.
 */
static struct Buffer *att_take_value(struct AttLink *att)
{
    struct Buffer *buffer = att->valuesFirst;

    if (buffer != NULL)
    {
        att->valuesFirst = buffer->next;
        att->values--;
    }

    return buffer;
}

/**
 * att_queue_value() - Keep a notification or indication for the platform.
 * @core: the core
 * @link: the link
 * @data: the PDU, a handle and a value
 * @length: its length in octets
 *
 * A full queue loses its oldest; without a free buffer the new one is lost.
 */
static void att_queue_value(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    struct AttLink *att = &link->att;

    if (att->values == CORE_GATT_VALUE_QUEUE)
    {
        acl_release(core, att_take_value(att));
    }

    struct Buffer *buffer = acl_buffer(core);

    if (buffer == NULL)
    {
        return;
    }
    core_copy(buffer->data, data, length);
    buffer->length = (UWORD)length;
    if (att->valuesFirst == NULL)
    {
        att->valuesFirst = buffer;
    }
    else
    {
        att->valuesLast->next = buffer;
    }
    att->valuesLast = buffer;
    att->values++;
    core_post(core, CORE_EVENT_GATT_VALUE, 0, link_number(link));
}

/**
 * att_value() - A notification or an indication from the device.
 * @core: the core
 * @link: the link
 * @data: the PDU
 * @length: its length in octets, at least 1
 *
 * An indication is confirmed at once, even one too short to use. One
 * without a handle, or with handle 0, is thrown away.
 */
static void att_value(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    const struct AttHandle *value = (const struct AttHandle *)data;

    if (data[0] == ATT_HANDLE_VALUE_INDICATION)
    {
        link->att.sendConfirmation = TRUE;
        att_flush(core, link);
    }
    if (length >= sizeof(*value) && le16(value->handle) != 0)
    {
        att_queue_value(core, link, data, length);
    }
}

/**
 * att_link_up() - An LE link is up: offer the device our larger MTU.
 * @core: the core
 * @link: the link
 *
 * Until the exchange ends ATT_MTU is the default, and a request waits.
 */
void att_link_up(struct Core *core, struct Link *link)
{
    struct AttLink *att = &link->att;

    att->mtu = ATT_MTU_DEFAULT;
    att->exchanging = TRUE;
    att->sendExchange = TRUE;
    att_arm(core, link);
    att_flush(core, link);
}

/**
 * att_link_down() - An LE link is gone: so is its bearer.
 * @core: the core
 * @link: the link
 *
 * A request under way ends; the values nobody took are freed. The last
 * result stays readable.
 */
void att_link_down(struct Core *core, struct Link *link)
{
    struct AttLink *att = &link->att;

    timer_cancel(&core->timers, &att->timer);
    att_quiet(att);
    if (att->state != ATT_IDLE)
    {
        att_finish(core, link, CORE_GATT_LINK_LOST);
    }
    while (att->valuesFirst != NULL)
    {
        acl_release(core, att_take_value(att));
    }
}

/**
 * att_receive() - Take a PDU of the attribute channel.
 * @core: the core
 * @link: the link
 * @data: the PDU
 * @length: its length in octets
 *
 * Commands, and anything on a bearer that timed out, are ignored.
 */
void att_receive(struct Core *core, struct Link *link, const UBYTE *data, ULONG length)
{
    if (length == 0 || link->att.dead || (data[0] & ATT_COMMAND_FLAG))
    {
        return;
    }
    switch (att_role(data[0]))
    {
    case ATT_ROLE_REQUEST:
        att_serve(core, link, data, length);
        break;
    case ATT_ROLE_RESPONSE:
        att_response(core, link, data, length);
        break;
    case ATT_ROLE_VALUE:
        att_value(core, link, data, length);
        break;
    default:
        break;
    }
}

/**
 * att_room() - A buffer came free: send what waits on the LE links.
 * @core: the core
 */
void att_room(struct Core *core)
{
    for (ULONG index = 0; index < CORE_LINKS_MAX; index++)
    {
        struct Link *link = &core->links[index];

        if (link->state == CORE_LINK_UP && link->kind != CORE_ADDRESS_CLASSIC)
        {
            att_flush(core, link);
        }
    }
}

/**
 * att_busy() - Tell whether a core_gatt_request() is under way on a link.
 * @link: the link
 *
 * Return: TRUE from its acceptance to its CORE_EVENT_GATT_DONE.
 */
BOOL att_busy(const struct Link *link)
{
    return (BOOL)(link->att.state != ATT_IDLE);
}

/**
 * att_send_request() - Send the client's request, now or once a buffer is free.
 * @core: the core
 * @link: the link
 * @length: the request's length; the PDU is in the link's request
 *
 * The device's time to answer runs from now, so that a request that never
 * finds a buffer ends too.
 */
void att_send_request(struct Core *core, struct Link *link, ULONG length)
{
    struct AttLink *att = &link->att;

    att->requestLength = (UWORD)length;
    att->sendRequest = TRUE;
    att_arm(core, link);
    att_flush(core, link);
}

/**
 * att_finish() - End the core_gatt_request() under way and tell the platform.
 * @core: the core
 * @link: the link
 * @status: an enum CoreGattStatus
 *
 * A failed request leaves no result, except CORE_GATT_TOO_LARGE, which
 * keeps what fitted.
 */
void att_finish(struct Core *core, struct Link *link, UBYTE status)
{
    struct AttLink *att = &link->att;

    timer_cancel(&core->timers, &att->timer);
    att->state = ATT_IDLE;
    att->outstanding = 0;
    att->sendRequest = FALSE;
    if (status != CORE_GATT_OK && status != CORE_GATT_TOO_LARGE)
    {
        att->resultLength = 0;
    }
    core_post(core, CORE_EVENT_GATT_DONE, status, link_number(link));
    link_used(core, link);
}

/**
 * core_gatt_receive() - Take the oldest notification or indication a link holds.
 * @core: the core
 * @link: the link's number
 * @handle: set to the attribute's handle
 * @data: where its value goes
 * @size: the room there
 *
 * Its buffer goes back to the pool, and what waited for one is sent.
 *
 * Return: the value's length in octets, cut to @size; 0 with @handle 0 when nothing waits.
 */
ULONG core_gatt_receive(struct Core *core, ULONG link, UWORD *handle, UBYTE *data, ULONG size)
{
    struct Buffer *buffer = link < CORE_LINKS_MAX ? att_take_value(&core->links[link].att) : NULL;

    *handle = 0;
    if (buffer == NULL)
    {
        return 0;
    }

    const struct AttHandle *value = (const struct AttHandle *)buffer->data;
    ULONG length = (ULONG)buffer->length - (ULONG)sizeof(*value);

    if (length > size)
    {
        length = size;
    }
    *handle = le16(value->handle);
    core_copy(data, value + 1, length);
    acl_release(core, buffer);
    l2cap_room(core);

    return length;
}
