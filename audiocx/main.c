/* SPDX-License-Identifier: MPL-2.0 */
/*
 * HaraldAudioCX - a wireless speaker at a glance: its volume, how well it
 * is received, its battery level; and its buttons, handed on to the
 * program that plays. A commodity with a small MUI window.
 *
 * A client of the audio service's port and of nothing else
 * (audio/link.h): it subscribes, shows what it is told, and asks for the
 * volume. It does not open harald.library; what a wireless device can do
 * is the service's to know.
 *
 * Decided here:
 *
 * - Arguments, as tool types of the icon or on the command line:
 *
 *     DEVICE=<address>     the speaker shown: aa:bb:cc:dd:ee:ff. Without
 *                          it, whatever the sound goes to.
 *     PLAYER=<name>        the player chosen at first; without it "Auto":
 *                          the first of the list that runs when a button
 *                          is pressed
 *     APP=<line>           a player known, once for each
 *     CX_PRIORITY=<n>      the commodity's priority
 *     CX_POPKEY=<key>      the key that hides and shows the window
 *     CX_POPUP=NO          start hidden
 *
 * - Nothing is kept in a file of the program's own: its settings are its
 *   icon's tool types (audiocx/icon.h). The players are the tool types
 *   APP=<name> <port> <commands>, one a player (audiocx/players.h), and
 *   without any the players known without one. "Save Settings" writes
 *   the player chosen as PLAYER, and has MUI remember the window.
 * - The window's four buttons (the piece before, play or pause, the next
 *   piece, mute) send the chosen player its command for that; a button the
 *   player has no command for, or whose player does not run, is ghosted.
 *   Mute is the exception: without a command of the player's it sets the
 *   speaker's volume to nothing, and back to what it was when pressed
 *   again. A volume set meanwhile, by anyone, ends that silence.
 * - A button that goes down is sent to the player as one ARexx command;
 *   its answer is not waited for. A player that does not run is passed
 *   over. Buttons of another speaker than DEVICE are not handed on.
 * - When the program starts it asks the service to read the battery
 *   level now; after that the service reads it when it is due.
 * - The service may come and go: while it is away the bars are empty,
 *   and every RETRY_SECONDS it is looked for again. A service that went
 *   without saying so is noticed the same way.
 */

#include <devices/timer.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/icon.h>
#include <proto/intuition.h>
#include <proto/rexxsyslib.h>
#include <rexx/rxslib.h>
#include <rexx/storage.h>

#include <clib/alib_protos.h>
#include <string.h>

#include "audio/link.h"
#include "audiocx/gui.h"
#include "audiocx/icon.h"
#include "audiocx/players.h"
#include "audiocx/mui.h"
#include "audiocx/view.h"
#include "tools/common.h"
#include "tools/words.h"

#define SYSTEM_VERSION 37        /* the oldest system the program works with */
#define STACK_SIZE 32768         /* the stack MUI's classes are given */
#define RETRY_SECONDS 2u         /* how often the service is looked for */
#define SECONDS_A_MINUTE 60u     /* in a minute */
#define PLAYER_AUTO 0u           /* the choice's first entry: whichever player runs */

static const char version[] __attribute__((used)) = "$VER: HaraldAudioCX " TOOL_VERSION;

/* libnix gives main() a stack of this size. */
unsigned long __stack = STACK_SIZE;

struct IntuitionBase *IntuitionBase;
struct Library *MUIMasterBase;
struct Library *IconBase;
struct RxsLib *RexxSysBase;

/* What the program works with. */
struct Program
{
    struct Gui          gui;         /* the window */
    struct MsgPort     *events;      /* the service's events */
    struct MsgPort     *answers;     /* the players' answers to the commands sent */
    struct MsgPort     *timerPort;   /* the timer request's replies */
    struct timerequest *timer;       /* the tick */
    BOOL                timerOpen;   /* timer.device is open */
    BOOL                timerArmed;  /* the tick is under way */
    BOOL                subscribed;  /* the service sends its events */
    BOOL                filtered;    /* device is valid: only that speaker is shown */
    UBYTE               device[AUDIO_LINK_ADDRESS_SIZE]; /* the speaker shown */
    ULONG               sent;        /* commands sent whose answers are awaited */
    BOOL                muted;       /* the program silenced the speaker itself, by its volume */
    UBYTE               mutedVolume; /* the speaker's volume before that, as the service counts it */
    struct Players      players;     /* the players known */
    struct IconPlace    icon;        /* where the settings are kept */
    const char         *choices[PLAYERS_MAX + 2u]; /* the player's choice: "Auto", the players, NULL */
    struct AudioLinkStatus status;   /* how the sink stands, as last told */
};

/**
 * program_mine() - Whether a status is of the speaker shown.
 * @program: the program
 * @status: the status
 *
 * Return: TRUE for the sink when no speaker was named, else for the one named.
 */
static BOOL program_mine(const struct Program *program, const struct AudioLinkStatus *status)
{
    if ((status->state & AUDIO_LINK_IS_SINK) == 0)
    {
        return FALSE;
    }

    return (BOOL)(!program->filtered || memcmp(status->address, program->device, AUDIO_LINK_ADDRESS_SIZE) == 0);
}

/**
 * show_battery() - Show the battery's bar.
 * @program: the program
 * @status: the speaker's status
 */
static void show_battery(struct Program *program, const struct AudioLinkStatus *status)
{
    char text[GUI_TEXT] = "";
    char help[GUI_HELP] = "";
    BOOL known = (BOOL)((status->state & AUDIO_LINK_HAS_BATTERY) != 0);

    if (known)
    {
        (void)words_append_number(text, sizeof(text), status->battery);
        (void)words_append(text, sizeof(text), " %");
        (void)words_append(help, sizeof(help), "Battery level as seen ");
        (void)words_append_number(help, sizeof(help), status->batteryAge / SECONDS_A_MINUTE);
        (void)words_append(help, sizeof(help), " minutes ago");
    }
    else
    {
        (void)words_append(help, sizeof(help), "Battery level");
    }
    gui_bar(&program->gui, GUI_BAR_BATTERY, known ? (LONG)status->battery : GUI_UNKNOWN, known ? text : "-", help);
}

/**
 * show_signal() - Show the signal's bar.
 * @program: the program
 * @status: the speaker's status
 *
 * The stack tells a level, not a figure: a connected BR/EDR device has none in dBm.
 */
static void show_signal(struct Program *program, const struct AudioLinkStatus *status)
{
    static const char *const words[] = {"-", "weak", "good", "strong"};
    BOOL known = (BOOL)(status->signal != 0 && status->signal < sizeof(words) / sizeof(words[0]));

    gui_bar(&program->gui, GUI_BAR_SIGNAL, known ? (LONG)view_signal_percent(status->signal) : GUI_UNKNOWN,
            words[known ? status->signal : 0], "Signal strength");
}

/**
 * show_volume() - Show the volume's slider.
 * @program: the program
 * @status: the speaker's status
 */
static void show_volume(struct Program *program, const struct AudioLinkStatus *status)
{
    char text[GUI_TEXT] = "";
    BOOL known = (BOOL)((status->state & AUDIO_LINK_HAS_VOLUME) != 0);
    ULONG percent = view_volume_percent(status->volume);

    (void)words_append_number(text, sizeof(text), percent);
    (void)words_append(text, sizeof(text), " %");
    if (status->volume != 0)
    {
        program->muted = FALSE;
    }
    gui_usable(&program->gui, known);
    gui_bar(&program->gui, GUI_BAR_VOLUME, known ? (LONG)percent : GUI_UNKNOWN, known ? text : "-",
            "Device volume");
}

/**
 * show_nothing() - Empty the bars: the service is away, or the speaker is not what the sound goes to.
 * @program: the program
 * @why: what the window's title says
 */
static void show_nothing(struct Program *program, const char *why)
{
    static const char *const helps[GUI_BARS] = {"Device volume", "Signal strength", "Battery level"};

    gui_title(&program->gui, why);
    gui_lamp(&program->gui, VIEW_LAMP_OFF);
    gui_usable(&program->gui, FALSE);

    for (UBYTE bar = 0; bar < GUI_BARS; bar++)
    {
        gui_bar(&program->gui, bar, GUI_UNKNOWN, "-", helps[bar]);
    }
}

/**
 * program_show() - Show a status.
 * @program: the program
 * @status: the status; it is kept
 */
static void program_show(struct Program *program, const struct AudioLinkStatus *status)
{
    char name[GUI_TITLE];

    program->status = *status;
    if (!program_mine(program, status))
    {
        show_nothing(program, (status->state & AUDIO_LINK_IS_SINK) ? "Another speaker plays" : "No speaker");
        return;
    }
    words_device(name, sizeof(name), status->name, status->address);
    (void)words_append(name, sizeof(name), !(status->state & AUDIO_LINK_IS_CONNECTED)   ? " (not connected)"
                                           : (status->state & AUDIO_LINK_IS_STREAMING) ? " (playing)"
                                                                                       : " (connected)");
    gui_title(&program->gui, name);
    gui_lamp(&program->gui, !(status->state & AUDIO_LINK_IS_CONNECTED)   ? VIEW_LAMP_OFF
                            : (status->state & AUDIO_LINK_IS_STREAMING) ? VIEW_LAMP_OK
                                                                        : VIEW_LAMP_BUSY);
    show_volume(program, status);
    show_signal(program, status);
    show_battery(program, status);
}

/**
 * program_player() - The player a button goes to.
 * @program: the program
 *
 * The one chosen; with "Auto" chosen, the first of the list whose port is there.
 *
 * Return: the player, NULL when none is known or none runs.
 */
static const struct PlayersEntry *program_player(const struct Program *program)
{
    ULONG chosen = gui_player(&program->gui);
    const struct PlayersEntry *found = NULL;

    if (chosen != PLAYER_AUTO)
    {
        return chosen <= program->players.count ? &program->players.entries[chosen - 1u] : NULL;
    }
    Forbid();
    for (ULONG index = 0; index < program->players.count && found == NULL; index++)
    {
        if (FindPort((CONST_STRPTR)program->players.entries[index].port) != NULL)
        {
            found = &program->players.entries[index];
        }
    }
    Permit();

    return found;
}

/**
 * program_send() - Send a player one ARexx command; its answer comes to the answers' port.
 * @program: the program
 * @port: the player's port
 * @command: the command
 */
static void program_send(struct Program *program, const char *port, const char *command)
{
    struct RexxMsg *message = RexxSysBase != NULL ? CreateRexxMsg(program->answers, NULL, NULL) : NULL;
    struct MsgPort *player;

    if (message == NULL)
    {
        return;
    }
    message->rm_Args[0] = (STRPTR)CreateArgstring((CONST_STRPTR)command, strlen(command));
    message->rm_Action = RXCOMM;
    if (message->rm_Args[0] == NULL)
    {
        DeleteRexxMsg(message);
        return;
    }
    Forbid();
    player = FindPort((CONST_STRPTR)port);
    if (player != NULL)
    {
        PutMsg(player, &message->rm_Node);
    }
    Permit();
    if (player != NULL)
    {
        program->sent++;
        return;
    }
    DeleteArgstring((UBYTE *)message->rm_Args[0]);
    DeleteRexxMsg(message);
}

/**
 * program_answers() - Take the players' answers: each command sent is freed.
 * @program: the program
 */
static void program_answers(struct Program *program)
{
    struct RexxMsg *message;

    while ((message = (struct RexxMsg *)GetMsg(program->answers)) != NULL)
    {
        DeleteArgstring((UBYTE *)message->rm_Args[0]);
        DeleteRexxMsg(message);
        program->sent--;
    }
}

/**
 * program_button() - A button of the sink went down: hand it on to the player.
 * @program: the program
 * @event: the event
 */
static void program_button(struct Program *program, const struct AudioLinkEvent *event)
{
    const struct PlayersEntry *player = program_mine(program, &event->status) ? program_player(program) : NULL;
    const char *command = player != NULL ? players_text(player, event->button) : NULL;

    if (command != NULL)
    {
        program_send(program, player->port, command);
    }
}

/* What each of the window's buttons asks of the player. */
static const UBYTE buttonCommands[GUI_BUTTONS] = {PLAYERS_PREVIOUS, PLAYERS_TOGGLE, PLAYERS_NEXT, PLAYERS_MUTE};

/**
 * program_speaker() - Whether the speaker shown has a volume the program may set.
 * @program: the program
 *
 * Return: TRUE when it has.
 */
static BOOL program_speaker(const struct Program *program)
{
    return (BOOL)(program->subscribed && program_mine(program, &program->status) &&
                  (program->status.state & AUDIO_LINK_HAS_VOLUME) != 0);
}

/**
 * program_set_volume() - Ask the service for a volume of the speaker.
 * @program: the program
 * @volume: the volume, as the service counts it
 */
static void program_set_volume(struct Program *program, UBYTE volume)
{
    struct AudioLinkControl control;

    if (!program->subscribed || !program_mine(program, &program->status))
    {
        return;
    }
    memset(&control, 0, sizeof(control));
    control.action = AUDIO_LINK_SET_VOLUME;
    control.volume = volume;
    (void)audio_control(&control);
}

/**
 * program_volume() - The user moved the slider: ask the service for that volume.
 * @program: the program
 */
static void program_volume(struct Program *program)
{
    program_set_volume(program, (UBYTE)view_volume_from_percent((ULONG)gui_volume(&program->gui)));
}

/**
 * program_mute() - Silence the speaker by its volume, or give it back the volume it had.
 * @program: the program
 *
 * For a player without a command to mute. A volume set by anyone meanwhile ends the silence
 * (show_volume()), so that the next press silences again.
 */
static void program_mute(struct Program *program)
{
    if (!program_speaker(program))
    {
        return;
    }
    if (program->muted)
    {
        program->muted = FALSE;
        program_set_volume(program, program->mutedVolume);
    }
    else if (program->status.volume != 0)
    {
        program->mutedVolume = program->status.volume;
        program->muted = TRUE;
        program_set_volume(program, 0);
    }
}

/**
 * program_pressed() - A button of the window was pressed: send the player its command.
 * @program: the program
 * @button: an enum GuiButton
 *
 * Mute without a player's command for it silences the speaker itself.
 */
static void program_pressed(struct Program *program, ULONG button)
{
    const struct PlayersEntry *player = button < GUI_BUTTONS ? program_player(program) : NULL;
    const char *command = player != NULL ? players_action(player, buttonCommands[button]) : NULL;

    if (command != NULL)
    {
        program_send(program, player->port, command);
    }
    else if (button == GUI_BUTTON_MUTE)
    {
        program_mute(program);
    }
}

/**
 * program_buttons() - Let those of the window's buttons be pressed that the player has a command for.
 * @program: the program
 *
 * The player may start, end or be chosen at any time: this is asked at every tick.
 */
static void program_buttons(struct Program *program)
{
    const struct PlayersEntry *player = program_player(program);
    UBYTE enabled = 0;

    for (UBYTE button = 0; player != NULL && button < GUI_BUTTONS; button++)
    {
        if (players_action(player, buttonCommands[button]) != NULL)
        {
            enabled |= (UBYTE)(1u << button);
        }
    }
    if (program_speaker(program))
    {
        enabled |= (UBYTE)(1u << GUI_BUTTON_MUTE);
    }
    gui_buttons(&program->gui, enabled);
}

/**
 * program_events() - Take the service's events.
 * @program: the program
 *
 * After the closing event the subscription is over: the service is looked for again.
 */
static void program_events(struct Program *program)
{
    struct AudioLinkEvent *event;

    while ((event = (struct AudioLinkEvent *)GetMsg(program->events)) != NULL)
    {
        if ((event->events & AUDIO_LINK_EVENT_BUTTON) != 0 && event->down != 0)
        {
            program_button(program, event);
        }
        if ((event->events & AUDIO_LINK_EVENT_CLOSING) != 0)
        {
            program->subscribed = FALSE;
            show_nothing(program, "No audio service");
        }
        else if ((event->events & ~(ULONG)AUDIO_LINK_EVENT_BUTTON) != 0)
        {
            program_show(program, &event->status);
        }
        ReplyMsg(&event->message);
    }
}

/**
 * program_subscribe() - Look for the service: subscribe, show how things stand, have the battery read.
 * @program: the program, not subscribed
 */
static void program_subscribe(struct Program *program)
{
    struct AudioLinkRequest request;
    struct AudioLinkStatus status;

    if (!audio_subscribe(program->events, AUDIO_LINK_EVENT_ALL, &status))
    {
        show_nothing(program, "No audio service");
        return;
    }
    program->subscribed = TRUE;
    program_show(program, &status);
    memset(&request, 0, sizeof(request));
    request.ask = AUDIO_LINK_READ_BATTERY;
    (void)audio_request(&request);
}

/**
 * program_tick() - When the tick came: look for the service, or see that it is still there; time the next tick.
 * @program: the program
 *
 * A service that went without its closing event took its messages with it: the subscription is
 * dropped without a word to anybody.
 */
static void program_tick(struct Program *program)
{
    struct MsgPort *service;

    if (program->timerArmed && CheckIO(&program->timer->tr_node) == NULL)
    {
        return;
    }
    if (program->timerArmed)
    {
        (void)WaitIO(&program->timer->tr_node);
    }
    Forbid();
    service = FindPort((CONST_STRPTR)AUDIO_LINK_PORT);
    Permit();
    if (program->subscribed && service == NULL)
    {
        program->subscribed = FALSE;
        show_nothing(program, "No audio service");
    }
    else if (!program->subscribed)
    {
        program_subscribe(program);
    }
    program_buttons(program);
    program->timer->tr_node.io_Command = TR_ADDREQUEST;
    program->timer->tr_time.tv_secs = RETRY_SECONDS;
    program->timer->tr_time.tv_micro = 0;
    SendIO(&program->timer->tr_node);
    program->timerArmed = TRUE;
}

/**
 * program_save() - "Save Settings" was chosen: write the player chosen to the icon.
 * @program: the program
 *
 * MUI has remembered the window by now (gui_input()).
 */
static void program_save(struct Program *program)
{
    ULONG chosen = gui_player(&program->gui);
    const char *player = chosen != PLAYER_AUTO && chosen <= program->players.count
                             ? program->players.entries[chosen - 1u].name
                             : NULL;

    if (!icon_save(&program->icon, player, &program->players))
    {
        gui_tell(&program->gui, "The settings are kept in the program's icon,\nand it has none that could be written.");
    }
}

/**
 * program_loop() - Take the user's input, the service's events, the players' answers and the tick.
 * @program: the program, its window made
 */
static void program_loop(struct Program *program)
{
    ULONG wait = (1UL << program->events->mp_SigBit) | (1UL << program->answers->mp_SigBit) |
                 (1UL << program->timerPort->mp_SigBit) | SIGBREAKF_CTRL_C;
    BOOL running = TRUE;

    while (running)
    {
        ULONG signals = 0;
        ULONG action = gui_input(&program->gui, &signals);

        running = (BOOL)(action != GUI_QUIT);
        if (action == GUI_VOLUME)
        {
            program_volume(program);
        }
        else if (action == GUI_TOGGLE)
        {
            gui_toggle(&program->gui);
        }
        else if (action == GUI_SAVE)
        {
            program_save(program);
        }
        else if (action >= GUI_BUTTON && action < GUI_QUIT)
        {
            program_pressed(program, action - GUI_BUTTON);
        }
        program_events(program);
        program_answers(program);
        program_tick(program);
        if (running && signals != 0)
        {
            signals = Wait(signals | wait);
            running = (BOOL)((signals & SIGBREAKF_CTRL_C) == 0);
        }
    }
}

/**
 * program_setup() - Read the arguments (the icon's tool types, or the command line): the players, the window's setup.
 * @program: the program, its players loaded
 * @argc: main()'s
 * @argv: main()'s
 * @setup: the setup
 *
 * The strings of the setup stay valid: they are copied.
 */
static void program_setup(struct Program *program, int argc, char **argv, struct GuiSetup *setup)
{
    static char key[GUI_HELP];
    UBYTE **arguments = (UBYTE **)ArgArrayInit(argc, (CONST_STRPTR *)argv);
    const char *device = (const char *)ArgString((CONST_STRPTR *)arguments, (CONST_STRPTR) "DEVICE", (CONST_STRPTR) "");
    const char *player = (const char *)ArgString((CONST_STRPTR *)arguments, (CONST_STRPTR) "PLAYER", (CONST_STRPTR) "");
    const char *popup = (const char *)ArgString((CONST_STRPTR *)arguments, (CONST_STRPTR) "CX_POPUP", (CONST_STRPTR) "YES");
    const char *popkey = (const char *)ArgString((CONST_STRPTR *)arguments, (CONST_STRPTR) "CX_POPKEY", (CONST_STRPTR) "");
    UBYTE chosen;

    icon_players(&program->players, (const char *const *)arguments);
    program->choices[0] = "Auto";
    for (ULONG index = 0; index < program->players.count; index++)
    {
        program->choices[index + 1u] = program->players.entries[index].name;
    }
    program->choices[program->players.count + 1u] = NULL;
    chosen = players_find(&program->players, player);

    program->filtered = tool_parse_address((CONST_STRPTR)device, program->device);
    strncpy(key, popkey, sizeof(key) - 1u);
    setup->version = version;
    setup->players = program->choices;
    setup->player = chosen != PLAYERS_NONE ? chosen + 1u : PLAYER_AUTO;
    setup->priority = ArgInt((CONST_STRPTR *)arguments, (CONST_STRPTR) "CX_PRIORITY", 0);
    setup->key = key[0] != '\0' ? key : NULL;
    setup->shown = (BOOL)(popup[0] != 'N' && popup[0] != 'n');
    ArgArrayDone();
}

/**
 * program_no_mui() - Tell the user that the program needs MUI.
 */
static void program_no_mui(void)
{
    static const struct EasyStruct words = {
        sizeof(struct EasyStruct),
        0,
        (CONST_STRPTR)"HaraldAudioCX",
        (CONST_STRPTR)"HaraldAudioCX needs MUI:\nmuimaster.library 19 or newer cannot be opened.",
        (CONST_STRPTR)"OK",
    };

    (void)EasyRequestArgs(NULL, &words, NULL, NULL);
}

/**
 * program_close() - Give back what program_open() took.
 * @program: the program
 *
 * The players' answers still awaited are waited for: their messages are ours.
 */
static void program_close(struct Program *program)
{
    if (program->subscribed)
    {
        audio_unsubscribe(program->events);
    }
    while (program->sent != 0)
    {
        (void)WaitPort(program->answers);
        program_answers(program);
    }
    if (MUIMasterBase != NULL)
    {
        gui_close(&program->gui);
        CloseLibrary(MUIMasterBase);
    }
    if (program->timerArmed)
    {
        AbortIO(&program->timer->tr_node);
        (void)WaitIO(&program->timer->tr_node);
    }
    if (program->timerOpen)
    {
        CloseDevice(&program->timer->tr_node);
    }
    DeleteIORequest(&program->timer->tr_node);
    DeleteMsgPort(program->timerPort);
    DeleteMsgPort(program->answers);
    DeleteMsgPort(program->events);
    CloseLibrary((struct Library *)RexxSysBase);
    CloseLibrary(IconBase);
    CloseLibrary((struct Library *)IntuitionBase);
}

/**
 * program_open() - Take what the program needs: the libraries, its ports, the tick.
 * @program: the program, cleared
 *
 * Without rexxsyslib.library the buttons are not handed on; the bars work all the same.
 *
 * Return: FALSE when something is missing; program_close() gives back what was taken.
 */
static BOOL program_open(struct Program *program)
{
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR)"intuition.library", SYSTEM_VERSION);
    IconBase = OpenLibrary((STRPTR)"icon.library", SYSTEM_VERSION);
    RexxSysBase = (struct RxsLib *)OpenLibrary((STRPTR)"rexxsyslib.library", 0);
    if (IntuitionBase == NULL || IconBase == NULL)
    {
        return FALSE;
    }
    MUIMasterBase = OpenLibrary((STRPTR)MUIMASTER_NAME, MUI_VERSION_OLDEST);
    if (MUIMasterBase == NULL)
    {
        program_no_mui();
        return FALSE;
    }
    program->events = CreateMsgPort();
    program->answers = CreateMsgPort();
    program->timerPort = CreateMsgPort();
    if (program->events == NULL || program->answers == NULL || program->timerPort == NULL)
    {
        return FALSE;
    }
    program->timer = (struct timerequest *)CreateIORequest(program->timerPort, sizeof(*program->timer));
    if (program->timer == NULL || OpenDevice((STRPTR)TIMERNAME, UNIT_VBLANK, &program->timer->tr_node, 0) != 0)
    {
        return FALSE;
    }
    program->timerOpen = TRUE;

    return TRUE;
}

/**
 * main() - Show the speaker and hand on its buttons until the user quits.
 * @argc: the number of arguments; 0 when started from the Workbench
 * @argv: the arguments, or the Workbench's message
 *
 * Return: RETURN_OK, RETURN_FAIL when the program could not make its window.
 */
int main(int argc, char **argv)
{
    static struct Program program;
    struct GuiSetup setup;
    LONG rc = RETURN_FAIL;

    if (program_open(&program))
    {
        icon_find(&program.icon, argc, argv);
        program_setup(&program, argc, argv, &setup);
        if (gui_open(&program.gui, &setup))
        {
            show_nothing(&program, "No audio service");
            program_loop(&program);
            rc = RETURN_OK;
        }
    }
    icon_done(&program.icon);
    program_close(&program);

    return rc;
}
