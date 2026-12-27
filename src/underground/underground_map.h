/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_map.h The underground pieces, kept by location in a fixed order, only where something is built. */

#ifndef UNDERGROUND_MAP_H
#define UNDERGROUND_MAP_H

#include "underground_type.h"
#include "../map_func.h"
#include "../tile_map.h"

/** Whether something may be built below a tile: a tile of the map, not on the two edges whose north corner lies outside it. */
inline bool IsUndergroundCoordinate(TileIndex tile)
{
	return IsValidTile(tile) && TileX(tile) > 0 && TileY(tile) > 0;
}

const UndergroundPiece *GetUndergroundPiece(MapLocation loc);
UndergroundPiece &MakeUndergroundPiece(MapLocation loc);
void RemoveUndergroundPiece(MapLocation loc);
const std::map<MapLocation, UndergroundPiece> &GetUndergroundPieces();
void ResetUnderground();
bool IsUndergroundRecordSound(MapLocation loc, const UndergroundPiece &piece);
bool IsUndergroundPieceSound(MapLevel level, const UndergroundPiece &piece);
bool IsUndergroundPieceSupported(MapLevel level, const UndergroundPiece &piece);
bool IsUndergroundSupported();
bool AreVehiclesOnTheirLevel();
bool AreUndergroundRoadTypesInPlace();
uint8_t GetSignalBits(Track track, TrackdirBits trackdirs);
void ConvertUndergroundRailTypes(std::span<const RailType> conversion_map);
void ConvertUndergroundRoadTypes(std::span<const RoadType> conversion_map);

#endif /* UNDERGROUND_MAP_H */
