/* SPDX-License-Identifier: MPL-2.0 */
/*
 * harald pair - pair with a device, or forget one.
 *
 *     harald pair <address>            pair with the device and store its key
 *     harald pair <address> FORGET     remove the device's key
 *
 * The address is written as six pairs of hexadecimal digits with colons,
 * 00:1A:7D:DA:71:13. The command answers the stack's pairing questions by
 * asking the user in the shell. YES answers every yes-or-no question with
 * yes; PIN=<code> gives a PIN code without asking.
 */

#include <dos/dos.h>
#include <dos/rdargs.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>

#include "tools/common.h"

#define ANSWER_SIZE 32    /* a line the user types */
#define DECIMAL_BASE 10   /* a passkey in decimal */


/* The command's arguments. */
struct Arguments
{
    STRPTR address; /* ADDRESS/A */
    LONG   forget;  /* FORGET/S */
    LONG   yes;     /* YES/S */
    STRPTR pin;     /* PIN/K */
};

/* What the command works with. */
struct Pairing
{
    struct MsgPort  *port;      /* the session's events */
    HaraldHandle     session;   /* the session */
    HaraldHandle     device;    /* the device */
    LONG             request;   /* the pairing's request number */
    struct Arguments arguments; /* what the user asked for */
};

/**
 * read_answer() - Read a line the user types.
 * @answer: where it goes, without its line end
 *
 * Return: FALSE when nothing can be read: no console, or the end of the input.
 */
static BOOL read_answer(char *answer)
{
    Flush(Output());
    if (FGets(Input(), (STRPTR)answer, ANSWER_SIZE) == NULL)
    {
        answer[0] = '\0';
        return FALSE;
    }
    for (ULONG index = 0; index < ANSWER_SIZE; index++)
    {
        if (answer[index] == '\n' || answer[index] == '\0')
        {
            answer[index] = '\0';
            break;
        }
    }

    return TRUE;
}

/**
 * ask_yes() - Ask the user a yes-or-no question.
 * @pairing: the pairing
 *
 * Return: TRUE for yes. With YES given, nothing is asked.
 */
static BOOL ask_yes(const struct Pairing *pairing)
{
    char answer[ANSWER_SIZE];

    if (pairing->arguments.yes)
    {
        Printf((STRPTR)"yes\n");
        return TRUE;
    }

    return (BOOL)(read_answer(answer) && (answer[0] == 'y' || answer[0] == 'Y'));
}

/**
 * answer_number() - Ask the user for the number the device shows and give it to the stack.
 * @pairing: the pairing
 */
static void answer_number(const struct Pairing *pairing)
{
    char answer[ANSWER_SIZE];
    LONG number = 0;
    BOOL typed;

    Printf((STRPTR)"Type the number the device shows: ");
    typed = (BOOL)(read_answer(answer) && StrToLong((STRPTR)answer, &number) > 0);
    (void)HaraldAnswerPairing(pairing->session, pairing->device, typed, (ULONG)number, NULL);
}

/**
 * answer_pin() - Ask the user for the device's PIN code and give it to the stack.
 * @pairing: the pairing
 */
static void answer_pin(const struct Pairing *pairing)
{
    char answer[ANSWER_SIZE];
    CONST_STRPTR pin = pairing->arguments.pin;

    if (pin == NULL)
    {
        Printf((STRPTR)"Type the device's PIN code: ");
        pin = read_answer(answer) ? (CONST_STRPTR)answer : NULL;
    }
    (void)HaraldAnswerPairing(pairing->session, pairing->device, (LONG)(pin != NULL), 0, pin);
}

/**
 * take_question() - Put one of the stack's pairing questions to the user.
 * @pairing: the pairing
 * @event: the question
 */
static void take_question(const struct Pairing *pairing, const struct HaraldEvent *event)
{
    switch (event->status)
    {
    case HARALD_QUESTION_CONSENT:
        Printf((STRPTR)"Pair with this device? (y/n) ");
        (void)HaraldAnswerPairing(pairing->session, pairing->device, ask_yes(pairing), 0, NULL);
        break;
    case HARALD_QUESTION_CONFIRM:
        Printf((STRPTR)"Does the device show %06ld? (y/n) ", event->value);
        (void)HaraldAnswerPairing(pairing->session, pairing->device, ask_yes(pairing), 0, NULL);
        break;
    case HARALD_QUESTION_PASSKEY:
        answer_number(pairing);
        break;
    case HARALD_QUESTION_PIN:
        answer_pin(pairing);
        break;
    case HARALD_QUESTION_SHOW:
        Printf((STRPTR)"Type %06ld on the device, then Enter there.\n", event->value);
        break;
    default:
        break;
    }
}

/**
 * wait_for_pairing() - Take the session's events until the pairing ends or the user breaks.
 * @pairing: the pairing, its request under way
 *
 * Return: RETURN_OK when the device is paired, RETURN_WARN otherwise.
 */
static LONG wait_for_pairing(const struct Pairing *pairing)
{
    LONG rc = -1;

    while (rc < 0)
    {
        struct Message *message;

        if (Wait((1UL << pairing->port->mp_SigBit) | SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
        {
            Printf((STRPTR)"Stopped.\n");
            rc = RETURN_WARN;
        }
        while ((message = GetMsg(pairing->port)) != NULL)
        {
            const struct HaraldEvent *event = (const struct HaraldEvent *)message;

            if (event->kind == HARALD_EVENT_PAIRING_QUESTION && event->device == pairing->device)
            {
                take_question(pairing, event);
            }
            else if (event->kind == HARALD_EVENT_REQUEST_COMPLETE && event->request == pairing->request)
            {
                rc = event->error == HARALD_OK ? RETURN_OK : RETURN_WARN;
                if (rc == RETURN_OK)
                {
                    Printf((STRPTR)"Paired.\n");
                }
                else
                {
                    Printf((STRPTR)"Not paired: the controller's status %02lx.\n", event->status);
                }
            }
            ReplyMsg(message);
        }
    }

    return rc;
}

/**
 * run() - Pair with the device, or forget it.
 * @pairing: the pairing, its session open
 * @address: the device's address
 *
 * Return: the command's return code.
 */
static LONG run(struct Pairing *pairing, const UBYTE *address)
{
    HaraldHandle adapter = tool_first_adapter(pairing->session);

    if (adapter == HARALD_HANDLE_NONE)
    {
        Printf((STRPTR)"No adapter is running.\n");
        return RETURN_WARN;
    }
    pairing->device = HaraldFindDevice(pairing->session, adapter, address);
    if (pairing->device == HARALD_HANDLE_NONE)
    {
        return tool_fail("The device cannot be named", HARALD_ERROR_MEMORY);
    }
    if (pairing->arguments.forget)
    {
        LONG error = HaraldForget(pairing->session, pairing->device);

        return error == HARALD_OK ? RETURN_OK : tool_fail("The device cannot be forgotten", error);
    }
    if (HaraldRegisterAgent(pairing->session) != HARALD_OK)
    {
        Printf((STRPTR)"Another program answers the pairing questions.\n");
    }
    pairing->request = HaraldPair(pairing->session, pairing->device);
    if (pairing->request <= 0)
    {
        return tool_fail("The pairing cannot be started", pairing->request);
    }
    Printf((STRPTR)"Pairing...\n");

    return wait_for_pairing(pairing);
}

/**
 * command_pair() - harald pair: Pair with a device, or forget one.
 *
 * Return: RETURN_OK, RETURN_WARN when the device was not paired, RETURN_FAIL.
 */
LONG command_pair(void)
{
    static struct Pairing pairing;
    UBYTE address[HARALD_ADDRESS_SIZE];
    struct RDArgs *parsed = tool_read_args("ADDRESS/A,FORGET/S,YES/S,PIN/K", (LONG *)&pairing.arguments);
    LONG rc = RETURN_FAIL;

    if (parsed == NULL || !tool_parse_address(pairing.arguments.address, address))
    {
        Printf((STRPTR)"Usage: harald pair <aa:bb:cc:dd:ee:ff> [FORGET] [YES] [PIN=<code>]\n");
    }
    else if ((pairing.port = CreateMsgPort()) != NULL && tool_open())
    {
        pairing.session = HaraldOpenSession(pairing.port);
        if (pairing.session == HARALD_HANDLE_NONE)
        {
            rc = tool_fail("No session", HARALD_ERROR_NOT_RUNNING);
        }
        else
        {
            struct Message *message;

            rc = run(&pairing, address);
            HaraldCloseSession(pairing.session);
            while ((message = GetMsg(pairing.port)) != NULL)
            {
                ReplyMsg(message);
            }
        }
        tool_close();
    }
    if (pairing.port != NULL)
    {
        DeleteMsgPort(pairing.port);
    }
    if (parsed != NULL)
    {
        tool_free_args(parsed);
    }

    return rc;
}
