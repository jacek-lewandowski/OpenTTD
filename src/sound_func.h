/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file sound_func.h Functions related to sound. */

#ifndef SOUND_FUNC_H
#define SOUND_FUNC_H

#include "core/geometry_type.hpp"
#include "sound_type.h"
#include "vehicle_type.h"
#include "tile_type.h"
#include "zoom_type.h"

void ChangeSoundSet(int index);

/** How a viewport hears a sound made on the map. */
struct SoundHearing {
	float panning; ///< Between the left speaker, 0, and the right one, 1.
	ZoomLevel zoom; ///< Zoom of the viewport, which sets the volume.
};

std::optional<SoundHearing> HearMapSound(const Rect &area, int ground_z);
void SndPlayTileFx(SoundID sound, TileIndex tile);
void SndPlayVehicleFx(SoundID sound, const Vehicle *v);
void SndPlayFx(SoundID sound);
void SndCopyToPool();

void SndClickBeep();
void SndConfirmBeep();

#endif /* SOUND_FUNC_H */
