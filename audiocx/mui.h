/* SPDX-License-Identifier: MPL-2.0 */
/*
 * mui.h - MUI as HaraldAudioCX uses it: the Prefs program's rules
 * (prefs/mui.h), and Lamp.mcc's attributes.
 *
 * Lamp.mcc's header defines LampObject with the SDK's MUI_NewObject(),
 * which prefs/mui.h poisons: it must come first. LampObject is never
 * used; gui.c makes its lamp with MUI_NewObjectA() like everything else.
 */

#ifndef HARALD_AUDIOCX_MUI_H
#define HARALD_AUDIOCX_MUI_H

#include <mui/Lamp_mcc.h>

#include "prefs/mui.h"

#endif /* HARALD_AUDIOCX_MUI_H */
