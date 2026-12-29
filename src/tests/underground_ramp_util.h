/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_ramp_util.h Slopes for the mouth of a ramp. */

#ifndef UNDERGROUND_RAMP_UTIL_H
#define UNDERGROUND_RAMP_UTIL_H

#include "../command_func.h"
#include "../tile_map.h"
#include "../underground/underground_cmd.h"
#include "../underground/ramp_mouth_map.h"
#include "underground_test_util.h"

/** A ramp to try: its mouth, the way it descends and the height of the ground at the mouth. */
struct TestRamp {
	TileIndex mouth;
	DiagDirection down;
	uint height;

	TileIndex Tile(uint i) const { return this->mouth + static_cast<int>(i) * TileOffsByDiagDir(this->down); }
};

/** The mouth for a direction, with room on a 64x64 map for a ramp of 54 tiles. */
inline TestRamp MakeTestRamp(DiagDirection down, uint height)
{
	switch (down) {
		case DiagDirection::NE: return {TileXY(58, 32), down, height};
		case DiagDirection::SW: return {TileXY(4, 32), down, height};
		case DiagDirection::NW: return {TileXY(32, 58), down, height};
		default: return {TileXY(32, 4), down, height};
	}
}

/** Raise the two corners of a tile on the side of a direction, which makes the slope a tunnel could start on. */
inline void RaiseEdge(TileIndex tile, DiagDirection side, uint height)
{
	const uint x = TileX(tile);
	const uint y = TileY(tile);
	switch (side) {
		case DiagDirection::NE: SetTileHeight(TileXY(x, y), height); SetTileHeight(TileXY(x, y + 1), height); break;
		case DiagDirection::SW: SetTileHeight(TileXY(x + 1, y), height); SetTileHeight(TileXY(x + 1, y + 1), height); break;
		case DiagDirection::NW: SetTileHeight(TileXY(x, y), height); SetTileHeight(TileXY(x + 1, y), height); break;
		default: SetTileHeight(TileXY(x, y + 1), height); SetTileHeight(TileXY(x + 1, y + 1), height); break;
	}
}

/** A plateau at the ramp's height, with the hill its mouth leads into. */
inline void ShapeHill(const TestRamp &ramp)
{
	for (TileIndex tile : Map::Iterate()) SetTileHeight(tile, ramp.height);
	RaiseEdge(ramp.mouth, ramp.down, ramp.height + 1);
}

inline CommandCost BuildTestRamp(const TestRamp &ramp, DoCommandFlags flags = DoCommandFlag::Execute, RailType railtype = RAILTYPE_RAIL)
{
	return Command<Commands::BuildRamp>::Do(flags, ramp.mouth, ramp.down, TransportType::Rail, railtype, INVALID_ROADTYPE);
}

inline const UndergroundPiece *PieceAt(TileIndex tile)
{
	return GetUndergroundPiece({MapLevel::Underground, tile});
}

#endif /* UNDERGROUND_RAMP_UTIL_H */
