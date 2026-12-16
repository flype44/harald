/* SPDX-License-Identifier: MPL-2.0 */
/*
 * mui.h - MUI as the Prefs program uses it.
 *
 * The program is compiled against the MUI 5 SDK and uses what MUI 3.8
 * (muimaster.library 19) has, so it runs on any MUI since. The SDK's
 * inline MUI_NewObject() takes the address of its first tag and expects
 * the others behind it, which an optimising compiler does not keep: it
 * must not be used. gui.c makes its objects with a function of its own
 * that hands MUI_NewObjectA() the argument list.
 */

#ifndef HARALD_PREFS_MUI_H
#define HARALD_PREFS_MUI_H

#include <proto/muimaster.h>
#include <libraries/mui.h>

#pragma GCC poison MUI_NewObject

#define MUI_VERSION_OLDEST 19 /* muimaster.library of MUI 3.8 */

#endif /* HARALD_PREFS_MUI_H */
