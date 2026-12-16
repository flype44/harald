/* SPDX-License-Identifier: MPL-2.0 */
/*
 * core.c - the logic program for the core (tests/README.md): the core with
 * a scripted controller behind it, time moved by hand.
 *
 *     LogicCore @<file>       the steps, one a line, from a file
 *     LogicCore <step>...     or as arguments
 *
 * The controller answers each command from the answers it was given. An
 * opcode's answers are used in the order given; the last one repeats.
 *
 * Each step, then the state after it as step.N.*:
 *
 *     identity=<vendor>,<product>,<release>   the USB identity; before start
 *     uart=<baud>,<line>[,<address>]   a controller on a UART: the board's fastest speed, what the
 *                              transport can do with the line (1 speed, 2 power), and the
 *                              platform's address for it in hexadecimal as HCI carries it; before start
 *     line=<0|1>               core_line_done(): the line was changed, or could not be
 *     reply=<opcode>:<hex>     answer with Command Complete and these return parameters
 *     status=<opcode>:<hex>    answer with Command Status and this status
 *     echo=<opcode>            answer with Command Complete: status 0 and the command's first octet
 *     silent=<opcode>          do not answer
 *     start                    core_start()
 *     stop                     core_stop()
 *     auto                     answer commands until none is unanswered
 *     rx=<hex>                 a packet from the controller, type octet first
 *     tick=<ms>                move the time on and core_run()
 *     wait=<ms>                the platform waited: move the time on and core_time(), before the step that follows
 *     fw=<file>|none           core_firmware() with a file's content, or with none
 *     refuse=<n>               the transport refuses the next n packets
 *     writable                 core_writable()
 *     name=<text>              core_set_name()
 *     class=<class>            core_set_class()
 *     scan=<connectable>,<discoverable>   core_set_scan(), 0 or 1 each
 *     discover[=<kinds>]       core_discover(); the kinds as a number, 1 (BR/EDR) when left out
 *     discover_stop            core_discover_stop()
 *     connect=<address>[,<kind>]   core_connect(); the kind of address as a number, 0 (BR/EDR) when left out
 *     hold=<link>,<0|1>        core_link_hold()
 *     disconnect=<link>        core_disconnect()
 *     agent=<0|1>              core_set_agent()
 *     pair=<link>              core_pair()
 *     answer=<link>,<accept>,<number>   core_answer() without a PIN; accept is 0 or 1
 *     pin=<link>:<text>        core_answer() with a PIN
 *     question=<link>          core_question() as step.N.question.*
 *     bond=<address>:<key>,<type>,<pin length>   core_bond_add(); the key in hexadecimal
 *     lebond=<address>,<kind>:<key>,<diversifier>,<random>,<key size>,<flags>[,<identity key>]
 *                              core_bond_add() for an LE device; keys and the random number in hexadecimal
 *     unbond=<address>[,<kind>]    core_bond_remove()
 *     reconnect=<address>,<kind>,<0|1>   core_bond_reconnect()
 *     bonds                    every core_bond() as step.N.bond.K.*
 *     authenticated            core_bond_authenticated() of each bond in turn, as .authenticated: a
 *                              y or n a bond
 *     listen=<psm>,<security>  core_listen()
 *     unlisten=<psm>           core_unlisten()
 *     open=<link>,<psm>,<security>   core_channel_open()
 *     send=<channel>:<hex>     core_channel_send()
 *     fill=<channel>,<length>  core_channel_send() of that many octets, counting up from 0
 *     receive=<channel>        core_channel_receive() as step.N.payload and step.N.length
 *     close=<channel>          core_channel_close()
 *     channel=<number>         core_channel() as step.N.channel.*
 *     search=<link>,<uuid>     core_sdp_search()
 *     result                   core_sdp_result() as step.N.result.* and, for each record, step.N.record.K.attributes
 *     attribute=<record>,<id>  one attribute of a record of the result as step.N.attribute.*
 *     publish=<hex>            core_sdp_publish() of a record
 *     withdraw=<record>        core_sdp_withdraw()
 *     valid=<hex>              core_sdp_valid() of a record as step.N.valid
 *     ask=<hex>                a packet from the controller, as rx; then each packet the core sent in this
 *                              step, whole, as step.N.answer.K.J (its octets in parts) and the count as
 *                              step.N.answers
 *     gatt=<link>,<kind>,<first>,<last>[,<uuid>]   core_gatt_request() of a search or a read; a UUID (16 octets in
 *                              hexadecimal, most significant first) makes a search for services a filtered one
 *     gatt_write=<link>,<handle>,<answer>:<hex>   core_gatt_request() of a write: answer 1 for a Write Request, 0 for a Write Command
 *     gatt_result=<link>       core_gatt_result() read by the kind of the link's last request, and core_gatt_error(), as step.N.gatt.*
 *     gatt_value=<link>[,<size>]   core_gatt_receive(), with room for size octets when given, as step.N.value.*
 *     info                     core_info() as step.N.info.*
 *     device=<index>           core_device() as step.N.device.*
 *     link=<number>            core_link() as step.N.link.*; .rssi (the octet, 0 to 255) once measured
 *     measure=<link>           core_link_measure() as .result
 *
 * After each step: state, degraded, wait, unanswered, the packets the core
 * sent (sent.K.hex with the first octets, sent.K.length, and sent.K.sum, the
 * Adler-32 checksum of the whole packet) and the events it posted (event.K).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "core/core.h"
#include "core/hci.h"
#include "core/sdp.h"

#define ANSWERS_MAX 96u       /* answers the controller can be given */
#define SENT_MAX 512u         /* packets one step may send */
#define SENT_SHOWN 64u        /* octets of a packet printed */
#define ADLER_MODULUS 65521u  /* the Adler-32 checksum's modulus */
#define ADLER_SHIFT 16u       /* where its second sum sits */
#define RSSI_MASK 0xFFu       /* a signal strength is printed as its octet */
#define PACKET_MAX 1040u      /* the largest packet either way: an ACL packet of 1024 octets and its headers */
#define FILES_MAX 4u          /* firmware files held at a time */
#define SCRIPT_STEPS_MAX 512  /* steps in a script file */
#define AUTO_ROUNDS_MAX 4096u /* answers one auto step gives at most */
#define HEX_BASE 16           /* strtoul: hexadecimal */
#define ADDRESS_TEXT 18u      /* an address as text with its NUL */
#define OCTET_BITS 8u         /* bits in an octet */
#define GATT_NUMBERS 4u       /* the numbers of a gatt step before its UUID */
#define GATT_WRITE_NUMBERS 3u /* the numbers of a gatt_write step */
#define RECORD_ROOM (2u * CORE_SDP_RECORD_MAX) /* a record a step gives: room for one too long */
#define ANSWER_PART 200u      /* octets of a packet in one fact of an ask step */

/* How the controller answers a command. */
enum AnswerKind : UBYTE
{
    ANSWER_COMPLETE, /* Command Complete with the return parameters given */
    ANSWER_STATUS,   /* Command Status with the status given */
    ANSWER_ECHO,     /* Command Complete: status 0 and the command's first parameter octet */
    ANSWER_SILENT,   /* nothing */
};

/* One answer the controller was given. */
struct Answer
{
    UWORD opcode;                   /* the command it answers */
    UBYTE kind;                     /* enum AnswerKind */
    UBYTE length;                   /* octets in data */
    BOOL  used;                     /* it was given once */
    UBYTE data[HCI_PARAMETERS_MAX]; /* return parameters, or the status */
};

/* One packet the core sent. */
struct Sent
{
    UWORD length;            /* its length */
    BOOL  answered;          /* the controller answered it, or will not */
    BOOL  printed;           /* an earlier step printed it */
    UBYTE data[PACKET_MAX];  /* the packet */
};

/* The program's state. */
struct Program
{
    struct Core        *core;                /* the core under test */
    struct CoreIdentity identity;            /* what it is told the controller is */
    ULONG               now;                 /* the time */
    ULONG               refuse;              /* packets the transport still refuses */
    struct Answer       answers[ANSWERS_MAX]; /* the controller's answers */
    ULONG               answerCount;         /* how many */
    struct Sent        *sent;                /* the packets sent in this step */
    ULONG               sentCount;           /* how many */
    UBYTE              *files[FILES_MAX];    /* firmware files given to the core */
    ULONG               fileCount;           /* how many */
    UBYTE               gattKinds[CORE_LINKS_MAX]; /* the enum CoreGattKind of each link's last gatt step */
};

/**
 * program_send() - The core's send operation: record the packet.
 * @context: the program
 * @packet: the packet
 * @length: its length
 *
 * Return: FALSE while the transport refuses packets.
 */
static BOOL program_send(APTR context, const UBYTE *packet, ULONG length)
{
    struct Program *program = context;

    if (program->refuse > 0)
    {
        program->refuse--;
        return FALSE;
    }
    if (program->sentCount < SENT_MAX && length <= PACKET_MAX)
    {
        struct Sent *sent = &program->sent[program->sentCount++];

        sent->length = (UWORD)length;
        sent->answered = FALSE;
        sent->printed = FALSE;
        memcpy(sent->data, packet, length);
    }

    return TRUE;
}

static const struct CoreOps programOps = {program_send};

/**
 * parse_hex() - Read octets written as hexadecimal pairs, spaces allowed.
 * @text: the text
 * @data: where the octets go
 * @max: how many fit
 *
 * Return: how many were read, -1 for text that is not hexadecimal or too long.
 */
static LONG parse_hex(const char *text, UBYTE *data, ULONG max)
{
    ULONG count = 0;

    while (*text != '\0')
    {
        char pair[3] = {text[0], text[1], '\0'};
        char *end;

        if (*text == ' ')
        {
            text++;
            continue;
        }
        if (count == max || text[1] == '\0')
        {
            return -1;
        }
        data[count++] = (UBYTE)strtoul(pair, &end, HEX_BASE);
        if (*end != '\0')
        {
            return -1;
        }
        text += 2;
    }

    return (LONG)count;
}

/**
 * format_hex() - Write octets as hexadecimal pairs.
 * @text: room for two characters an octet and a NUL
 * @data: the octets
 * @length: how many
 */
static void format_hex(char *text, const UBYTE *data, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        sprintf(text + index * 2, "%02x", data[index]);
    }
    text[length * 2] = '\0';
}

/**
 * checksum() - The Adler-32 checksum of a packet, as zlib computes it.
 * @data: the octets
 * @length: how many
 *
 * Return: the checksum.
 */
static ULONG checksum(const UBYTE *data, ULONG length)
{
    ULONG low = 1;
    ULONG high = 0;

    for (ULONG index = 0; index < length; index++)
    {
        low = (low + data[index]) % ADLER_MODULUS;
        high = (high + low) % ADLER_MODULUS;
    }

    return (high << ADLER_SHIFT) | low;
}

/**
 * format_address() - Write an address the way people read it.
 * @text: room for ADDRESS_TEXT characters
 * @address: the address, least significant octet first
 */
static void format_address(char *text, const struct CoreAddress *address)
{
    const UBYTE *octets = address->octets;

    sprintf(text, "%02x:%02x:%02x:%02x:%02x:%02x", octets[5], octets[4], octets[3], octets[2], octets[1], octets[0]);
}

/**
 * parse_address() - Read an address written the way people read it.
 * @text: the text, or NULL
 * @address: where it goes, least significant octet first
 *
 * Return: FALSE for text that is no address.
 */
static BOOL parse_address(const char *text, struct CoreAddress *address)
{
    unsigned int octets[CORE_ADDRESS_SIZE];

    if (text == NULL || sscanf(text, "%x:%x:%x:%x:%x:%x", &octets[5], &octets[4], &octets[3], &octets[2], &octets[1],
                               &octets[0]) != (int)CORE_ADDRESS_SIZE)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < CORE_ADDRESS_SIZE; index++)
    {
        address->octets[index] = (UBYTE)octets[index];
    }

    return TRUE;
}

/**
 * add_answer() - Give the controller an answer.
 * @program: the program
 * @operands: <opcode>[:<hex>]
 * @kind: an enum AnswerKind
 *
 * Return: FALSE for operands that do not read, or when the table is full.
 */
static BOOL add_answer(struct Program *program, const char *operands, UBYTE kind)
{
    char *end;

    if (operands == NULL || program->answerCount == ANSWERS_MAX)
    {
        return FALSE;
    }

    struct Answer *answer = &program->answers[program->answerCount];
    LONG length = 0;

    answer->opcode = (UWORD)strtoul(operands, &end, HEX_BASE);
    if (*end == ':')
    {
        length = parse_hex(end + 1, answer->data, sizeof(answer->data));
    }
    else if (*end != '\0')
    {
        return FALSE;
    }
    if (length < 0)
    {
        return FALSE;
    }
    answer->kind = kind;
    answer->length = (UBYTE)length;
    answer->used = FALSE;
    program->answerCount++;

    return TRUE;
}

/**
 * find_answer() - The answer the controller gives a command now.
 * @program: the program
 * @opcode: the command
 *
 * Return: the first answer for it not given yet, else the last one for it,
 * NULL when it has none.
 */
static struct Answer *find_answer(struct Program *program, UWORD opcode)
{
    struct Answer *last = NULL;

    for (ULONG index = 0; index < program->answerCount; index++)
    {
        struct Answer *answer = &program->answers[index];

        if (answer->opcode == opcode)
        {
            last = answer;
            if (!answer->used)
            {
                break;
            }
        }
    }

    return last;
}

/**
 * give_answer() - Answer one command the core sent.
 * @program: the program
 * @sent: the command
 *
 * Return: FALSE when the controller has no answer for it.
 */
static BOOL give_answer(struct Program *program, const struct Sent *sent)
{
    UWORD opcode = (UWORD)(sent->data[1] | (sent->data[2] << OCTET_BITS));
    struct Answer *answer = find_answer(program, opcode);
    UBYTE event[PACKET_MAX] = {HCI_PACKET_EVENT};
    ULONG length = 0;

    if (answer == NULL)
    {
        return FALSE;
    }
    answer->used = TRUE;
    if (answer->kind == ANSWER_STATUS)
    {
        const UBYTE status[] = {HCI_EVENT_COMMAND_STATUS, 4, answer->length > 0 ? answer->data[0] : 0, 1,
                                sent->data[1], sent->data[2]};

        memcpy(event + 1, status, sizeof(status));
        length = 1 + sizeof(status);
    }
    else if (answer->kind != ANSWER_SILENT)
    {
        const UBYTE echo[] = {0, sent->data[4]};
        const UBYTE *returned = answer->kind == ANSWER_ECHO ? echo : answer->data;
        ULONG returnedLength = answer->kind == ANSWER_ECHO ? sizeof(echo) : answer->length;
        const UBYTE complete[] = {HCI_EVENT_COMMAND_COMPLETE, (UBYTE)(3 + returnedLength), 1, sent->data[1],
                                  sent->data[2]};

        memcpy(event + 1, complete, sizeof(complete));
        memcpy(event + 1 + sizeof(complete), returned, returnedLength);
        length = 1 + (ULONG)sizeof(complete) + returnedLength;
    }
    if (length > 0)
    {
        core_receive(program->core, event, length);
    }

    return TRUE;
}

/**
 * step_identity() - Set the USB identity the core is told.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: vendor, product and release
 *
 * Return: FALSE for operands that are not three numbers.
 */
static BOOL step_identity(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG numbers[3];

    (void)prefix;
    if (!logic_numbers(operands, numbers, 3))
    {
        return FALSE;
    }
    program->identity.bus = CORE_BUS_USB;
    program->identity.usbVendor = (UWORD)numbers[0];
    program->identity.usbProduct = (UWORD)numbers[1];
    program->identity.usbRelease = (UWORD)numbers[2];
    core_init(program->core, &programOps, program, &program->identity, program->now);

    return TRUE;
}

/**
 * step_uart() - Tell the core its controller is on a UART.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the fastest speed, the line flags and, optionally, the platform's address
 *
 * Return: FALSE for operands that are not two numbers, or an address that is not six octets.
 */
static BOOL step_uart(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    char address[CORE_ADDRESS_SIZE * 2 + 1] = "";
    unsigned long baud = 0;
    unsigned int line = 0;

    (void)prefix;
    if (operands == NULL || sscanf(operands, "%lu,%u,%12s", &baud, &line, address) < 2)
    {
        return FALSE;
    }
    memset(&program->identity, 0, sizeof(program->identity));
    program->identity.bus = CORE_BUS_UART;
    program->identity.line = (UBYTE)line;
    program->identity.maxBaud = (ULONG)baud;
    if (address[0] != '\0')
    {
        if (parse_hex(address, program->identity.address, CORE_ADDRESS_SIZE) != (LONG)CORE_ADDRESS_SIZE)
        {
            return FALSE;
        }
        program->identity.addressValid = TRUE;
    }
    core_init(program->core, &programOps, program, &program->identity, program->now);

    return TRUE;
}

/**
 * step_line() - Answer the core's request to change the line.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: 1 when the line was changed, 0 when it could not be
 *
 * Return: FALSE without a number.
 */
static BOOL step_line(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG done = 0;

    (void)prefix;
    if (!logic_numbers(operands, &done, 1))
    {
        return FALSE;
    }
    core_line_done(program->core, (BOOL)(done != 0));

    return TRUE;
}

/**
 * step_reply() - Give the controller a Command Complete answer.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <opcode>:<return parameters>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_reply(void *context, const char *prefix, const char *operands)
{
    (void)prefix;
    return add_answer(context, operands, ANSWER_COMPLETE);
}

/**
 * step_status() - Give the controller a Command Status answer.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <opcode>:<status>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_status(void *context, const char *prefix, const char *operands)
{
    (void)prefix;
    return add_answer(context, operands, ANSWER_STATUS);
}

/**
 * step_echo() - Give the controller an answer that echoes the command's first octet.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <opcode>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_echo(void *context, const char *prefix, const char *operands)
{
    (void)prefix;
    return add_answer(context, operands, ANSWER_ECHO);
}

/**
 * step_silent() - Have the controller not answer a command.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <opcode>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_silent(void *context, const char *prefix, const char *operands)
{
    (void)prefix;
    return add_answer(context, operands, ANSWER_SILENT);
}

/**
 * step_start() - core_start().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_start(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;

    (void)prefix;
    core_start(program->core);

    return operands == NULL;
}

/**
 * step_stop() - core_stop().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_stop(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;

    (void)prefix;
    core_stop(program->core);

    return operands == NULL;
}

/**
 * step_auto() - Answer commands until none is unanswered or one has no answer.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_auto(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG rounds = 0;

    (void)prefix;
    for (ULONG index = 0; index < program->sentCount && rounds < AUTO_ROUNDS_MAX; index++)
    {
        struct Sent *sent = &program->sent[index];

        if (!sent->answered && sent->data[0] == HCI_PACKET_COMMAND)
        {
            if (!give_answer(program, sent))
            {
                break;
            }
            sent->answered = TRUE;
            rounds++;
        }
    }

    return operands == NULL;
}

/**
 * step_rx() - Give the core a packet from the controller.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the packet in hexadecimal, type octet first
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_rx(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    UBYTE packet[PACKET_MAX];
    LONG length = operands != NULL ? parse_hex(operands, packet, sizeof(packet)) : -1;

    (void)prefix;
    if (length < 0)
    {
        return FALSE;
    }
    core_receive(program->core, packet, (ULONG)length);

    return TRUE;
}

/**
 * step_tick() - Move the time on.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: milliseconds
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_tick(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG delay;

    (void)prefix;
    if (!logic_numbers(operands, &delay, 1))
    {
        return FALSE;
    }
    program->now += delay;
    core_run(program->core, program->now);

    return TRUE;
}

/**
 * step_wait() - The platform waited: tell the core the time.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: milliseconds
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_wait(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG delay;

    (void)prefix;
    if (!logic_numbers(operands, &delay, 1))
    {
        return FALSE;
    }
    program->now += delay;
    core_time(program->core, program->now);

    return TRUE;
}

/**
 * read_file() - Read a whole file.
 * @name: its name
 * @length: set to its length
 *
 * Return: its content, to free(); NULL when it cannot be read.
 */
static UBYTE *read_file(const char *name, ULONG *length)
{
    FILE *file = fopen(name, "rb");
    UBYTE *data = NULL;

    if (file == NULL)
    {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) == 0)
    {
        long size = ftell(file);

        rewind(file);
        data = size >= 0 ? malloc((size_t)size + 1) : NULL;
        if (data != NULL && fread(data, 1, (size_t)size, file) != (size_t)size)
        {
            free(data);
            data = NULL;
        }
        *length = (ULONG)size;
    }
    fclose(file);

    return data;
}

/**
 * step_fw() - Answer the core's request for a firmware file.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the file to give it, or none
 *
 * Return: FALSE without operands, or for a file that cannot be read.
 */
static BOOL step_fw(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG length = 0;

    (void)prefix;
    if (operands == NULL || program->fileCount == FILES_MAX)
    {
        return FALSE;
    }
    if (strcmp(operands, "none") == 0)
    {
        core_firmware(program->core, NULL, 0);
        return TRUE;
    }

    UBYTE *data = read_file(operands, &length);

    if (data == NULL)
    {
        return FALSE;
    }
    program->files[program->fileCount++] = data;
    core_firmware(program->core, data, length);

    return TRUE;
}

/**
 * step_refuse() - Have the transport refuse packets.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: how many
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_refuse(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;

    (void)prefix;
    return logic_numbers(operands, &program->refuse, 1);
}

/**
 * step_writable() - core_writable().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_writable(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;

    (void)prefix;
    core_writable(program->core);

    return operands == NULL;
}

/**
 * step_name() - core_set_name().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the name
 *
 * Return: FALSE without operands.
 */
static BOOL step_name(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;

    (void)prefix;
    if (operands == NULL)
    {
        return FALSE;
    }
    core_set_name(program->core, operands);

    return TRUE;
}

/**
 * step_class() - core_set_class().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the 24-bit class of device
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_class(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG classOfDevice;

    (void)prefix;
    if (!logic_numbers(operands, &classOfDevice, 1))
    {
        return FALSE;
    }
    core_set_class(program->core, classOfDevice);

    return TRUE;
}

/**
 * step_scan() - core_set_scan().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: connectable and discoverable, 0 or 1 each
 *
 * Return: FALSE for operands that are not two numbers.
 */
static BOOL step_scan(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG numbers[2];

    (void)prefix;
    if (!logic_numbers(operands, numbers, 2))
    {
        return FALSE;
    }
    core_set_scan(program->core, (BOOL)(numbers[0] != 0), (BOOL)(numbers[1] != 0));

    return TRUE;
}

/**
 * step_discover() - core_discover().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none, or the kinds
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_discover(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG kinds = CORE_DISCOVER_CLASSIC;

    if (operands != NULL && !logic_numbers(operands, &kinds, 1))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".result", (ULONG)core_discover(program->core, (UBYTE)kinds));

    return TRUE;
}

/**
 * step_discover_stop() - core_discover_stop().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_discover_stop(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;

    logic_print_number(prefix, ".result", (ULONG)core_discover_stop(program->core));

    return operands == NULL;
}

/**
 * parse_device() - Read a device's address and, after a comma, the kind of address.
 * @text: the text; NULL fails
 * @address: where the address goes
 * @kind: where the enum CoreAddressKind goes, CORE_ADDRESS_CLASSIC when the text names none
 *
 * Return: the text after what was read, NULL when it does not read.
 */
static const char *parse_device(const char *text, struct CoreAddress *address, UBYTE *kind)
{
    *kind = CORE_ADDRESS_CLASSIC;
    if (!parse_address(text, address))
    {
        return NULL;
    }
    text += ADDRESS_TEXT - 1;
    if (text[0] == ',' && text[1] >= '0' && text[1] <= '2')
    {
        *kind = (UBYTE)(text[1] - '0');
        text += 2;
    }

    return text;
}

/**
 * step_connect() - core_connect().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the device's address and, optionally, its kind
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_connect(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    struct CoreAddress address;
    UBYTE kind;
    char key[LOGIC_KEY_TEXT];

    if (!parse_device(operands, &address, &kind))
    {
        return FALSE;
    }
    logic_key(key, prefix, ".result");
    kv_num(key, core_connect(program->core, &address, kind));

    return TRUE;
}

/**
 * step_hold() - core_link_hold().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number and 0 or 1
 *
 * Return: FALSE for operands that are not two numbers.
 */
static BOOL step_hold(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG numbers[2];

    if (!logic_numbers(operands, numbers, 2))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".result", (ULONG)core_link_hold(program->core, numbers[0], (BOOL)(numbers[1] != 0)));

    return TRUE;
}

/**
 * step_disconnect() - core_disconnect().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_disconnect(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG number;

    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".result", (ULONG)core_disconnect(program->core, number));

    return TRUE;
}

/**
 * print_result() - Print what a call returned, as a signed number.
 * @prefix: the step's prefix
 * @result: the call's result
 */
static void print_result(const char *prefix, LONG result)
{
    char key[LOGIC_KEY_TEXT];

    logic_key(key, prefix, ".result");
    kv_num(key, result);
}

/**
 * step_agent() - core_set_agent().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: 0 or 1
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_agent(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG present;

    (void)prefix;
    if (!logic_numbers(operands, &present, 1))
    {
        return FALSE;
    }
    core_set_agent(program->core, (BOOL)(present != 0));

    return TRUE;
}

/**
 * step_pair() - core_pair().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_pair(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG link;

    if (!logic_numbers(operands, &link, 1))
    {
        return FALSE;
    }
    print_result(prefix, core_pair(program->core, link));

    return TRUE;
}

/**
 * step_answer() - core_answer() with yes or no, and a number.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number, 0 or 1, and the number
 *
 * Return: FALSE for operands that are not three numbers.
 */
static BOOL step_answer(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG numbers[3];

    if (!logic_numbers(operands, numbers, 3))
    {
        return FALSE;
    }
    print_result(prefix, core_answer(program->core, numbers[0], (BOOL)(numbers[1] != 0), numbers[2], NULL));

    return TRUE;
}

/**
 * step_pin() - core_answer() with a PIN.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number, a colon, the PIN
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_pin(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    char *end;
    ULONG link = operands != NULL ? (ULONG)strtoul(operands, &end, 0) : 0;

    if (operands == NULL || *end != ':')
    {
        return FALSE;
    }
    print_result(prefix, core_answer(program->core, link, TRUE, 0, end + 1));

    return TRUE;
}

/**
 * step_question() - Print core_question().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_question(void *context, const char *prefix, const char *operands)
{
    static const char *const kinds[] = {"none", "consent", "confirm", "passkey", "pin", "show"};
    struct Program *program = context;
    struct CoreQuestion question;
    ULONG link;

    if (!logic_numbers(operands, &link, 1) || !core_question(program->core, link, &question))
    {
        return FALSE;
    }
    logic_print_text(prefix, ".question.kind", kinds[question.kind]);
    logic_print_number(prefix, ".question.number", question.number);

    return TRUE;
}

/**
 * step_bond() - core_bond_add().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the address, a colon, the key in hexadecimal, the key type and the PIN length
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_bond(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    struct CoreBond bond;
    char key[CORE_KEY_SIZE * 2 + 1] = "";
    unsigned int type = 0;
    unsigned int pinLength = 0;

    memset(&bond, 0, sizeof(bond));
    if (!parse_address(operands, &bond.address) ||
        sscanf(operands + ADDRESS_TEXT - 1, ":%32[0-9a-fA-F],%u,%u", key, &type, &pinLength) != 3 ||
        parse_hex(key, bond.key, sizeof(bond.key)) != (LONG)sizeof(bond.key))
    {
        return FALSE;
    }
    bond.keyType = (UBYTE)type;
    bond.pinLength = (UBYTE)pinLength;
    print_result(prefix, core_bond_add(program->core, &bond));

    return TRUE;
}

/**
 * step_unbond() - core_bond_remove().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the device's address and, optionally, its kind
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_unbond(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    struct CoreAddress address;
    UBYTE kind;

    if (!parse_device(operands, &address, &kind))
    {
        return FALSE;
    }
    print_result(prefix, core_bond_remove(program->core, &address, kind));

    return TRUE;
}

/**
 * step_lebond() - core_bond_add() for an LE device.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the address and its kind, a colon, the long-term key, the diversifier, the random number, the key
 *            size, the flags and, optionally, the identity resolving key
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_lebond(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    struct CoreBond bond;
    char key[CORE_KEY_SIZE * 2 + 1] = "";
    char random[CORE_RANDOM_SIZE * 2 + 1] = "";
    char identity[CORE_KEY_SIZE * 2 + 1] = "";
    unsigned int diversifier = 0;
    unsigned int keySize = 0;
    unsigned int flags = 0;

    memset(&bond, 0, sizeof(bond));

    const char *rest = parse_device(operands, &bond.address, &bond.kind);

    if (rest == NULL || sscanf(rest, ":%32[0-9a-fA-F],%u,%16[0-9a-fA-F],%u,%u,%32[0-9a-fA-F]", key, &diversifier,
                               random, &keySize, &flags, identity) < 5 ||
        parse_hex(key, bond.key, sizeof(bond.key)) != (LONG)sizeof(bond.key) ||
        parse_hex(random, bond.random, sizeof(bond.random)) != (LONG)sizeof(bond.random))
    {
        return FALSE;
    }
    if (identity[0] != '\0' && parse_hex(identity, bond.identity, sizeof(bond.identity)) != (LONG)sizeof(bond.identity))
    {
        return FALSE;
    }
    bond.diversifier = (UWORD)diversifier;
    bond.keySize = (UBYTE)keySize;
    bond.flags = (UBYTE)flags;
    print_result(prefix, core_bond_add(program->core, &bond));

    return TRUE;
}

/**
 * step_reconnect() - core_bond_reconnect().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the device's address, its kind and 0 or 1
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_reconnect(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    struct CoreAddress address;
    UBYTE kind;
    const char *rest = parse_device(operands, &address, &kind);

    if (rest == NULL || rest[0] != ',' || (rest[1] != '0' && rest[1] != '1'))
    {
        return FALSE;
    }
    print_result(prefix, core_bond_reconnect(program->core, &address, kind, (BOOL)(rest[1] == '1')));

    return TRUE;
}

/**
 * print_le_bond() - Print what an LE device's bond holds beyond the key.
 * @prefix: the step's prefix
 * @count: the bond's place in the list printed
 * @bond: the bond
 */
static void print_le_bond(const char *prefix, ULONG count, const struct CoreBond *bond)
{
    char key[LOGIC_KEY_TEXT];
    char text[CORE_KEY_SIZE * 2 + 1];

    logic_key(key, prefix, ".bond.%lu.kind", (unsigned long)count);
    kv_unum(key, bond->kind);
    logic_key(key, prefix, ".bond.%lu.flags", (unsigned long)count);
    kv_unum(key, bond->flags);
    logic_key(key, prefix, ".bond.%lu.key_size", (unsigned long)count);
    kv_unum(key, bond->keySize);
    logic_key(key, prefix, ".bond.%lu.diversifier", (unsigned long)count);
    kv_unum(key, bond->diversifier);
    format_hex(text, bond->random, sizeof(bond->random));
    logic_key(key, prefix, ".bond.%lu.random", (unsigned long)count);
    kv_str(key, text);
    format_hex(text, bond->identity, sizeof(bond->identity));
    logic_key(key, prefix, ".bond.%lu.identity", (unsigned long)count);
    kv_str(key, text);
}

/**
 * step_authenticated() - Print which of the core's bonds have an authenticated key.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_authenticated(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    struct CoreBond bond;
    char text[CORE_BONDS_MAX + 1];
    ULONG count = 0;

    for (ULONG slot = 0; slot < CORE_BONDS_MAX; slot++)
    {
        if (core_bond(program->core, slot, &bond))
        {
            text[count++] = core_bond_authenticated(&bond) ? 'y' : 'n';
        }
    }
    text[count] = '\0';
    logic_print_text(prefix, ".authenticated", text);

    return (BOOL)(operands == NULL);
}

/**
 * step_bonds() - Print every link key the core holds.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_bonds(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    struct CoreBond bond;
    char key[LOGIC_KEY_TEXT];
    char text[CORE_KEY_SIZE * 2 + 1];
    ULONG count = 0;

    for (ULONG slot = 0; slot < CORE_BONDS_MAX; slot++)
    {
        if (core_bond(program->core, slot, &bond))
        {
            format_address(text, &bond.address);
            logic_key(key, prefix, ".bond.%lu.address", (unsigned long)count);
            kv_str(key, text);
            format_hex(text, bond.key, sizeof(bond.key));
            logic_key(key, prefix, ".bond.%lu.key", (unsigned long)count);
            kv_str(key, text);
            logic_key(key, prefix, ".bond.%lu.type", (unsigned long)count);
            kv_unum(key, bond.keyType);
            logic_key(key, prefix, ".bond.%lu.pin_length", (unsigned long)count);
            kv_unum(key, bond.pinLength);
            if (bond.kind != CORE_ADDRESS_CLASSIC)
            {
                print_le_bond(prefix, count, &bond);
            }
            else if (bond.flags != 0)
            {
                logic_key(key, prefix, ".bond.%lu.flags", (unsigned long)count);
                kv_unum(key, bond.flags);
            }
            logic_key(key, prefix, ".bond.%lu.slot", (unsigned long)count);
            kv_unum(key, slot);
            count++;
        }
    }
    logic_print_number(prefix, ".bonds", count);

    return operands == NULL;
}

/**
 * step_listen() - core_listen().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the PSM and the security level
 *
 * Return: FALSE for operands that are not two numbers.
 */
static BOOL step_listen(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG numbers[2];

    if (!logic_numbers(operands, numbers, 2))
    {
        return FALSE;
    }
    print_result(prefix, core_listen(program->core, (UWORD)numbers[0], (UBYTE)numbers[1]));

    return TRUE;
}

/**
 * step_unlisten() - core_unlisten().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the PSM
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_unlisten(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG psm;

    if (!logic_numbers(operands, &psm, 1))
    {
        return FALSE;
    }
    print_result(prefix, core_unlisten(program->core, (UWORD)psm));

    return TRUE;
}

/**
 * step_open() - core_channel_open().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number, the PSM and the security level
 *
 * Return: FALSE for operands that are not three numbers.
 */
static BOOL step_open(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG numbers[3];

    if (!logic_numbers(operands, numbers, 3))
    {
        return FALSE;
    }
    print_result(prefix, core_channel_open(program->core, numbers[0], (UWORD)numbers[1], (UBYTE)numbers[2]));

    return TRUE;
}

/**
 * step_send() - core_channel_send() of the octets given.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the channel's number, a colon, the payload in hexadecimal
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_send(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    static UBYTE payload[CORE_L2CAP_MTU + 1];
    char *end;
    ULONG number = operands != NULL ? (ULONG)strtoul(operands, &end, 0) : 0;
    LONG length = operands != NULL && *end == ':' ? parse_hex(end + 1, payload, sizeof(payload)) : -1;

    if (length < 0)
    {
        return FALSE;
    }
    print_result(prefix, core_channel_send(program->core, number, payload, (ULONG)length));

    return TRUE;
}

/**
 * step_fill() - core_channel_send() of a payload of a given length.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the channel's number and the length
 *
 * Return: FALSE for operands that are not two numbers, or a length no buffer here holds.
 */
static BOOL step_fill(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    static UBYTE payload[CORE_L2CAP_MTU + 1];
    ULONG numbers[2];

    if (!logic_numbers(operands, numbers, 2) || numbers[1] > sizeof(payload))
    {
        return FALSE;
    }
    for (ULONG index = 0; index < numbers[1]; index++)
    {
        payload[index] = (UBYTE)index;
    }
    print_result(prefix, core_channel_send(program->core, numbers[0], payload, numbers[1]));

    return TRUE;
}

/**
 * step_receive() - core_channel_receive().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the channel's number
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_receive(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    static UBYTE payload[CORE_L2CAP_MTU];
    char text[SENT_SHOWN * 2 + 1];
    ULONG number;

    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }

    ULONG length = core_channel_receive(program->core, number, payload, sizeof(payload));

    format_hex(text, payload, length < SENT_SHOWN ? length : SENT_SHOWN);
    logic_print_text(prefix, ".payload", text);
    logic_print_number(prefix, ".length", length);
    logic_print_number(prefix, ".sum", checksum(payload, length));

    return TRUE;
}

/**
 * step_close() - core_channel_close().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the channel's number
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_close(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG number;

    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    print_result(prefix, core_channel_close(program->core, number));

    return TRUE;
}

/**
 * step_channel() - Print core_channel().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the channel's number
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_channel(void *context, const char *prefix, const char *operands)
{
    static const char *const states[] = {"free", "opening", "open", "closing"};
    struct Program *program = context;
    struct CoreChannel channel;
    ULONG number;

    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }

    BOOL found = core_channel(program->core, number, &channel);

    logic_print_flag(prefix, ".channel.found", found);
    if (found)
    {
        logic_print_number(prefix, ".channel.psm", channel.psm);
        logic_print_number(prefix, ".channel.mtu", channel.mtu);
        logic_print_number(prefix, ".channel.link", channel.link);
        logic_print_text(prefix, ".channel.state", states[channel.state]);
        logic_print_flag(prefix, ".channel.incoming", channel.incoming);
    }

    return TRUE;
}

/**
 * step_search() - core_sdp_search().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number and the UUID
 *
 * Return: FALSE for operands that are not two numbers.
 */
static BOOL step_search(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG numbers[2];

    if (!logic_numbers(operands, numbers, 2))
    {
        return FALSE;
    }
    print_result(prefix, core_sdp_search(program->core, numbers[0], (UWORD)numbers[1]));

    return TRUE;
}

/**
 * print_record() - Print the attribute IDs of one record of a search's result.
 * @prefix: the step's prefix
 * @index: the record's number
 * @record: the record's attributes
 */
static void print_record(const char *prefix, ULONG index, struct Reader *record)
{
    char text[LOGIC_VALUE_TEXT] = "";
    char key[LOGIC_KEY_TEXT];
    struct SdpElement id;
    struct SdpElement value;
    size_t used = 0;

    while (reader_left(record) > 0 && sdp_element(record, &id) && sdp_element(record, &value) &&
           used + 6 < sizeof(text))
    {
        used += (size_t)snprintf(text + used, sizeof(text) - used, "%s%04lx", used > 0 ? "," : "",
                                 (unsigned long)sdp_number(&id));
    }
    logic_key(key, prefix, ".record.%lu.attributes", (unsigned long)index);
    kv_str(key, text);
}

/**
 * step_result() - Print core_sdp_result(): its size, its start, its checksum, and each record's attribute IDs.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_result(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    const UBYTE *data;
    ULONG length = core_sdp_result(program->core, &data);
    char text[SENT_SHOWN * 2 + 1];
    struct Reader record;
    ULONG records = 0;

    format_hex(text, data, length < SENT_SHOWN ? length : SENT_SHOWN);
    logic_print_text(prefix, ".result.hex", text);
    logic_print_number(prefix, ".result.length", length);
    logic_print_number(prefix, ".result.sum", checksum(data, length));
    while (sdp_record(data, length, records, &record))
    {
        print_record(prefix, records, &record);
        records++;
    }
    logic_print_number(prefix, ".records", records);

    return operands == NULL;
}

/**
 * step_attribute() - Print one attribute of one record of the last search's result.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the record's number and the attribute ID
 *
 * Return: FALSE for operands that are not two numbers.
 */
static BOOL step_attribute(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    const UBYTE *data;
    ULONG length = core_sdp_result(program->core, &data);
    char text[SENT_SHOWN * 2 + 1];
    struct SdpElement value;
    struct Reader record;
    ULONG numbers[2];

    if (!logic_numbers(operands, numbers, 2))
    {
        return FALSE;
    }

    BOOL found = (BOOL)(sdp_record(data, length, numbers[0], &record) &&
                        sdp_attribute(&record, (UWORD)numbers[1], &value));

    logic_print_flag(prefix, ".attribute.found", found);
    if (found)
    {
        logic_print_number(prefix, ".attribute.type", value.type);
        logic_print_number(prefix, ".attribute.length", value.length);
        logic_print_number(prefix, ".attribute.number", sdp_number(&value));
        format_hex(text, value.value, value.length < SENT_SHOWN ? value.length : SENT_SHOWN);
        logic_print_text(prefix, ".attribute.hex", text);
    }

    return TRUE;
}

/**
 * step_publish() - core_sdp_publish().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the record in hexadecimal
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_publish(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    static UBYTE record[RECORD_ROOM];
    LONG length = operands != NULL ? parse_hex(operands, record, sizeof(record)) : -1;

    if (length < 0)
    {
        return FALSE;
    }
    print_result(prefix, core_sdp_publish(program->core, record, (ULONG)length));

    return TRUE;
}

/**
 * step_withdraw() - core_sdp_withdraw().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the record's number
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_withdraw(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG record;

    if (!logic_numbers(operands, &record, 1))
    {
        return FALSE;
    }
    print_result(prefix, core_sdp_withdraw(program->core, record));

    return TRUE;
}

/**
 * step_valid() - Print core_sdp_valid().
 * @context: the program, unused
 * @prefix: the step's prefix
 * @operands: the record in hexadecimal
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_valid(void *context, const char *prefix, const char *operands)
{
    static UBYTE record[RECORD_ROOM];
    LONG length = operands != NULL ? parse_hex(operands, record, sizeof(record)) : -1;

    (void)context;
    if (length < 0)
    {
        return FALSE;
    }
    logic_print_flag(prefix, ".valid", core_sdp_valid(record, (ULONG)length));

    return TRUE;
}

/**
 * print_whole() - Print a packet whole, in parts short enough for a line.
 * @prefix: the step's prefix
 * @number: the packet's number in the step
 * @sent: the packet
 */
static void print_whole(const char *prefix, ULONG number, const struct Sent *sent)
{
    char text[ANSWER_PART * 2 + 1];
    char key[LOGIC_KEY_TEXT];

    for (ULONG start = 0, part = 0; start < sent->length; start += ANSWER_PART, part++)
    {
        ULONG length = sent->length - start < ANSWER_PART ? sent->length - start : ANSWER_PART;

        format_hex(text, sent->data + start, length);
        logic_key(key, prefix, ".answer.%lu.%lu", (unsigned long)number, (unsigned long)part);
        kv_str(key, text);
    }
}

/**
 * step_ask() - Give the core a packet from the controller, and print whole what it sent in answer.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the packet in hexadecimal, type octet first
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_ask(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG before = program->sentCount;

    if (!step_rx(context, prefix, operands))
    {
        return FALSE;
    }
    for (ULONG index = before; index < program->sentCount; index++)
    {
        print_whole(prefix, index - before, &program->sent[index]);
    }
    logic_print_number(prefix, ".answers", program->sentCount - before);

    return TRUE;
}

/**
 * step_info() - Print core_info().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_info(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    struct CoreInfo info;
    char text[CORE_FEATURES_SIZE * 2 + 1];
    char address[ADDRESS_TEXT];

    core_info(program->core, &info);
    logic_print_number(prefix, ".info.hci_version", info.hciVersion);
    logic_print_number(prefix, ".info.hci_revision", info.hciRevision);
    logic_print_number(prefix, ".info.lmp_version", info.lmpVersion);
    logic_print_number(prefix, ".info.lmp_subversion", info.lmpSubversion);
    logic_print_number(prefix, ".info.manufacturer", info.manufacturer);
    logic_print_number(prefix, ".info.acl_length", info.aclLength);
    logic_print_number(prefix, ".info.acl_packets", info.aclPackets);
    format_address(address, &info.address);
    logic_print_text(prefix, ".info.address", address);
    format_hex(text, info.features[0], CORE_FEATURES_SIZE);
    logic_print_text(prefix, ".info.features0", text);
    format_hex(text, info.features[1], CORE_FEATURES_SIZE);
    logic_print_text(prefix, ".info.features1", text);
    logic_print_text(prefix, ".info.setup", info.setup != NULL ? info.setup : "none");
    if (info.le)
    {
        logic_print_flag(prefix, ".info.le", info.le);
    }

    return operands == NULL;
}

/**
 * step_device() - Print core_device().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the device's index
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_device(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    struct CoreDevice device;
    char text[ADDRESS_TEXT];
    char key[LOGIC_KEY_TEXT];
    ULONG index;

    if (!logic_numbers(operands, &index, 1))
    {
        return FALSE;
    }

    BOOL found = core_device(program->core, index, &device);

    logic_print_flag(prefix, ".device.found", found);
    if (found)
    {
        format_address(text, &device.address);
        logic_print_text(prefix, ".device.address", text);
        format_hex(text, device.classOfDevice, CORE_CLASS_SIZE);
        logic_print_text(prefix, ".device.class", text);
        logic_print_number(prefix, ".device.flags", device.flags);
        logic_key(key, prefix, ".device.rssi");
        kv_num(key, device.rssi);
        logic_print_number(prefix, ".device.page_scan_repetition", device.pageScanRepetition);
        logic_print_number(prefix, ".device.clock_offset", device.clockOffset);
        logic_print_text(prefix, ".device.name", device.name);
        if (device.kind != CORE_ADDRESS_CLASSIC)
        {
            logic_print_number(prefix, ".device.kind", device.kind);
            logic_print_number(prefix, ".device.appearance", device.appearance);
        }
    }

    return TRUE;
}

/**
 * step_link() - Print core_link().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_link(void *context, const char *prefix, const char *operands)
{
    static const char *const states[] = {"free", "connecting", "accepting", "up", "disconnecting"};
    struct Program *program = context;
    struct CoreLink link;
    char address[ADDRESS_TEXT];
    ULONG number;

    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }

    BOOL found = core_link(program->core, number, &link);

    logic_print_flag(prefix, ".link.found", found);
    if (found)
    {
        format_address(address, &link.address);
        logic_print_text(prefix, ".link.address", address);
        logic_print_number(prefix, ".link.handle", link.handle);
        logic_print_text(prefix, ".link.state", states[link.state]);
        logic_print_flag(prefix, ".link.incoming", link.incoming);
        logic_print_flag(prefix, ".link.authenticated", link.authenticated);
        logic_print_flag(prefix, ".link.encrypted", link.encrypted);
        logic_print_number(prefix, ".link.key_type", link.keyType);
        if (link.measured)
        {
            logic_print_number(prefix, ".link.rssi", (ULONG)(LONG)link.rssi & RSSI_MASK);
        }
        if (link.kind != CORE_ADDRESS_CLASSIC)
        {
            logic_print_number(prefix, ".link.kind", link.kind);
        }
    }

    return TRUE;
}

/**
 * step_measure() - core_link_measure().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number
 *
 * Return: FALSE for anything but one number.
 */
static BOOL step_measure(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    ULONG number;

    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".result", (ULONG)core_link_measure(program->core, number));

    return TRUE;
}

/**
 * split_after() - Split text after its Nth comma.
 * @text: the text; the comma becomes its end
 * @commas: N
 *
 * Return: what follows the comma, NULL when the text has fewer.
 */
static char *split_after(char *text, ULONG commas)
{
    ULONG seen = 0;

    for (char *at = text; *at != '\0'; at++)
    {
        if (*at == ',' && ++seen == commas)
        {
            *at = '\0';
            return at + 1;
        }
    }

    return NULL;
}

/**
 * step_gatt() - core_gatt_request() of a search or a read.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link, the kind, the first and last handles, and for a filtered search the UUID in hexadecimal
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_gatt(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    struct CoreGattRequest request;
    char numbers[LOGIC_VALUE_TEXT];
    ULONG values[GATT_NUMBERS];

    if (operands == NULL || strlen(operands) >= sizeof(numbers))
    {
        return FALSE;
    }
    strcpy(numbers, operands);

    const char *uuid = split_after(numbers, GATT_NUMBERS);

    memset(&request, 0, sizeof(request));
    request.filtered = (BOOL)(uuid != NULL);
    if (!logic_numbers(numbers, values, GATT_NUMBERS) ||
        (uuid != NULL && parse_hex(uuid, request.uuid, sizeof(request.uuid)) != (LONG)CORE_UUID_SIZE))
    {
        return FALSE;
    }
    request.kind = (UBYTE)values[1];
    request.first = (UWORD)values[2];
    request.last = (UWORD)values[3];
    if (values[0] < CORE_LINKS_MAX)
    {
        program->gattKinds[values[0]] = request.kind;
    }
    print_result(prefix, core_gatt_request(program->core, values[0], &request));

    return TRUE;
}

/**
 * step_gatt_write() - core_gatt_request() of a write.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link, the handle, 1 for a Write Request or 0 for a Write Command, a colon, the value in hexadecimal
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_gatt_write(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    static UBYTE value[CORE_L2CAP_MTU];
    struct CoreGattRequest request;
    char numbers[LOGIC_VALUE_TEXT];
    ULONG values[GATT_WRITE_NUMBERS];
    const char *colon = operands != NULL ? strchr(operands, ':') : NULL;
    size_t length = colon != NULL ? (size_t)(colon - operands) : sizeof(numbers);

    if (length >= sizeof(numbers))
    {
        return FALSE;
    }
    memcpy(numbers, operands, length);
    numbers[length] = '\0';

    LONG size = parse_hex(colon + 1, value, sizeof(value));

    if (!logic_numbers(numbers, values, GATT_WRITE_NUMBERS) || size < 0)
    {
        return FALSE;
    }
    memset(&request, 0, sizeof(request));
    request.kind = values[2] != 0 ? CORE_GATT_WRITE : CORE_GATT_COMMAND;
    request.first = (UWORD)values[1];
    request.data = value;
    request.length = (ULONG)size;
    if (values[0] < CORE_LINKS_MAX)
    {
        program->gattKinds[values[0]] = request.kind;
    }
    print_result(prefix, core_gatt_request(program->core, values[0], &request));

    return TRUE;
}

/**
 * print_gatt_entry() - Print one entry of a search's result as text.
 * @prefix: the step's prefix
 * @index: the entry's number
 * @text: the entry
 */
static void print_gatt_entry(const char *prefix, ULONG index, const char *text)
{
    char key[LOGIC_KEY_TEXT];

    logic_key(key, prefix, ".gatt.%lu", (unsigned long)index);
    kv_str(key, text);
}

/**
 * print_gatt_entries() - Print the entries of a search's result: first,last,uuid for a service;
 * handle,value,properties,uuid for a characteristic; handle,uuid for a descriptor. Numbers in hexadecimal.
 * @prefix: the step's prefix
 * @kind: the search's enum CoreGattKind
 * @data: the result
 * @length: its length
 */
static void print_gatt_entries(const char *prefix, UBYTE kind, const UBYTE *data, ULONG length)
{
    static const ULONG sizes[] = {sizeof(struct CoreGattService), sizeof(struct CoreGattCharacteristic),
                                  sizeof(struct CoreGattDescriptor)};
    char text[LOGIC_VALUE_TEXT];
    char uuid[CORE_UUID_SIZE * 2 + 1];
    ULONG count = length / sizes[kind];

    for (ULONG index = 0; index < count; index++)
    {
        struct CoreGattService service;
        struct CoreGattCharacteristic characteristic;
        struct CoreGattDescriptor descriptor;

        memcpy(&service, data + index * sizes[kind], sizeof(service));
        memcpy(&characteristic, data + index * sizes[kind], sizeof(characteristic));
        memcpy(&descriptor, data + index * sizes[kind], sizeof(descriptor));
        if (kind == CORE_GATT_SERVICES)
        {
            format_hex(uuid, service.uuid, CORE_UUID_SIZE);
            snprintf(text, sizeof(text), "%04x,%04x,%s", service.first, service.last, uuid);
        }
        else if (kind == CORE_GATT_CHARACTERISTICS)
        {
            format_hex(uuid, characteristic.uuid, CORE_UUID_SIZE);
            snprintf(text, sizeof(text), "%04x,%04x,%02x,%s", characteristic.handle, characteristic.value,
                     characteristic.properties, uuid);
        }
        else
        {
            format_hex(uuid, descriptor.uuid, CORE_UUID_SIZE);
            snprintf(text, sizeof(text), "%04x,%s", descriptor.handle, uuid);
        }
        print_gatt_entry(prefix, index, text);
    }
    logic_print_number(prefix, ".gatt.count", count);
}

/**
 * step_gatt_result() - Print core_gatt_result(), read by the kind of the link's last request, and core_gatt_error().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number
 *
 * Return: FALSE for operands that are not one number.
 */
static BOOL step_gatt_result(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    char text[SENT_SHOWN * 2 + 1];
    const UBYTE *data;
    ULONG link;

    if (!logic_numbers(operands, &link, 1))
    {
        return FALSE;
    }

    ULONG length = core_gatt_result(program->core, link, &data);
    UBYTE kind = link < CORE_LINKS_MAX ? program->gattKinds[link] : CORE_GATT_READ;

    logic_print_number(prefix, ".gatt.length", length);
    logic_print_number(prefix, ".gatt.error", core_gatt_error(program->core, link));
    if (kind <= CORE_GATT_DESCRIPTORS)
    {
        print_gatt_entries(prefix, kind, data, length);
        return TRUE;
    }
    format_hex(text, data, length < SENT_SHOWN ? length : SENT_SHOWN);
    logic_print_text(prefix, ".gatt.hex", text);
    logic_print_number(prefix, ".gatt.sum", checksum(data, length));

    return TRUE;
}

/**
 * step_gatt_value() - core_gatt_receive() as step.N.value.*.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: the link's number, and the room for the value when it is to be less than a PDU
 *
 * Return: FALSE for operands that are not one or two numbers.
 */
static BOOL step_gatt_value(void *context, const char *prefix, const char *operands)
{
    struct Program *program = context;
    UBYTE value[CORE_PDU_MAX];
    char text[SENT_SHOWN * 2 + 1];
    ULONG numbers[2] = {0, sizeof(value)};
    UWORD handle;

    if (!logic_numbers(operands, numbers, 2) && !logic_numbers(operands, numbers, 1))
    {
        return FALSE;
    }

    ULONG length = core_gatt_receive(program->core, numbers[0], &handle, value,
                                     numbers[1] < sizeof(value) ? numbers[1] : sizeof(value));

    format_hex(text, value, length < SENT_SHOWN ? length : SENT_SHOWN);
    logic_print_number(prefix, ".value.handle", handle);
    logic_print_number(prefix, ".value.length", length);
    logic_print_text(prefix, ".value.hex", text);

    return TRUE;
}

/**
 * print_event() - Print one event the core posted.
 * @program: the program
 * @key: the key to print it under
 * @event: the event
 *
 * When the core says the firmware files are done with, they are freed.
 */
static void print_event(struct Program *program, const char *key, const struct CoreEvent *event)
{
    static const char *const states[] = {"down", "starting", "running", "failed", "stopping"};
    static const char *const kinds[] = {"state",          "firmware",       "firmware_done",  "found",
                                        "changed",        "discovery_done", "link_up",        "link_down",
                                        "link_changed",   "question",       "paired",         "bond_changed",
                                        "channel_open",   "channel_closed", "channel_data",   "channel_writable",
                                        "sdp_done",       "gatt_done",      "gatt_value",     "line"};
    struct CoreLine line;
    char text[LOGIC_VALUE_TEXT];

    switch (event->kind)
    {
    case CORE_EVENT_STATE:
        snprintf(text, sizeof(text), "state=%s", states[event->status]);
        break;
    case CORE_EVENT_FIRMWARE_WANTED:
        snprintf(text, sizeof(text), "firmware=%s", core_firmware_name(program->core));
        break;
    case CORE_EVENT_FIRMWARE_DONE:
        while (program->fileCount > 0)
        {
            free(program->files[--program->fileCount]);
        }
        snprintf(text, sizeof(text), "firmware_done");
        break;
    case CORE_EVENT_LINE_WANTED:
        core_line(program->core, &line);
        snprintf(text, sizeof(text), "line=%lu,%u", (unsigned long)line.baud, (unsigned int)line.powerCycle);
        break;
    default:
        snprintf(text, sizeof(text), "%s=%u,0x%02x", kinds[event->kind], (unsigned int)event->subject,
                 (unsigned int)event->status);
        break;
    }
    kv_str(key, text);
}

/**
 * print_state() - Print the state after a step, and forget the answered packets.
 * @context: the program
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    static const char *const states[] = {"down", "starting", "running", "failed", "stopping"};
    struct Program *program = (struct Program *)context;
    struct CoreInfo info;
    struct CoreEvent event;
    char key[LOGIC_KEY_TEXT];
    char hex[SENT_SHOWN * 2 + 1];
    ULONG unanswered = 0;
    ULONG events = 0;
    ULONG kept = 0;
    ULONG shown = 0;

    core_run(program->core, program->now);
    core_info(program->core, &info);
    logic_print_text(prefix, ".state", states[info.state]);
    logic_print_number(prefix, ".degraded", info.degraded);
    logic_print_number(prefix, ".wait", core_wait(program->core));

    for (ULONG index = 0; index < program->sentCount; index++)
    {
        struct Sent *sent = &program->sent[index];

        if (!sent->printed)
        {
            format_hex(hex, sent->data, sent->length < SENT_SHOWN ? sent->length : SENT_SHOWN);
            logic_key(key, prefix, ".sent.%lu.hex", (unsigned long)shown);
            kv_str(key, hex);
            logic_key(key, prefix, ".sent.%lu.length", (unsigned long)shown);
            kv_unum(key, sent->length);
            logic_key(key, prefix, ".sent.%lu.sum", (unsigned long)shown);
            kv_unum(key, checksum(sent->data, sent->length));
            sent->printed = TRUE;
            shown++;
        }
        if (!sent->answered && sent->data[0] == HCI_PACKET_COMMAND)
        {
            unanswered++;
            program->sent[kept++] = *sent;
        }
    }
    program->sentCount = kept;
    logic_print_number(prefix, ".unanswered", unanswered);

    while (core_event(program->core, &event))
    {
        logic_key(key, prefix, ".event.%lu", (unsigned long)events++);
        print_event(program, key, &event);
    }
}

static const struct LogicStep steps[] = {
    {"identity", step_identity},
    {"uart", step_uart},
    {"line", step_line},
    {"reply", step_reply},
    {"status", step_status},
    {"echo", step_echo},
    {"silent", step_silent},
    {"start", step_start},
    {"stop", step_stop},
    {"auto", step_auto},
    {"rx", step_rx},
    {"tick", step_tick},
    {"wait", step_wait},
    {"fw", step_fw},
    {"refuse", step_refuse},
    {"writable", step_writable},
    {"name", step_name},
    {"class", step_class},
    {"scan", step_scan},
    {"discover", step_discover},
    {"discover_stop", step_discover_stop},
    {"connect", step_connect},
    {"hold", step_hold},
    {"disconnect", step_disconnect},
    {"agent", step_agent},
    {"pair", step_pair},
    {"answer", step_answer},
    {"pin", step_pin},
    {"question", step_question},
    {"bond", step_bond},
    {"lebond", step_lebond},
    {"unbond", step_unbond},
    {"reconnect", step_reconnect},
    {"bonds", step_bonds},
    {"authenticated", step_authenticated},
    {"listen", step_listen},
    {"unlisten", step_unlisten},
    {"open", step_open},
    {"send", step_send},
    {"fill", step_fill},
    {"receive", step_receive},
    {"close", step_close},
    {"channel", step_channel},
    {"search", step_search},
    {"result", step_result},
    {"attribute", step_attribute},
    {"publish", step_publish},
    {"withdraw", step_withdraw},
    {"valid", step_valid},
    {"ask", step_ask},
    {"info", step_info},
    {"device", step_device},
    {"link", step_link},
    {"measure", step_measure},
    {"gatt", step_gatt},
    {"gatt_write", step_gatt_write},
    {"gatt_result", step_gatt_result},
    {"gatt_value", step_gatt_value},
};

static const struct LogicProgram logicProgram = {"core", steps, LOGIC_COUNT_OF(steps), print_state};

/**
 * read_script() - Read a script file's lines as arguments.
 * @name: the file's name
 * @arguments: where the arguments go, from index 1
 * @max: how many fit there
 *
 * Return: the argument count with the program's name, 0 when the file cannot be read.
 */
static int read_script(const char *name, char **arguments, int max)
{
    ULONG length = 0;
    char *text = (char *)read_file(name, &length);
    int count = 1;

    if (text == NULL)
    {
        return 0;
    }
    text[length] = '\0';
    for (char *line = strtok(text, "\r\n"); line != NULL && count < max; line = strtok(NULL, "\r\n"))
    {
        arguments[count++] = line;
    }

    return count;
}

/**
 * main() - Make the core, then take the steps.
 * @argc: the argument count
 * @argv: the steps, or @<file> naming a file of them
 *
 * Return: logic_main()'s return code; KV_RC_ENVIRONMENT without memory or script.
 */
int main(int argc, char **argv)
{
    static struct Program program;
    static char *script[SCRIPT_STEPS_MAX];

    program.core = malloc(core_size());
    program.sent = malloc(sizeof(struct Sent) * SENT_MAX);
    if (argc == 2 && argv[1][0] == '@')
    {
        script[0] = argv[0];
        argc = read_script(argv[1] + 1, script, SCRIPT_STEPS_MAX);
        argv = script;
    }
    if (program.core == NULL || program.sent == NULL || argc == 0)
    {
        kv_begin("core");
        kv_environment("no memory, or the script cannot be read");
        return kv_end(KV_RC_ENVIRONMENT);
    }
    program.identity.bus = CORE_BUS_VIRTUAL;
    core_init(program.core, &programOps, &program, &program.identity, program.now);

    return logic_main(&logicProgram, &program, argc, argv);
}
