/* SPDX-License-Identifier: MPL-2.0 */
/*
 * gui.c - HaraldAudioCX's window (audiocx/gui.h).
 *
 * Decided here:
 *
 * - From the top: the lamp with the device's name and state, the three
 *   bars lying one under the other with their labels, then the player's
 *   choice over its four buttons. The gauges say their value themselves,
 *   and the slider's knob says the volume. The window's title is the
 *   program's name and never changes.
 * - The pictures on the player's buttons are a class of ours (glyph.c):
 *   MUI has none to skip a piece or to mute.
 * - What a bar shows is set only when it changes: the service may tell
 *   the same status many times.
 * - The lamp is Lamp.mcc's. Without that class the window has none; the
 *   state beside the name says everything it says.
 * - The menus are the usual ones: Project (About, About MUI, MUI's
 *   settings, Hide, Iconify, Quit), Edit (the player's four buttons) and
 *   Settings. Save Settings has MUI remember the window's place and size
 *   here; the player chosen is the program's to save (audiocx/icon.h).
 * - The key that hides and shows the window is a filter on the
 *   application's own broker (MUIA_Application_Broker): commodities
 *   sends its message to the application's port, and the broker hook
 *   hands it to the program's loop as GUI_TOGGLE, and Exchange's Show
 *   and Hide as GUI_SHOW and GUI_HIDE.
 * - Hidden is not iconified. A commodity is hidden most of the time: its
 *   window is closed and nothing is left on the Workbench; the key or
 *   Exchange brings it back. Iconify is MUI's: the program becomes an
 *   icon on the Workbench. The key shows the window from either.
 */

#include <clib/alib_protos.h>
#include <libraries/commodities.h>
#include <libraries/gadtools.h>
#include <proto/commodities.h>
#include <proto/exec.h>
#include <proto/intuition.h>

#include <stdarg.h>
#include <string.h>

#include "audiocx/glyph.h"
#include "audiocx/gui.h"
#include "audiocx/mui.h"
#include "audiocx/view.h"

#define PERCENT 100            /* a full bar */
#define KEY_EVENT 1            /* the commodity message's number for the key */
#define GAUGE_WIDTH "MMMMstrongMMMM" /* a gauge's first text: the least width the bars take */
#define WINDOW_ID 0x48414358u  /* 'HACX': where MUI keeps the window's place */
#define VERSION_SKIP 6u        /* "$VER: " before a version string's words */
#define SNAPSHOT 1             /* MUIM_Window_Snapshot: remember the place and size */
#define SHOWN_NEVER (-2)       /* a bar that was never set */

struct Library *CxBase;

/**
 * mui_new() - Make a MUI object.
 * @class: the class's name
 * @...: its attributes as tags, each 32 bits wide, ending with TAG_DONE
 *
 * Return: the object, NULL when it could not be made. An object made with a
 * child that is NULL is not made, and its other children are disposed of.
 */
__attribute__((noinline)) static Object *mui_new(const char *class, ...)
{
    va_list tags;
    Object *object;

    va_start(tags, class);
    object = MUI_NewObjectA((CONST_STRPTR)class, (struct TagItem *)tags);
    va_end(tags);

    return object;
}

/**
 * make_bar() - Make a bar: the volume's slider, or a gauge that says its value.
 * @bar: an enum GuiBar
 *
 * Return: the object, or NULL.
 */
static Object *make_bar(UBYTE bar)
{
    if (bar == GUI_BAR_VOLUME)
    {
        return mui_new(MUIC_Slider,
                       MUIA_Numeric_Min, 0,
                       MUIA_Numeric_Max, PERCENT,
                       MUIA_Numeric_Format, "%ld %%",
                       MUIA_CycleChain, 1,
                       TAG_DONE);
    }

    return mui_new(MUIC_Gauge,
                   MUIA_Frame, MUIV_Frame_Gauge,
                   MUIA_Gauge_Horiz, TRUE,
                   MUIA_Gauge_Max, PERCENT,
                   MUIA_Gauge_InfoText, GAUGE_WIDTH,
                   TAG_DONE);
}

/**
 * make_bars() - Make the bars, one a row, each with its label before it.
 * @gui: the window: the bars are kept
 *
 * Return: the group, or NULL.
 */
static Object *make_bars(struct Gui *gui)
{
    for (UBYTE bar = 0; bar < GUI_BARS; bar++)
    {
        gui->bars[bar] = make_bar(bar);
    }

    return mui_new(MUIC_Group,
                   MUIA_Frame, MUIV_Frame_Group,
                   MUIA_Background, MUII_GroupBack,
                   MUIA_Group_Columns, 2,
                   MUIA_Group_Child, MUI_MakeObject(MUIO_Label, (ULONG)"Volume", 0),
                   MUIA_Group_Child, gui->bars[GUI_BAR_VOLUME],
                   MUIA_Group_Child, MUI_MakeObject(MUIO_Label, (ULONG)"Signal", 0),
                   MUIA_Group_Child, gui->bars[GUI_BAR_SIGNAL],
                   MUIA_Group_Child, MUI_MakeObject(MUIO_Label, (ULONG)"Battery", 0),
                   MUIA_Group_Child, gui->bars[GUI_BAR_BATTERY],
                   TAG_DONE);
}

/**
 * make_lamp() - Make the lamp, when Lamp.mcc can be had.
 *
 * Return: the lamp, NULL without the class.
 */
static Object *make_lamp(void)
{
    return mui_new(MUIC_Lamp,
                   MUIA_Lamp_Type, MUIV_Lamp_Type_Big,
                   MUIA_Lamp_Color, MUIV_Lamp_Color_Off,
                   TAG_DONE);
}

/**
 * make_buttons() - Make the row of the player's buttons; none can be pressed yet.
 * @gui: the window: the buttons are kept
 *
 * Return: the row, or NULL.
 */
static Object *make_buttons(struct Gui *gui)
{
    static const char *const helps[GUI_BUTTONS] = {"Previous", "Play/Pause", "Next", "Mute/Unmute"};
    static const UBYTE kinds[GUI_BUTTONS] = {GLYPH_PREVIOUS, GLYPH_PLAY, GLYPH_NEXT, GLYPH_MUTE};

    for (UBYTE button = 0; button < GUI_BUTTONS; button++)
    {
        gui->buttons[button] = glyph_new(kinds[button], helps[button]);
    }

    return mui_new(MUIC_Group,
                   MUIA_Group_Horiz, TRUE,
                   MUIA_Group_SameWidth, TRUE,
                   MUIA_Group_Child, gui->buttons[GUI_BUTTON_PREVIOUS],
                   MUIA_Group_Child, gui->buttons[GUI_BUTTON_PLAY],
                   MUIA_Group_Child, gui->buttons[GUI_BUTTON_NEXT],
                   MUIA_Group_Child, gui->buttons[GUI_BUTTON_MUTE],
                   TAG_DONE);
}

/**
 * make_choice() - Make the player's choice.
 * @gui: the window: it is kept
 * @players: what the choice offers, ending with NULL
 *
 * Return: the object, or NULL.
 */
static Object *make_choice(struct Gui *gui, const char **players)
{
    gui->players = mui_new(MUIC_Cycle,
                           MUIA_Cycle_Entries, players,
                           MUIA_ShortHelp, "Audio application",
                           MUIA_Font, MUIV_Font_Tiny,
                           MUIA_CycleChain, 1,
                           TAG_DONE);

    return gui->players;
}

/**
 * make_top() - Make what is above the bars: the lamp, if there is one, and the device's name and state.
 * @gui: the window: both are kept
 *
 * Return: the group, or NULL.
 */
static Object *make_top(struct Gui *gui)
{
    gui->lamp = make_lamp();
    gui->device = mui_new(MUIC_Text,
                          MUIA_Text_Contents, "",
                          MUIA_Text_SetMin, FALSE,
                          TAG_DONE);

    return mui_new(MUIC_Group,
                   MUIA_Frame, MUIV_Frame_Group,
                   MUIA_Background, MUII_GroupBack,
                   MUIA_Group_Horiz, TRUE,
                   gui->lamp != NULL ? MUIA_Group_Child : TAG_IGNORE, gui->lamp,
                   MUIA_Group_Child, gui->device,
                   TAG_DONE);
}

/**
 * make_bottom() - Make what is under the bars: the player's choice, and its buttons under it.
 * @gui: the window: the objects are kept
 * @players: what the choice offers, ending with NULL
 *
 * Return: the group, or NULL.
 */
static Object *make_bottom(struct Gui *gui, const char **players)
{
    return mui_new(MUIC_Group,
                   MUIA_Frame, MUIV_Frame_Group,
                   MUIA_Background, MUII_GroupBack,
                   MUIA_Group_Child, make_choice(gui, players),
                   MUIA_Group_Child, make_buttons(gui),
                   TAG_DONE);
}

/**
 * make_window() - Make the window.
 * @gui: the window: its objects are kept
 * @players: what the player's choice offers, ending with NULL
 *
 * Return: the window, or NULL.
 */
static Object *make_window(struct Gui *gui, const char **players)
{
    return mui_new(MUIC_Window,
                   MUIA_Window_Title, "HaraldAudioCX",
                   MUIA_Window_ID, WINDOW_ID,
                   MUIA_Window_RootObject, mui_new(MUIC_Group,
                                                   MUIA_Group_Child, make_top(gui),
                                                   MUIA_Group_Child, make_bars(gui),
                                                   MUIA_Group_Child, make_bottom(gui, players),
                                                   TAG_DONE),
                   TAG_DONE);
}

/* The menus. An item's user data is what gui_input() gets when it is chosen. */
static const struct NewMenu menus[] = {
    {NM_TITLE, (STRPTR) "Project", NULL, 0, 0, NULL},
    {NM_ITEM, (STRPTR) "About...", (STRPTR) "?", 0, 0, (APTR)GUI_ABOUT},
    {NM_ITEM, (STRPTR) "About MUI...", NULL, 0, 0, (APTR)GUI_ABOUT_MUI},
    {NM_ITEM, (STRPTR)NM_BARLABEL, NULL, 0, 0, NULL},
    {NM_ITEM, (STRPTR) "MUI Settings...", NULL, 0, 0, (APTR)GUI_MUI},
    {NM_ITEM, (STRPTR)NM_BARLABEL, NULL, 0, 0, NULL},
    {NM_ITEM, (STRPTR) "Hide", (STRPTR) "H", 0, 0, (APTR)GUI_HIDE},
    {NM_ITEM, (STRPTR) "Iconify", (STRPTR) "I", 0, 0, (APTR)GUI_ICONIFY},
    {NM_ITEM, (STRPTR)NM_BARLABEL, NULL, 0, 0, NULL},
    {NM_ITEM, (STRPTR) "Quit", (STRPTR) "Q", 0, 0, (APTR)GUI_QUIT},
    {NM_TITLE, (STRPTR) "Edit", NULL, 0, 0, NULL},
    {NM_ITEM, (STRPTR) "Play/Pause", (STRPTR) "P", 0, 0, (APTR)(GUI_BUTTON + GUI_BUTTON_PLAY)},
    {NM_ITEM, (STRPTR)NM_BARLABEL, NULL, 0, 0, NULL},
    {NM_ITEM, (STRPTR) "Previous", (STRPTR) "B", 0, 0, (APTR)(GUI_BUTTON + GUI_BUTTON_PREVIOUS)},
    {NM_ITEM, (STRPTR) "Next", (STRPTR) "N", 0, 0, (APTR)(GUI_BUTTON + GUI_BUTTON_NEXT)},
    {NM_ITEM, (STRPTR)NM_BARLABEL, NULL, 0, 0, NULL},
    {NM_ITEM, (STRPTR) "Mute/Unmute", (STRPTR) "M", 0, 0, (APTR)(GUI_BUTTON + GUI_BUTTON_MUTE)},
    {NM_TITLE, (STRPTR) "Settings", NULL, 0, 0, NULL},
    {NM_ITEM, (STRPTR) "Save Settings", (STRPTR) "S", 0, 0, (APTR)GUI_SAVE},
    {NM_END, NULL, NULL, 0, 0, NULL},
};

/**
 * gui_about() - Say what the program is, in a requester.
 * @gui: the window
 *
 * The version string is "$VER: <name> <version> (<date>) <more>": the name gets a line, the version and
 * its date the next, and what follows the date, if anything does, a third.
 */
static void gui_about(const struct Gui *gui)
{
    char text[GUI_TITLE];
    const char *version = gui->version + VERSION_SKIP;
    ULONG words[] = {(ULONG)text};

    while (*version != '\0' && *version != ' ')
    {
        version++;
    }
    strncpy(text, *version == ' ' ? version + 1 : version, sizeof(text) - 1u);
    text[sizeof(text) - 1u] = '\0';

    char *more = strstr(text, ") ");

    if (more != NULL)
    {
        more[1] = '\n';
    }
    (void)MUI_RequestA(gui->application, gui->window, 0, (CONST_STRPTR) "About", (CONST_STRPTR) "*_OK",
                       (CONST_STRPTR) "\33c\33bHaraldAudioCX\33n\n%s\n\nA commodity for Harald audio devices.\n\n"
                                      "Mozilla Public License 2.0",
                       words);
}

/**
 * gui_hide() - Hide the window: close it, and leave nothing on the Workbench.
 * @gui: the window
 *
 * MUI answers Exchange's Hide by making the program an icon before this is reached: the icon is taken
 * away again, after the window is closed so that it does not come back with it.
 */
static void gui_hide(const struct Gui *gui)
{
    SetAttrs(gui->window, MUIA_Window_Open, FALSE, TAG_DONE);
    SetAttrs(gui->application, MUIA_Application_Iconified, FALSE, TAG_DONE);
}

/**
 * gui_show() - Show the window, whether it was hidden or the program was an icon.
 * @gui: the window
 */
static void gui_show(const struct Gui *gui)
{
    SetAttrs(gui->application, MUIA_Application_Iconified, FALSE, TAG_DONE);
    SetAttrs(gui->window, MUIA_Window_Open, TRUE, TAG_DONE);
}

/**
 * gui_menu() - Do what an item of the menus asks that is the window's own to do.
 * @gui: the window
 * @action: an enum GuiAction
 *
 * Return: GUI_NOTHING when it was done here, else the action, for the program.
 */
static ULONG gui_menu(struct Gui *gui, ULONG action)
{
    switch (action)
    {
    case GUI_ABOUT:
        gui_about(gui);
        break;
    case GUI_ABOUT_MUI:
        (void)DoMethod(gui->application, MUIM_Application_AboutMUI, (ULONG)gui->window);
        break;
    case GUI_MUI:
        (void)DoMethod(gui->application, MUIM_Application_OpenConfigWindow, 0);
        break;
    case GUI_HIDE:
        gui_hide(gui);
        break;
    case GUI_SHOW:
        gui_show(gui);
        break;
    case GUI_ICONIFY:
        SetAttrs(gui->application, MUIA_Application_Iconified, TRUE, TAG_DONE);
        break;
    case GUI_SAVE:
        (void)DoMethod(gui->window, MUIM_Window_Snapshot, SNAPSHOT);
        return action;
    default:
        return action;
    }

    return GUI_NOTHING;
}

/**
 * gui_tell() - Tell the user something, in a requester.
 * @gui: the window
 * @words: what to say
 */
void gui_tell(const struct Gui *gui, const char *words)
{
    (void)MUI_RequestA(gui->application, gui->window, 0, (CONST_STRPTR) "HaraldAudioCX", (CONST_STRPTR) "*_OK",
                       (CONST_STRPTR)words, NULL);
}

/**
 * gui_broker() - The broker hook: the key was pressed or Exchange asks, so the program's loop is told.
 * @hook: the hook
 * @application: the application
 * @message: the commodity's message
 *
 * Called through amiga.lib's HookEntry(), which hands on the registers MUI calls with.
 *
 * Return: 0.
 */
static ULONG gui_broker(struct Hook *hook, Object *application, CxMsg *message)
{
    (void)hook;
    if (CxMsgType(message) == CXM_IEVENT && CxMsgID(message) == KEY_EVENT)
    {
        (void)DoMethod(application, MUIM_Application_ReturnID, GUI_TOGGLE);
    }
    else if (CxMsgType(message) == CXM_COMMAND && CxMsgID(message) == CXCMD_APPEAR)
    {
        (void)DoMethod(application, MUIM_Application_ReturnID, GUI_SHOW);
    }
    else if (CxMsgType(message) == CXM_COMMAND && CxMsgID(message) == CXCMD_DISAPPEAR)
    {
        (void)DoMethod(application, MUIM_Application_ReturnID, GUI_HIDE);
    }

    return 0;
}

/**
 * gui_key() - Put the key that hides and shows the window on the application's broker.
 * @gui: the window, its application made
 * @key: the key, as commodities.library reads it
 *
 * Without commodities, or with a key that does not read, there is no key.
 */
static void gui_key(struct Gui *gui, const char *key)
{
    ULONG broker = 0;
    ULONG port = 0;

    (void)GetAttr(MUIA_Application_Broker, gui->application, &broker);
    (void)GetAttr(MUIA_Application_BrokerPort, gui->application, &port);
    if (CxBase == NULL || broker == 0 || port == 0)
    {
        return;
    }

    CxObj *filter = CxFilter((CONST_STRPTR)key);

    if (filter == NULL)
    {
        return;
    }
    AttachCxObj(filter, CxSender((struct MsgPort *)port, KEY_EVENT));
    AttachCxObj(filter, CxTranslate(NULL));
    if (CxObjError(filter) != 0)
    {
        DeleteCxObjAll(filter);
        return;
    }
    AttachCxObj((CxObj *)broker, filter);
    gui->broker.h_Entry = (HOOKFUNC)(void (*)(void))HookEntry;
    gui->broker.h_SubEntry = (HOOKFUNC)(void (*)(void))gui_broker;
    SetAttrs(gui->application, MUIA_Application_BrokerHook, &gui->broker, TAG_DONE);
}

/**
 * gui_notify() - Say what the window's objects do.
 * @gui: the window
 */
static void gui_notify(const struct Gui *gui)
{
    (void)DoMethod(gui->window, MUIM_Notify, MUIA_Window_CloseRequest, TRUE, (ULONG)gui->application, 2,
                   MUIM_Application_ReturnID, GUI_QUIT);
    (void)DoMethod(gui->bars[GUI_BAR_VOLUME], MUIM_Notify, MUIA_Numeric_Value, MUIV_EveryTime, (ULONG)gui->application,
                   2, MUIM_Application_ReturnID, GUI_VOLUME);
    (void)DoMethod(gui->players, MUIM_Notify, MUIA_Cycle_Active, MUIV_EveryTime, (ULONG)gui->application, 2,
                   MUIM_Application_ReturnID, GUI_PLAYER);
    for (UBYTE button = 0; button < GUI_BUTTONS; button++)
    {
        (void)DoMethod(gui->buttons[button], MUIM_Notify, MUIA_Pressed, FALSE, (ULONG)gui->application, 2,
                       MUIM_Application_ReturnID, GUI_BUTTON + button);
    }
}

/**
 * gui_open() - Make the application, its commodity key and its window.
 * @gui: the window, cleared
 * @setup: how it is to be made
 *
 * Return: FALSE when the application could not be made, and when the program runs
 * already; gui_close() gives back what was made.
 */
BOOL gui_open(struct Gui *gui, const struct GuiSetup *setup)
{
    CxBase = OpenLibrary((STRPTR)"commodities.library", 0);
    if (!glyph_open())
    {
        return FALSE;
    }
    gui->window = make_window(gui, setup->players);
    gui->application = mui_new(MUIC_Application,
                               MUIA_Application_Title, "HaraldAudioCX",
                               MUIA_Application_Version, setup->version,
                               MUIA_Application_Copyright, "Mozilla Public License 2.0",
                               MUIA_Application_Description, "A commodity for Harald audio devices",
                               MUIA_Application_Base, "HARALDAUDIOCX",
                               MUIA_Application_SingleTask, TRUE,
                               MUIA_Application_BrokerPri, setup->priority,
                               MUIA_Application_Menustrip, MUI_MakeObject(MUIO_MenustripNM, (ULONG)menus, 0),
                               MUIA_Application_Window, gui->window,
                               TAG_DONE);
    if (gui->application == NULL)
    {
        return FALSE;
    }
    for (ULONG bar = 0; bar < GUI_BARS; bar++)
    {
        gui->shown[bar] = SHOWN_NEVER;
    }
    if (setup->key != NULL)
    {
        gui_key(gui, setup->key);
    }
    gui_notify(gui);
    gui->version = setup->version;
    SetAttrs(gui->players, MUIA_NoNotify, TRUE, MUIA_Cycle_Active, setup->player, TAG_DONE);
    SetAttrs(gui->window, MUIA_Window_Open, setup->shown ? TRUE : FALSE, TAG_DONE);

    return TRUE;
}

/**
 * gui_close() - Dispose of the application, its window and its broker with it.
 * @gui: the window; may be closed already
 */
void gui_close(struct Gui *gui)
{
    if (gui->application != NULL)
    {
        MUI_DisposeObject(gui->application);
    }
    glyph_close();
    if (CxBase != NULL)
    {
        CloseLibrary(CxBase);
        CxBase = NULL;
    }
    memset(gui, 0, sizeof(*gui));
}

/**
 * gui_input() - Let MUI take the user's input.
 * @gui: the window
 * @signals: where the signals go that MUI waits for; 0 when it wants to be called again at once
 *
 * Return: what the user asked for, an enum GuiAction.
 */
ULONG gui_input(struct Gui *gui, ULONG *signals)
{
    ULONG action = DoMethod(gui->application, MUIM_Application_NewInput, (ULONG)signals);

    return action == (ULONG)MUIV_Application_ReturnID_Quit ? GUI_QUIT : gui_menu(gui, action);
}

/**
 * gui_title() - Say which device is shown and how it stands, beside the lamp.
 * @gui: the window
 * @title: the words; cut to GUI_TITLE
 */
void gui_title(struct Gui *gui, const char *title)
{
    if (strncmp(gui->title, title, GUI_TITLE - 1u) == 0 && gui->title[0] != '\0')
    {
        return;
    }
    strncpy(gui->title, title, GUI_TITLE - 1u);
    gui->title[GUI_TITLE - 1u] = '\0';
    SetAttrs(gui->device, MUIA_Text_Contents, gui->title, TAG_DONE);
}

/**
 * gui_bar() - Change what a bar shows, the text under it and its help, when they say something else.
 * @gui: the window
 * @bar: an enum GuiBar
 * @percent: 0 to 100; GUI_UNKNOWN for an empty bar. The volume's slider is moved without
 *           that counting as the user's doing.
 * @text: what a gauge says of its value; cut to GUI_TEXT. The volume's knob says its own
 * @help: what its help bubble says; cut to GUI_HELP
 */
void gui_bar(struct Gui *gui, UBYTE bar, LONG percent, const char *text, const char *help)
{
    if (bar >= GUI_BARS)
    {
        return;
    }
    if (gui->shown[bar] != percent)
    {
        gui->shown[bar] = percent;
        SetAttrs(gui->bars[bar], MUIA_NoNotify, TRUE, bar == GUI_BAR_VOLUME ? MUIA_Numeric_Value : MUIA_Gauge_Current,
                 percent >= 0 ? percent : 0, TAG_DONE);
    }
    if (strncmp(gui->words[bar], text, GUI_TEXT - 1u) != 0)
    {
        strncpy(gui->words[bar], text, GUI_TEXT - 1u);
        gui->words[bar][GUI_TEXT - 1u] = '\0';
        if (bar != GUI_BAR_VOLUME)
        {
            SetAttrs(gui->bars[bar], MUIA_Gauge_InfoText, gui->words[bar], TAG_DONE);
        }
    }
    if (strncmp(gui->helps[bar], help, GUI_HELP - 1u) != 0)
    {
        strncpy(gui->helps[bar], help, GUI_HELP - 1u);
        gui->helps[bar][GUI_HELP - 1u] = '\0';
        SetAttrs(gui->bars[bar], MUIA_ShortHelp, gui->helps[bar], TAG_DONE);
    }
}

/**
 * gui_usable() - Make the volume's slider usable, or not.
 * @gui: the window
 * @usable: whether the user can move it
 */
void gui_usable(const struct Gui *gui, BOOL usable)
{
    ULONG disabled = 0;

    (void)GetAttr(MUIA_Disabled, gui->bars[GUI_BAR_VOLUME], &disabled);
    if ((disabled != 0) == (usable != FALSE))
    {
        SetAttrs(gui->bars[GUI_BAR_VOLUME], MUIA_Disabled, usable ? FALSE : TRUE, TAG_DONE);
    }
}

/**
 * gui_buttons() - Say which of the player's buttons can be pressed.
 * @gui: the window
 * @enabled: bit n set for button n of enum GuiButton
 */
void gui_buttons(struct Gui *gui, UBYTE enabled)
{
    for (UBYTE button = 0; button < GUI_BUTTONS; button++)
    {
        UBYTE bit = (UBYTE)(1u << button);

        if ((gui->enabled & bit) != (enabled & bit))
        {
            SetAttrs(gui->buttons[button], MUIA_Disabled, (enabled & bit) ? FALSE : TRUE, TAG_DONE);
        }
    }
    gui->enabled = enabled;
}

/**
 * gui_lamp() - Change what the lamp shows, when it shows something else.
 * @gui: the window
 * @shown: an enum ViewLamp
 */
void gui_lamp(struct Gui *gui, UBYTE shown)
{
    static const ULONG colours[VIEW_LAMPS] = {MUIV_Lamp_Color_Off, MUIV_Lamp_Color_Ok, MUIV_Lamp_Color_Connecting};

    if (gui->lamp == NULL || shown >= VIEW_LAMPS || gui->lampShown == shown)
    {
        return;
    }
    gui->lampShown = shown;
    SetAttrs(gui->lamp, MUIA_Lamp_Color, colours[shown], TAG_DONE);
}

/**
 * gui_volume() - Where the volume's slider stands.
 * @gui: the window
 *
 * Return: 0 to 100.
 */
LONG gui_volume(const struct Gui *gui)
{
    ULONG value = 0;

    (void)GetAttr(MUIA_Numeric_Value, gui->bars[GUI_BAR_VOLUME], &value);

    return (LONG)value;
}

/**
 * gui_player() - Which player is chosen.
 * @gui: the window
 *
 * Return: its number in the choice, from 0.
 */
ULONG gui_player(const struct Gui *gui)
{
    ULONG active = 0;

    (void)GetAttr(MUIA_Cycle_Active, gui->players, &active);

    return active;
}

/**
 * gui_toggle() - Hide the window if it is shown, show it if it is hidden.
 * @gui: the window
 */
void gui_toggle(const struct Gui *gui)
{
    ULONG icon = 0;
    ULONG open = 0;

    (void)GetAttr(MUIA_Application_Iconified, gui->application, &icon);
    (void)GetAttr(MUIA_Window_Open, gui->window, &open);
    if (open && !icon)
    {
        SetAttrs(gui->window, MUIA_Window_Open, FALSE, TAG_DONE);
    }
    else
    {
        gui_show(gui);
    }
}
