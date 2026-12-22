/* SPDX-License-Identifier: MPL-2.0 */
/*
 * view.c - a volume and a signal level in percent (audiocx/view.h).
 */

#include "audiocx/view.h"

#define LEVEL_STRONG 3u /* enum HaraldSignal's best level */

/**
 * view_signal_percent() - How far a signal's bar goes for a level.
 * @level: the level, an enum HaraldSignal
 *
 * Return: a third of the bar a level, the whole bar for the best and above.
 */
ULONG view_signal_percent(ULONG level)
{
    return level < LEVEL_STRONG ? level * VIEW_PERCENT / LEVEL_STRONG : VIEW_PERCENT;
}

/**
 * view_volume_percent() - A sink's volume in percent.
 * @volume: the volume, 0 to VIEW_VOLUME_MAX; anything above counts as the loudest
 *
 * Return: the percentage, rounded to the nearest.
 */
ULONG view_volume_percent(ULONG volume)
{
    ULONG level = volume < VIEW_VOLUME_MAX ? volume : VIEW_VOLUME_MAX;

    return (level * VIEW_PERCENT + VIEW_VOLUME_MAX / 2u) / VIEW_VOLUME_MAX;
}

/**
 * view_volume_from_percent() - The sink's volume for a percentage.
 * @percent: the percentage; anything above a hundred counts as a hundred
 *
 * Return: the volume, rounded to the nearest: view_volume_percent() of it gives the percentage back.
 */
ULONG view_volume_from_percent(ULONG percent)
{
    ULONG part = percent < VIEW_PERCENT ? percent : VIEW_PERCENT;

    return (part * VIEW_VOLUME_MAX + VIEW_PERCENT / 2u) / VIEW_PERCENT;
}
