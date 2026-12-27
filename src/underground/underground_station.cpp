/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_station.cpp Rail stations with platforms underground. */

#include "../stdafx.h"
#include "underground_station.h"
#include "underground_map.h"
#include "../station_base.h"
#include "../station_func.h"
#include "../viewport_func.h"

#include "../safeguards.h"

/**
 * Derive the area of a station's platforms underground from the pieces.
 * @param st The station.
 */
static void UpdateUndergroundPlatforms(Station *st)
{
	st->underground_platforms.Clear();
	for (const auto &[location, piece] : GetUndergroundPieces()) {
		if (piece.kind == UndergroundKind::Platform && piece.station == st->index) st->underground_platforms.Add(location.tile);
	}
}

/**
 * Bring a station up to date after platforms of it underground were built or removed, as the surface commands do for
 * the parts above. Whoever adds the first platform has added the train facility before.
 * @param st The station.
 * @param adding \c true after building, \c false after removing.
 */
void UpdateUndergroundStation(Station *st, bool adding)
{
	UpdateUndergroundPlatforms(st);
	if (adding) {
		st->spread.Add(st->underground_platforms);
		st->MarkTilesDirty(false);
		st->AfterStationTileSetChange(true, StationType::Rail);
		return;
	}

	UpdateStationAfterRailRemoval(st);
	st->MarkTilesDirty(false);
	MarkCatchmentTilesDirty();
	st->RecomputeCatchment();
}

/**
 * Derive what stations keep of their platforms underground after loading. The savegame holds the pieces only, so the
 * spread built from the map tiles does not have them either.
 */
void RebuildUndergroundStationAreas()
{
	for (const auto &[location, piece] : GetUndergroundPieces()) {
		if (piece.kind != UndergroundKind::Platform) continue;
		Station *st = Station::Get(piece.station);
		st->underground_platforms.Add(location.tile);
		st->spread.Add(location.tile);
	}
}

/**
 * Whether each platform underground belongs to a rail station of its own company.
 * @return \c false if the savegame is damaged.
 */
bool AreUndergroundStationsSound()
{
	return std::ranges::all_of(GetUndergroundPieces(), [](const auto &entry) {
		const UndergroundPiece &piece = entry.second;
		if (piece.kind != UndergroundKind::Platform) return true;
		const Station *st = Station::GetIfValid(piece.station);
		return st != nullptr && st->owner == piece.rail.owner && st->facilities.Test(StationFacility::Train);
	});
}

/**
 * Add the stations with a platform underground in an area, seen from above, for ForAllStationsAroundTiles.
 * @param ta The area.
 * @param[in,out] stations The stations.
 */
void AddUndergroundStationsAround(const TileArea &ta, FlatSet<StationID> &stations)
{
	const auto &pieces = GetUndergroundPieces();
	if (pieces.empty()) return;

	/* The pieces are ordered by their tile, so each row of the area is one stretch of them. */
	for (uint y = TileY(ta.tile); y < TileY(ta.tile) + ta.h; y++) {
		const TileIndex last = TileXY(TileX(ta.tile) + ta.w - 1, y);
		for (auto it = pieces.lower_bound({MapLevel::Underground, TileXY(TileX(ta.tile), y)});
				it != pieces.end() && it->first.level == MapLevel::Underground && it->first.tile <= last; ++it) {
			if (it->second.kind == UndergroundKind::Platform) stations.insert(it->second.station);
		}
	}
}

/**
 * The levels a station has parts on.
 * @return None for a station that is gone and only keeps its sign.
 */
MapLevels Station::GetPartLevels() const
{
	MapLevels levels;
	if (!this->train_station.IsEmpty() || this->bus_stops != nullptr || this->truck_stops != nullptr ||
			!this->ship_station.IsEmpty() || !this->airport.IsEmpty()) {
		levels.Set(MapLevel::Surface);
	}
	if (!this->underground_platforms.IsEmpty()) levels.Set(MapLevel::Underground);
	return levels;
}
