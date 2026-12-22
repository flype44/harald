/* SPDX-License-Identifier: MPL-2.0 */
/*
 * glyph.c - the pictures on HaraldAudioCX's buttons for the player: the
 * piece before, play or pause, the next piece, mute. A small MUI class.
 *
 * MUI 3.8 has pictures for a tape deck (play, pause, stop, record) and
 * none to skip a piece or to mute, so the four are drawn here. A glyph is
 * a button: MUI's button frame and background, pressed like any other,
 * ghosted by MUI when it is disabled. Its picture is drawn with the text
 * pen, so it follows the user's colours.
 *
 * Decided here:
 *
 * - A picture is GLYPH_COLUMNS by GLYPH_ROWS dots, written below as rows
 *   of '#' and '.'. It is drawn in the middle of the button, every dot as
 *   many pixels as fit whole, at least one: a button that is made larger
 *   gets a larger picture, never a blurred one.
 * - The least a glyph takes is the picture at one pixel a dot, and the
 *   font's height, so that it is as high as a button with a text.
 */

#include <clib/alib_protos.h>
#include <graphics/rastport.h>
#include <intuition/classes.h>
#include <intuition/classusr.h>
#include <intuition/screens.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/utility.h>

#include "audiocx/glyph.h"
#include "audiocx/mui.h"

#define GLYPH_COLUMNS 13                /* dots across a picture */
#define GLYPH_ROWS 9                    /* dots down a picture */
#define GLYPH_DOT '#'                   /* a dot that is drawn */
#define GLYPH_ATTRIBUTE_KIND 0xFECF0001u /* our own tag at creation: the enum GlyphKind */

/* What an object of the class keeps. */
struct GlyphData
{
    UBYTE kind; /* which picture: an enum GlyphKind */
};

static const char *const pictures[GLYPH_KINDS][GLYPH_ROWS] = {
    {
        "##.....#....#",
        "##....##...##",
        "##...###..###",
        "##..####.####",
        "##.##########",
        "##..####.####",
        "##...###..###",
        "##....##...##",
        "##.....#....#",
    },
    {
        "#......##..##",
        "##.....##..##",
        "###....##..##",
        "####...##..##",
        "#####..##..##",
        "####...##..##",
        "###....##..##",
        "##.....##..##",
        "#......##..##",
    },
    {
        "#....#.....##",
        "##...##....##",
        "###..###...##",
        "####.####..##",
        "##########.##",
        "####.####..##",
        "###..###...##",
        "##...##....##",
        "#....#.....##",
    },
    {
        ".....#.......",
        "....##.......",
        "...###..#...#",
        "######...#.#.",
        "######....#..",
        "######...#.#.",
        "...###..#...#",
        "....##.......",
        ".....#.......",
    },
};

static struct MUI_CustomClass *glyphClass;

/**
 * glyph_made() - A glyph is made: keep which picture it shows.
 * @class: the class
 * @object: the class's object for the call
 * @message: the creation's tags
 *
 * Return: the new object, 0 when it could not be made.
 */
static ULONG glyph_made(struct IClass *class, Object *object, struct opSet *message)
{
    Object *made = (Object *)DoSuperMethodA(class, object, (Msg)message);

    if (made != NULL)
    {
        struct GlyphData *data = INST_DATA(class, made);
        ULONG kind = GetTagData(GLYPH_ATTRIBUTE_KIND, 0, message->ops_AttrList);

        data->kind = (UBYTE)(kind < GLYPH_KINDS ? kind : 0);
    }

    return (ULONG)made;
}

/**
 * glyph_sizes() - Say how much room a glyph takes: its picture at least, and any width.
 * @class: the class
 * @object: the glyph
 * @message: where the sizes go, after the frame's
 *
 * Return: 0.
 */
static ULONG glyph_sizes(struct IClass *class, Object *object, struct MUIP_AskMinMax *message)
{
    WORD height = (WORD)(_font(object)->tf_YSize > GLYPH_ROWS ? _font(object)->tf_YSize : GLYPH_ROWS);

    (void)DoSuperMethodA(class, object, (Msg)message);
    message->MinMaxInfo->MinWidth = (WORD)(message->MinMaxInfo->MinWidth + GLYPH_COLUMNS);
    message->MinMaxInfo->DefWidth = (WORD)(message->MinMaxInfo->DefWidth + GLYPH_COLUMNS);
    message->MinMaxInfo->MaxWidth = MUI_MAXMAX;
    message->MinMaxInfo->MinHeight = (WORD)(message->MinMaxInfo->MinHeight + height);
    message->MinMaxInfo->DefHeight = (WORD)(message->MinMaxInfo->DefHeight + height);
    message->MinMaxInfo->MaxHeight = (WORD)(message->MinMaxInfo->MaxHeight + height);

    return 0;
}

/**
 * glyph_row() - Draw one row of a picture: every run of dots as one rectangle.
 * @port: where to draw, its pen set
 * @row: the row, GLYPH_COLUMNS characters
 * @left: the left edge of the picture
 * @top: the top edge of the row
 * @dot: pixels a dot
 */
static void glyph_row(struct RastPort *port, const char *row, LONG left, LONG top, LONG dot)
{
    LONG column = 0;

    while (column < GLYPH_COLUMNS)
    {
        LONG first = column;

        while (column < GLYPH_COLUMNS && row[column] == GLYPH_DOT)
        {
            column++;
        }
        if (column > first)
        {
            RectFill(port, left + first * dot, top, left + column * dot - 1, top + dot - 1);
        }
        else
        {
            column++;
        }
    }
}

/**
 * glyph_drawn() - Draw a glyph: MUI's frame and background, then the picture in the middle.
 * @class: the class
 * @object: the glyph
 * @message: what is to be drawn
 *
 * Return: 0.
 */
static ULONG glyph_drawn(struct IClass *class, Object *object, struct MUIP_Draw *message)
{
    const struct GlyphData *data = INST_DATA(class, object);
    LONG across = _mwidth(object) / GLYPH_COLUMNS;
    LONG down = _mheight(object) / GLYPH_ROWS;
    LONG dot = across < down ? across : down;

    (void)DoSuperMethodA(class, object, (Msg)message);
    if ((message->flags & MADF_DRAWOBJECT) == 0 || dot < 1)
    {
        return 0;
    }

    LONG left = _mleft(object) + (_mwidth(object) - GLYPH_COLUMNS * dot) / 2;
    LONG top = _mtop(object) + (_mheight(object) - GLYPH_ROWS * dot) / 2;

    SetAPen(_rp(object), _dri(object)->dri_Pens[TEXTPEN]);
    SetDrMd(_rp(object), JAM1);
    for (LONG row = 0; row < GLYPH_ROWS; row++)
    {
        glyph_row(_rp(object), pictures[data->kind][row], left, top + row * dot, dot);
    }

    return 0;
}

/**
 * glyph_dispatch() - The class's dispatcher: what a glyph does itself, the rest is the area's.
 * @class: the class
 * @object: the object
 * @message: the method
 *
 * Return: what the method returns.
 */
static ULONG glyph_dispatch(struct IClass *class asm("a0"), Object *object asm("a2"), Msg message asm("a1"))
{
    switch (message->MethodID)
    {
    case OM_NEW:
        return glyph_made(class, object, (struct opSet *)message);
    case MUIM_AskMinMax:
        return glyph_sizes(class, object, (struct MUIP_AskMinMax *)message);
    case MUIM_Draw:
        return glyph_drawn(class, object, (struct MUIP_Draw *)message);
    default:
        return DoSuperMethodA(class, object, message);
    }
}

/**
 * glyph_open() - Make the class.
 *
 * Return: FALSE when MUI could not make it.
 */
BOOL glyph_open(void)
{
    glyphClass = MUI_CreateCustomClass(NULL, (STRPTR)MUIC_Area, NULL, sizeof(struct GlyphData),
                                       (APTR)glyph_dispatch);

    return (BOOL)(glyphClass != NULL);
}

/**
 * glyph_close() - End the class; every glyph must be disposed of by then.
 */
void glyph_close(void)
{
    if (glyphClass != NULL)
    {
        (void)MUI_DeleteCustomClass(glyphClass);
        glyphClass = NULL;
    }
}

/**
 * glyph_new() - Make a button with a picture; it cannot be pressed until it is enabled.
 * @kind: an enum GlyphKind
 * @help: its help bubble
 *
 * Return: the button, NULL without the class or without memory.
 */
Object *glyph_new(UBYTE kind, const char *help)
{
    struct TagItem tags[] = {
        {GLYPH_ATTRIBUTE_KIND, kind},
        {MUIA_Frame, MUIV_Frame_Button},
        {MUIA_Background, MUII_ButtonBack},
        {MUIA_InputMode, MUIV_InputMode_RelVerify},
        {MUIA_ShortHelp, (ULONG)help},
        {MUIA_Disabled, TRUE},
        {MUIA_CycleChain, 1},
        {TAG_DONE, 0},
    };

    return glyphClass != NULL ? NewObjectA(glyphClass->mcc_Class, NULL, tags) : NULL;
}
