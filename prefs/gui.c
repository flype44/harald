/* SPDX-License-Identifier: MPL-2.0 */
/*
 * gui.c - the Prefs program's windows (prefs/gui.h), made of MUI's own
 * classes.
 *
 * The main window has the chooser of the adapter with the Start button,
 * the chosen adapter's line, the list of devices, the buttons and a line that says what happened. Two more
 * windows, About and the question before a device is forgotten, are the
 * application's too and open without blocking it. What the user does
 * comes back from gui_input() as an enum GuiAction.
 */

#include <clib/alib_protos.h>
#include <libraries/asl.h>
#include <libraries/gadtools.h>
#include <libraries/iffparse.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/intuition.h>

#include <stdarg.h>
#include <string.h>

#include "prefs/gui.h"
#include "prefs/mui.h"

#define WINDOW_WIDTH_PERCENT 50 /* the main window's first width, in percent of the screen's visible width */
#define PERCENT_FULL 100            /* the top of the volume slider */
#define LOG_WEIGHT 30               /* the log's share of the window's height, against the device list's 100 */
#define LOG_LINES 100               /* lines the log keeps */
#define CHOOSER_NONE "No adapter"   /* what the chooser says when there is none */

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
 * make_text() - Make a line of text that can change.
 * @preparse: what goes before its contents: MUI's codes for how the text is set
 *
 * Its contents do not set the window's smallest width.
 *
 * Return: the object, or NULL.
 */
static Object *make_text(const char *preparse)
{
    return mui_new(MUIC_Text,
                   MUIA_Frame, MUIV_Frame_Text,
                   MUIA_Background, MUII_TextBack,
                   MUIA_Text_PreParse, preparse,
                   MUIA_Text_Contents, "",
                   MUIA_Text_SetMin, FALSE,
                   TAG_DONE);
}

/**
 * make_button() - Make a button.
 * @label: its label
 *
 * Return: the object, or NULL.
 */
static Object *make_button(const char *label)
{
    return MUI_MakeObject(MUIO_Button, (ULONG)label);
}

/**
 * make_row() - Make a row of two or three objects.
 * @first: the first object
 * @second: the second
 * @third: the third
 * @three: whether there is a third
 *
 * Return: the group, or NULL: also when one of its objects is NULL.
 */
static Object *make_row(Object *first, Object *second, Object *third, BOOL three)
{
    return mui_new(MUIC_Group,
                   MUIA_Group_Horiz, TRUE,
                   MUIA_Group_Child, first,
                   MUIA_Group_Child, second,
                   three ? MUIA_Group_Child : TAG_DONE, third,
                   TAG_DONE);
}

/**
 * make_option() - Make a row of a checkmark and what it stands for, at the left.
 * @checkmark: the checkmark
 * @label: what it stands for
 *
 * Return: the group, or NULL: also when the checkmark is NULL.
 */
static Object *make_option(Object *checkmark, const char *label)
{
    return mui_new(MUIC_Group,
                   MUIA_Group_Horiz, TRUE,
                   MUIA_Group_Child, checkmark,
                   MUIA_Group_Child, MUI_MakeObject(MUIO_Label, (ULONG)label, 0),
                   MUIA_Group_Child, MUI_MakeObject(MUIO_HSpace, 0),
                   TAG_DONE);
}

/**
 * gui_display() - Give the list a row's columns, or the titles of the columns.
 * @hook: the hook, unused
 * @object: where the list wants the columns' texts
 * @message: the row, a struct GuiRow; NULL for the titles
 *
 * Called through amiga.lib's HookEntry(), which hands on the registers the list calls with.
 *
 * Return: 0.
 */
static ULONG gui_display(struct Hook *hook, Object *object, APTR message)
{
    static const char *const titles[GUI_COLUMNS] = {"Name", "Type", "Kind", "Status", "Signal", "Address"};
    const char **columns = (const char **)object;
    const struct GuiRow *row = message;

    (void)hook;
    for (ULONG index = 0; index < GUI_COLUMNS; index++)
    {
        columns[index] = row != NULL ? row->columns[index] : titles[index];
    }

    return 0;
}

/**
 * chooser_fill() - Write the chooser's entries.
 * @gui: the windows
 * @names: the adapters' names
 * @count: how many; 0 gives one entry that says there is none
 *
 * A cycle gadget keeps the pointer to its entries: no gadget may be using
 * them when this is called.
 *
 * Return: the entries, for a cycle gadget to be made of.
 */
static const char **chooser_fill(struct Gui *gui, const char *const *names, ULONG count)
{
    ULONG entries = count == 0 ? 1u : count;

    for (ULONG index = 0; index < entries; index++)
    {
        char *name = gui->chooserNames[index];

        strncpy(name, count == 0 ? CHOOSER_NONE : names[index], GUI_ADAPTER_TEXT - 1u);
        name[GUI_ADAPTER_TEXT - 1u] = '\0';
        gui->chooserEntries[index] = name;
    }
    gui->chooserEntries[entries] = NULL;

    return gui->chooserEntries;
}

/**
 * chooser_same() - Whether the chooser lists these adapters already.
 * @gui: the windows
 * @names: the adapters' names
 * @count: how many
 *
 * Return: TRUE when it does.
 */
static BOOL chooser_same(const struct Gui *gui, const char *const *names, ULONG count)
{
    if (count != gui->chooserCount)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < count; index++)
    {
        if (strncmp(names[index], gui->chooserNames[index], GUI_ADAPTER_TEXT - 1u) != 0)
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * make_main() - Make the main window.
 * @gui: the windows; the objects the program changes later are put there
 *
 * Return: the window, or NULL.
 */
static Object *make_main(struct Gui *gui)
{
    gui->display.h_Entry = (HOOKFUNC)(void (*)(void))HookEntry;
    gui->display.h_SubEntry = (HOOKFUNC)(void (*)(void))gui_display;
    gui->chooser = MUI_MakeObject(MUIO_Cycle, (ULONG)NULL, (ULONG)chooser_fill(gui, NULL, 0));
    gui->chooserGroup = mui_new(MUIC_Group,
                                MUIA_Group_Horiz, TRUE,
                                MUIA_Group_Child, MUI_MakeObject(MUIO_Label, (ULONG)"Adapter", 0),
                                MUIA_Group_Child, gui->chooser,
                                TAG_DONE);
    gui->adapter = make_text("");
    gui->start = make_button("Start");
    gui->list = mui_new(MUIC_List,
                        MUIA_Frame, MUIV_Frame_InputList,
                        MUIA_List_Format, "D=16,D=16,D=16,D=16,D=16,",
                        MUIA_List_Title, TRUE,
                        MUIA_List_DisplayHook, &gui->display,
                        TAG_DONE);
    gui->listview = mui_new(MUIC_Listview,
                            MUIA_Listview_List, gui->list,
                            TAG_DONE);
    gui->unnamed = MUI_MakeObject(MUIO_Checkmark, (ULONG)NULL);
    gui->search = make_button("Search");
    gui->pair = make_button("Pair");
    gui->reach = make_button("Connect");
    gui->forget = make_button("Forget");
    gui->logClear = make_button("Clear log");
    gui->logSave = make_button("Save log...");
    gui->log = mui_new(MUIC_List,
                       MUIA_Frame, MUIV_Frame_ReadList,
                       MUIA_List_ConstructHook, MUIV_List_ConstructHook_String,
                       MUIA_List_DestructHook, MUIV_List_DestructHook_String,
                       TAG_DONE);
    if (gui->start != NULL)
    {
        SetAttrs(gui->start, MUIA_HorizWeight, 0, TAG_DONE);
    }

    return mui_new(MUIC_Window,
                   MUIA_Window_Title, "Harald",
                   MUIA_Window_ID, MAKE_ID('M', 'A', 'I', 'N'),
                   MUIA_Window_Width, MUIV_Window_Width_Visible(WINDOW_WIDTH_PERCENT),
                   MUIA_Window_RootObject, mui_new(MUIC_Group,
                                                   MUIA_Group_Child, make_row(gui->chooserGroup, gui->start, NULL, FALSE),
                                                   MUIA_Group_Child, gui->adapter,
                                                   MUIA_Group_Child, gui->listview,
                                                   MUIA_Group_Child, make_option(gui->unnamed,
                                                                                 "List devices without a name too"),
                                                   MUIA_Group_Child, mui_new(MUIC_Group,
                                                                             MUIA_Group_Horiz, TRUE,
                                                                             MUIA_Group_Child, gui->search,
                                                                             MUIA_Group_Child, gui->pair,
                                                                             MUIA_Group_Child, gui->reach,
                                                                             MUIA_Group_Child, gui->forget,
                                                                             TAG_DONE),
                                                   MUIA_Group_Child, mui_new(MUIC_Listview,
                                                                             MUIA_Listview_List, gui->log,
                                                                             MUIA_Listview_Input, FALSE,
                                                                             MUIA_VertWeight, LOG_WEIGHT,
                                                                             TAG_DONE),
                                                   MUIA_Group_Child, mui_new(MUIC_Group,
                                                                             MUIA_Group_Horiz, TRUE,
                                                                             MUIA_Group_Child, MUI_MakeObject(MUIO_HSpace, 0),
                                                                             MUIA_Group_Child, gui->logClear,
                                                                             MUIA_Group_Child, gui->logSave,
                                                                             TAG_DONE),
                                                   TAG_DONE),
                   TAG_DONE);
}

/**
 * make_about() - Make the About window.
 * @about: what it says
 * @close: where its button goes
 *
 * Return: the window, or NULL.
 */
static Object *make_about(const char *about, Object **close)
{
    *close = make_button("OK");

    return mui_new(MUIC_Window,
                   MUIA_Window_Title, "About Harald",
                   MUIA_Window_ID, MAKE_ID('A', 'B', 'O', 'U'),
                   MUIA_Window_RootObject, mui_new(MUIC_Group,
                                                   MUIA_Group_Child, mui_new(MUIC_Text,
                                                                             MUIA_Frame, MUIV_Frame_Text,
                                                                             MUIA_Background, MUII_TextBack,
                                                                             MUIA_Text_PreParse, "\33c",
                                                                             MUIA_Text_Contents, about,
                                                                             TAG_DONE),
                                                   MUIA_Group_Child, *close,
                                                   TAG_DONE),
                   TAG_DONE);
}

/**
 * make_details() - Make the window that shows what is known of a device.
 * @gui: the windows; its text and its part for a speaker or headphones are put there
 * @close: where its button goes
 *
 * Return: the window, or NULL.
 */
static Object *make_details(struct Gui *gui, Object **close)
{
    gui->detailsText = make_text("\33l");
    gui->soundText = make_text("\33l");
    gui->useSink = make_button("Play sound here");
    gui->volume = MUI_MakeObject(MUIO_Slider, (ULONG)NULL, 0, PERCENT_FULL);
    gui->sound = mui_new(MUIC_Group,
                         MUIA_Group_Child, gui->soundText,
                         MUIA_Group_Child, mui_new(MUIC_Group,
                                                   MUIA_Group_Horiz, TRUE,
                                                   MUIA_Group_Child, MUI_MakeObject(MUIO_Label, (ULONG)"Volume", 0),
                                                   MUIA_Group_Child, gui->volume,
                                                   MUIA_Group_Child, gui->useSink,
                                                   TAG_DONE),
                         TAG_DONE);
    *close = make_button("OK");

    return mui_new(MUIC_Window,
                   MUIA_Window_Title, "Device",
                   MUIA_Window_ID, MAKE_ID('D', 'E', 'T', 'L'),
                   MUIA_Window_Width, MUIV_Window_Width_Visible(WINDOW_WIDTH_PERCENT),
                   MUIA_Window_RootObject, mui_new(MUIC_Group,
                                                   MUIA_Group_Child, gui->detailsText,
                                                   MUIA_Group_Child, gui->sound,
                                                   MUIA_Group_Child, *close,
                                                   TAG_DONE),
                   TAG_DONE);
}

/**
 * make_confirm() - Make the window that asks before a device is forgotten.
 * @gui: the windows; its question is put there
 * @yes: where the button that forgets goes
 * @no: where the button that does not goes
 *
 * Return: the window, or NULL.
 */
static Object *make_confirm(struct Gui *gui, Object **yes, Object **no)
{
    gui->question = make_text("\33c");
    *yes = make_button("Forget");
    *no = make_button("Cancel");

    return mui_new(MUIC_Window,
                   MUIA_Window_Title, "Forget a device",
                   MUIA_Window_ID, MAKE_ID('F', 'R', 'G', 'T'),
                   MUIA_Window_Width, MUIV_Window_Width_Visible(WINDOW_WIDTH_PERCENT),
                   MUIA_Window_RootObject, mui_new(MUIC_Group,
                                                   MUIA_Group_Child, gui->question,
                                                   MUIA_Group_Child, make_row(*yes, *no, NULL, FALSE),
                                                   TAG_DONE),
                   TAG_DONE);
}

/**
 * make_menus() - Make the application's menus.
 *
 * Return: the menu strip, or NULL. An item's user data is the return ID that choosing it gives.
 */
static Object *make_menus(void)
{
    static const struct NewMenu menus[] = {
        {NM_TITLE, (CONST_STRPTR)"Project", NULL, 0, 0, NULL},
        {NM_ITEM, (CONST_STRPTR)"About...", (CONST_STRPTR)"?", 0, 0, (APTR)GUI_ABOUT},
        {NM_ITEM, NM_BARLABEL, NULL, 0, 0, NULL},
        {NM_ITEM, (CONST_STRPTR)"Quit", (CONST_STRPTR)"Q", 0, 0, (APTR)GUI_QUIT},
        {NM_END, NULL, NULL, 0, 0, NULL},
    };

    return MUI_MakeObject(MUIO_MenustripNM, (ULONG)menus, 0);
}

/**
 * notify_action() - Have a change of an object's attribute come back from gui_input() as an action.
 * @gui: the windows
 * @object: the object
 * @attribute: the attribute
 * @value: the value that counts, MUIV_EveryTime for every change
 * @action: an enum GuiAction
 */
static void notify_action(const struct Gui *gui, Object *object, ULONG attribute, ULONG value, ULONG action)
{
    (void)DoMethod(object, MUIM_Notify, attribute, value, (ULONG)gui->application, 2, MUIM_Application_ReturnID,
                   action);
}

/**
 * notify_close() - Have a window close by its close gadget and by its button.
 * @window: the window
 * @button: its button
 */
static void notify_close(Object *window, Object *button)
{
    (void)DoMethod(window, MUIM_Notify, MUIA_Window_CloseRequest, TRUE, (ULONG)window, 3, MUIM_Set, MUIA_Window_Open,
                   FALSE);
    (void)DoMethod(button, MUIM_Notify, MUIA_Pressed, FALSE, (ULONG)window, 3, MUIM_Set, MUIA_Window_Open, FALSE);
}

/**
 * notify_all() - Say what the windows' objects do.
 * @gui: the windows
 * @aboutClose: the About window's button
 * @detailsClose: the device window's button
 * @yes: the button that forgets a device
 * @no: the button that does not
 */
static void notify_all(const struct Gui *gui, Object *aboutClose, Object *detailsClose, Object *yes, Object *no)
{
    notify_action(gui, gui->window, MUIA_Window_CloseRequest, TRUE, GUI_QUIT);
    notify_action(gui, gui->start, MUIA_Pressed, FALSE, GUI_START);
    notify_action(gui, gui->chooser, MUIA_Cycle_Active, MUIV_EveryTime, GUI_ADAPTER);
    notify_action(gui, gui->search, MUIA_Pressed, FALSE, GUI_SEARCH);
    notify_action(gui, gui->pair, MUIA_Pressed, FALSE, GUI_PAIR);
    notify_action(gui, gui->forget, MUIA_Pressed, FALSE, GUI_FORGET);
    notify_action(gui, gui->reach, MUIA_Pressed, FALSE, GUI_REACH);
    notify_action(gui, gui->list, MUIA_List_Active, MUIV_EveryTime, GUI_SELECT);
    notify_action(gui, gui->listview, MUIA_Listview_DoubleClick, TRUE, GUI_DETAILS);
    notify_action(gui, gui->unnamed, MUIA_Selected, MUIV_EveryTime, GUI_UNNAMED);
    notify_action(gui, gui->logClear, MUIA_Pressed, FALSE, GUI_LOG_CLEAR);
    notify_action(gui, gui->logSave, MUIA_Pressed, FALSE, GUI_LOG_SAVE);
    notify_action(gui, gui->useSink, MUIA_Pressed, FALSE, GUI_USE_SINK);
    notify_action(gui, gui->volume, MUIA_Numeric_Value, MUIV_EveryTime, GUI_VOLUME);
    notify_action(gui, yes, MUIA_Pressed, FALSE, GUI_FORGET_YES);
    notify_action(gui, no, MUIA_Pressed, FALSE, GUI_FORGET_NO);
    notify_action(gui, gui->confirm, MUIA_Window_CloseRequest, TRUE, GUI_FORGET_NO);
    notify_close(gui->about, aboutClose);
    notify_close(gui->details, detailsClose);
}

/**
 * gui_open() - Make the application and open its main window.
 * @gui: the windows, cleared
 * @version: the program's version string, "$VER: ..."
 * @about: what the About window says
 *
 * Return: FALSE when the application could not be made or its window not opened, and when
 * the program runs already; gui_close() gives back what was made.
 */
BOOL gui_open(struct Gui *gui, const char *version, const char *about)
{
    Object *aboutClose;
    Object *detailsClose;
    Object *yes;
    Object *no;
    ULONG open = FALSE;

    gui->window = make_main(gui);
    gui->about = make_about(about, &aboutClose);
    gui->details = make_details(gui, &detailsClose);
    gui->confirm = make_confirm(gui, &yes, &no);
    gui->application = mui_new(MUIC_Application,
                               MUIA_Application_Title, "Harald",
                               MUIA_Application_Version, version,
                               MUIA_Application_Copyright, "Mozilla Public License 2.0",
                               MUIA_Application_Description, "Wireless devices: search, pair, forget",
                               MUIA_Application_Base, "HARALD",
                               MUIA_Application_SingleTask, TRUE,
                               MUIA_Application_Menustrip, make_menus(),
                               MUIA_Application_Window, gui->window,
                               MUIA_Application_Window, gui->about,
                               MUIA_Application_Window, gui->details,
                               MUIA_Application_Window, gui->confirm,
                               TAG_DONE);
    if (gui->application == NULL)
    {
        return FALSE;
    }
    notify_all(gui, aboutClose, detailsClose, yes, no);
    gui_enable(gui->chooser, FALSE);
    gui_show(gui->start, FALSE);
    gui_window(gui->window, TRUE);
    (void)GetAttr(MUIA_Window_Open, gui->window, &open);

    return (BOOL)(open != FALSE);
}

/**
 * gui_close() - Close the windows and dispose of the application.
 * @gui: the windows; may be closed already
 */
void gui_close(struct Gui *gui)
{
    if (gui->application != NULL)
    {
        MUI_DisposeObject(gui->application);
    }
    memset(gui, 0, sizeof(*gui));
}

/**
 * gui_input() - Let MUI take the user's input.
 * @gui: the windows
 * @signals: where the signals go that MUI waits for; 0 when it wants to be called again at once
 *
 * Return: what the user asked for, an enum GuiAction.
 */
ULONG gui_input(const struct Gui *gui, ULONG *signals)
{
    ULONG action = DoMethod(gui->application, MUIM_Application_NewInput, (ULONG)signals);

    return action == (ULONG)MUIV_Application_ReturnID_Quit ? GUI_QUIT : action;
}

/**
 * gui_text() - Change what a line of text says.
 * @text: the text object
 * @contents: its new contents, which must stay where they are while they are shown
 */
void gui_text(Object *text, const char *contents)
{
    SetAttrs(text, MUIA_Text_Contents, contents, TAG_DONE);
}

/**
 * chooser_replace() - Put a chooser with other entries in the old one's place.
 * @gui: the windows
 * @names: the adapters' names
 * @count: how many
 *
 * A cycle gadget takes its entries when it is made, so another list of
 * adapters needs another gadget. The old one goes first, since it reads the
 * entries that are written anew. Without memory for the new one there is
 * no chooser, and the window works with the adapter the program chooses.
 */
static void chooser_replace(struct Gui *gui, const char *const *names, ULONG count)
{
    if (DoMethod(gui->chooserGroup, MUIM_Group_InitChange) == 0)
    {
        return;
    }
    if (gui->chooser != NULL)
    {
        (void)DoMethod(gui->chooserGroup, OM_REMMEMBER, (ULONG)gui->chooser);
        MUI_DisposeObject(gui->chooser);
    }
    gui->chooser = MUI_MakeObject(MUIO_Cycle, (ULONG)NULL, (ULONG)chooser_fill(gui, names, count));
    gui->chooserCount = count;
    if (gui->chooser != NULL)
    {
        (void)DoMethod(gui->chooserGroup, OM_ADDMEMBER, (ULONG)gui->chooser);
        notify_action(gui, gui->chooser, MUIA_Cycle_Active, MUIV_EveryTime, GUI_ADAPTER);
    }
    (void)DoMethod(gui->chooserGroup, MUIM_Group_ExitChange);
}

/**
 * gui_adapters() - Say which adapters there are to choose from, and which one is chosen.
 * @gui: the windows
 * @names: the adapters' names
 * @count: how many, GUI_ADAPTERS_MAX at most; 0 when there is none
 * @active: the chosen one's place among them
 *
 * With fewer than two there is nothing to choose, and the gadget only shows. Setting the
 * chosen one here does not come back as the user's doing.
 */
void gui_adapters(struct Gui *gui, const char *const *names, ULONG count, ULONG active)
{
    if (!chooser_same(gui, names, count))
    {
        chooser_replace(gui, names, count);
    }
    if (gui->chooser == NULL)
    {
        return;
    }
    SetAttrs(gui->chooser, MUIA_NoNotify, TRUE, MUIA_Cycle_Active, count == 0 ? 0 : active, TAG_DONE);
    gui_enable(gui->chooser, (BOOL)(count > 1));
}

/**
 * gui_adapter() - Which adapter the chooser stands on.
 * @gui: the windows
 *
 * Return: its place among those given to gui_adapters().
 */
ULONG gui_adapter(const struct Gui *gui)
{
    ULONG active = 0;

    if (gui->chooser != NULL)
    {
        (void)GetAttr(MUIA_Cycle_Active, gui->chooser, &active);
    }

    return active;
}

/**
 * gui_log() - Add a line to the log of what happened, and show it.
 * @gui: the windows
 * @line: the line; the log keeps a copy
 *
 * The oldest line goes when the log is full.
 */
void gui_log(const struct Gui *gui, const char *line)
{
    ULONG entries = 0;

    (void)DoMethod(gui->log, MUIM_List_InsertSingle, (ULONG)line, MUIV_List_Insert_Bottom);
    (void)GetAttr(MUIA_List_Entries, gui->log, &entries);
    if (entries > LOG_LINES)
    {
        (void)DoMethod(gui->log, MUIM_List_Remove, MUIV_List_Remove_First);
    }
    (void)DoMethod(gui->log, MUIM_List_Jump, MUIV_List_Jump_Bottom);
}

/**
 * gui_log_clear() - Empty the log.
 * @gui: the windows
 */
void gui_log_clear(const struct Gui *gui)
{
    (void)DoMethod(gui->log, MUIM_List_Clear);
}

/**
 * gui_log_line() - A line of the log.
 * @gui: the windows
 * @index: the line's number from 0, the oldest first
 *
 * Return: the line, NULL behind the last.
 */
const char *gui_log_line(const struct Gui *gui, ULONG index)
{
    const char *line = NULL;

    (void)DoMethod(gui->log, MUIM_List_GetEntry, index, (ULONG)&line);

    return line;
}

/**
 * gui_save_name() - Ask the user where to save a file.
 * @gui: the windows; they take no input while the requester is open
 * @title: the requester's title
 * @file: the name it offers, in RAM:
 * @name: where the name chosen goes, with its path
 * @size: the room there
 *
 * Return: FALSE when the user cancelled, the requester could not be had or the name does not fit.
 */
BOOL gui_save_name(const struct Gui *gui, const char *title, const char *file, char *name, ULONG size)
{
    const struct TagItem tags[] = {{ASLFR_TitleText, (ULONG)title}, {ASLFR_InitialDrawer, (ULONG)"RAM:"},
                                   {ASLFR_InitialFile, (ULONG)file}, {ASLFR_DoSaveMode, TRUE},
                                   {TAG_DONE, 0}};
    struct FileRequester *requester = MUI_AllocAslRequest(ASL_FileRequest, (struct TagItem *)tags);
    ULONG window = 0;
    BOOL chosen = FALSE;

    if (requester == NULL)
    {
        return FALSE;
    }
    (void)GetAttr(MUIA_Window_Window, gui->window, &window);

    const struct TagItem where[] = {{ASLFR_Window, window}, {TAG_DONE, 0}};

    SetAttrs(gui->application, MUIA_Application_Sleep, TRUE, TAG_DONE);
    if (MUI_AslRequest(requester, (struct TagItem *)where) && strlen((const char *)requester->fr_Drawer) < size)
    {
        strcpy(name, (const char *)requester->fr_Drawer);
        chosen = (BOOL)(AddPart((STRPTR)name, requester->fr_File, size) != FALSE);
    }
    SetAttrs(gui->application, MUIA_Application_Sleep, FALSE, TAG_DONE);
    MUI_FreeAslRequest(requester);

    return chosen;
}

/**
 * gui_enable() - Make an object usable, or not.
 * @object: the object
 * @enabled: whether the user can use it
 */
void gui_enable(Object *object, BOOL enabled)
{
    SetAttrs(object, MUIA_Disabled, enabled ? FALSE : TRUE, TAG_DONE);
}

/**
 * gui_checked() - Whether a checkmark is set.
 * @checkmark: the checkmark
 *
 * Return: TRUE when it is.
 */
BOOL gui_checked(Object *checkmark)
{
    ULONG selected = FALSE;

    (void)GetAttr(MUIA_Selected, checkmark, &selected);

    return (BOOL)(selected != FALSE);
}

/**
 * gui_number() - Where a slider stands.
 * @slider: the slider
 *
 * Return: its value.
 */
LONG gui_number(Object *slider)
{
    ULONG value = 0;

    (void)GetAttr(MUIA_Numeric_Value, slider, &value);

    return (LONG)value;
}

/**
 * gui_number_set() - Move a slider without that counting as the user's doing.
 * @slider: the slider
 * @value: its new value
 */
void gui_number_set(Object *slider, LONG value)
{
    SetAttrs(slider, MUIA_NoNotify, TRUE, MUIA_Numeric_Value, value, TAG_DONE);
}

/**
 * gui_show() - Show an object, or take it out of its window.
 * @object: the object
 * @shown: whether it is there
 */
void gui_show(Object *object, BOOL shown)
{
    SetAttrs(object, MUIA_ShowMe, shown ? TRUE : FALSE, TAG_DONE);
}

/**
 * gui_window() - Open or close a window.
 * @window: the window object
 * @open: whether it is open
 */
void gui_window(Object *window, BOOL open)
{
    SetAttrs(window, MUIA_Window_Open, open ? TRUE : FALSE, TAG_DONE);
}

/**
 * gui_is_open() - Whether a window is open.
 * @window: the window object
 *
 * Return: TRUE when it is.
 */
BOOL gui_is_open(Object *window)
{
    ULONG open = FALSE;

    (void)GetAttr(MUIA_Window_Open, window, &open);

    return (BOOL)(open != FALSE);
}

/**
 * gui_selected() - Which row of the list is selected.
 * @gui: the windows
 *
 * Return: the row's number from 0, GUI_NO_ROW for none.
 */
LONG gui_selected(const struct Gui *gui)
{
    ULONG active = (ULONG)MUIV_List_Active_Off;

    (void)GetAttr(MUIA_List_Active, gui->list, &active);

    return (LONG)active >= 0 ? (LONG)active : GUI_NO_ROW;
}

/**
 * gui_select() - Select a row of the list.
 * @gui: the windows
 * @row: the row's number from 0, GUI_NO_ROW for none
 */
void gui_select(const struct Gui *gui, LONG row)
{
    SetAttrs(gui->list, MUIA_List_Active, row >= 0 ? row : MUIV_List_Active_Off, TAG_DONE);
}

/**
 * gui_rows_clear() - Empty the list.
 * @gui: the windows
 */
void gui_rows_clear(const struct Gui *gui)
{
    (void)DoMethod(gui->list, MUIM_List_Clear);
}

/**
 * gui_rows_quiet() - Have the list hold its drawing back while many rows change, or draw again.
 * @gui: the windows
 * @quiet: whether it holds back
 */
void gui_rows_quiet(const struct Gui *gui, BOOL quiet)
{
    SetAttrs(gui->list, MUIA_List_Quiet, quiet ? TRUE : FALSE, TAG_DONE);
}

/**
 * gui_row_add() - Add a row to the end of the list.
 * @gui: the windows
 * @row: the row; the list keeps the pointer, so it must stay where it is
 */
void gui_row_add(const struct Gui *gui, const struct GuiRow *row)
{
    (void)DoMethod(gui->list, MUIM_List_InsertSingle, (ULONG)row, MUIV_List_Insert_Bottom);
}

/**
 * gui_rows_changed() - Draw the rows of the list again.
 * @gui: the windows
 */
void gui_rows_changed(const struct Gui *gui)
{
    (void)DoMethod(gui->list, MUIM_List_Redraw, MUIV_List_Redraw_All, 0);
}
