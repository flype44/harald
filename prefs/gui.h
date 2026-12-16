/* SPDX-License-Identifier: MPL-2.0 */
/*
 * gui.h - the Prefs program's windows: every call to MUI is behind this.
 */

#ifndef HARALD_PREFS_GUI_H
#define HARALD_PREFS_GUI_H

#include <exec/types.h>
#include <intuition/classusr.h>
#include <utility/hooks.h>

#define GUI_COLUMNS 6u    /* the columns of the list of devices */
#define GUI_NO_ROW (-1)   /* gui_selected(): no row is selected */
#define GUI_ADAPTERS_MAX 8u   /* adapters the chooser lists */
#define GUI_ADAPTER_TEXT 48u  /* an adapter's name in the chooser, with its NUL */

/* What the user asked for: the return IDs of the application. */
enum GuiAction : ULONG
{
    GUI_NOTHING,    /* nothing */
    GUI_START,      /* start the stack */
    GUI_SEARCH,     /* search for devices, or stop searching */
    GUI_PAIR,       /* pair with the selected device */
    GUI_FORGET,     /* forget the selected device: ask first */
    GUI_FORGET_YES, /* forget it */
    GUI_FORGET_NO,  /* do not */
    GUI_SELECT,     /* another row of the list is selected, or none */
    GUI_REACH,      /* connect to the selected device, or end its connection */
    GUI_UNNAMED,    /* devices without a name are to be listed, or no longer */
    GUI_DETAILS,    /* show what is known of the selected device */
    GUI_USE_SINK,   /* play sound on the device the device window shows */
    GUI_VOLUME,     /* the volume slider of the device window was moved */
    GUI_LOG_CLEAR,  /* empty the log */
    GUI_LOG_SAVE,   /* save the log as a file */
    GUI_ADAPTER,    /* another adapter was chosen */
    GUI_ABOUT,      /* show what the program is */
    GUI_QUIT,       /* end the program */
};

/* What the list shows of one device. */
struct GuiRow
{
    const char *columns[GUI_COLUMNS]; /* name, type, kind, status, signal, address */
};

/* The program's windows. */
struct Gui
{
    Object     *application; /* the application, NULL when there is none */
    Object     *window;      /* the main window */
    Object     *chooserGroup; /* what holds the chooser: its label and the chooser itself, last */
    Object     *chooser;     /* the gadget that chooses the adapter to work with; NULL when one could not be made */
    Object     *adapter;     /* the adapter's line */
    Object     *start;       /* the Start button */
    Object     *list;        /* the list of devices */
    Object     *listview;    /* what shows the list and takes the clicks on it */
    Object     *unnamed;     /* the checkmark that lists devices without a name too */
    Object     *reach;       /* the Connect button, which is Disconnect for a connected device */
    Object     *details;     /* the window that shows what is known of a device */
    Object     *detailsText; /* its text */
    Object     *sound;       /* its part for a speaker or headphones: shown for those only */
    Object     *soundText;   /* whether sound plays there */
    Object     *useSink;     /* the button that makes sound play there */
    Object     *volume;      /* the volume slider, in percent */
    Object     *search;      /* the Search button */
    Object     *pair;        /* the Pair button */
    Object     *forget;      /* the Forget button */
    Object     *log;         /* the list of what happened, the newest line last */
    Object     *logClear;    /* the button that empties it */
    Object     *logSave;     /* the button that saves it as a file */
    Object     *about;       /* the About window */
    Object     *confirm;     /* the window that asks before a device is forgotten */
    Object     *question;    /* its question */
    struct Hook display;     /* what the list calls for a row's columns */
    ULONG       chooserCount; /* how many adapters it lists; 0 when it says there is none */
    const char *chooserEntries[GUI_ADAPTERS_MAX + 1u];            /* its entries, NULL after the last; the gadget keeps the pointer */
    char        chooserNames[GUI_ADAPTERS_MAX][GUI_ADAPTER_TEXT]; /* what they say */
};

BOOL gui_open(struct Gui *gui, const char *version, const char *about);
void gui_close(struct Gui *gui);
ULONG gui_input(const struct Gui *gui, ULONG *signals);
void gui_text(Object *text, const char *contents);
void gui_adapters(struct Gui *gui, const char *const *names, ULONG count, ULONG active);
ULONG gui_adapter(const struct Gui *gui);
void gui_log(const struct Gui *gui, const char *line);
void gui_log_clear(const struct Gui *gui);
const char *gui_log_line(const struct Gui *gui, ULONG index);
BOOL gui_save_name(const struct Gui *gui, const char *title, const char *file, char *name, ULONG size);
void gui_enable(Object *object, BOOL enabled);
BOOL gui_checked(Object *checkmark);
LONG gui_number(Object *slider);
void gui_number_set(Object *slider, LONG value);
void gui_show(Object *object, BOOL shown);
void gui_window(Object *window, BOOL open);
BOOL gui_is_open(Object *window);
LONG gui_selected(const struct Gui *gui);
void gui_select(const struct Gui *gui, LONG row);
void gui_rows_clear(const struct Gui *gui);
void gui_rows_quiet(const struct Gui *gui, BOOL quiet);
void gui_row_add(const struct Gui *gui, const struct GuiRow *row);
void gui_rows_changed(const struct Gui *gui);

#endif /* HARALD_PREFS_GUI_H */
