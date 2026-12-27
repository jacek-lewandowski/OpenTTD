/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_view.h What a viewport of the underground level looks like and where its things lie. */

#ifndef UNDERGROUND_VIEW_H
#define UNDERGROUND_VIEW_H

#include "../gfx_type.h"
#include "../station_type.h"
#include "../tile_cmd.h"
#include "../window_gui.h"
#include "underground_type.h"


/* The only pair by which a viewport goes from the map to the screen and back. */
Point MapToViewport(const Viewport &vp, int x, int y, int z);
Point ViewportToMap(const Viewport &vp, int virtual_x, int virtual_y, bool clamp_to_map);

int LevelDrop(MapLevel level, int ground_z);
Point ScrollPositionForLevel(const ViewportData &vp, MapLevel level);
void SetViewportLevel(Window *w, MapLevel level);
bool ShowFollowedLevel(Window *w, MapLevel level);
void CopyViewportLevel(const Viewport &from, Viewport &to);

bool IsStationShownAt(MapLevel view, TileIndex tile, StationID station);

void DrawFlatMapTile(TileInfo *ti);
void DrawShapeTile(const TileInfo *ti);
bool IsPlainGround(SpriteID image);
void DrawUndergroundTile(const TileInfo *ti);

#endif /* UNDERGROUND_VIEW_H */
