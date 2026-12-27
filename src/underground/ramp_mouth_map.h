/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file ramp_mouth_map.h Map accessors for the mouth of a ramp, and for what it shares with a tunnel mouth. */

#ifndef RAMP_MOUTH_MAP_H
#define RAMP_MOUTH_MAP_H

#include "../tunnelbridge_map.h"

/*
 * The mouth is a tile of its own: m5 bits 0..1 hold the way the ramp descends, m7 bit 5 snow or desert as for a tunnel,
 * m1 no owner. Owner, rail type and everything else are in the ramp piece below it.
 */

/** Make the mouth of a ramp; the height of the tile stays. */
/* READ OUTSIDE: the releases on the other players' computers read these bits from the map chunks of a save. */
inline void MakeRampMouth(Tile t, DiagDirection down)
{
	SetTileType(t, TileType::RampMouth);
	t.m1() = 0;
	SetTileOwner(t, OWNER_NONE);
	t.m2() = 0;
	t.m3() = 0;
	t.m4() = 0;
	t.m5() = to_underlying(down);
	t.m6() = 0;
	t.m7() = 0;
	t.m8() = 0;
}

inline bool IsRampMouthTile(Tile t)
{
	return IsTileType(t, TileType::RampMouth);
}

/** The way the ramp of a mouth descends, which is the way into the hill. */
inline DiagDirection GetRampMouthDirection(Tile t)
{
	assert(IsRampMouthTile(t));
	return static_cast<DiagDirection>(GB(t.m5(), 0, 2));
}

inline bool HasRampMouthSnowOrDesert(Tile t)
{
	assert(IsRampMouthTile(t));
	return HasBit(t.m7(), 5);
}

inline void SetRampMouthSnowOrDesert(Tile t, bool snow_or_desert)
{
	assert(IsRampMouthTile(t));
	AssignBit(t.m7(), 5, snow_or_desert);
}

/** Whether the tile is a way underground that looks like a tunnel mouth: of a tunnel or of a ramp. */
inline bool IsPortalTile(Tile t)
{
	return IsTunnelTile(t) || IsRampMouthTile(t);
}

/** The way into the hill at a portal tile. */
inline DiagDirection GetPortalDirection(Tile t)
{
	return IsRampMouthTile(t) ? GetRampMouthDirection(t) : GetTunnelBridgeDirection(t);
}

#endif /* RAMP_MOUTH_MAP_H */
