/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_company.h What companies own underground. */

#ifndef UNDERGROUND_COMPANY_H
#define UNDERGROUND_COMPANY_H

#include "underground_map.h"
#include "../pathfinder/yapf/yapf_cache.h"

void CountUndergroundPiece(const UndergroundPiece &piece, int sign);
void CountUndergroundInfrastructure();
void ChangeUndergroundOwner(Owner old_owner, Owner new_owner);
void AddUndergroundSignalsToBuffer(Owner owner);

/**
 * The one way a command changes a piece: what its owners are charged for follows, and a piece with nothing left in it
 * goes away, and the route searches forget what they kept where its rail changed. Writing a piece in another way leaves
 * the company's counts wrong until the game is loaded again, and a change of rail unseen by the searches.
 * @param loc Location below the surface.
 * @param change What to do to the piece, which is empty where nothing was built.
 */
template <typename Change>
void ChangeUndergroundPiece(MapLocation loc, Change change)
{
	UndergroundPiece &piece = MakeUndergroundPiece(loc);
	const UndergroundRail before = piece.rail;
	const std::pair station_before{piece.kind, piece.station};
	CountUndergroundPiece(piece, -1);
	change(piece);
	CountUndergroundPiece(piece, 1);
	/* A search on the surface keeps whether track of an owner goes on below a mouth, so this covers both searches. */
	if (piece.rail != before || std::pair{piece.kind, piece.station} != station_before) YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);

	/* Not a comparison with an empty piece: a loaded record may hold a type or owner of a part it does not have. */
	const bool empty = piece.kind == UndergroundKind::Plain && piece.station == StationID::Invalid() && piece.rail.tracks.None() &&
			std::ranges::all_of(piece.road, [](const UndergroundRoad &road) { return road.bits.None(); });
	if (empty) RemoveUndergroundPiece(loc);
}

#endif /* UNDERGROUND_COMPANY_H */
