/* SPDX-License-Identifier: MPL-2.0 */
/*
 * Harald - the Prefs program: the adapter, the devices near it and the
 * paired ones; searching, pairing, connecting and forgetting. The list
 * shows the paired and connected devices first and leaves out what a
 * search no longer hears (prefs/listing.c); a double click shows what is
 * known of a device.
 *
 * A client of harald.library like any other, with MUI windows
 * (prefs/gui.h). It works with the stack stopped: it then offers to start
 * it, which also runs the services as harald start does. When the stack is
 * asked to stop, the program closes its session and stays, in the state
 * "the stack is not started".
 *
 * The questions of a pairing are not asked here: they go to the stack's
 * pairing agent, which is HaraldAgent unless another program registered.
 * This program starts the pairing and says how it ended.
 *
 * One loop takes MUI's input and the session's events: it waits for MUI's
 * signals, the session port's and Ctrl-C together, so the events are
 * replied while any of the windows is open.
 */

#include <devices/timer.h>
#include <dos/dos.h>
#include <proto/dos.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <libraries/harald.h>
#include <proto/exec.h>
#include <proto/harald.h>
#include <proto/intuition.h>

#include <string.h>

#include "audio/link.h"
#include "prefs/gui.h"
#include "prefs/listing.h"
#include "prefs/mui.h"
#include "tools/common.h"
#include "tools/words.h"

#define DEVICES_MAX 64u          /* devices listed */
#define ADAPTER_NONE (-1)        /* no index: the stack has no adapter */
#define NAME_TEXT 41u            /* a device's name as it is shown, with its NUL */
#define LINE_TEXT 160u           /* a line of text, with its NUL */
#define DETAILS_TEXT 640u        /* what the device window says, with its NUL */
#define SERVICE_AUDIO_SINK 0x110Bu /* the service of a speaker or headphones */
#define PERCENT 100              /* the volume slider's top */
#define SOUND_SEEN 1u            /* soundSeen: something is shown */
#define SOUND_HERE 2u            /* soundSeen: sound plays on the device shown */
#define SOUND_FLAGS 8u           /* soundSeen: where the audio service's flags are kept */
#define SOUND_VOLUME 16u         /* soundSeen: where the volume is kept */
#define POLL_MICROSECONDS 500000u /* how often the audio service is asked while the device window shows a sink */
#define FILE_NAME_TEXT 256u      /* a file's name with its path, with its NUL */
#define MINUTES_PER_HOUR 60u     /* a DateStamp counts the day's minutes */
#define TWO_DIGITS 10u           /* below it a part of the time gets a leading 0 */
#define SYSTEM_VERSION 37        /* the oldest Intuition the program works with */
#define STACK_SIZE 32768         /* the stack MUI's classes are given */

static const char version[] __attribute__((used)) = "$VER: Harald " TOOL_VERSION;
static const char about[] = "Harald " TOOL_VERSION "\n\nA wireless stack for AmigaOS.\n"
                            "Mozilla Public License 2.0";

/* libnix gives main() a stack of this size. */
unsigned long __stack = STACK_SIZE;

struct IntuitionBase *IntuitionBase;
struct Library *MUIMasterBase;

/* The columns of the list of devices. */
enum Column : UBYTE
{
    COLUMN_NAME,    /* the device's name */
    COLUMN_TYPE,    /* which radio it uses: Classic or LE */
    COLUMN_KIND,    /* what kind of device it is */
    COLUMN_STATUS,  /* how things stand with it */
    COLUMN_SIGNAL,  /* how strong its signal was */
    COLUMN_ADDRESS, /* its address */
};

/* A device the stack knows. */
struct Row
{
    struct GuiRow           shown;                       /* what the list shows of it */
    struct ListingDevice    listing;                     /* what its place in the list goes by */
    struct HaraldDeviceInfo info;                        /* what the stack says of it */
    HaraldHandle            device;                      /* the device */
    BOOL                    used;                        /* the slot holds a device */
    BOOL                    present;                     /* prefs_devices(): the stack still has it */
    BOOL                    heard;                       /* the search that runs has heard it */
    char                    name[NAME_TEXT];             /* its name in Latin-1, "" when unknown */
    char                    address[WORDS_ADDRESS_TEXT]; /* its address as text */
};

/* What the program works with. */
struct Prefs
{
    struct Gui      gui;                   /* the windows */
    struct MsgPort *port;                  /* the session's events */
    HaraldHandle    session;               /* the session, HARALD_HANDLE_NONE while the stack is not started */
    HaraldHandle    adapter;               /* the adapter the window works with when it runs, else HARALD_HANDLE_NONE */
    HaraldHandle    shown;                 /* the adapter the window works with, running or not; HARALD_HANDLE_NONE without one */
    HaraldHandle    adapters[GUI_ADAPTERS_MAX]; /* the adapters the chooser lists, in its order */
    ULONG           adapterCount;          /* how many */
    HaraldHandle    forgetDevice;          /* the device the user is asked about forgetting */
    HaraldHandle    pairDevice;            /* the device being paired with */
    HaraldHandle    reachDevice;           /* the device the user asked a connection to that is not up yet */
    HaraldHandle    guestDevice;           /* the device paired for its connection only */
    HaraldHandle    detailsDevice;         /* the device the device window shows */
    LONG            search;                /* the search's request number, 0 when none runs */
    LONG            pairing;               /* the pairing's request number, 0 when none runs */
    ULONG           listed;                /* the entries of the list; entry n is row order[n] */
    UBYTE           order[DEVICES_MAX];    /* the rows listed, in the list's order */
    struct Row      rows[DEVICES_MAX];     /* the devices */
    char            pairName[NAME_TEXT];   /* what the device being paired with is called */
    char            adapterLine[LINE_TEXT]; /* the adapter's line */
    char            statusLine[LINE_TEXT]; /* a line of the log, being put together */
    char            question[LINE_TEXT];   /* the question before a device is forgotten */
    char            details[DETAILS_TEXT]; /* what the device window says */
    char            soundLine[LINE_TEXT];  /* what it says of sound */
    struct MsgPort *timerPort;             /* the timer request's replies */
    struct timerequest *timer;             /* what makes the program ask the audio service again */
    ULONG           soundSeen;             /* what the device window shows of sound, to tell a change; 0 for nothing */
    BOOL            soundShown;            /* its part for sound is shown */
    BOOL            timerArmed;            /* the timer request is under way */
    BOOL            timerOpen;             /* timer.device is open */
};

/**
 * prefs_stamp() - Start a line of the log with the time of day.
 * @prefs: the program
 */
static void prefs_stamp(struct Prefs *prefs)
{
    struct DateStamp now;
    char *text = prefs->statusLine;

    (void)DateStamp(&now);

    ULONG parts[] = {(ULONG)now.ds_Minute / MINUTES_PER_HOUR, (ULONG)now.ds_Minute % MINUTES_PER_HOUR,
                     (ULONG)now.ds_Tick / TICKS_PER_SECOND};

    text[0] = '\0';
    for (ULONG index = 0; index < sizeof(parts) / sizeof(parts[0]); index++)
    {
        (void)words_append(text, LINE_TEXT, parts[index] < TWO_DIGITS ? "0" : "");
        (void)words_append_number(text, LINE_TEXT, parts[index]);
        (void)words_append(text, LINE_TEXT, index + 1 < sizeof(parts) / sizeof(parts[0]) ? ":" : "  ");
    }
}

/**
 * prefs_say() - Say what happened: a new line in the main window's log.
 * @prefs: the program
 * @first: the words
 * @second: more of them, or NULL
 * @third: and more, or NULL
 */
static void prefs_say(struct Prefs *prefs, const char *first, const char *second, const char *third)
{
    prefs_stamp(prefs);
    (void)words_append(prefs->statusLine, LINE_TEXT, first);
    (void)words_append(prefs->statusLine, LINE_TEXT, second != NULL ? second : "");
    (void)words_append(prefs->statusLine, LINE_TEXT, third != NULL ? third : "");
    gui_log(&prefs->gui, prefs->statusLine);
}

/**
 * row_called() - What to call a device: its name, or else its address.
 * @row: the device's row
 *
 * Return: the words.
 */
static const char *row_called(const struct Row *row)
{
    return row->name[0] != '\0' ? row->name : row->address;
}

/**
 * row_has() - Whether a device has one of its flags.
 * @row: the device's row, or NULL
 * @flag: an enum HaraldDeviceFlag
 *
 * Return: TRUE when there is a row and its device has the flag.
 */
static BOOL row_has(const struct Row *row, ULONG flag)
{
    return (BOOL)(row != NULL && (row->info.flags & flag) != 0);
}

/**
 * row_state() - How things stand with a device, in words.
 * @prefs: the program
 * @row: the device's row
 *
 * Return: the words.
 */
static const char *row_state(const struct Prefs *prefs, const struct Row *row)
{
    struct WordsState state = {
        .connected = row_has(row, HARALD_DEVICE_CONNECTED),
        .paired = row_has(row, HARALD_DEVICE_BONDED),
        .refused = row_has(row, HARALD_DEVICE_KEY_REFUSED),
        .guest = (BOOL)(row->device == prefs->guestDevice),
        .doing = WORDS_IDLE,
    };

    if (prefs->pairing != 0 && row->device == prefs->pairDevice)
    {
        state.doing = WORDS_PAIRING;
    }
    else if (row->info.connecting)
    {
        state.doing = WORDS_CONNECTING;
    }

    return words_state(&state);
}

/**
 * row_signal() - How well a device is received, in a word.
 * @info: the device
 *
 * Return: the word, "" when nothing is known.
 */
static const char *row_signal(const struct HaraldDeviceInfo *info)
{
    static const char *const words[] = {"", "weak", "good", "strong"};

    return words[info->signal < sizeof(words) / sizeof(words[0]) ? info->signal : 0];
}

/**
 * row_show() - Put what is known of a device into its row's columns and its place in the list.
 * @prefs: the program
 * @row: the row, its info read
 */
static void row_show(const struct Prefs *prefs, struct Row *row)
{
    const struct HaraldDeviceInfo *info = &row->info;
    BOOL le = row_has(row, HARALD_DEVICE_LE);

    row->shown.columns[COLUMN_NAME] = row->name;
    row->shown.columns[COLUMN_TYPE] = words_type(le);
    row->shown.columns[COLUMN_KIND] = le ? words_appearance(info->appearance) : words_kind(info->classOfDevice);
    row->shown.columns[COLUMN_STATUS] = row_state(prefs, row);
    row->shown.columns[COLUMN_SIGNAL] = row_signal(info);
    row->shown.columns[COLUMN_ADDRESS] = row->address;
    row->listing.name = row->name;
    row->listing.address = row->address;
    row->listing.level = info->signal;
    row->listing.paired = row_has(row, HARALD_DEVICE_BONDED);
    row->listing.connected = (BOOL)(row_has(row, HARALD_DEVICE_CONNECTED) || info->connecting);
}

/**
 * row_fill() - Fill a row with what the stack knows of a device.
 * @prefs: the program
 * @row: the row
 * @device: the device
 *
 * Return: FALSE when the device is gone; the row is untouched then.
 */
static BOOL row_fill(const struct Prefs *prefs, struct Row *row, HaraldHandle device)
{
    struct HaraldDeviceInfo info;

    if (HaraldGetDeviceInfo(device, &info, sizeof(info)) != HARALD_OK)
    {
        return FALSE;
    }
    row->device = device;
    row->info = info;
    row->name[0] = '\0';
    if (info.flags & HARALD_DEVICE_NAME)
    {
        (void)words_latin1(row->name, NAME_TEXT, info.name);
    }
    words_address(row->address, info.address);
    row_show(prefs, row);

    return TRUE;
}

/**
 * prefs_find() - Find a device's row.
 * @prefs: the program
 * @device: the device
 *
 * Return: the row, NULL when the program does not have the device.
 */
static struct Row *prefs_find(struct Prefs *prefs, HaraldHandle device)
{
    for (ULONG index = 0; index < DEVICES_MAX; index++)
    {
        if (prefs->rows[index].used && prefs->rows[index].device == device)
        {
            return &prefs->rows[index];
        }
    }

    return NULL;
}

/**
 * prefs_take() - Find a device's row, or a free one for it.
 * @prefs: the program
 * @device: the device
 *
 * Return: the row, filled and in use; NULL when the device is gone or every row is taken.
 */
static struct Row *prefs_take(struct Prefs *prefs, HaraldHandle device)
{
    struct Row *row = prefs_find(prefs, device);

    for (ULONG index = 0; index < DEVICES_MAX && row == NULL; index++)
    {
        if (!prefs->rows[index].used)
        {
            row = &prefs->rows[index];
            memset(row, 0, sizeof(*row));
        }
    }
    if (row == NULL || !row_fill(prefs, row, device))
    {
        return NULL;
    }
    row->used = TRUE;

    return row;
}

/**
 * prefs_selected() - The row the user selected.
 * @prefs: the program
 *
 * Return: the row, NULL when none is selected.
 */
static struct Row *prefs_selected(struct Prefs *prefs)
{
    LONG selected = gui_selected(&prefs->gui);

    return selected >= 0 && (ULONG)selected < prefs->listed ? &prefs->rows[prefs->order[selected]] : NULL;
}

/**
 * prefs_buttons() - Make the buttons usable that have something to do, and name the Connect button.
 * @prefs: the program
 */
static void prefs_buttons(struct Prefs *prefs)
{
    const struct Row *row = prefs_selected(prefs);
    BOOL adapter = (BOOL)(prefs->adapter != HARALD_HANDLE_NONE);
    BOOL paired = row_has(row, HARALD_DEVICE_BONDED);
    BOOL connected = (BOOL)(row_has(row, HARALD_DEVICE_CONNECTED) || (row != NULL && row->info.connecting));

    gui_enable(prefs->gui.search, adapter);
    gui_enable(prefs->gui.pair, (BOOL)(row != NULL && !paired && prefs->pairing == 0 && adapter));
    gui_text(prefs->gui.reach, connected ? "Disconnect" : "Connect");
    gui_enable(prefs->gui.reach, (BOOL)(adapter && (paired || connected)));
    gui_enable(prefs->gui.forget, paired);
}

/**
 * details_line() - Add a line to what the device window says.
 * @prefs: the program
 * @label: what the line is about
 * @value: what there is to say
 */
static void details_line(struct Prefs *prefs, const char *label, const char *value)
{
    (void)words_append(prefs->details, DETAILS_TEXT, label);
    (void)words_append(prefs->details, DETAILS_TEXT, value);
    (void)words_append(prefs->details, DETAILS_TEXT, "\n");
}

/**
 * details_services() - Add the line of a paired device's services.
 * @prefs: the program
 * @info: the device
 *
 * A service without words is left out; with none to name, so is the line.
 */
static void details_services(struct Prefs *prefs, const struct HaraldDeviceInfo *info)
{
    char line[LINE_TEXT] = "";

    for (ULONG index = 0; index < info->serviceCount && index < HARALD_DEVICE_SERVICES; index++)
    {
        const char *service = words_service(info->services[index]);

        if (service != NULL)
        {
            (void)words_append(line, LINE_TEXT, line[0] != '\0' ? ", " : "");
            (void)words_append(line, LINE_TEXT, service);
        }
    }
    if (line[0] != '\0')
    {
        details_line(prefs, "Services: ", line);
    }
}

/**
 * details_signal() - Add the line of a device's signal: its level and, when there is one, its strength.
 * @prefs: the program
 * @info: the device, its signal known
 *
 * A connected BR/EDR device has a level only.
 */
static void details_signal(struct Prefs *prefs, const struct HaraldDeviceInfo *info)
{
    char line[LINE_TEXT] = "";
    LONG rssi = info->rssi;

    (void)words_append(line, LINE_TEXT, row_signal(info));
    if (info->flags & HARALD_DEVICE_RSSI)
    {
        (void)words_append(line, LINE_TEXT, rssi < 0 ? " (-" : " (");
        (void)words_append_number(line, LINE_TEXT, (ULONG)(rssi < 0 ? -rssi : rssi));
        (void)words_append(line, LINE_TEXT, " dBm)");
    }
    details_line(prefs, "Signal: ", line);
}

/**
 * row_is_sink() - Whether a device is a paired speaker or headphones.
 * @row: the device's row
 *
 * Return: TRUE when the stack knows it to have the audio sink service.
 */
static BOOL row_is_sink(const struct Row *row)
{
    for (ULONG index = 0; index < row->info.serviceCount && index < HARALD_DEVICE_SERVICES; index++)
    {
        if (row->info.services[index] == SERVICE_AUDIO_SINK)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * prefs_sound_changed() - Tell whether the audio service's answer differs from what the device window shows, and note it.
 * @prefs: the program
 * @control: the audio service's answer, NULL when it does not run
 * @here: sound plays on the device shown
 * @known: and its volume is known
 *
 * Return: TRUE when the window's part for sound is to be drawn again.
 */
static BOOL prefs_sound_changed(struct Prefs *prefs, const struct AudioLinkControl *control, BOOL here, BOOL known)
{
    ULONG seen = SOUND_SEEN | (ULONG)(here ? SOUND_HERE : 0);

    if (control != NULL)
    {
        seen |= (ULONG)control->flags << SOUND_FLAGS;
    }
    if (known)
    {
        seen |= (ULONG)control->volume << SOUND_VOLUME;
    }
    if (seen == prefs->soundSeen)
    {
        return FALSE;
    }
    prefs->soundSeen = seen;

    return TRUE;
}

/**
 * prefs_sound() - Show the device window's part for a speaker or headphones as the audio service has it.
 * @prefs: the program
 * @row: the row of the device the window shows
 * @control: the audio service's answer, NULL when it does not run
 *
 * Sound plays on one device: the button chooses this one, the slider sets
 * the volume of the one that plays. Nothing is drawn again while the
 * answer stays the same: the program asks twice a second.
 */
static void prefs_sound(struct Prefs *prefs, const struct Row *row, const struct AudioLinkControl *control)
{
    BOOL here = (BOOL)(control != NULL && (control->flags & AUDIO_LINK_HAS_SINK) &&
                       memcmp(control->sink, row->info.address, AUDIO_LINK_ADDRESS_SIZE) == 0);
    BOOL known = (BOOL)(here && (control->flags & AUDIO_LINK_VOLUME_KNOWN));
    const char *words = "Sound: the audio service is not running.";

    if (here)
    {
        words = (control->flags & AUDIO_LINK_STREAMING) ? "Sound: playing here now." : "Sound: plays here.";
    }
    else if (control != NULL)
    {
        words = "Sound: plays on another device, or on none yet.";
    }
    if (!prefs_sound_changed(prefs, control, here, known))
    {
        return;
    }
    prefs->soundLine[0] = '\0';
    (void)words_append(prefs->soundLine, LINE_TEXT, words);
    gui_text(prefs->gui.soundText, prefs->soundLine);
    gui_enable(prefs->gui.useSink, (BOOL)(control != NULL && !here));
    gui_enable(prefs->gui.volume, known);
    if (known)
    {
        gui_number_set(prefs->gui.volume, (LONG)control->volume * PERCENT / (LONG)AUDIO_LINK_VOLUME_MAX);
    }
}

/**
 * prefs_ask_sound() - Ask the audio service something for the device the device window shows, and show its answer.
 * @prefs: the program
 * @action: an enum AudioLinkAction
 *
 * The window's part for sound is shown for a speaker or headphones only.
 */
static void prefs_ask_sound(struct Prefs *prefs, UBYTE action)
{
    const struct Row *row = prefs_find(prefs, prefs->detailsDevice);
    struct AudioLinkControl control;

    if (row == NULL || !row_is_sink(row))
    {
        gui_show(prefs->gui.sound, FALSE);
        prefs->soundShown = FALSE;
        prefs->soundSeen = 0;
        return;
    }
    memset(&control, 0, sizeof(control));
    control.action = action;
    control.volume = (UBYTE)(gui_number(prefs->gui.volume) * (LONG)AUDIO_LINK_VOLUME_MAX / PERCENT);
    memcpy(control.sink, row->info.address, AUDIO_LINK_ADDRESS_SIZE);
    prefs_sound(prefs, row, audio_control(&control) ? &control : NULL);
    if (!prefs->soundShown)
    {
        gui_show(prefs->gui.sound, TRUE);
        prefs->soundShown = TRUE;
    }
}

/**
 * prefs_use_sink() - The user wants sound to play on the device the device window shows.
 * @prefs: the program
 */
static void prefs_use_sink(struct Prefs *prefs)
{
    prefs_ask_sound(prefs, AUDIO_LINK_SET_SINK);
}

/**
 * prefs_volume() - The user moved the volume slider.
 * @prefs: the program
 */
static void prefs_volume(struct Prefs *prefs)
{
    prefs_ask_sound(prefs, AUDIO_LINK_SET_VOLUME);
}

/**
 * prefs_details() - Say in the device window what is known of the device it shows.
 * @prefs: the program
 */
static void prefs_details(struct Prefs *prefs)
{
    static const char *const keys[] = {"not paired", "paired without a check by you",
                                       "paired with a number you compared or typed"};
    const struct Row *row = prefs_find(prefs, prefs->detailsDevice);
    char heard[LINE_TEXT];

    if (row == NULL)
    {
        return;
    }

    const struct HaraldDeviceInfo *info = &row->info;
    const char *state = row_state(prefs, row);

    prefs->details[0] = '\0';
    details_line(prefs, "Name: ", row->name[0] != '\0' ? row->name : "unknown");
    details_line(prefs, "Address: ", row->address);
    details_line(prefs, "Type: ",
                 !row_has(row, HARALD_DEVICE_LE) ? "Classic"
                 : (row_has(row, HARALD_DEVICE_RANDOM) ? "LE, random address" : "LE, public address"));
    details_line(prefs, "Kind: ", row->shown.columns[COLUMN_KIND][0] != '\0' ? row->shown.columns[COLUMN_KIND] : "unknown");
    details_line(prefs, "Status: ", state[0] != '\0' ? state : "not paired, not connected");
    details_line(prefs, "Pairing: ", keys[info->key < sizeof(keys) / sizeof(keys[0]) ? info->key : 0]);
    details_services(prefs, info);
    if (info->signal != HARALD_SIGNAL_UNKNOWN)
    {
        details_signal(prefs, info);
    }
    words_heard(heard, LINE_TEXT, info->heard);
    details_line(prefs, "Last heard: ", heard);
    gui_text(prefs->gui.detailsText, prefs->details);
    prefs_ask_sound(prefs, AUDIO_LINK_QUERY);
}

/**
 * prefs_show_details() - The user double-clicked a device: show what is known of it.
 * @prefs: the program
 */
static void prefs_show_details(struct Prefs *prefs)
{
    const struct Row *row = prefs_selected(prefs);

    if (row == NULL)
    {
        return;
    }
    prefs->detailsDevice = row->device;
    (void)row_fill(prefs, prefs_find(prefs, row->device), row->device);
    prefs_details(prefs);
    gui_window(prefs->gui.details, TRUE);
}

/**
 * row_is_here() - Whether a row belongs in the list: it holds a device of the adapter the window works with.
 * @prefs: the program
 * @row: the row
 *
 * A device belongs to the adapter that found it or that it is paired through.
 *
 * Return: TRUE when it does. Without an adapter every device is listed.
 */
static BOOL row_is_here(const struct Prefs *prefs, const struct Row *row)
{
    return (BOOL)(row->used && (prefs->shown == HARALD_HANDLE_NONE || row->info.adapter == prefs->shown));
}

/**
 * prefs_list() - Put the devices to list into the list in their order.
 * @prefs: the program
 *
 * A list whose rows and order stay as they are is only drawn again. The
 * device that was selected stays selected when it is still listed.
 */
static void prefs_list(struct Prefs *prefs)
{
    static const struct ListingDevice *devices[DEVICES_MAX];
    UBYTE rows[DEVICES_MAX];
    UBYTE order[DEVICES_MAX];
    const struct Row *selected = prefs_selected(prefs);
    ULONG count = 0;

    for (ULONG index = 0; index < DEVICES_MAX; index++)
    {
        if (row_is_here(prefs, &prefs->rows[index]))
        {
            rows[count] = (UBYTE)index;
            devices[count++] = &prefs->rows[index].listing;
        }
    }

    ULONG listed = listing_order(devices, count, gui_checked(prefs->gui.unnamed), order);
    BOOL same = (BOOL)(listed == prefs->listed);

    for (ULONG index = 0; index < listed; index++)
    {
        order[index] = rows[order[index]];
        same = (BOOL)(same && order[index] == prefs->order[index]);
    }
    if (same)
    {
        gui_rows_changed(&prefs->gui);
        return;
    }
    gui_rows_quiet(&prefs->gui, TRUE);
    gui_rows_clear(&prefs->gui);
    prefs->listed = listed;
    for (ULONG index = 0; index < listed; index++)
    {
        prefs->order[index] = order[index];
        gui_row_add(&prefs->gui, &prefs->rows[order[index]].shown);
        if (&prefs->rows[order[index]] == selected)
        {
            gui_select(&prefs->gui, (LONG)index);
        }
    }
    gui_rows_quiet(&prefs->gui, FALSE);
}

/**
 * prefs_shown() - Show every device's row again, and the list and the buttons with them.
 * @prefs: the program
 *
 * For what changes how devices are shown without the stack saying so: a
 * pairing that starts or ends, the search's end, the user's choice.
 */
static void prefs_shown(struct Prefs *prefs)
{
    for (ULONG index = 0; index < DEVICES_MAX; index++)
    {
        if (prefs->rows[index].used)
        {
            row_show(prefs, &prefs->rows[index]);
        }
    }
    prefs_list(prefs);
    prefs_buttons(prefs);
    prefs_details(prefs);
}

/**
 * prefs_explain() - Say what is wrong with a device that refused its key.
 * @prefs: the program
 * @row: the device's row, or NULL
 *
 * The device has forgotten this computer: it was reset, or paired with
 * another one since.
 */
static void prefs_explain(struct Prefs *prefs, const struct Row *row)
{
    if (row_has(row, HARALD_DEVICE_KEY_REFUSED))
    {
        prefs_say(prefs, row_called(row), " no longer accepts its pairing. Forget it, then pair with it again.", NULL);
    }
}

/**
 * prefs_select() - The user selected a device.
 * @prefs: the program
 */
static void prefs_select(struct Prefs *prefs)
{
    prefs_buttons(prefs);
    prefs_explain(prefs, prefs_selected(prefs));
}

/**
 * prefs_set_search() - Note that a search runs, or that none does.
 * @prefs: the program
 * @request: the search's request number, 0 for none
 *
 * A search that starts has heard no device yet.
 */
static void prefs_set_search(struct Prefs *prefs, LONG request)
{
    if ((request > 0) != (prefs->search > 0))
    {
        gui_text(prefs->gui.search, request > 0 ? "Stop" : "Search");
    }
    if (request > 0)
    {
        for (ULONG index = 0; index < DEVICES_MAX; index++)
        {
            prefs->rows[index].heard = FALSE;
        }
    }
    prefs->search = request;
}

/**
 * prefs_search_ended() - A search ran to its end: the devices it did not hear leave the list.
 * @prefs: the program
 *
 * Paired and connected devices stay (prefs/listing.c).
 */
static void prefs_search_ended(struct Prefs *prefs)
{
    for (ULONG index = 0; index < DEVICES_MAX; index++)
    {
        prefs->rows[index].listing.stale = (BOOL)!prefs->rows[index].heard;
    }
    prefs_shown(prefs);
}

/**
 * prefs_reached() - Say how the connection the user asked for went, once that is known.
 * @prefs: the program
 * @row: the row of the device that changed
 *
 * A device paired for its connection only is that no more when the connection is gone.
 */
static void prefs_reached(struct Prefs *prefs, const struct Row *row)
{
    BOOL connected = row_has(row, HARALD_DEVICE_CONNECTED);

    if (row->device == prefs->guestDevice && !connected)
    {
        prefs->guestDevice = HARALD_HANDLE_NONE;
    }
    if (row->device != prefs->reachDevice || row->info.connecting)
    {
        return;
    }
    prefs->reachDevice = HARALD_HANDLE_NONE;
    if (connected)
    {
        prefs_say(prefs, "Connected to ", row_called(row), ".");
    }
    else
    {
        prefs_say(prefs, row_called(row), " did not answer. Is it switched on and near?", NULL);
    }
}

/**
 * prefs_device() - A device was found or changed: show it as it is now.
 * @prefs: the program
 * @device: the device
 *
 * It was heard, if a search runs. A device that has just refused its key is explained.
 */
static void prefs_device(struct Prefs *prefs, HaraldHandle device)
{
    const struct Row *known = prefs_find(prefs, device);
    BOOL refused = row_has(known, HARALD_DEVICE_KEY_REFUSED);
    struct Row *row = prefs_take(prefs, device);

    if (row == NULL)
    {
        return;
    }
    row->heard = (BOOL)(row->heard || prefs->search > 0);
    row->listing.stale = FALSE;
    prefs_reached(prefs, row);
    row_show(prefs, row);
    prefs_list(prefs);
    prefs_buttons(prefs);
    if (device == prefs->detailsDevice)
    {
        prefs_details(prefs);
    }
    if (!refused)
    {
        prefs_explain(prefs, row);
    }
}

/**
 * prefs_devices() - Take the devices the stack knows, afresh.
 * @prefs: the program
 *
 * A device the stack no longer has gives up its row.
 */
static void prefs_devices(struct Prefs *prefs)
{
    static HaraldHandle devices[DEVICES_MAX];
    LONG count = 0;

    if (prefs->session != HARALD_HANDLE_NONE)
    {
        count = HaraldGetDevices(prefs->session, devices, DEVICES_MAX);
    }
    for (ULONG index = 0; index < DEVICES_MAX; index++)
    {
        prefs->rows[index].present = FALSE;
    }
    for (LONG index = 0; index < count && index < (LONG)DEVICES_MAX; index++)
    {
        struct Row *row = prefs_take(prefs, devices[index]);

        if (row != NULL)
        {
            row->present = TRUE;
        }
    }
    for (ULONG index = 0; index < DEVICES_MAX; index++)
    {
        prefs->rows[index].used = (BOOL)(prefs->rows[index].used && prefs->rows[index].present);
    }
    prefs_list(prefs);
    prefs_buttons(prefs);
}

/**
 * adapter_line() - Say what the adapter is and does.
 * @text: room for LINE_TEXT characters
 * @info: the adapter, NULL when there is none
 */
static void adapter_line(char *text, const struct HaraldAdapterInfo *info)
{
    static const char *const states[] = {" is not started.", " is starting...", ": ready.", " could not be started.",
                                         " is stopping."};
    char address[WORDS_ADDRESS_TEXT];

    text[0] = '\0';
    if (info == NULL)
    {
        (void)words_append(text, LINE_TEXT, "No adapter is connected.");
        return;
    }
    (void)words_append(text, LINE_TEXT, "Adapter ");
    (void)words_append(text, LINE_TEXT, info->transport);
    (void)words_append(text, LINE_TEXT, " unit ");
    (void)words_append_number(text, LINE_TEXT, info->unit);
    if (info->state == HARALD_ADAPTER_RUNNING)
    {
        words_address(address, info->address);
        (void)words_append(text, LINE_TEXT, ", address ");
        (void)words_append(text, LINE_TEXT, address);
    }
    (void)words_append(text, LINE_TEXT, info->state < sizeof(states) / sizeof(states[0]) ? states[info->state] : ".");
    if (info->state == HARALD_ADAPTER_RUNNING && (info->flags & HARALD_ADAPTER_NO_FIRMWARE))
    {
        (void)words_append(text, LINE_TEXT, " It runs without its firmware file.");
    }
}

/**
 * adapter_name() - What the chooser calls an adapter: its transport and unit.
 * @text: room for GUI_ADAPTER_TEXT characters
 * @info: the adapter
 */
static void adapter_name(char *text, const struct HaraldAdapterInfo *info)
{
    text[0] = '\0';
    (void)words_append(text, GUI_ADAPTER_TEXT, info->transport);
    (void)words_append(text, GUI_ADAPTER_TEXT, " unit ");
    (void)words_append_number(text, GUI_ADAPTER_TEXT, info->unit);
}

/**
 * prefs_adapters() - Take the adapters the stack has, afresh.
 * @prefs: the program, its session open; gets their handles and how many
 * @infos: room for GUI_ADAPTERS_MAX: what is known of each, in the same order
 */
static void prefs_adapters(struct Prefs *prefs, struct HaraldAdapterInfo *infos)
{
    HaraldHandle adapters[GUI_ADAPTERS_MAX];
    LONG count = HaraldGetAdapters(prefs->session, adapters, GUI_ADAPTERS_MAX);

    prefs->adapterCount = 0;
    for (LONG index = 0; index < count && index < (LONG)GUI_ADAPTERS_MAX; index++)
    {
        if (HaraldGetAdapterInfo(adapters[index], &infos[prefs->adapterCount], sizeof(infos[0])) == HARALD_OK)
        {
            prefs->adapters[prefs->adapterCount++] = adapters[index];
        }
    }
}

/**
 * adapter_to_show() - Decide which of the stack's adapters the window works with.
 * @prefs: the program; prefs->adapters holds the adapters, as prefs_adapters() took them
 * @infos: what is known of each, in the same order
 * @wanted: the adapter to stay with or turn to: the one shown so far, or the one the
 *          user chose in the chooser; HARALD_HANDLE_NONE when there is no such adapter
 *
 * @wanted wins while the stack still has it, whether it runs or not, so
 * that the window does not jump to another adapter by itself. When it is
 * gone, or none is wanted, the first adapter that runs is taken; when
 * none runs, the first.
 *
 * Return: the adapter's index in prefs->adapters and @infos; ADAPTER_NONE when the stack has no adapter.
 */
static LONG adapter_to_show(const struct Prefs *prefs, const struct HaraldAdapterInfo *infos, HaraldHandle wanted)
{
    LONG running = ADAPTER_NONE;

    for (ULONG index = 0; index < prefs->adapterCount; index++)
    {
        if (wanted != HARALD_HANDLE_NONE && prefs->adapters[index] == wanted)
        {
            return (LONG)index;
        }
        if (running == ADAPTER_NONE && infos[index].state == HARALD_ADAPTER_RUNNING)
        {
            running = (LONG)index;
        }
    }
    if (running != ADAPTER_NONE)
    {
        return running;
    }

    return prefs->adapterCount > 0 ? 0 : ADAPTER_NONE;
}

/**
 * prefs_work_with() - Make an adapter the one the window works with.
 * @prefs: the program
 * @shown: the adapter, HARALD_HANDLE_NONE for none
 * @runs: whether it runs
 *
 * A search belongs to the adapter it was started on: it is stopped when
 * the window turns to another, and when its adapter no longer runs. The
 * list then shows the other adapter's devices.
 */
static void prefs_work_with(struct Prefs *prefs, HaraldHandle shown, BOOL runs)
{
    HaraldHandle adapter = runs ? shown : HARALD_HANDLE_NONE;
    BOOL other = (BOOL)(shown != prefs->shown);

    if (prefs->search > 0 && adapter != prefs->adapter)
    {
        if (prefs->adapter != HARALD_HANDLE_NONE)
        {
            (void)HaraldStopDiscovery(prefs->session, prefs->adapter);
        }
        prefs_set_search(prefs, 0);
    }
    prefs->shown = shown;
    prefs->adapter = adapter;
    if (other)
    {
        prefs_list(prefs);
    }
}

/**
 * prefs_turn_to() - Show the adapters to choose from, work with one of them and show what it does.
 * @prefs: the program, its session open
 * @wanted: the adapter to work with; one that is not there leaves the choice to the program
 */
static void prefs_turn_to(struct Prefs *prefs, HaraldHandle wanted)
{
    static struct HaraldAdapterInfo infos[GUI_ADAPTERS_MAX];
    static char names[GUI_ADAPTERS_MAX][GUI_ADAPTER_TEXT];
    const char *list[GUI_ADAPTERS_MAX];

    prefs_adapters(prefs, infos);

    LONG place = adapter_to_show(prefs, infos, wanted);
    const struct HaraldAdapterInfo *info = place != ADAPTER_NONE ? &infos[place] : NULL;

    for (ULONG index = 0; index < prefs->adapterCount; index++)
    {
        adapter_name(names[index], &infos[index]);
        list[index] = names[index];
    }
    gui_adapters(&prefs->gui, list, prefs->adapterCount, place != ADAPTER_NONE ? (ULONG)place : 0);
    prefs_work_with(prefs, info != NULL ? prefs->adapters[place] : HARALD_HANDLE_NONE,
                    (BOOL)(info != NULL && info->state == HARALD_ADAPTER_RUNNING));
    adapter_line(prefs->adapterLine, info);
    gui_text(prefs->gui.adapter, prefs->adapterLine);
    prefs_buttons(prefs);
}

/**
 * prefs_adapter() - Show the adapters afresh; the window stays with the one it works with while that is there.
 * @prefs: the program, its session open
 */
static void prefs_adapter(struct Prefs *prefs)
{
    prefs_turn_to(prefs, prefs->shown);
}

/**
 * prefs_pick() - The user chose an adapter: work with that one.
 * @prefs: the program
 */
static void prefs_pick(struct Prefs *prefs)
{
    ULONG place = gui_adapter(&prefs->gui);

    if (prefs->session == HARALD_HANDLE_NONE || place >= prefs->adapterCount)
    {
        return;
    }
    prefs_turn_to(prefs, prefs->adapters[place]);
    prefs_say(prefs, "Working with the adapter ", prefs->gui.chooserNames[place], ".");
}

/**
 * prefs_refresh() - Show everything afresh: the adapter or why there is none, and the devices.
 * @prefs: the program
 */
static void prefs_refresh(struct Prefs *prefs)
{
    BOOL stopped = (BOOL)(prefs->session == HARALD_HANDLE_NONE);

    if (stopped)
    {
        prefs->adapterCount = 0;
        prefs->shown = HARALD_HANDLE_NONE;
        prefs->adapter = HARALD_HANDLE_NONE;
        prefs_set_search(prefs, 0);
        gui_adapters(&prefs->gui, NULL, 0, 0);
        gui_text(prefs->gui.adapter, HaraldBase != NULL ? "The stack is not started."
                                                        : "harald.library cannot be opened. Is Harald installed?");
    }
    else
    {
        prefs_adapter(prefs);
    }
    gui_show(prefs->gui.start, (BOOL)(stopped && HaraldBase != NULL));
    prefs_devices(prefs);
}

/**
 * prefs_drain() - Reply every event waiting on the session's port, unread.
 * @prefs: the program
 */
static void prefs_drain(struct Prefs *prefs)
{
    struct Message *message;

    while ((message = GetMsg(prefs->port)) != NULL)
    {
        ReplyMsg(message);
    }
}

/**
 * prefs_connect() - Open a session with the stack and show what it has.
 * @prefs: the program, without a session
 *
 * Return: FALSE when the stack is not started.
 */
static BOOL prefs_connect(struct Prefs *prefs)
{
    if (HaraldBase != NULL)
    {
        prefs->session = HaraldOpenSession(prefs->port);
    }
    prefs_refresh(prefs);

    return (BOOL)(prefs->session != HARALD_HANDLE_NONE);
}

/**
 * prefs_disconnect() - Close the session and show that the stack is not started.
 * @prefs: the program
 *
 * What was under way is the stack's to end.
 */
static void prefs_disconnect(struct Prefs *prefs)
{
    if (prefs->session != HARALD_HANDLE_NONE)
    {
        HaraldCloseSession(prefs->session);
        prefs->session = HARALD_HANDLE_NONE;
    }
    prefs_drain(prefs);
    prefs->pairing = 0;
    prefs->forgetDevice = HARALD_HANDLE_NONE;
    prefs->pairDevice = HARALD_HANDLE_NONE;
    prefs->reachDevice = HARALD_HANDLE_NONE;
    prefs->guestDevice = HARALD_HANDLE_NONE;
    gui_window(prefs->gui.confirm, FALSE);
    prefs_refresh(prefs);
}

/**
 * prefs_start() - The user asks for the stack to be started.
 * @prefs: the program
 *
 * A stack that another program started meanwhile is as good.
 */
static void prefs_start(struct Prefs *prefs)
{
    if (prefs->session != HARALD_HANDLE_NONE || HaraldBase == NULL)
    {
        return;
    }

    LONG error = HaraldStartStack();

    if (error == HARALD_OK)
    {
        tool_run_services(NULL);
    }
    if (error != HARALD_OK && error != HARALD_ERROR_RUNNING)
    {
        prefs_say(prefs, "The stack cannot be started: ", tool_error_text(error), ".");
    }
    else if (prefs_connect(prefs))
    {
        prefs_say(prefs, "The stack is started.", NULL, NULL);
    }
    else
    {
        prefs_say(prefs, "The stack is started, but it takes no more programs.", NULL, NULL);
    }
}

/**
 * prefs_search() - The user asks for a search, or for the search to stop.
 * @prefs: the program
 */
static void prefs_search(struct Prefs *prefs)
{
    if (prefs->adapter == HARALD_HANDLE_NONE)
    {
        return;
    }
    if (prefs->search > 0)
    {
        if (HaraldStopDiscovery(prefs->session, prefs->adapter) != HARALD_OK)
        {
            prefs_set_search(prefs, 0);
        }
        return;
    }

    LONG request = HaraldStartDiscovery(prefs->session, prefs->adapter, HARALD_DISCOVER_ALL);

    if (request > 0)
    {
        prefs_set_search(prefs, request);
        prefs_say(prefs, "Searching for devices...", NULL, NULL);
    }
    else
    {
        prefs_say(prefs, "The search cannot be started: ", tool_error_text(request), ".");
    }
}

/**
 * prefs_pair() - The user asks for the selected device to be paired with.
 * @prefs: the program
 */
static void prefs_pair(struct Prefs *prefs)
{
    const struct Row *row = prefs_selected(prefs);

    if (row == NULL || prefs->session == HARALD_HANDLE_NONE || prefs->pairing != 0)
    {
        return;
    }

    LONG request = HaraldPair(prefs->session, row->device);

    if (request > 0)
    {
        prefs->pairing = request;
        prefs->pairDevice = row->device;
        prefs->pairName[0] = '\0';
        (void)words_append(prefs->pairName, NAME_TEXT, row_called(row));
        prefs_say(prefs, "Pairing with ", prefs->pairName, "... Answer the question if one appears.");
    }
    else
    {
        prefs_say(prefs, "The pairing cannot be started: ", tool_error_text(request), ".");
    }
    prefs_shown(prefs);
}

/**
 * prefs_reach() - The user asks for a connection to the selected device, or for its connection to end.
 * @prefs: the program
 */
static void prefs_reach(struct Prefs *prefs)
{
    const struct Row *row = prefs_selected(prefs);

    if (row == NULL || prefs->session == HARALD_HANDLE_NONE)
    {
        return;
    }

    BOOL connect = (BOOL)!(row_has(row, HARALD_DEVICE_CONNECTED) || row->info.connecting);
    LONG error = connect ? HaraldConnect(prefs->session, row->device) : HaraldDisconnect(prefs->session, row->device);

    if (error != HARALD_OK)
    {
        prefs_say(prefs, connect ? "The device cannot be connected to: " : "The connection cannot be ended: ",
                  tool_error_text(error), ".");
    }
    else if (connect)
    {
        prefs->reachDevice = row->device;
        prefs_say(prefs, "Connecting to ", row_called(row), "...");
    }
    else
    {
        prefs->reachDevice = HARALD_HANDLE_NONE;
        prefs_say(prefs, "Disconnected ", row_called(row), ". It stays so until you connect it.");
    }
    prefs_device(prefs, row->device);
}

/**
 * prefs_forget_ask() - The user asks for the selected device to be forgotten: ask whether that is meant.
 * @prefs: the program
 */
static void prefs_forget_ask(struct Prefs *prefs)
{
    const struct Row *row = prefs_selected(prefs);

    if (row == NULL || prefs->session == HARALD_HANDLE_NONE)
    {
        return;
    }
    prefs->forgetDevice = row->device;
    prefs->question[0] = '\0';
    (void)words_append(prefs->question, LINE_TEXT, "Forget ");
    (void)words_append(prefs->question, LINE_TEXT, row_called(row));
    (void)words_append(prefs->question, LINE_TEXT, "? It must be paired again before it can be used.");
    gui_text(prefs->gui.question, prefs->question);
    gui_window(prefs->gui.confirm, TRUE);
}

/**
 * prefs_forget_no() - The user does not want the device forgotten after all.
 * @prefs: the program
 */
static void prefs_forget_no(struct Prefs *prefs)
{
    prefs->forgetDevice = HARALD_HANDLE_NONE;
    gui_window(prefs->gui.confirm, FALSE);
}

/**
 * prefs_forget_yes() - The user wants the device forgotten.
 * @prefs: the program
 */
static void prefs_forget_yes(struct Prefs *prefs)
{
    HaraldHandle device = prefs->forgetDevice;
    const struct Row *row = prefs_find(prefs, device);

    prefs_forget_no(prefs);
    if (row == NULL || prefs->session == HARALD_HANDLE_NONE)
    {
        return;
    }

    LONG error = HaraldForget(prefs->session, device);

    if (error == HARALD_OK)
    {
        prefs_say(prefs, "Forgot ", row_called(row), ".");
    }
    else
    {
        prefs_say(prefs, "The device cannot be forgotten: ", tool_error_text(error), ".");
    }
    prefs_device(prefs, device);
}

/**
 * prefs_about() - The user asks what the program is.
 * @prefs: the program
 */
static void prefs_about(struct Prefs *prefs)
{
    gui_window(prefs->gui.about, TRUE);
}

/**
 * prefs_log_clear() - The user wants the log emptied.
 * @prefs: the program
 */
static void prefs_log_clear(struct Prefs *prefs)
{
    gui_log_clear(&prefs->gui);
}

/**
 * prefs_log_save() - The user wants the log saved: ask where, and write its lines as text.
 * @prefs: the program
 */
static void prefs_log_save(struct Prefs *prefs)
{
    static char name[FILE_NAME_TEXT];
    const char *line;
    BPTR file;

    if (!gui_save_name(&prefs->gui, "Save the log", "Harald.log", name, FILE_NAME_TEXT))
    {
        return;
    }
    file = Open((STRPTR)name, MODE_NEWFILE);
    if (file == 0)
    {
        prefs_say(prefs, "The log cannot be saved as ", name, ".");
        return;
    }
    for (ULONG index = 0; (line = gui_log_line(&prefs->gui, index)) != NULL; index++)
    {
        (void)FPuts(file, (STRPTR)line);
        (void)FPutC(file, '\n');
    }
    (void)Close(file);
    prefs_say(prefs, "The log is saved as ", name, ".");
}

/**
 * prefs_action() - Do what the user asked for.
 * @prefs: the program
 * @action: an enum GuiAction
 */
static void prefs_action(struct Prefs *prefs, ULONG action)
{
    static void (*const actions[])(struct Prefs *) = {
        [GUI_START] = prefs_start,
        [GUI_SEARCH] = prefs_search,
        [GUI_PAIR] = prefs_pair,
        [GUI_FORGET] = prefs_forget_ask,
        [GUI_FORGET_YES] = prefs_forget_yes,
        [GUI_FORGET_NO] = prefs_forget_no,
        [GUI_SELECT] = prefs_select,
        [GUI_REACH] = prefs_reach,
        [GUI_UNNAMED] = prefs_shown,
        [GUI_DETAILS] = prefs_show_details,
        [GUI_USE_SINK] = prefs_use_sink,
        [GUI_VOLUME] = prefs_volume,
        [GUI_LOG_CLEAR] = prefs_log_clear,
        [GUI_LOG_SAVE] = prefs_log_save,
        [GUI_ADAPTER] = prefs_pick,
        [GUI_ABOUT] = prefs_about,
    };

    if (action < sizeof(actions) / sizeof(actions[0]) && actions[action] != NULL)
    {
        actions[action](prefs);
    }
}

/**
 * prefs_paired() - The pairing ended: say how.
 * @prefs: the program
 * @event: the HARALD_EVENT_REQUEST_COMPLETE
 *
 * A device that is paired with and has no key stored keeps no pairing:
 * it is paired while its connection lasts.
 */
static void prefs_paired(struct Prefs *prefs, const struct HaraldEvent *event)
{
    const struct Row *row = prefs_take(prefs, event->device);
    BOOL kept = (BOOL)(row == NULL || row_has(row, HARALD_DEVICE_BONDED));

    prefs->pairing = 0;
    prefs->pairDevice = HARALD_HANDLE_NONE;
    if (event->error == HARALD_OK)
    {
        prefs->guestDevice = kept ? prefs->guestDevice : event->device;
        prefs_say(prefs, "Paired with ", prefs->pairName, kept ? "." : " until it disconnects: it keeps no pairing.");
    }
    else if (event->error == HARALD_ERROR_CONTROLLER)
    {
        words_not_paired(prefs->question, LINE_TEXT, event->status);
        prefs_say(prefs, prefs->question, NULL, NULL);
    }
    else
    {
        prefs_say(prefs, "Not paired: ", tool_error_text(event->error), ".");
    }
    prefs_shown(prefs);
}

/**
 * prefs_complete() - A request of the session ended: the search, or the pairing.
 * @prefs: the program
 * @event: the HARALD_EVENT_REQUEST_COMPLETE
 */
static void prefs_complete(struct Prefs *prefs, const struct HaraldEvent *event)
{
    if (prefs->search > 0 && event->request == prefs->search)
    {
        prefs_set_search(prefs, 0);
        prefs_say(prefs, event->error == HARALD_OK ? "The search is done." : "The search ended early.", NULL, NULL);
        if (event->error == HARALD_OK)
        {
            prefs_search_ended(prefs);
        }
    }
    else if (prefs->pairing > 0 && event->request == prefs->pairing)
    {
        prefs_paired(prefs, event);
    }
}

/**
 * prefs_event() - Act on one event of the session.
 * @prefs: the program
 * @event: the event
 */
static void prefs_event(struct Prefs *prefs, const struct HaraldEvent *event)
{
    switch (event->kind)
    {
    case HARALD_EVENT_ADAPTER_ADDED:
    case HARALD_EVENT_ADAPTER_REMOVED:
        prefs_refresh(prefs);
        break;
    case HARALD_EVENT_ADAPTER_CHANGED:
        prefs_adapter(prefs);
        break;
    case HARALD_EVENT_DEVICE_FOUND:
    case HARALD_EVENT_DEVICE_CHANGED:
        prefs_device(prefs, event->device);
        break;
    case HARALD_EVENT_REQUEST_COMPLETE:
        prefs_complete(prefs, event);
        break;
    case HARALD_EVENT_STACK_STOPPING:
        prefs_disconnect(prefs);
        prefs_say(prefs, "The stack was stopped.", NULL, NULL);
        break;
    default:
        break;
    }
}

/**
 * prefs_events() - Take and reply every event waiting on the session's port.
 * @prefs: the program
 */
static void prefs_events(struct Prefs *prefs)
{
    struct Message *message;

    while ((message = GetMsg(prefs->port)) != NULL)
    {
        if (prefs->session != HARALD_HANDLE_NONE)
        {
            prefs_event(prefs, (const struct HaraldEvent *)message);
        }
        ReplyMsg(message);
    }
}

/**
 * prefs_poll() - Ask the audio service again when it is time, and time the next asking.
 * @prefs: the program
 *
 * Only while the device window is open and shows a speaker or headphones:
 * their volume changes without the stack telling.
 */
static void prefs_poll(struct Prefs *prefs)
{
    BOOL wanted = (BOOL)(prefs->soundShown && gui_is_open(prefs->gui.details));

    if (prefs->timerArmed && CheckIO(&prefs->timer->tr_node) != NULL)
    {
        (void)WaitIO(&prefs->timer->tr_node);
        prefs->timerArmed = FALSE;
        if (wanted)
        {
            prefs_ask_sound(prefs, AUDIO_LINK_QUERY);
        }
    }
    if (wanted && !prefs->timerArmed)
    {
        prefs->timer->tr_node.io_Command = TR_ADDREQUEST;
        prefs->timer->tr_time.tv_secs = 0;
        prefs->timer->tr_time.tv_micro = POLL_MICROSECONDS;
        SendIO(&prefs->timer->tr_node);
        prefs->timerArmed = TRUE;
    }
}

/**
 * prefs_loop() - Take the user's input and the session's events until the user quits or breaks.
 * @prefs: the program, its windows open
 */
static void prefs_loop(struct Prefs *prefs)
{
    ULONG events = 1UL << prefs->port->mp_SigBit;
    ULONG tick = 1UL << prefs->timerPort->mp_SigBit;
    BOOL running = TRUE;

    while (running)
    {
        ULONG signals = 0;
        ULONG action = gui_input(&prefs->gui, &signals);

        running = (BOOL)(action != GUI_QUIT);
        prefs_action(prefs, action);
        prefs_events(prefs);
        prefs_poll(prefs);
        if (running && signals != 0)
        {
            signals = Wait(signals | events | tick | SIGBREAKF_CTRL_C);
            running = (BOOL)((signals & SIGBREAKF_CTRL_C) == 0);
        }
    }
}

/**
 * prefs_no_mui() - Tell the user that the program needs MUI.
 */
static void prefs_no_mui(void)
{
    static const struct EasyStruct words = {
        sizeof(struct EasyStruct),
        0,
        (CONST_STRPTR)"Harald",
        (CONST_STRPTR)"Harald's Prefs program needs MUI:\nmuimaster.library 19 or newer cannot be opened.",
        (CONST_STRPTR)"OK",
    };

    (void)EasyRequestArgs(NULL, &words, NULL, NULL);
}

/**
 * prefs_close_timer() - Give back the timer and its port.
 * @prefs: the program
 */
static void prefs_close_timer(struct Prefs *prefs)
{
    if (prefs->timerArmed)
    {
        AbortIO(&prefs->timer->tr_node);
        (void)WaitIO(&prefs->timer->tr_node);
    }
    if (prefs->timerOpen)
    {
        CloseDevice(&prefs->timer->tr_node);
    }
    if (prefs->timer != NULL)
    {
        DeleteIORequest(&prefs->timer->tr_node);
    }
    if (prefs->timerPort != NULL)
    {
        DeleteMsgPort(prefs->timerPort);
    }
}

/**
 * prefs_close() - Give back what prefs_open() took.
 * @prefs: the program
 */
static void prefs_close(struct Prefs *prefs)
{
    if (prefs->session != HARALD_HANDLE_NONE)
    {
        HaraldCloseSession(prefs->session);
        prefs->session = HARALD_HANDLE_NONE;
    }
    if (prefs->port != NULL)
    {
        prefs_drain(prefs);
    }
    if (MUIMasterBase != NULL)
    {
        gui_close(&prefs->gui);
        CloseLibrary(MUIMasterBase);
    }
    prefs_close_timer(prefs);
    if (prefs->port != NULL)
    {
        DeleteMsgPort(prefs->port);
    }
    if (HaraldBase != NULL)
    {
        CloseLibrary(HaraldBase);
        HaraldBase = NULL;
    }
    if (IntuitionBase != NULL)
    {
        CloseLibrary((struct Library *)IntuitionBase);
    }
}

/**
 * prefs_open() - Take what the program needs: the libraries, its port, its windows; and look for the stack.
 * @prefs: the program, cleared
 *
 * Without harald.library the program still opens, and says so.
 *
 * Return: FALSE when something is missing; prefs_close() gives back what was taken.
 */
static BOOL prefs_open(struct Prefs *prefs)
{
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR)"intuition.library", SYSTEM_VERSION);
    if (IntuitionBase == NULL)
    {
        return FALSE;
    }
    MUIMasterBase = OpenLibrary((STRPTR)MUIMASTER_NAME, MUI_VERSION_OLDEST);
    if (MUIMasterBase == NULL)
    {
        prefs_no_mui();
        return FALSE;
    }
    prefs->port = CreateMsgPort();
    prefs->timerPort = CreateMsgPort();
    if (prefs->timerPort != NULL)
    {
        prefs->timer = (struct timerequest *)CreateIORequest(prefs->timerPort, sizeof(*prefs->timer));
    }
    if (prefs->timer == NULL || OpenDevice((STRPTR)TIMERNAME, UNIT_VBLANK, &prefs->timer->tr_node, 0) != 0)
    {
        return FALSE;
    }
    prefs->timerOpen = TRUE;
    if (prefs->port == NULL || !gui_open(&prefs->gui, version, about))
    {
        return FALSE;
    }
    HaraldBase = OpenLibrary((STRPTR)HARALD_NAME, HARALD_LIBRARY_VERSION);
    (void)prefs_connect(prefs);

    return TRUE;
}

/**
 * main() - Show the adapter and the devices, and search, pair and forget as the user asks.
 *
 * Return: RETURN_OK, RETURN_FAIL when the program could not open its windows.
 */
int main(void)
{
    static struct Prefs prefs;
    LONG rc = RETURN_FAIL;

    if (prefs_open(&prefs))
    {
        prefs_loop(&prefs);
        rc = RETURN_OK;
    }
    prefs_close(&prefs);

    return rc;
}
