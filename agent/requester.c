/* SPDX-License-Identifier: MPL-2.0 */
/*
 * requester.c - a requester that does not block (agent/requester.h): a
 * window on the default public screen with GadTools gadgets, laid out by
 * the screen's font.
 */

#include <intuition/gadgetclass.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <libraries/gadtools.h>
#include <proto/exec.h>
#include <proto/gadtools.h>
#include <proto/intuition.h>

#include <string.h>

#include "agent/requester.h"
#include "tools/words.h"

#define MARGIN 8             /* pixels between the window's borders and what is in it */
#define GADGET_EXTRA 6       /* pixels a button or a string gadget is higher than its font */
#define BUTTON_EXTRA 24      /* pixels a button is wider than its label */
#define WIDTH_MIN 200        /* pixels the window's inside is wide at least */
#define TITLE_EXTRA 1        /* pixels a window's title bar is higher than the screen's border and font */
#define CODE_TAB 0x09        /* the code of a string gadget's message when Tab ended the typing */
#define BUTTONS 2u           /* the buttons a requester can have */

/* The numbers of the gadgets. */
enum GadgetNumber : UWORD
{
    GADGET_TEXT,   /* a line of text */
    GADGET_ENTRY,  /* where the user types */
    GADGET_ACCEPT, /* the button that accepts */
    GADGET_REFUSE, /* the button that refuses */
};

/* Where things go in a requester's window. */
struct Layout
{
    struct NewGadget gadget;  /* what every gadget is made from: the font, the visual info */
    WORD             left;    /* the left edge of what is in the window */
    WORD             top;     /* where the next thing goes */
    WORD             width;   /* the width of what is in the window */
    WORD             line;    /* the font's height */
    WORD             button;  /* the width of a button */
};

/**
 * text_width() - How wide a text is in a font.
 * @font: the font
 * @text: the text, or NULL
 *
 * Return: the width in pixels, 0 for no text.
 */
static WORD text_width(const struct TextAttr *font, const char *text)
{
    struct IntuiText measured = {0};

    if (text == NULL)
    {
        return 0;
    }
    measured.ITextFont = (struct TextAttr *)font;
    measured.IText = (STRPTR)text;

    return (WORD)IntuiTextLength(&measured);
}

/**
 * wider() - The larger of two widths.
 * @first: one width
 * @second: the other
 *
 * Return: the larger.
 */
static WORD wider(WORD first, WORD second)
{
    return first > second ? first : second;
}

/**
 * layout_measure() - Work out the sizes of a requester's window.
 * @layout: the layout, cleared
 * @screen: the screen the window opens on
 * @requester: the requester, its lines set
 * @ask: what it asks
 */
static void layout_measure(struct Layout *layout, const struct Screen *screen, const struct AskWindow *requester,
                           const struct RequesterAsk *ask)
{
    const struct TextAttr *font = screen->Font;
    WORD buttons;

    layout->gadget.ng_TextAttr = font;
    layout->line = (WORD)font->ta_YSize;
    layout->left = (WORD)(screen->WBorLeft + MARGIN);
    layout->top = (WORD)(screen->WBorTop + layout->line + TITLE_EXTRA + MARGIN);
    layout->button = (WORD)(wider(text_width(font, ask->accept), text_width(font, ask->refuse)) + BUTTON_EXTRA);
    buttons = ask->refuse != NULL ? (WORD)(layout->button * (WORD)BUTTONS + INTERWIDTH) : layout->button;
    layout->width = wider(text_width(font, requester->lines[0]), text_width(font, requester->lines[1]));
    layout->width = wider(wider(layout->width, buttons), WIDTH_MIN);
}

/**
 * add_line() - Add a line of text to a requester's gadgets.
 * @layout: the layout; moved below the line
 * @previous: the gadget before this one, NULL when one could not be made
 * @text: the line; "" adds nothing
 *
 * Return: the last gadget made, NULL when one could not be made.
 */
static struct Gadget *add_line(struct Layout *layout, struct Gadget *previous, const char *text)
{
    if (text[0] == '\0')
    {
        return previous;
    }
    layout->gadget.ng_LeftEdge = layout->left;
    layout->gadget.ng_TopEdge = layout->top;
    layout->gadget.ng_Width = layout->width;
    layout->gadget.ng_Height = layout->line;
    layout->gadget.ng_GadgetText = NULL;
    layout->gadget.ng_GadgetID = GADGET_TEXT;
    layout->gadget.ng_Flags = 0;
    layout->top = (WORD)(layout->top + layout->line + INTERHEIGHT);

    return CreateGadget(TEXT_KIND, previous, &layout->gadget, GTTX_Text, text, TAG_DONE);
}

/**
 * add_entry() - Add the place to type to a requester's gadgets.
 * @layout: the layout; moved below the gadget
 * @previous: the gadget before this one, NULL when one could not be made
 * @characters: how many characters the user may type
 *
 * Return: the gadget, NULL when it could not be made.
 */
static struct Gadget *add_entry(struct Layout *layout, struct Gadget *previous, ULONG characters)
{
    layout->gadget.ng_LeftEdge = layout->left;
    layout->gadget.ng_TopEdge = layout->top;
    layout->gadget.ng_Width = layout->width;
    layout->gadget.ng_Height = (WORD)(layout->line + GADGET_EXTRA);
    layout->gadget.ng_GadgetText = NULL;
    layout->gadget.ng_GadgetID = GADGET_ENTRY;
    layout->gadget.ng_Flags = 0;
    layout->top = (WORD)(layout->top + layout->gadget.ng_Height + INTERHEIGHT);

    return CreateGadget(STRING_KIND, previous, &layout->gadget, GTST_MaxChars, characters, TAG_DONE);
}

/**
 * add_button() - Add a button to a requester's gadgets, in the row at the layout's place.
 * @layout: the layout
 * @previous: the gadget before this one, NULL when one could not be made
 * @label: the button's label
 * @number: its number, an enum GadgetNumber
 * @left: its left edge
 *
 * Return: the gadget, NULL when it could not be made.
 */
static struct Gadget *add_button(struct Layout *layout, struct Gadget *previous, const char *label, UWORD number,
                                 WORD left)
{
    layout->gadget.ng_LeftEdge = left;
    layout->gadget.ng_TopEdge = layout->top;
    layout->gadget.ng_Width = layout->button;
    layout->gadget.ng_Height = (WORD)(layout->line + GADGET_EXTRA);
    layout->gadget.ng_GadgetText = (CONST_STRPTR)label;
    layout->gadget.ng_GadgetID = number;
    layout->gadget.ng_Flags = PLACETEXT_IN;

    return CreateGadget(BUTTON_KIND, previous, &layout->gadget, TAG_DONE);
}

/**
 * add_gadgets() - Make a requester's gadgets.
 * @requester: the requester, its lines and its visual info set
 * @layout: the layout, measured; moved below the gadgets
 * @ask: what the requester asks
 *
 * Return: FALSE when a gadget could not be made; requester_close() frees those that were.
 */
static BOOL add_gadgets(struct AskWindow *requester, struct Layout *layout, const struct RequesterAsk *ask)
{
    struct Gadget *gadget = CreateContext(&requester->gadgets);

    layout->gadget.ng_VisualInfo = requester->visual;
    gadget = add_line(layout, gadget, requester->lines[0]);
    gadget = add_line(layout, gadget, requester->lines[1]);
    if (ask->entry != 0)
    {
        gadget = add_entry(layout, gadget, ask->entry);
        requester->entry = gadget;
    }
    if (ask->refuse != NULL)
    {
        gadget = add_button(layout, gadget, ask->accept, GADGET_ACCEPT, layout->left);
        gadget = add_button(layout, gadget, ask->refuse, GADGET_REFUSE,
                            (WORD)(layout->left + layout->width - layout->button));
    }
    else
    {
        gadget = add_button(layout, gadget, ask->accept, GADGET_ACCEPT,
                            (WORD)(layout->left + (layout->width - layout->button) / 2));
    }
    layout->top = (WORD)(layout->top + layout->line + GADGET_EXTRA);

    return (BOOL)(gadget != NULL);
}

/**
 * open_window() - Open a requester's window in the middle of its screen.
 * @requester: the requester, its gadgets made
 * @layout: the layout, below the gadgets
 * @screen: the screen
 *
 * Return: FALSE when the window could not be opened.
 */
static BOOL open_window(struct AskWindow *requester, const struct Layout *layout, struct Screen *screen)
{
    LONG width = layout->width + 2 * MARGIN;
    LONG height = layout->top + MARGIN - (screen->WBorTop + layout->line + TITLE_EXTRA);
    LONG left = (screen->Width - width - screen->WBorLeft - screen->WBorRight) / 2;
    LONG top = (screen->Height - layout->top - MARGIN - screen->WBorBottom) / 2;

    requester->window = OpenWindowTags(NULL,
                                       WA_Left, left > 0 ? left : 0,
                                       WA_Top, top > 0 ? top : 0,
                                       WA_InnerWidth, width,
                                       WA_InnerHeight, height,
                                       WA_Title, "Harald",
                                       WA_PubScreen, screen,
                                       WA_Gadgets, requester->gadgets,
                                       WA_IDCMP, IDCMP_CLOSEWINDOW | IDCMP_REFRESHWINDOW | BUTTONIDCMP | STRINGIDCMP,
                                       WA_DragBar, TRUE,
                                       WA_DepthGadget, TRUE,
                                       WA_CloseGadget, TRUE,
                                       WA_Activate, TRUE,
                                       WA_SimpleRefresh, TRUE,
                                       WA_AutoAdjust, TRUE,
                                       TAG_DONE);
    if (requester->window == NULL)
    {
        return FALSE;
    }
    GT_RefreshWindow(requester->window, NULL);
    ScreenToFront(screen);
    if (requester->entry != NULL)
    {
        (void)ActivateGadget(requester->entry, requester->window, NULL);
    }

    return TRUE;
}

/**
 * requester_open() - Put a requester on the default public screen.
 * @requester: the requester, not open
 * @ask: what it asks; the texts are copied
 *
 * Return: FALSE when it could not be opened; nothing is left behind then.
 */
BOOL requester_open(struct AskWindow *requester, const struct RequesterAsk *ask)
{
    struct Screen *screen = LockPubScreen(NULL);
    struct Layout layout;
    BOOL opened = FALSE;

    memset(requester, 0, sizeof(*requester));
    memset(&layout, 0, sizeof(layout));
    if (screen == NULL)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < REQUESTER_LINES; index++)
    {
        (void)words_append(requester->lines[index], REQUESTER_LINE_SIZE, ask->lines[index] != NULL ? ask->lines[index] : "");
    }
    requester->visual = GetVisualInfo(screen, TAG_DONE);
    if (requester->visual != NULL)
    {
        layout_measure(&layout, screen, requester, ask);
        opened = (BOOL)(add_gadgets(requester, &layout, ask) && open_window(requester, &layout, screen));
    }
    UnlockPubScreen(NULL, screen);
    if (!opened)
    {
        requester_close(requester);
    }

    return opened;
}

/**
 * requester_close() - Take a requester off the screen and free what it holds.
 * @requester: the requester; may be closed already
 */
void requester_close(struct AskWindow *requester)
{
    if (requester->window != NULL)
    {
        CloseWindow(requester->window);
    }
    if (requester->gadgets != NULL)
    {
        FreeGadgets(requester->gadgets);
    }
    if (requester->visual != NULL)
    {
        FreeVisualInfo(requester->visual);
    }
    memset(requester, 0, sizeof(*requester));
}

/**
 * requester_signals() - The signals that say a requester has something to take.
 * @requester: the requester
 *
 * Return: the signal mask, 0 when it is not open.
 */
ULONG requester_signals(const struct AskWindow *requester)
{
    return requester->window != NULL ? 1UL << requester->window->UserPort->mp_SigBit : 0;
}

/**
 * requester_message() - What one message of a requester's window means.
 * @requester: the requester
 * @class: the message's class
 * @code: its code
 * @gadget: the gadget of a gadget's message
 *
 * Return: an enum RequesterAnswer.
 */
static UBYTE requester_message(struct AskWindow *requester, ULONG class, UWORD code, const struct Gadget *gadget)
{
    switch (class)
    {
    case IDCMP_CLOSEWINDOW:
        return REQUESTER_REFUSE;
    case IDCMP_REFRESHWINDOW:
        GT_BeginRefresh(requester->window);
        GT_EndRefresh(requester->window, TRUE);
        return REQUESTER_NOTHING;
    case IDCMP_GADGETUP:
        if (gadget->GadgetID == GADGET_REFUSE)
        {
            return REQUESTER_REFUSE;
        }
        if (gadget->GadgetID == GADGET_ACCEPT || (gadget->GadgetID == GADGET_ENTRY && code != CODE_TAB))
        {
            return REQUESTER_ACCEPT;
        }
        return REQUESTER_NOTHING;
    default:
        return REQUESTER_NOTHING;
    }
}

/**
 * requester_take() - Take what the user did with a requester.
 * @requester: the requester, open
 *
 * The messages of its window are taken up to the first that is an answer;
 * a caller that leaves the requester open calls again until there is
 * nothing.
 *
 * Return: an enum RequesterAnswer.
 */
UBYTE requester_take(struct AskWindow *requester)
{
    struct IntuiMessage *message;
    UBYTE answer = REQUESTER_NOTHING;

    while (answer == REQUESTER_NOTHING && (message = GT_GetIMsg(requester->window->UserPort)) != NULL)
    {
        answer = requester_message(requester, message->Class, message->Code, (const struct Gadget *)message->IAddress);
        GT_ReplyIMsg(message);
    }

    return answer;
}

/**
 * requester_typed() - What the user typed into a requester.
 * @requester: the requester, open
 *
 * Return: the text, valid until the requester closes; "" for a requester without a place to type.
 */
const char *requester_typed(const struct AskWindow *requester)
{
    if (requester->entry == NULL)
    {
        return "";
    }

    return (const char *)((const struct StringInfo *)requester->entry->SpecialInfo)->Buffer;
}

/**
 * requester_beep() - Tell the user that what was typed is not usable.
 * @requester: the requester, open
 */
void requester_beep(const struct AskWindow *requester)
{
    DisplayBeep(requester->window->WScreen);
    if (requester->entry != NULL)
    {
        (void)ActivateGadget(requester->entry, requester->window, NULL);
    }
}
