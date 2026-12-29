/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_station_util.h A small game with a town, and the stations of it, for tests of platforms underground. */

#ifndef UNDERGROUND_STATION_UTIL_H
#define UNDERGROUND_STATION_UTIL_H

#include "underground_train_util.h"

#include "../newgrf_station.h"
#include "../openttd.h"
#include "../road_map.h"
#include "../station_base.h"
#include "../station_cmd.h"
#include "../station_kdtree.h"
#include "../station_map.h"
#include "../table/strings.h"
#include "../underground/underground_cmd.h"
#include "../town.h"
#include "../underground/underground_company.h"
#include "../underground/underground_station.h"

static constexpr DoCommandFlags STATION_EXECUTE{DoCommandFlag::Execute};

inline MapLocation Below(uint x, uint y)
{
	return {MapLevel::Underground, TileXY(x, y)};
}

/** A tile area as numbers: x and y of its first tile, width and height. */
using AreaNumbers = std::array<uint, 4>;

inline AreaNumbers Of(const TileArea &area)
{
	REQUIRE_FALSE(area.IsEmpty());
	return {TileX(area.tile), TileY(area.tile), area.w, area.h};
}

/** A game with a town, on a map of 64 by 64. */
struct StationGame : TrainGame {
	AutoRestoreBackup<bool> catchment{_settings_game.station.modified_catchment, true};

	StationGame() : TrainGame(64)
	{
		NewTown(TileXY(50, 50), "Borowice");
	}
};

/** Platforms of one track between two tiles of a straight line, built by the player's command. */
inline StationID Platforms(TileIndex first, TileIndex last, StationID join = StationID::Invalid(), bool adjacent = false, RailType railtype = RAILTYPE_RAIL)
{
	const Axis axis = TileY(first) == TileY(last) ? Axis::X : Axis::Y;
	const TileIndex north = std::min(first, last);
	const uint8_t length = static_cast<uint8_t>(DistanceManhattan(first, last) + 1);
	const CommandCost cost = Command<Commands::BuildUndergroundRailStation>::Do(STATION_EXECUTE, north, railtype, axis, 1, length, join, adjacent);
	INFO(cost.GetErrorMessage().base());
	REQUIRE(cost.Succeeded());
	return GetRailStationAt({MapLevel::Underground, first});
}

/** A station with no part yet, as a building command makes one. */
inline Station *NewStation(TileIndex tile)
{
	REQUIRE(Station::CanAllocateItem());
	Station *st = Station::Create(tile);
	_station_kdtree.Insert(st->index);
	st->town = ClosestTownFromTile(tile, UINT_MAX);
	st->string_id = STR_SV_STNAME;
	st->owner = _current_company;
	return st;
}

inline void WritePlatform(MapLocation at, StationID station, Track track, RailType railtype = RAILTYPE_RAIL)
{
	ChangeUndergroundPiece(at, [&](UndergroundPiece &piece) {
		piece.kind = UndergroundKind::Platform;
		piece.rail = {track, railtype, _current_company};
		piece.station = station;
	});
}

/** Platforms of one track along x, written as a building command adds them to a station. */
inline void AddPlatforms(Station *st, uint x, uint y, uint length)
{
	for (uint i = 0; i < length; i++) WritePlatform(Below(x + i, y), st->index, Track::X);
	st->AddFacility(StationFacility::Train, TileXY(x, y));
	UpdateUndergroundStation(st, true);
}

inline void RemovePlatforms(Station *st, uint x, uint y, uint length)
{
	for (uint i = 0; i < length; i++) {
		ChangeUndergroundPiece(Below(x + i, y), [](UndergroundPiece &piece) { piece = {}; });
	}
	UpdateUndergroundStation(st, false);
}

inline Station *BuildSurfaceRail(uint x, uint y, uint length, StationID join)
{
	const CommandCost cost = Command<Commands::BuildRailStation>::Do(STATION_EXECUTE, TileXY(x, y), RAILTYPE_RAIL, Axis::X, 1, length, STAT_CLASS_DFLT, 0, join, true);
	INFO(cost.GetErrorMessage().base());
	REQUIRE(cost.Succeeded());
	return Station::GetByTile(TileXY(x, y));
}

inline CommandCost BuildBusStop(uint x, uint y, StationID join, DoCommandFlags flags = STATION_EXECUTE, bool adjacent = true)
{
	return Command<Commands::BuildRoadStop>::Do(flags, TileXY(x, y), 1, 1, RoadStopType::Bus, true, DiagDirection::NE,
			ROADTYPE_ROAD, ROADSTOP_CLASS_DFLT, 0, join, adjacent);
}

#endif /* UNDERGROUND_STATION_UTIL_H */
