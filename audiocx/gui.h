/* SPDX-License-Identifier: MPL-2.0 */
/*
 * gui.h - HaraldAudioCX's window: three bars side by side (the volume,
 * a slider; the signal and the battery, gauges), a lamp and the choice of
 * the player. Every MUI call of the program is in gui.c.
 *
 * MUI makes the program a commodity: its broker is the application's, so
 * Exchange shows it, and hides and shows its window. gui.c adds the key
 * that does the same.
 */

#ifndef HARALD_AUDIOCX_GUI_H
#define HARALD_AUDIOCX_GUI_H

#include <exec/types.h>
#include <intuition/classusr.h>
#include <utility/hooks.h>

#define GUI_TEXT 32u     /* the text under a bar, with its NUL */
#define GUI_HELP 80u     /* a bar's help bubble, with its NUL */
#define GUI_TITLE 64u    /* the device's name and state, with its NUL */
#define GUI_UNKNOWN (-1) /* gui_bar(): nothing is known; the bar is empty */

/* What the user asked for: gui_input(). */
enum GuiAction : ULONG
{
    GUI_NOTHING, /* nothing */
    GUI_VOLUME,  /* the volume slider moved */
    GUI_PLAYER,  /* another player was chosen */
    GUI_TOGGLE,  /* the key was pressed: hide the window, or show it */
    GUI_BUTTON,  /* from here on, a button was pressed: GUI_BUTTON + an enum GuiButton */
    GUI_QUIT = GUI_BUTTON + 8u, /* quit */
    GUI_ABOUT,      /* the menu: about the program; gui_input() does it */
    GUI_ABOUT_MUI,  /* the menu: about MUI; likewise */
    GUI_MUI,        /* the menu: MUI's settings for the program; likewise */
    GUI_HIDE,       /* the menu: hide the window, as the key does: nothing is left to see; likewise */
    GUI_SHOW,       /* Exchange asks for the window; likewise */
    GUI_ICONIFY,    /* the menu: make the program an icon on the Workbench; likewise */
    GUI_SAVE,       /* the menu: save the settings; gui_input() has MUI remember the window, the rest is the program's */
};

/* The bars. */
enum GuiBar : UBYTE
{
    GUI_BAR_VOLUME,  /* the volume: a slider */
    GUI_BAR_SIGNAL,  /* how well the device is received */
    GUI_BAR_BATTERY, /* its battery level */
    GUI_BARS,        /* how many */
};

/* The buttons under the bars, for the player. */
enum GuiButton : UBYTE
{
    GUI_BUTTON_PREVIOUS, /* the piece before */
    GUI_BUTTON_PLAY,     /* play or pause */
    GUI_BUTTON_NEXT,     /* the next piece */
    GUI_BUTTON_MUTE,     /* silence */
    GUI_BUTTONS,         /* how many */
};

/* How the window is to be made: gui_open(). */
struct GuiSetup
{
    const char  *version;  /* the program's version string, "$VER: ..." */
    const char **players;  /* what the player's choice offers, ending with NULL */
    ULONG        player;   /* the one chosen at first */
    LONG         priority; /* the broker's priority */
    const char  *key;      /* the key that hides and shows the window, as commodities.library reads it; NULL for none */
    BOOL         shown;    /* the window opens at once; else the program starts hidden */
};

/* The window. */
struct Gui
{
    Object     *application;      /* the application */
    Object     *window;           /* its window */
    Object     *bars[GUI_BARS];   /* the slider and the two gauges */
    Object     *buttons[GUI_BUTTONS]; /* the player's buttons */
    UBYTE       enabled;          /* which of them can be pressed: bit n for button n */
    Object     *players;          /* the player's choice */
    const char *version;          /* the program's version string, for the About requester */
    Object     *lamp;             /* the lamp, NULL without Lamp.mcc */
    struct Hook broker;           /* called for the commodity's messages */
    LONG        shown[GUI_BARS];  /* what each bar shows */
    UBYTE       lampShown;        /* what the lamp shows: an enum ViewLamp */
    char        words[GUI_BARS][GUI_TEXT]; /* the texts in the gauges: MUI keeps the pointers */
    char        helps[GUI_BARS][GUI_HELP]; /* the bars' help bubbles, likewise */
    Object     *device;           /* the device's name and state, beside the lamp */
    char        title[GUI_TITLE]; /* what it says, likewise */
};

BOOL gui_open(struct Gui *gui, const struct GuiSetup *setup);
void gui_close(struct Gui *gui);
ULONG gui_input(struct Gui *gui, ULONG *signals);
void gui_title(struct Gui *gui, const char *title);
void gui_bar(struct Gui *gui, UBYTE bar, LONG percent, const char *text, const char *help);
void gui_usable(const struct Gui *gui, BOOL usable);
void gui_buttons(struct Gui *gui, UBYTE enabled);
void gui_lamp(struct Gui *gui, UBYTE shown);
LONG gui_volume(const struct Gui *gui);
ULONG gui_player(const struct Gui *gui);
void gui_toggle(const struct Gui *gui);
void gui_tell(const struct Gui *gui, const char *words);

#endif /* HARALD_AUDIOCX_GUI_H */
