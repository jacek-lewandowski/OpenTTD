/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_net_util.h Rail networks with junctions on both levels, built with the game's commands.
 *
 * SW is the way of growing x and SE of growing y. Ground is flat at height 0, where a ramp is its mouth alone and the
 * tile behind it is on the plane.
 */

#ifndef UNDERGROUND_NET_UTIL_H
#define UNDERGROUND_NET_UTIL_H

#include "underground_train_util.h"
#include "../landscape_cmd.h"
#include "../order_cmd.h"
#include "../station_cmd.h"
#include "../station_map.h"
#include "../waypoint_cmd.h"

#include <map>

static constexpr DoCommandFlags NET_FLAGS{DoCommandFlag::Execute};

/** The track that joins two sides of a tile. */
inline Track TrackBetween(DiagDirection a, DiagDirection b)
{
	for (Track track : {Track::X, Track::Y, Track::Upper, Track::Lower, Track::Left, Track::Right}) {
		const Trackdir trackdir = TrackToTrackdir(track);
		const DiagDirection exit = TrackdirToExitdir(trackdir);
		const DiagDirection back = TrackdirToExitdir(ReverseTrackdir(trackdir));
		if ((exit == a && back == b) || (exit == b && back == a)) return track;
	}
	FAIL("no track between " << to_underlying(a) << " and " << to_underlying(b));
	return Track::X;
}

/** The side of a tile that a neighbour in a straight line lies on. */
inline DiagDirection SideTowards(TileIndex from, TileIndex to)
{
	if (TileY(from) == TileY(to)) return TileX(to) > TileX(from) ? DiagDirection::SW : DiagDirection::NE;
	REQUIRE(TileX(from) == TileX(to));
	return TileY(to) > TileY(from) ? DiagDirection::SE : DiagDirection::NW;
}

inline void BuildNetTrack(MapLevel level, TileIndex tile, Track track, RailType railtype = RAILTYPE_RAIL)
{
	CAPTURE(to_underlying(level), TileX(tile), TileY(tile), to_underlying(track));
	const CommandCost cost = level == MapLevel::Surface ?
			Command<Commands::BuildRail>::Do(NET_FLAGS, tile, railtype, track, false) :
			Command<Commands::BuildUndergroundRail>::Do(NET_FLAGS, tile, railtype, track);
	REQUIRE(cost.Succeeded());
}

/**
 * Lay track along a path of straight stretches. The first and the last tile of the path get none: they are what the
 * path leads from and to, a depot, a mouth or the next tile of an existing line.
 */
inline void LayPath(MapLevel level, const std::vector<TileIndex> &corners, RailType railtype = RAILTYPE_RAIL)
{
	std::vector<TileIndex> tiles{corners.front()};
	for (size_t i = 1; i < corners.size(); i++) {
		const TileIndexDiff step = TileOffsByDiagDir(SideTowards(tiles.back(), corners[i]));
		while (tiles.back() != corners[i]) tiles.push_back(tiles.back() + step);
	}
	for (size_t i = 1; i + 1 < tiles.size(); i++) {
		BuildNetTrack(level, tiles[i], TrackBetween(SideTowards(tiles[i], tiles[i - 1]), SideTowards(tiles[i], tiles[i + 1])), railtype);
	}
}

/** A ramp at height 0: the mouth, with its hill, going down the way given. */
inline void LayMouth(TileIndex mouth, DiagDirection down, RailType railtype = RAILTYPE_RAIL)
{
	RaiseEdge(mouth, down, 1);
	REQUIRE(BuildTestRamp({mouth, down, 0}, NET_FLAGS, railtype).Succeeded());
}

inline void LayDepot(TileIndex tile, DiagDirection exit, RailType railtype = RAILTYPE_RAIL)
{
	REQUIRE(Command<Commands::BuildRailDepot>::Do(NET_FLAGS, tile, railtype, exit).Succeeded());
}

/** A station of one platform whose lowest tile is given; a town must exist. */
inline StationID LayStation(TileIndex tile, Axis axis, uint length = 2)
{
	const CommandCost cost = Command<Commands::BuildRailStation>::Do(NET_FLAGS, tile, RAILTYPE_RAIL, axis, 1, length, STAT_CLASS_DFLT, 0, StationID::Invalid(), false);
	INFO(cost.GetErrorMessage().base());
	REQUIRE(cost.Succeeded());
	return GetStationIndex(tile);
}

/** A signal on the track of a location, facing those who go along the trackdir, or both ways. */
inline void LayNetSignal(MapLevel level, TileIndex tile, Trackdir trackdir, SignalType type, bool two_way = false)
{
	const Track track = TrackdirToTrack(trackdir);
	const uint8_t sides = two_way ? SignalOnTrack(track) : SignalAlongTrackdir(trackdir);
	const CommandCost cost = level == MapLevel::Surface ?
			Command<Commands::BuildSignal>::Do(NET_FLAGS, tile, track, type, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, sides) :
			Command<Commands::BuildUndergroundSignal>::Do(NET_FLAGS, tile, track, type, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, sides);
	REQUIRE(cost.Succeeded());
	UpdateSignalsInBuffer();
}

/** Every location with rail, on either level. */
inline std::vector<MapLocation> AllRail()
{
	std::vector<MapLocation> places;
	for (TileIndex tile : Map::Iterate()) {
		if (GetRailTrackStatus(OnSurface(tile)).trackdirs.Any()) places.push_back(OnSurface(tile));
		if (GetRailTrackStatus({MapLevel::Underground, tile}).trackdirs.Any()) places.push_back({MapLevel::Underground, tile});
	}
	return places;
}

/** What is reserved and what the signals show, on both levels: all that a reservation changes. */
struct Held {
	std::map<MapLocation, TrackBits> tracks;
	std::map<std::pair<MapLocation, Trackdir>, SignalState> signals;

	bool operator==(const Held &other) const { return this->tracks == other.tracks && this->signals == other.signals; }
};

inline Held TakeHeld(const std::vector<MapLocation> &places)
{
	Held held;
	for (MapLocation at : places) {
		if (GetReservedTrackbits(at).Any()) held.tracks.emplace(at, GetReservedTrackbits(at));
		if (!HasSignalsAt(at)) continue;
		for (Trackdir td : GetRailTrackStatus(at).trackdirs) {
			if (HasSignalOnTrackdirAt(at, td)) held.signals.emplace(std::pair{at, td}, GetSignalStateAt(at, td));
		}
	}
	return held;
}

/** Make the reservations and signals what they were. */
inline void PutHeld(const Held &held, const std::vector<MapLocation> &places)
{
	for (MapLocation at : places) {
		const auto it = held.tracks.find(at);
		const TrackBits want = it == held.tracks.end() ? TrackBits{} : it->second;
		for (Track t : GetReservedTrackbits(at)) {
			if (!want.Test(t)) UnreserveRailTrack(at, t);
		}
		for (Track t : want) {
			if (!GetReservedTrackbits(at).Test(t)) REQUIRE(TryReserveRailTrack(at, t));
		}
	}
	for (const auto &[signal, state] : held.signals) SetSignalStateAt(signal.first, signal.second, state);
}

#endif /* UNDERGROUND_NET_UTIL_H */
