/* SPDX-License-Identifier: MPL-2.0 */
/*
 * HaraldAgent - the built-in pairing requester: it puts the stack's
 * pairing questions to the user.
 *
 * A client of harald.library like any other, and the stack's pairing
 * agent unless another program registered first. harald start runs it from
 * DEVS:Harald/Services when the stack starts, and it ends when the stack
 * stops or on Ctrl-C. It needs Intuition and GadTools only.
 *
 * A question is a requester that does not block (agent/requester.h): the
 * program goes on taking the session's events while requesters are up,
 * and closes one when the stack takes its question back. A device has one
 * question at a time; a new one replaces the one shown.
 */

#include <dos/dos.h>
#include <intuition/intuitionbase.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>

#include "agent/requester.h"
#include "tools/words.h"

#define QUESTIONS 4u            /* the devices that can have a question shown at once */
#define DEVICE_TEXT 41u         /* what a device is called in a requester, with its NUL */
#define SYSTEM_VERSION 37       /* the oldest Intuition and GadTools the program works with */

static const char version[] __attribute__((used)) = "$VER: HaraldAgent " TOOL_VERSION;

struct Library *HaraldBase;
struct IntuitionBase *IntuitionBase;
struct Library *GadToolsBase;

/* The words of one kind of question. */
struct QuestionWords
{
    const char *before; /* the second line, up to the number; NULL for a question of one line */
    const char *after;  /* what follows the number; NULL for a question without one */
    const char *accept; /* the label of the button that accepts */
    const char *refuse; /* the label of the button that refuses; NULL for a question without an answer */
    ULONG       entry;  /* how many characters the user types; 0: nothing is typed */
};

/* A question shown. */
struct Question
{
    HaraldHandle     device;    /* the device it is about, HARALD_HANDLE_NONE for a free slot */
    ULONG            kind;      /* an enum HaraldQuestion */
    struct AskWindow requester; /* its requester */
};

/* What the program works with. */
struct Agent
{
    struct MsgPort *port;                 /* the session's events */
    HaraldHandle    session;              /* the session */
    struct Question questions[QUESTIONS]; /* the questions shown */
    BOOL            quit;                 /* the program was told to end */
};

/* By enum HaraldQuestion. */
static const struct QuestionWords questionWords[] = {
    [HARALD_QUESTION_CONSENT] = {NULL, NULL, "Yes", "No", 0},
    [HARALD_QUESTION_CONFIRM] = {"Does it show the number ", "?", "Yes", "No", 0},
    [HARALD_QUESTION_PASSKEY] = {"Type the number it shows:", NULL, "OK", "Cancel", WORDS_NUMBER_DIGITS},
    [HARALD_QUESTION_PIN] = {"Type its PIN code:", NULL, "OK", "Cancel", WORDS_PIN_MAX},
    [HARALD_QUESTION_SHOW] = {"Type ", " on it, then Enter there.", "OK", NULL, 0},
};

/**
 * agent_find() - Find the question shown for a device.
 * @agent: the program
 * @device: the device; HARALD_HANDLE_NONE finds a free slot
 *
 * Return: the question, NULL when there is none.
 */
static struct Question *agent_find(struct Agent *agent, HaraldHandle device)
{
    for (ULONG index = 0; index < QUESTIONS; index++)
    {
        if (agent->questions[index].device == device)
        {
            return &agent->questions[index];
        }
    }

    return NULL;
}

/**
 * agent_drop() - Take a question off the screen.
 * @question: the question
 */
static void agent_drop(struct Question *question)
{
    requester_close(&question->requester);
    question->device = HARALD_HANDLE_NONE;
}

/**
 * agent_refuse() - Answer a question with a refusal.
 * @agent: the program
 * @device: the device the question is about
 * @kind: the question, an enum HaraldQuestion
 *
 * A question that takes no answer gets none.
 */
static void agent_refuse(const struct Agent *agent, HaraldHandle device, ULONG kind)
{
    if (kind != HARALD_QUESTION_SHOW)
    {
        (void)HaraldAnswerPairing(agent->session, device, FALSE, 0, NULL);
    }
}

/**
 * agent_name() - What to call a device: its name, or else its address.
 * @text: room for DEVICE_TEXT characters
 * @device: the device
 */
static void agent_name(char *text, HaraldHandle device)
{
    struct HaraldDeviceInfo info;

    text[0] = '\0';
    if (HaraldGetDeviceInfo(device, &info, sizeof(info)) == HARALD_OK)
    {
        words_device(text, DEVICE_TEXT, (info.flags & HARALD_DEVICE_NAME) ? info.name : NULL, info.address);
    }
    else
    {
        (void)words_append(text, DEVICE_TEXT, "a device");
    }
}

/**
 * agent_show() - Put a question on the screen.
 * @question: a free slot
 * @device: the device the question is about
 * @kind: the question, an enum HaraldQuestion with words of its own
 * @number: the number the question is about
 *
 * Return: FALSE when the requester could not be opened; the slot stays free.
 */
static BOOL agent_show(struct Question *question, HaraldHandle device, ULONG kind, ULONG number)
{
    const struct QuestionWords *words = &questionWords[kind];
    char first[REQUESTER_LINE_SIZE] = "";
    char second[REQUESTER_LINE_SIZE] = "";
    char name[DEVICE_TEXT];
    char digits[WORDS_NUMBER_TEXT];
    struct RequesterAsk ask = {{first, words->before != NULL ? second : NULL}, words->accept, words->refuse, words->entry};

    agent_name(name, device);
    words_number(digits, number);
    (void)words_append(first, sizeof(first), kind == HARALD_QUESTION_CONSENT ? "Pair with " : "Pairing with ");
    (void)words_append(first, sizeof(first), name);
    (void)words_append(first, sizeof(first), kind == HARALD_QUESTION_CONSENT ? "?" : ".");
    if (words->before != NULL)
    {
        (void)words_append(second, sizeof(second), words->before);
    }
    if (words->after != NULL)
    {
        (void)words_append(second, sizeof(second), digits);
        (void)words_append(second, sizeof(second), words->after);
    }
    if (!requester_open(&question->requester, &ask))
    {
        return FALSE;
    }
    question->device = device;
    question->kind = kind;

    return TRUE;
}

/**
 * agent_question() - The stack asks something about a device, or takes its question back.
 * @agent: the program
 * @event: the HARALD_EVENT_PAIRING_QUESTION
 *
 * A question that cannot be shown is refused.
 */
static void agent_question(struct Agent *agent, const struct HaraldEvent *event)
{
    struct Question *shown = agent_find(agent, event->device);
    ULONG kind = event->status;

    if (shown != NULL)
    {
        agent_drop(shown);
    }
    if (kind == HARALD_QUESTION_NONE || event->device == HARALD_HANDLE_NONE)
    {
        return;
    }

    struct Question *slot = agent_find(agent, HARALD_HANDLE_NONE);
    BOOL known = (BOOL)(kind < sizeof(questionWords) / sizeof(questionWords[0]));

    if (slot == NULL || !known || !agent_show(slot, event->device, kind, event->value))
    {
        agent_refuse(agent, event->device, kind);
    }
}

/**
 * agent_accept() - Give the stack the user's answer to a question.
 * @agent: the program
 * @question: the question, which the user accepted
 *
 * Return: FALSE when what the user typed is not usable: the question stays.
 */
static BOOL agent_accept(const struct Agent *agent, const struct Question *question)
{
    const char *typed = requester_typed(&question->requester);
    ULONG number = 0;

    switch (question->kind)
    {
    case HARALD_QUESTION_PASSKEY:
        if (!words_passkey(typed, &number))
        {
            return FALSE;
        }
        (void)HaraldAnswerPairing(agent->session, question->device, TRUE, number, NULL);
        break;
    case HARALD_QUESTION_PIN:
        if (!words_pin(typed))
        {
            return FALSE;
        }
        (void)HaraldAnswerPairing(agent->session, question->device, TRUE, 0, (CONST_STRPTR)typed);
        break;
    case HARALD_QUESTION_SHOW:
        break;
    default:
        (void)HaraldAnswerPairing(agent->session, question->device, TRUE, 0, NULL);
        break;
    }

    return TRUE;
}

/**
 * agent_requester() - Take what the user did with a question's requester.
 * @agent: the program
 * @question: the question
 */
static void agent_requester(const struct Agent *agent, struct Question *question)
{
    UBYTE answer;

    while (question->device != HARALD_HANDLE_NONE &&
           (answer = requester_take(&question->requester)) != REQUESTER_NOTHING)
    {
        if (answer == REQUESTER_REFUSE)
        {
            agent_refuse(agent, question->device, question->kind);
            agent_drop(question);
        }
        else if (agent_accept(agent, question))
        {
            agent_drop(question);
        }
        else
        {
            requester_beep(&question->requester);
        }
    }
}

/**
 * agent_events() - Take and reply every event waiting on the session's port.
 * @agent: the program
 */
static void agent_events(struct Agent *agent)
{
    struct Message *message;

    while ((message = GetMsg(agent->port)) != NULL)
    {
        const struct HaraldEvent *event = (const struct HaraldEvent *)message;

        if (event->kind == HARALD_EVENT_PAIRING_QUESTION)
        {
            agent_question(agent, event);
        }
        else if (event->kind == HARALD_EVENT_STACK_STOPPING)
        {
            agent->quit = TRUE;
        }
        ReplyMsg(message);
    }
}

/**
 * agent_loop() - Answer questions until the stack stops or the user breaks.
 * @agent: the program, its session open
 */
static void agent_loop(struct Agent *agent)
{
    while (!agent->quit)
    {
        ULONG signals = (1UL << agent->port->mp_SigBit) | SIGBREAKF_CTRL_C;

        for (ULONG index = 0; index < QUESTIONS; index++)
        {
            signals |= requester_signals(&agent->questions[index].requester);
        }
        signals = Wait(signals);
        agent_events(agent);
        for (ULONG index = 0; index < QUESTIONS; index++)
        {
            agent_requester(agent, &agent->questions[index]);
        }
        agent->quit = (BOOL)(agent->quit || (signals & SIGBREAKF_CTRL_C));
    }
}

/**
 * agent_serve() - Open the session, be the agent, and close the session.
 * @agent: the program, its libraries and its port open
 *
 * Return: RETURN_OK, RETURN_WARN when the stack is not started or another program is the agent.
 */
static LONG agent_serve(struct Agent *agent)
{
    struct Message *message;
    LONG rc = RETURN_WARN;

    agent->session = HaraldOpenSession(agent->port);
    if (agent->session == HARALD_HANDLE_NONE)
    {
        return RETURN_WARN;
    }
    if (HaraldRegisterAgent(agent->session) == HARALD_OK)
    {
        agent_loop(agent);
        for (ULONG index = 0; index < QUESTIONS; index++)
        {
            if (agent->questions[index].device != HARALD_HANDLE_NONE)
            {
                agent_refuse(agent, agent->questions[index].device, agent->questions[index].kind);
                agent_drop(&agent->questions[index]);
            }
        }
        rc = RETURN_OK;
    }
    HaraldCloseSession(agent->session);
    while ((message = GetMsg(agent->port)) != NULL)
    {
        ReplyMsg(message);
    }

    return rc;
}

/**
 * agent_close() - Give back what agent_open() took.
 * @agent: the program
 */
static void agent_close(struct Agent *agent)
{
    DeleteMsgPort(agent->port);
    CloseLibrary(HaraldBase);
    CloseLibrary(GadToolsBase);
    CloseLibrary((struct Library *)IntuitionBase);
}

/**
 * agent_open() - Take what the program needs: the libraries and its port.
 * @agent: the program, cleared
 *
 * Return: FALSE when something is missing; agent_close() gives back what was taken.
 */
static BOOL agent_open(struct Agent *agent)
{
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR)"intuition.library", SYSTEM_VERSION);
    GadToolsBase = OpenLibrary((STRPTR)"gadtools.library", SYSTEM_VERSION);
    HaraldBase = OpenLibrary((STRPTR)HARALD_NAME, 0);
    agent->port = CreateMsgPort();

    return (BOOL)(IntuitionBase != NULL && GadToolsBase != NULL && HaraldBase != NULL && agent->port != NULL);
}

/**
 * main() - Put the stack's pairing questions to the user until the stack stops.
 *
 * Return: RETURN_OK, RETURN_WARN when the stack is not started or another program answers, RETURN_FAIL.
 */
int main(void)
{
    static struct Agent agent;
    LONG rc = RETURN_FAIL;

    if (agent_open(&agent))
    {
        rc = agent_serve(&agent);
    }
    agent_close(&agent);

    return rc;
}
