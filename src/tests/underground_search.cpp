/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_search.cpp The route search of trains over both levels. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_net_util.h"
#include "../pathfinder/yapf/yapf.h"
#include "../pathfinder/yapf/yapf_rail_levels.h"
#include "../waypoint_base.h"
#include "../pathfinder/follow_track.hpp"
#include "../pathfinder/yapf/yapf_cache.h"
#include "../pathfinder/yapf/yapf_costcache.hpp"
#include "../underground/underground_company.h"
#include "../underground/underground_map.h"
#include "../debug.h"
#include "../station_func.h"


#include <functional>
#include <random>
#include <set>
#ifdef UNIX
#	include <unistd.h>
#endif

#include "../safeguards.h"

namespace {

/** A random web of surface track on a square, with signals, and depots around it. */
struct RandomWeb {
	static constexpr uint FROM = 40;
	static constexpr uint SIDE = 14;

	std::vector<TileIndex> depots;
	std::vector<TileIndex> track;
	std::vector<StationID> stations;
	std::vector<StationID> waypoints;

	static TileIndex At(uint x, uint y) { return TileXY(FROM + x, FROM + y); }

	RandomWeb(std::mt19937 &random)
	{
		for (uint y = 0; y < SIDE; y++) {
			for (uint x = 0; x < SIDE; x++) {
				const TileIndex tile = At(x, y);
				/* A lattice of lines every third tile, with turns where they cross, and some track anywhere. */
				if (y % 3 == 0) BuildNetTrack(MapLevel::Surface, tile, Track::X);
				if (x % 3 == 2) BuildNetTrack(MapLevel::Surface, tile, Track::Y);
				for (Track t : {Track::Upper, Track::Lower, Track::Left, Track::Right}) {
					if (y % 3 == 0 && x % 3 == 2 && random() % 2 == 0) BuildNetTrack(MapLevel::Surface, tile, t);
				}
				if (y % 3 != 0 && x % 3 != 2 && random() % 8 == 0) BuildNetTrack(MapLevel::Surface, tile, random() % 2 == 0 ? Track::X : Track::Upper);
				if (IsPlainRailTile(tile)) this->track.push_back(tile);
			}
		}
		/* Stations and waypoints on the lines, between their crossings. */
		NewTown(TileXY(20, 20), "Borowice");
		for (uint i = 0; i < 2; i++) {
			const TileIndex platform = At(3 * i + 3, 3 * i + 3);
			this->stations.push_back(LayStation(platform, Axis::X));
			const TileIndex waypoint = At(9, 3 * i + 3);
			const CommandCost cost = Command<Commands::BuildRailWaypoint>::Do(NET_FLAGS, waypoint, Axis::X, 1, 1, STAT_CLASS_WAYP, 0, StationID::Invalid(), false);
			INFO(cost.GetErrorMessage().base() << " at " << TileX(waypoint) - FROM << "," << TileY(waypoint) - FROM);
			REQUIRE(cost.Succeeded());
			this->waypoints.push_back(GetStationIndex(waypoint));
		}
		std::erase_if(this->track, [](TileIndex tile) { return !IsPlainRailTile(tile); });
		/* Depots on the west side, their exits into the web. */
		for (uint y = 0; y < SIDE; y += 3) {
			const TileIndex tile = At(0, y) - TileDiffXY(1, 0);
			LayDepot(tile, DiagDirection::SW);
			this->depots.push_back(tile);
		}
		for (TileIndex tile : this->track) {
			if (random() % 5 != 0 || TracksOverlap(GetTrackBits(tile))) continue;
			const Track t = FindFirstTrack(GetTrackBits(tile));
			const SignalType type = static_cast<SignalType>(random() % to_underlying(SignalType::End));
			const Trackdir trackdir = random() % 2 == 0 ? TrackToTrackdir(t) : ReverseTrackdir(TrackToTrackdir(t));
			LayNetSignal(MapLevel::Surface, tile, trackdir, type, random() % 2 == 0);
		}
		/* Reserved track, which a path behind path signals pays to cross. */
		for (TileIndex tile : this->track) {
			if (random() % 6 == 0) TryReserveRailTrack(tile, FindFirstTrack(GetTrackBits(tile)));
		}
		for (TileIndex tile : this->track) {
			if (!HasSignals(tile)) continue;
			const Track t = FindFirstTrack(GetTrackBits(tile));
			for (Trackdir trackdir : {TrackToTrackdir(t), ReverseTrackdir(TrackToTrackdir(t))}) {
				if (HasSignalOnTrackdir(tile, trackdir)) SetSignalStateByTrackdir(tile, trackdir, random() % 3 == 0 ? SignalState::Red : SignalState::Green);
			}
		}
	}
};

/** Stand a train of one vehicle on a straight piece of surface track, or in a depot. */
void Stand(Train *train, TileIndex tile, DiagDirection heading)
{
	train->tile = tile;
	train->x_pos = TileX(tile) * TILE_SIZE + TILE_SIZE / 2;
	train->y_pos = TileY(tile) * TILE_SIZE + TILE_SIZE / 2;
	train->direction = DiagDirToDir(heading);
	train->track = IsRailDepotTile(tile) ? Track::Depot : DiagDirToDiagTrack(heading);
}

/** A straight piece of surface track, and a way along it, drawn from those given. */
std::pair<TileIndex, DiagDirection> AnyStraight(std::mt19937 &random, const std::vector<TileIndex> &tiles)
{
	for (;;) {
		const TileIndex tile = tiles[random() % tiles.size()];
		if (!IsPlainRailTile(tile)) continue;
		const TrackBits bits = GetTrackBits(tile);
		if (bits.Test(Track::X)) return {tile, random() % 2 == 0 ? DiagDirection::SW : DiagDirection::NE};
		if (bits.Test(Track::Y)) return {tile, random() % 2 == 0 ? DiagDirection::SE : DiagDirection::NW};
	}
}

/** What the two searches answered for one question, to compare. */
struct DepotAnswer {
	TileIndex tile;
	uint length;
	bool reverse;
	auto operator<=>(const DepotAnswer &) const = default;
};

DepotAnswer Answer(const FindDepotData &data) { return {data.tile, data.best_length, data.reverse}; }

/** The tile a train with an order for a station is told to head for: see Train::GetOrderStationLocation. */
TileIndex OrderTile(StationID station)
{
	const Station *st = Station::Get(station);
	return st->train_station.tile != INVALID_TILE ? st->train_station.tile : st->xy;
}

/** Platforms underground of one track along x, built by the player's command; a station of their own unless joined. */
StationID BuildBelow(TileIndex tile, uint8_t length, StationID join = StationID::Invalid(), uint8_t tracks = 1)
{
	const CommandCost cost = Command<Commands::BuildUndergroundRailStation>::Do(NET_FLAGS, tile, RAILTYPE_RAIL, Axis::X, tracks, length, join, join == StationID::Invalid());
	INFO(cost.GetErrorMessage().base());
	REQUIRE(cost.Succeeded());
	return GetRailStationAt({MapLevel::Underground, tile});
}

/** What a train in a depot right before a junction is asked about. */
struct Junction {
	TrainGame &game;
	Train *train = nullptr;
	TileIndex depot{};

	void Build(TileIndex at, uint coaches = 0)
	{
		this->depot = at;
		this->train = this->game.BuildTrain(at, STEAM_ENGINE, coaches);
	}

	/** The track the game's search takes at the tile in front of the depot. */
	Track Choose(bool *path_found = nullptr)
	{
		bool found = false;
		const DiagDirection exit = GetRailDepotDirection(this->depot);
		const TileIndex next = this->depot + TileOffsByDiagDir(exit);
		const Track track = YapfTrainChooseTrack(this->train, next, exit, TrackdirBitsToTrackBits(GetRailTrackStatus(OnSurface(next)).trackdirs & DiagdirReachesTrackdirs(exit)),
				found, false, nullptr, nullptr);
		if (path_found != nullptr) *path_found = found;
		return track;
	}

	/** The same from the search over both levels, asked directly. */
	Track ChooseLevels(bool *path_found = nullptr)
	{
		bool found = false;
		const Trackdir trackdir = YapfLevelsChooseRailTrack(this->train, found);
		REQUIRE(trackdir != Trackdir::Invalid);
		if (path_found != nullptr) *path_found = found;
		return TrackdirToTrack(trackdir);
	}

	void OrderStation(StationID station)
	{
		this->train->current_order.MakeGoToStation(station);
		this->train->dest_tile = OrderTile(station);
	}
};

/**
 * A depot with a junction right in front of it, a surface line straight on to station \c above, and a side branch that
 * goes down a ramp, runs on the plane, comes up and leads to station \c below and a second depot.
 */
struct TownLine {
	static constexpr uint Y = 60;
	Junction at;
	StationID above{};
	StationID below{};
	Track straight = Track::X;
	Track turn = Track::X;
	TileIndex far_depot{};

	static TileIndex T(uint x, uint y = Y) { return TileXY(x, y); }

	TownLine(TrainGame &game) : at{game}
	{
		NewTown(TileXY(20, 20), "Borowice");
		this->turn = TrackBetween(DiagDirection::NE, DiagDirection::SE);
		LayDepot(T(50), DiagDirection::SW);
		LayPath(MapLevel::Surface, {T(50), T(72)});
		/* The side branch leaves the junction to the south east and turns south west. */
		BuildNetTrack(MapLevel::Surface, T(51), this->turn);
		LayPath(MapLevel::Surface, {T(51), T(51, Y + 3), T(55, Y + 3)});
		LayMouth(T(55, Y + 3), DiagDirection::SW);
		LayMouth(T(65, Y + 3), DiagDirection::NE);
		LayPath(MapLevel::Underground, {T(55, Y + 3), T(65, Y + 3)});
		LayPath(MapLevel::Surface, {T(65, Y + 3), T(76, Y + 3)});
		this->far_depot = T(76, Y + 3);
		LayDepot(this->far_depot, DiagDirection::NE);
		this->above = LayStation(T(68), Axis::X);
		this->below = LayStation(T(70, Y + 3), Axis::X);
		this->at.Build(T(50));
	}
};

} // namespace

TEST_CASE("The search over both levels answers as the surface search on surface track", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	std::mt19937 random{GENERATE(range(1u, 9u))};
	const RandomWeb web{random};

	Train *train = game.BuildTrain(web.depots[0], STEAM_ENGINE, 0);
	_settings_game.pf.forbid_90_deg = GENERATE(false, true);

	uint found_paths = 0;
	uint found_depots = 0;
	for (uint from = 0; from < 40; from++) {
		/* In the middle of the web, so that a depot is a way off and its cost says what the search counts. */
		const auto [origin, heading] = AnyStraight(random, web.track);
		Stand(train, origin, heading);
		const Trackdir forward = DiagDirToDiagTrackdir(heading);
		const TileIndex next = TileAddByDiagDir(origin, heading);
		CAPTURE(TileX(origin), TileY(origin), to_underlying(heading));

		for (uint i = 0; i < 8; i++) {
			if (i % 4 == 1) {
				const StationID station = web.stations[random() % web.stations.size()];
				train->current_order.MakeGoToStation(station);
				train->dest_tile = Station::Get(station)->train_station.tile;
			} else if (i % 4 == 2) {
				const StationID waypoint = web.waypoints[random() % web.waypoints.size()];
				train->current_order.MakeGoToWaypoint(waypoint);
				train->dest_tile = Waypoint::Get(waypoint)->train_station.tile;
			} else {
				const TileIndex dest = web.depots[random() % web.depots.size()];
				train->current_order.MakeGoToDepot(GetDepotIndex(dest), {});
				train->dest_tile = dest;
			}
			CAPTURE(i, TileX(train->dest_tile), TileY(train->dest_tile));

			bool surface_found = false;
			bool levels_found = false;
			const Track track = YapfTrainChooseTrack(train, next, heading, TRACK_BIT_ALL, surface_found, false, nullptr, nullptr);
			const Trackdir levels = YapfLevelsChooseRailTrack(train, levels_found);
			CHECK(surface_found == levels_found);
			CHECK(track == (levels != Trackdir::Invalid ? TrackdirToTrack(levels) : FindFirstTrack(TRACK_BIT_ALL)));
			found_paths += surface_found ? 1 : 0;

			const bool surface_turns = YapfTrainCheckReverse(train);
			const bool levels_turns = YapfLevelsCheckReverse(train, OnSurface(origin), forward, OnSurface(origin), ReverseTrackdir(forward), 1);
			CHECK(surface_turns == levels_turns);
		}

		/* The depot search gives the length of the way, which every cost goes into. */
		for (int penalty : {0, 4000}) {
			const FindDepotData surface = YapfTrainFindNearestDepot(train, penalty);
			const PBSTileInfo end = FollowTrainReservation(train);
			const FindDepotData levels = YapfLevelsFindNearestDepot(train, end.GetLocation(), end.trackdir,
					OnSurface(origin), ReverseTrackdir(forward), penalty, YAPF_INFINITE_PENALTY);
			CHECK(Answer(surface) == Answer(levels));
			found_depots += surface.best_length != UINT_MAX && surface.best_length > 0 ? 1 : 0;
		}
	}
	/* The comparison says nothing if nothing was ever found. */
	CHECK(found_paths > 20);
	CHECK(found_depots > 20);
}

/*
 * Two tracks through one waypoint. Behind it the first is free up to a path signal, by way of a turn beside one that is
 * too sharp where the 90 degree rule is on: the surface search takes the two for a junction and the platform for taken.
 */
TEST_CASE("Both searches judge alike whether a platform of a waypoint is free", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	NewTown(TileXY(20, 20), "Borowice");
	_settings_game.pf.forbid_90_deg = GENERATE(false, true);
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };
	const Trackdir along = DiagDirToDiagTrackdir(DiagDirection::SW);

	LayDepot(T(50), DiagDirection::SW);
	LayPath(MapLevel::Surface, {T(50), T(60), T(60, 59), T(70, 59)});
	BuildNetTrack(MapLevel::Surface, T(60, 59), TrackBetween(DiagDirection::SE, DiagDirection::NE));
	BuildNetTrack(MapLevel::Surface, T(52), TrackBetween(DiagDirection::NE, DiagDirection::SE));
	LayPath(MapLevel::Surface, {T(52), T(52, 61), T(70, 61)});
	REQUIRE(Command<Commands::BuildRailWaypoint>::Do(NET_FLAGS, T(58), Axis::X, 1, 2, STAT_CLASS_WAYP, 0, StationID::Invalid(), false).Succeeded());
	for (uint y : {59, 61}) {
		LayNetSignal(MapLevel::Surface, T(64, y), along, SignalType::Path);
		SetSignalStateAt(OnSurface(T(64, y)), along, SignalState::Green);
	}

	Train *train = game.BuildTrain(T(50), STEAM_ENGINE, 0);
	Stand(train, T(51), DiagDirection::SW);
	train->current_order.MakeGoToWaypoint(GetStationIndex(T(58)));
	train->dest_tile = T(58);

	bool surface_found = false;
	bool levels_found = false;
	const Track track = YapfTrainChooseTrack(train, T(52), DiagDirection::SW, TRACK_BIT_ALL, surface_found, false, nullptr, nullptr);
	const Trackdir levels = YapfLevelsChooseRailTrack(train, levels_found);
	CHECK(surface_found);
	CHECK(levels_found);
	REQUIRE(levels != Trackdir::Invalid);
	CHECK(track == TrackdirToTrack(levels));
}

TEST_CASE("The search over both levels follows a line underground", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};

	town.at.OrderStation(town.below);
	bool found = false;
	CHECK(town.at.ChooseLevels(&found) == town.turn);
	CHECK(found);

	town.at.OrderStation(town.above);
	CHECK(town.at.ChooseLevels(&found) == town.straight);
	CHECK(found);

	/* From the side branch the only depot ahead is behind the two ramps. */
	const FindDepotData depot = YapfLevelsFindNearestDepot(town.at.train, OnSurface(TownLine::T(52, TownLine::Y + 3)), DiagDirToDiagTrackdir(DiagDirection::SW),
			OnSurface(INVALID_TILE), Trackdir::Invalid, 0, 0);
	CHECK(depot.tile == town.far_depot);
	CHECK_FALSE(depot.reverse);
}

namespace {

/** Send a train with orders out of its depot and run it until something holds; false if it never does. */
template <class Tdone>
bool Runs(TrainGame &game, Train *train, Tdone done, uint limit = 5000)
{
	game.Start(train);
	for (uint tick = 0; tick < limit; tick++) {
		CallVehicleTicks();
		if (done()) return true;
	}
	return false;
}

void AddOrder(Train *train, Order order)
{
	const VehicleOrderID at = train->GetNumOrders();
	REQUIRE(Command<Commands::InsertOrder>::Do(NET_FLAGS, train->index, at, order).Succeeded());
}

Order StationOrder(StationID station)
{
	Order order;
	order.MakeGoToStation(station);
	return order;
}

/**
 * A second way from the straight line of a TownLine to the station that otherwise only the line under the town leads
 * to: on the surface, and much longer.
 */
void AddWayRound(const TownLine &town)
{
	/* The game runs the signal updates after each command; those left by building hold only while the depot stands. */
	UpdateSignalsInBuffer();
	REQUIRE(Command<Commands::LandscapeClear>::Do(NET_FLAGS, town.far_depot).Succeeded());
	UpdateSignalsInBuffer();
	/* From the end of the straight line round to the far end of the side branch. */
	BuildNetTrack(MapLevel::Surface, TownLine::T(72), Track::X);
	LayPath(MapLevel::Surface, {TownLine::T(72), TownLine::T(90), TownLine::T(90, TownLine::Y + 3), TownLine::T(75, TownLine::Y + 3)});
}

} // namespace

TEST_CASE("A surface search that meets a mouth the train can enter is made again over both levels", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	bool found = false;

	/* The station reached only under the town. */
	town.at.OrderStation(town.below);
	CHECK(town.at.Choose(&found) == town.turn);
	CHECK(found);

	/* The one on the straight line, whose search never meets the mouth. */
	town.at.OrderStation(town.above);
	CHECK(town.at.Choose(&found) == town.straight);
	CHECK(found);
}

TEST_CASE("A train takes the line under a town before a longer way and goes round when it is cut", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	town.at.OrderStation(town.below);
	bool found = false;
	AddWayRound(town);

	CHECK(town.at.Choose(&found) == town.turn);
	CHECK(found);

	const TileIndex cut = TownLine::T(60, TownLine::Y + 3);
	REQUIRE(Command<Commands::RemoveUndergroundRail>::Do(NET_FLAGS, cut, Track::X).Succeeded());
	CHECK(town.at.Choose(&found) == town.straight);
	CHECK(found);

	BuildNetTrack(MapLevel::Underground, cut, Track::X);
	CHECK(town.at.Choose(&found) == town.turn);

	/* Without the ramp up as well. */
	REQUIRE(Command<Commands::LandscapeClear>::Do(NET_FLAGS, TownLine::T(65, TownLine::Y + 3)).Succeeded());
	CHECK(town.at.Choose(&found) == town.straight);
}

TEST_CASE("A train runs to a station that only a line under a town leads to", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	AddOrder(town.at.train, StationOrder(town.below));
	bool went_below = false;
	CHECK(Runs(game, town.at.train, [&] {
		went_below |= town.at.train->GetMovingFront()->level == MapLevel::Underground;
		return town.at.train->last_station_visited == town.below;
	}));
	CHECK(went_below);
	CHECK_FALSE(town.at.train->vehicle_flags.Test(VehicleFlag::PathfinderLost));
}

TEST_CASE("A train at a junction below its destination takes the way to it", "[underground][search]")
{
	enum class Kind { Station, Waypoint, Depot };
	const Kind kind = GENERATE(Kind::Station, Kind::Waypoint, Kind::Depot);
	CAPTURE(static_cast<int>(kind));

	TrainGame game;
	game.Flatten(0);
	NewTown(TileXY(20, 20), "Borowice");
	auto T = [](uint x, uint y = 100) { return TileXY(x, y); };

	const TileIndex depot = T(40);
	LayDepot(depot, DiagDirection::SW);
	LayPath(MapLevel::Surface, {depot, T(45)});
	LayMouth(T(45), DiagDirection::SW);
	const TileIndex junction = T(52);
	/* Straight on: up the other ramp to the station of the order after. */
	LayPath(MapLevel::Underground, {T(45), T(60)});
	LayMouth(T(60), DiagDirection::NE);
	LayPath(MapLevel::Surface, {T(60), T(72)});
	const StationID after = LayStation(T(68), Axis::X);
	/* To the side: up a ramp, round and back along the surface to the tile right above the one before the junction. */
	BuildNetTrack(MapLevel::Underground, junction, TrackBetween(DiagDirection::NE, DiagDirection::SE));
	LayPath(MapLevel::Underground, {junction, T(52, 105), T(56, 105)});
	LayMouth(T(56, 105), DiagDirection::NE);
	LayPath(MapLevel::Surface, {T(56, 105), T(58, 105), T(58, 97), T(56, 97), T(56), T(51)});

	Order order;
	switch (kind) {
		case Kind::Station:
			BuildNetTrack(MapLevel::Surface, T(50), Track::X);
			order.MakeGoToStation(LayStation(T(50), Axis::X));
			break;
		case Kind::Waypoint: {
			BuildNetTrack(MapLevel::Surface, T(51), Track::X);
			BuildNetTrack(MapLevel::Surface, T(50), Track::X);
			REQUIRE(Command<Commands::BuildRailWaypoint>::Do(NET_FLAGS, T(51), Axis::X, 1, 1, STAT_CLASS_WAYP, 0, StationID::Invalid(), false).Succeeded());
			order.MakeGoToWaypoint(GetStationIndex(T(51)));
			break;
		}
		case Kind::Depot:
			LayDepot(T(51), DiagDirection::SW);
			order.MakeGoToDepot(GetDepotIndex(T(51)), OrderDepotTypeFlag::PartOfOrders);
			break;
	}

	Train *train = game.BuildTrain(depot, STEAM_ENGINE, 0);
	AddOrder(train, order);
	AddOrder(train, StationOrder(after));
	REQUIRE(Runs(game, train, [&] { return train->GetMovingFront()->tile == junction && train->GetMovingFront()->level == MapLevel::Underground; }));
	CHECK(train->GetMovingFront()->track == TrackBetween(DiagDirection::NE, DiagDirection::SE));
}

namespace {

/**
 * Two webs of surface track joined under the ground: west of them depots, in the middle ramps down and up with a
 * lattice between them on the plane, and one surface line as a way round. Signals on both levels, none of which the
 * game's rule for a first red two-way signal touches, so whatever can be reached step by step is to be found.
 */
struct LevelsWeb {
	static constexpr uint WEST = 40;
	static constexpr uint DOWN = 56; ///< Column of the mouths that lead down.
	static constexpr uint UP = 66;   ///< Column of the mouths that lead up again.
	static constexpr uint EAST = 78; ///< Past the last column of the eastern web.
	static constexpr uint TOP = 40;
	static constexpr uint BOTTOM = 53; ///< Past the last row.
	static constexpr uint ROUND = 6;   ///< The row that stays on the surface.

	std::vector<TileIndex> depots;       ///< On the west side, their exits to the south west.
	std::vector<TileIndex> far_depots;   ///< On the east side, to be sent to.
	std::vector<StationID> stations;
	std::vector<StationID> waypoints;
	std::vector<std::pair<MapLevel, TileIndex>> track;

	static TileIndex At(uint x, uint y) { return TileXY(x, TOP + y); }

	static bool IsLine(uint y) { return y % 3 == 0; }

	/** A lattice on one level between two columns, the second past the last. */
	void Lattice(std::mt19937 &random, MapLevel level, uint from, uint to)
	{
		for (uint y = 0; y < BOTTOM - TOP; y++) {
			for (uint x = from; x < to; x++) {
				const TileIndex tile = At(x, y);
				const bool column = (x - from) % 3 == 2;
				if (IsLine(y)) BuildNetTrack(level, tile, Track::X);
				if (column) BuildNetTrack(level, tile, Track::Y);
				if (IsLine(y) && column) {
					for (Track t : {Track::Upper, Track::Lower, Track::Left, Track::Right}) {
						if (random() % 2 == 0) BuildNetTrack(level, tile, t);
					}
				}
				if (IsLine(y) || column) this->track.emplace_back(level, tile);
			}
		}
	}

	/** What the web holds underground to stop at: nothing, stations of their own, or lower parts of the surface ones too. */
	enum class Platforms : uint8_t { None, Own, Joined };

	LevelsWeb(std::mt19937 &random, Platforms platforms = Platforms::None)
	{
		NewTown(TileXY(20, 20), "Borowice");
		this->Lattice(random, MapLevel::Surface, WEST, DOWN - 2);
		this->Lattice(random, MapLevel::Underground, DOWN + 1, UP);
		this->Lattice(random, MapLevel::Surface, UP + 1, EAST);
		for (uint y = 0; y < BOTTOM - TOP; y++) {
			if (!IsLine(y)) continue;
			for (uint x = DOWN - 2; x <= UP; x++) {
				if (y != ROUND && (x == DOWN || x == UP)) continue;
				if (y != ROUND && x > DOWN && x < UP) continue;
				BuildNetTrack(MapLevel::Surface, At(x, y), Track::X);
			}
			const TileIndex depot = At(WEST - 1, y);
			LayDepot(depot, DiagDirection::SW);
			this->depots.push_back(depot);
			const TileIndex far_depot = At(EAST, y);
			LayDepot(far_depot, DiagDirection::NE);
			this->far_depots.push_back(far_depot);
		}
		/* The mouths last: a hill slopes the tiles beside its mouth, which hold nothing on the surface. */
		for (uint y = 0; y < BOTTOM - TOP; y++) {
			if (!IsLine(y) || y == ROUND || random() % 4 == 0) continue;
			LayMouth(At(DOWN, y), DiagDirection::SW);
			LayMouth(At(UP, y), DiagDirection::NE);
		}

		for (uint i = 0; i < 2; i++) {
			this->stations.push_back(LayStation(At(UP + 1 + 3 * i, 3 * i), Axis::X));
			const TileIndex waypoint = At(UP + 4, 9 + 3 * i);
			REQUIRE(Command<Commands::BuildRailWaypoint>::Do(NET_FLAGS, waypoint, Axis::X, 1, 1, STAT_CLASS_WAYP, 0, StationID::Invalid(), false).Succeeded());
			this->waypoints.push_back(GetStationIndex(waypoint));
		}
		if (platforms != Platforms::None) {
			_settings_game.station.distant_join_stations = true;
			_settings_game.station.station_spread = 48;
			/* Between the columns of the lattice below: a platform of one tile or of two, a station of its own each,
			 * or for the first two lines a part of one of the stations above. */
			for (uint y = 0; y < BOTTOM - TOP; y += 3) {
				const uint from = DOWN + 1 + 3 * (random() % 2);
				const uint length = 1 + random() % 2;
				if (platforms == Platforms::Joined && y / 3 < 2) {
					BuildBelow(At(from, y), length, this->stations[y / 3]);
				} else {
					this->stations.push_back(BuildBelow(At(from, y), length));
				}
			}
		}
		UpdateSignalsInBuffer();
		this->Signals(random);
	}

	void Signals(std::mt19937 &random)
	{
		for (const auto &[level, tile] : this->track) {
			const MapLocation at{level, tile};
			if (random() % 10 != 0 || (level == MapLevel::Surface && !IsPlainRailTile(tile)) || IsRailStationPlatformAt(at)) continue;
			const TrackBits bits = TrackdirBitsToTrackBits(GetRailTrackStatus(at).trackdirs);
			if (bits.Count() != 1) continue;
			const Track t = FindFirstTrack(bits);
			const Trackdir trackdir = random() % 2 == 0 ? TrackToTrackdir(t) : ReverseTrackdir(TrackToTrackdir(t));
			/* One way, or a path signal that may be passed from behind. */
			const std::array<SignalType, 3> types{SignalType::Block, SignalType::PathOneWay, SignalType::Path};
			LayNetSignal(level, tile, trackdir, types[random() % types.size()]);
			SetSignalStateAt(at, trackdir, random() % 3 == 0 ? SignalState::Red : SignalState::Green);
		}
		/* The states are part of no cache, so setting them after the signals leaves them as set. */
		YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
	}
};

/** Whether a train can get from a place on the surface to what its order names, one step of the follower at a time. */
bool Reachable(const Train *train, TileIndex from, Trackdir heading)
{
	std::set<std::pair<MapLocation, Trackdir>> seen;
	std::vector<std::pair<MapLocation, Trackdir>> open{{OnSurface(from), heading}};
	const Order &order = train->current_order;
	while (!open.empty()) {
		const auto [at, trackdir] = open.back();
		open.pop_back();
		CFollowTrackRailLevels follower{train};
		if (!follower.Follow(at, trackdir)) continue;
		const MapLocation next{follower.new_level, follower.new_tile};
		for (Trackdir td : follower.new_td_bits) {
			if (HasOnewaySignalBlockingTrackdirAt(next, td) || !seen.emplace(next, td).second) continue;
			if (order.IsType(OT_GOTO_STATION) || order.IsType(OT_GOTO_WAYPOINT)) {
				if (GetRailStationAt(next) == order.GetDestination()) return true;
			} else if (next.level == MapLevel::Surface && next.tile == train->dest_tile) {
				return true;
			}
			open.emplace_back(next, td);
		}
	}
	return false;
}

/** What one question was answered with. */
struct ChooseAnswer {
	Track track;
	bool path_found;
	auto operator<=>(const ChooseAnswer &) const = default;
};

} // namespace

TEST_CASE("Answers over both levels are the same with and without the cache and found wherever a way is", "[underground][search][station-search]")
{
	TrainGame game;
	game.Flatten(0);
	std::mt19937 random{GENERATE(range(1u, 13u))};
	const LevelsWeb::Platforms platforms = GENERATE(LevelsWeb::Platforms::None, LevelsWeb::Platforms::Own, LevelsWeb::Platforms::Joined);
	CAPTURE(to_underlying(platforms));
	const LevelsWeb web{random, platforms};
	_settings_game.pf.forbid_90_deg = GENERATE(false, true);
	/* A stretch is kept for all trains once this many signals lie before it. */
	_settings_game.pf.yapf.rail_look_ahead_max_signals = GENERATE(0u, 10u);

	Train *train = game.BuildTrain(web.depots.front(), STEAM_ENGINE, 0);
	/* Asked from every depot, and from pieces of track among the signals and ramps. */
	std::vector<std::pair<TileIndex, DiagDirection>> origins;
	for (TileIndex depot : web.depots) origins.emplace_back(depot, DiagDirection::SW);
	std::vector<TileIndex> above;
	for (const auto &[level, tile] : web.track) {
		if (level == MapLevel::Surface) above.push_back(tile);
	}
	for (uint i = 0; i < 8; i++) origins.push_back(AnyStraight(random, above));

	uint differing = 0;
	uint lost = 0;
	uint spurious = 0;
	uint found = 0;
	uint below = 0;
	std::vector<std::function<bool()>> again; ///< Each question once more: whether its answer is still the one it had with an empty cache.
	for (const auto &[origin, heading] : origins) {
		Stand(train, origin, heading);
		const Trackdir forward = DiagDirToDiagTrackdir(heading);
		const TileIndex next = TileAddByDiagDir(origin, heading);

		for (uint i = 0; i < 24; i++) {
			if (i % 4 == 0) {
				const StationID station = web.stations[random() % web.stations.size()];
				train->current_order.MakeGoToStation(station);
				train->dest_tile = OrderTile(station);
			} else if (i % 4 == 1) {
				const StationID waypoint = web.waypoints[random() % web.waypoints.size()];
				train->current_order.MakeGoToWaypoint(waypoint);
				train->dest_tile = Waypoint::Get(waypoint)->train_station.tile;
			} else {
				/* A plain tile is no destination: a search looks for one only where a stretch may end at it. */
				const TileIndex dest = web.far_depots[random() % web.far_depots.size()];
				train->current_order.MakeGoToDepot(GetDepotIndex(dest), {});
				train->dest_tile = dest;
			}
			CAPTURE(TileX(origin), TileY(origin), to_underlying(heading), i, TileX(train->dest_tile), TileY(train->dest_tile));

			YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
			auto ask = [&] {
				ChooseAnswer answer{};
				answer.track = YapfTrainChooseTrack(train, next, heading, TRACK_BIT_ALL, answer.path_found, false, nullptr, nullptr);
				return answer;
			};
			const ChooseAnswer cold = ask();
			const ChooseAnswer warm = ask();
			bool direct_found = false;
			const Trackdir direct = YapfLevelsChooseRailTrack(train, direct_found);

			differing += (cold != warm) ? 1 : 0;
			again.emplace_back([=, order = train->current_order, dest = train->dest_tile, origin = origin, heading = heading] {
				Stand(train, origin, heading);
				train->current_order = order;
				train->dest_tile = dest;
				ChooseAnswer answer{};
				answer.track = YapfTrainChooseTrack(train, next, heading, TRACK_BIT_ALL, answer.path_found, false, nullptr, nullptr);
				return answer == cold;
			});
			/* Of a station on both levels the game's search may take the upper platform where it meets that before a mouth,
			 * and the one over both levels the lower; neither may then be lost. */
			const bool both = train->current_order.IsType(OT_GOTO_STATION) && Station::Get(train->current_order.GetDestination().ToStationID())->GetPartLevels().Count() > 1;
			if (both) {
				differing += (direct_found != warm.path_found) ? 1 : 0;
			} else {
				differing += (direct_found != warm.path_found || (direct != Trackdir::Invalid ? TrackdirToTrack(direct) : FindFirstTrack(TRACK_BIT_ALL)) != warm.track) ? 1 : 0;
			}
			const PBSTileInfo end = FollowTrainReservation(train);
			const bool reachable = Reachable(train, end.tile, end.trackdir);
			lost += (reachable && !cold.path_found) ? 1 : 0;
			spurious += (!reachable && cold.path_found) ? 1 : 0;
			found += cold.path_found ? 1 : 0;
		}

		/* Where to go for service, and whether to turn round for it. */
		const PBSTileInfo end = FollowTrainReservation(train);
		for (int penalty : {0, 4000}) {
			const DepotAnswer surface = Answer(YapfTrainFindNearestDepot(train, penalty));
			const DepotAnswer direct = Answer(YapfLevelsFindNearestDepot(train, end.GetLocation(), end.trackdir,
					OnSurface(origin), ReverseTrackdir(forward), penalty, YAPF_INFINITE_PENALTY));
			differing += (surface != direct) ? 1 : 0;
		}
		for (TileIndex dest : web.far_depots) {
			train->current_order.MakeGoToDepot(GetDepotIndex(dest), {});
			train->dest_tile = dest;
			differing += YapfTrainCheckReverse(train) != YapfLevelsCheckReverse(train, OnSurface(origin), forward, OnSurface(origin), ReverseTrackdir(forward), 1) ? 1 : 0;
		}
	}
	/* A computer that joined late starts with an empty cache, one that did not with what all earlier questions left there. */
	YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
	uint remembered = 0;
	for (uint round = 0; round < 2; round++) {
		for (const auto &question : again) remembered += question() ? 0 : 1;
	}
	/* How much of the web lies past a ramp, so that the comparison means something. */
	for (const auto &[loc, piece] : GetUndergroundPieces()) below += piece.kind == UndergroundKind::Ramp ? 1 : 0;

	CHECK(differing == 0);
	CHECK(remembered == 0);
	CHECK(lost == 0);
	CHECK(spurious == 0);
	CHECK(found > 20);
	CHECK(below > 0);
}

/*
 * Electric track on the surface and a ramp of plain rail, which only the steam engine can take. The junction lies
 * behind more signals than a search looks ahead, so the stretch from it to the mouth is one that all trains share.
 */
TEST_CASE("A stretch kept for all trains hands over only the train that can take the ramp", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	NewTown(TileXY(20, 20), "Borowice");
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };
	const Trackdir along = DiagDirToDiagTrackdir(DiagDirection::SW);
	const Track turn = TrackBetween(DiagDirection::NE, DiagDirection::SE);

	const TileIndex depot = T(30);
	const TileIndex junction = T(56);
	LayDepot(depot, DiagDirection::SW, RAILTYPE_ELECTRIC);
	LayPath(MapLevel::Surface, {depot, T(72)}, RAILTYPE_ELECTRIC);
	BuildNetTrack(MapLevel::Surface, junction, turn, RAILTYPE_ELECTRIC);
	LayPath(MapLevel::Surface, {junction, T(56, 63), T(60, 63)}, RAILTYPE_ELECTRIC);
	LayMouth(T(60, 63), DiagDirection::SW);
	LayMouth(T(68, 63), DiagDirection::NE);
	LayPath(MapLevel::Underground, {T(60, 63), T(68, 63)});
	LayPath(MapLevel::Surface, {T(68, 63), T(76, 63)});
	const StationID station = LayStation(T(72, 63), Axis::X);
	for (uint x = 32; x < 56; x += 2) LayNetSignal(MapLevel::Surface, T(x), along, SignalType::Block);

	Junction steam{game};
	steam.Build(depot);
	Junction electric{game};
	electric.Build(depot);
	Train *train = game.BuildTrain(depot, ELECTRIC_ENGINE, 0);
	electric.train = train;
	steam.OrderStation(station);
	electric.OrderStation(station);

	auto ask = [&](Junction &who) {
		/* The choice is made in front of the junction, past all the signals: from a train standing there. */
		ChooseAnswer answer{};
		answer.track = who.Choose(&answer.path_found);
		return answer;
	};
	const bool electric_first = GENERATE(true, false);
	CAPTURE(electric_first);
	YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
	ChooseAnswer by_steam{};
	ChooseAnswer by_electric{};
	if (electric_first) by_electric = ask(electric);
	by_steam = ask(steam);
	if (!electric_first) by_electric = ask(electric);

	CHECK(by_steam.path_found);
	CHECK_FALSE(by_electric.path_found);
	/* Again, now that the stretches are kept. */
	CHECK(ask(steam) == by_steam);
	CHECK(ask(electric) == by_electric);
}

/* The surface line and, right below it, the line under it have a junction on the same tile, taken the same way. */
TEST_CASE("A place below is not taken for the place above it", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	NewTown(TileXY(20, 20), "Borowice");
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };
	_settings_game.pf.yapf.rail_look_ahead_max_signals = GENERATE(0u, 10u);

	const TileIndex depot = T(50);
	const TileIndex upper = T(65);
	LayDepot(depot, DiagDirection::SW);
	/* Above: on to a junction, and straight on to a station that is not asked for, so that the way is not dropped. */
	LayPath(MapLevel::Surface, {depot, T(75)});
	BuildNetTrack(MapLevel::Surface, upper, TrackBetween(DiagDirection::NE, DiagDirection::NW));
	LayPath(MapLevel::Surface, {upper, T(65, 57), T(65, 55)});
	/* Below: a longer way to the same tile, and from there to the station. */
	BuildNetTrack(MapLevel::Surface, T(51), TrackBetween(DiagDirection::NE, DiagDirection::SE));
	LayPath(MapLevel::Surface, {T(51), T(51, 64), T(55, 64)});
	LayMouth(T(55, 64), DiagDirection::SW);
	LayPath(MapLevel::Underground, {T(55, 64), T(58, 64), T(58), T(69), T(69, 67), T(72, 67)});
	BuildNetTrack(MapLevel::Underground, upper, TrackBetween(DiagDirection::NE, DiagDirection::NW));
	LayPath(MapLevel::Underground, {upper, T(65, 57), T(65, 55)});
	LayMouth(T(72, 67), DiagDirection::NE);
	LayPath(MapLevel::Surface, {T(72, 67), T(80, 67)});
	const StationID station = LayStation(T(75, 67), Axis::X);
	LayStation(T(70), Axis::X);

	Junction junction{game};
	junction.Build(depot);
	junction.OrderStation(station);
	bool found = false;
	CHECK(junction.Choose(&found) != Track::X);
	CHECK(found);
	found = false;
	CHECK(junction.Choose(&found) != Track::X);
	CHECK(found);
}

TEST_CASE("A search from the tile right in front of a mouth goes down it", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	NewTown(TileXY(20, 20), "Borowice");
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };

	const TileIndex depot = T(50);
	LayDepot(depot, DiagDirection::SW);
	LayMouth(T(51), DiagDirection::SW);
	LayMouth(T(60), DiagDirection::NE);
	LayPath(MapLevel::Underground, {T(51), T(60)});
	LayPath(MapLevel::Surface, {T(60), T(70)});
	const StationID station = LayStation(T(65), Axis::X);

	Junction junction{game};
	junction.Build(depot);
	junction.OrderStation(station);
	bool found = false;
	junction.Choose(&found);
	CHECK(found);
}

TEST_CASE("A train finds the depot past two ramps from the surface and from below", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	Train *train = town.at.train;
	AddOrder(train, StationOrder(town.below));
	const bool below = GENERATE(false, true);
	CAPTURE(below);

	/* On the side branch, the depot it started from is behind the train. */
	const TileIndex stop = TownLine::T(below ? 60 : 53, TownLine::Y + 3);
	REQUIRE(Runs(game, train, [&] { return train->GetMovingFront()->tile == stop; }));
	REQUIRE((train->GetMovingFront()->level == MapLevel::Underground) == below);

	const ClosestDepot depot = train->FindClosestDepot();
	REQUIRE(depot.found);
	CHECK(depot.location == town.far_depot);
	CHECK_FALSE(depot.reverse);
}

/* A train too long for the street between the mouth and the station it leaves: its end is still on the ramp. */
TEST_CASE("A train leaving a station turns round for an order behind it with its end below", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	Train *train = game.BuildTrain(TownLine::T(50), STEAM_ENGINE, 8);
	_settings_game.difficulty.train_flip_reverse_allowed = TrainFlipReversingAllowed::All;
	const StationID near = LayStation(TownLine::T(66, TownLine::Y + 3), Axis::X);
	AddOrder(train, StationOrder(near));
	AddOrder(train, StationOrder(town.above));

	REQUIRE(Runs(game, train, [&] { return train->current_order.IsType(OT_LOADING); }));
	REQUIRE(train->GetMovingBack()->level == MapLevel::Underground);
	REQUIRE(train->GetMovingFront()->level == MapLevel::Surface);
	const Direction heading = train->GetMovingFront()->GetMovingDirection();

	bool turned = false;
	for (uint tick = 0; tick < 3000 && !turned; tick++) {
		CallVehicleTicks();
		turned = train->GetMovingFront()->GetMovingDirection() == ReverseDir(heading);
		if (train->GetMovingFront()->tile != TownLine::T(67, TownLine::Y + 3)) break;
	}
	CHECK(turned);
}

TEST_CASE("Every change of rail underground empties the cache of the searches", "[underground][search]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 2);
	ShapeHill(ramp);
	const TileIndex tile = ramp.Tile(5);
	int seen = CSegmentCostCacheBase::s_rail_change_counter;
	auto flushed = [&](const CommandCost &cost) {
		REQUIRE(cost.Succeeded());
		const bool rose = CSegmentCostCacheBase::s_rail_change_counter != seen;
		seen = CSegmentCostCacheBase::s_rail_change_counter;
		UpdateSignalsInBuffer();
		return rose;
	};

	CHECK(flushed(BuildTestRamp(ramp)));
	CHECK(flushed(Command<Commands::BuildUndergroundRail>::Do(NET_FLAGS, tile, RAILTYPE_RAIL, Track::X)));
	CHECK(flushed(Command<Commands::BuildUndergroundSignal>::Do(NET_FLAGS, tile, Track::X, SignalType::Block, SignalVariant::Electric, false, false, false,
			SignalType::Block, SignalType::Block, 0, 0)));
	CHECK(flushed(Command<Commands::RemoveUndergroundSignal>::Do(NET_FLAGS, tile, Track::X)));
	CHECK(flushed(Command<Commands::ConvertUndergroundRail>::Do(NET_FLAGS, tile, tile, RAILTYPE_ELECTRIC, false)));
	CHECK(flushed(Command<Commands::ConvertUndergroundRail>::Do(NET_FLAGS, ramp.mouth, ramp.mouth, RAILTYPE_ELECTRIC, false)));

	/* A buyer's trains may take the ramps their own could not before. */
	const CompanyID seller = _current_company;
	const CompanyID buyer = fixture.MakeCompany()->index;
	seen = CSegmentCostCacheBase::s_rail_change_counter;
	ChangeUndergroundOwner(seller, buyer);
	CHECK(CSegmentCostCacheBase::s_rail_change_counter != seen);
	_current_company = buyer;
	seen = CSegmentCostCacheBase::s_rail_change_counter;

	CHECK(flushed(Command<Commands::RemoveUndergroundRail>::Do(NET_FLAGS, tile, Track::X)));
	CHECK(flushed(Command<Commands::LandscapeClear>::Do(NET_FLAGS, ramp.mouth)));

	/* A company that goes takes its ramps with it. */
	CHECK(flushed(BuildTestRamp(ramp)));
	ChangeUndergroundOwner(buyer, INVALID_OWNER);
	CHECK(CSegmentCostCacheBase::s_rail_change_counter != seen);
}

/* The track stays as it is there, but a stretch kept for later searches ends at a station and counts its penalties. */
TEST_CASE("A platform underground built on track, and taken off it, empties the cache of the searches", "[underground][search][station-search]")
{
	TrainGame game;
	game.Flatten(0);
	NewTown(TileXY(20, 20), "Borowice");
	const TileIndex first = TileXY(60, 60);
	const TileIndex last = TileXY(62, 60);
	for (TileIndex tile : TileArea(first, last)) BuildNetTrack(MapLevel::Underground, tile, Track::X);
	const UndergroundRail track = GetUndergroundPiece({MapLevel::Underground, first})->rail;

	int seen = CSegmentCostCacheBase::s_rail_change_counter;
	REQUIRE(Command<Commands::BuildUndergroundRailStation>::Do(NET_FLAGS, first, RAILTYPE_RAIL, Axis::X, 1, 3, StationID::Invalid(), false).Succeeded());
	REQUIRE(GetUndergroundPiece({MapLevel::Underground, first})->rail == track);
	CHECK(CSegmentCostCacheBase::s_rail_change_counter != seen);

	seen = CSegmentCostCacheBase::s_rail_change_counter;
	REQUIRE(Command<Commands::RemoveFromUndergroundRailStation>::Do(NET_FLAGS, first, last, true).Succeeded());
	REQUIRE(GetUndergroundPiece({MapLevel::Underground, first})->rail == track);
	CHECK(CSegmentCostCacheBase::s_rail_change_counter != seen);
}

/* What is kept of the street in front of a mouth says that the ramp is another company's, until that company buys it. */
TEST_CASE("A purchase of only the street in front of a mouth empties the cache", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	AddWayRound(town);
	town.at.OrderStation(town.below);
	_settings_game.pf.yapf.rail_look_ahead_max_signals = 0;
	const CompanyID buyer = game.company->index;
	REQUIRE(Company::CanAllocateItem());
	const CompanyID seller = Company::Create()->index;
	UpdateSignalsInBuffer();

	/* All on the surface is the seller's, with the train; the ramps and the line between them are the buyer's. */
	for (TileIndex tile : Map::Iterate()) {
		if (IsTileType(tile, TileType::Railway) || IsTileType(tile, TileType::Station)) SetTileOwner(tile, seller);
	}
	town.at.train->owner = seller;
	YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
	CHECK(town.at.Choose() == town.straight);

	ChangeUndergroundOwner(seller, buyer);
	for (TileIndex tile : Map::Iterate()) ChangeTileOwner(tile, seller, buyer);
	town.at.train->owner = buyer;
	CHECK(town.at.Choose() == town.turn);
}

/* Kept stretches must be found again after the line they lie on was changed, without anything else emptying the cache. */
TEST_CASE("Answers follow a piece, a signal and a ramp that are removed and built", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	AddWayRound(town);
	town.at.OrderStation(town.below);
	_settings_game.pf.yapf.rail_look_ahead_max_signals = 0;
	const TileIndex under = TownLine::T(60, TownLine::Y + 3);
	const TileIndex up = TownLine::T(65, TownLine::Y + 3);
	const Trackdir against = DiagDirToDiagTrackdir(DiagDirection::NE);

	/* Asked twice, so that the second time uses what the first one kept. */
	auto ask = [&] {
		town.at.Choose();
		bool found = false;
		const Track track = town.at.Choose(&found);
		bool direct_found = false;
		CHECK(town.at.ChooseLevels(&direct_found) == track);
		CHECK(direct_found == found);
		UpdateSignalsInBuffer();
		return track;
	};

	CHECK(ask() == town.turn);
	LayNetSignal(MapLevel::Underground, under, against, SignalType::PathOneWay);
	CHECK(ask() == town.straight);
	REQUIRE(Command<Commands::RemoveUndergroundSignal>::Do(NET_FLAGS, under, Track::X).Succeeded());
	CHECK(ask() == town.turn);
	REQUIRE(Command<Commands::RemoveUndergroundRail>::Do(NET_FLAGS, under, Track::X).Succeeded());
	CHECK(ask() == town.straight);
	BuildNetTrack(MapLevel::Underground, under, Track::X);
	CHECK(ask() == town.turn);
	UpdateSignalsInBuffer();
	REQUIRE(Command<Commands::LandscapeClear>::Do(NET_FLAGS, up).Succeeded());
	CHECK(ask() == town.straight);
	LayMouth(up, DiagDirection::NE);
	CHECK(ask() == town.turn);
}

/*
 * Item 4: the search this code comes from gives up after 10,000 nodes, one a tile, so it cannot follow a route this long. Hidden,
 * as it builds a map of 4096 by 4096: openttd_test "[search-4096]".
 * With maps of 8192 it runs there too, in the far corner, where the coordinates need all 13 bits of each and the key of
 * a node, level, tile and direction, has no bit to spare.
 */
TEST_CASE("A route of over 10,000 tiles through two ramps is found on a large map", "[.][search-4096]")
{
	const uint size = GENERATE(4096U, 8192U);
	CAPTURE(size);
	TrainGame game{size};
	REQUIRE(Map::SizeX() == size);
	game.Flatten(0);
	/* The whole net keeps its shape, moved to the far corner of the larger map. */
	const uint dx = size == 8192 ? 4096 : 0, dy = size == 8192 ? 8060 : 0;
	auto T = [dx, dy](uint x, uint y) { return TileXY(x + dx, y + dy); };
	NewTown(T(20, 20), "Borowice");

	const TileIndex depot = T(10, 100);
	LayDepot(depot, DiagDirection::SW);
	/* Straight on: a dead end. */
	LayPath(MapLevel::Surface, {depot, T(40, 100)});
	/* To the side: across the map, back under the ground for most of the way, and across once more. */
	BuildNetTrack(MapLevel::Surface, T(11, 100), TrackBetween(DiagDirection::NE, DiagDirection::SE));
	LayPath(MapLevel::Surface, {T(11, 100), T(11, 103), T(4080, 103), T(4080, 110), T(4000, 110)});
	LayMouth(T(4000, 110), DiagDirection::NE);
	LayMouth(T(20, 110), DiagDirection::SW);
	LayPath(MapLevel::Underground, {T(4000, 110), T(20, 110)});
	LayPath(MapLevel::Surface, {T(20, 110), T(12, 110), T(12, 117), T(4070, 117)});
	const StationID station = LayStation(T(4060, 117), Axis::X);
	/* The tiles of the legs: 4069 across, 3980 under the ground and 4048 back across. */
	constexpr uint TILES = (4080 - 11) + (4000 - 20) + (4060 - 12);
	static_assert(TILES > 10000);

	Junction junction{game};
	junction.Build(depot);
	junction.OrderStation(station);
	bool found = false;
	CHECK(junction.Choose(&found) == TrackBetween(DiagDirection::NE, DiagDirection::SE));
	CHECK(found);
	found = false;
	CHECK(junction.ChooseLevels(&found) == TrackBetween(DiagDirection::NE, DiagDirection::SE));
	CHECK(found);
}

namespace {

/** What a search that reserves answers, and what it leaves reserved. */
struct ReserveAnswer {
	bool found = false;
	Trackdir next = Trackdir::Invalid; ///< The way chosen, or for a safe place whether one was reserved.
	TileIndex target = INVALID_TILE;
	MapLevel level = MapLevel::Surface;
	Trackdir target_td = Trackdir::Invalid;
	bool okay = false;
	TileIndex dest = INVALID_TILE;
	Held held;

	bool operator==(const ReserveAnswer &) const = default;
};

/** Ask a search that reserves, from the game or over both levels, and take the reservation back. */
ReserveAnswer AskReserving(const Train *train, TileIndex next, DiagDirection heading, bool levels, const std::vector<MapLocation> &places)
{
	const Held before = TakeHeld(places);
	ReserveAnswer answer;
	PBSTileInfo target;
	if (levels) {
		answer.next = YapfLevelsChooseRailTrack(train, answer.found, true, &target, &answer.dest);
		/* The game's search names a track, the first of all where it has none. */
		answer.next = TrackToTrackdir(answer.next != Trackdir::Invalid ? TrackdirToTrack(answer.next) : FindFirstTrack(TRACK_BIT_ALL));
	} else {
		answer.next = TrackToTrackdir(YapfTrainChooseTrack(train, next, heading, TRACK_BIT_ALL, answer.found, true, &target, &answer.dest));
	}
	answer.target = target.tile;
	if (target.tile != INVALID_TILE) {
		answer.level = target.level;
		answer.target_td = target.trackdir;
		answer.okay = target.okay;
	}
	answer.held = TakeHeld(places);
	PutHeld(before, places);
	return answer;
}

/** The same for the search for any place to wait. */
ReserveAnswer AskSafePlace(const Train *train, TileIndex from, Trackdir heading, bool override_railtype, bool levels, const std::vector<MapLocation> &places)
{
	const Held before = TakeHeld(places);
	ReserveAnswer answer;
	answer.found = levels ? YapfLevelsFindNearestSafeTile(train, OnSurface(from), heading, override_railtype) :
			YapfTrainFindNearestSafeTile(train, from, heading, override_railtype);
	answer.held = TakeHeld(places);
	PutHeld(before, places);
	return answer;
}

} // namespace

/*
 * Ramps of every direction and depth thrown at random, lattices right up to their mouths on both levels, two rail
 * types. Every search, those that reserve too, answers the same when handed over as when asked over both levels
 * directly, with an empty cache as with what earlier questions left there.
 */
TEST_CASE("Searches agree on tight webs of ramps, with two rail types", "[underground][search][webs]")
{
	const uint seed = GENERATE(range(1u, 21u));
	CAPTURE(seed);
	TrainGame game;
	std::mt19937 random{seed};
	game.Flatten(random() % 3);
	_settings_game.pf.forbid_90_deg = GENERATE(false, true);
	_settings_game.pf.yapf.rail_look_ahead_max_signals = std::array<uint, 3>{1, 2, 10}[seed % 3];
	NewTown(TileXY(20, 20), "Borowice");
	constexpr uint F = 40, S = 20;
	const DoCommandFlags flags{DoCommandFlag::Execute, DoCommandFlag::Auto};
	auto At = [](uint x, uint y) { return TileXY(F + x, F + y); };
	auto type = [&](uint x, uint y) { return seed % 2 == 0 && ((x / 7 + y / 7) % 3) == 0 ? RAILTYPE_ELECTRIC : RAILTYPE_RAIL; };

	uint ramps = 0;
	std::vector<TileIndex> mouths;
	for (uint i = 0; i < 60 && ramps < 14; i++) {
		const TileIndex m = At(random() % S, random() % S);
		if (BuildTestRamp({m, static_cast<DiagDirection>(random() % 4), 0}, flags, random() % 4 == 0 && seed % 2 == 0 ? RAILTYPE_ELECTRIC : RAILTYPE_RAIL).Succeeded()) {
			ramps++;
			mouths.push_back(m);
		}
		UpdateSignalsInBuffer();
	}
	/* The street in front of every mouth, then lattices on both levels. */
	for (TileIndex m : mouths) {
		const DiagDirection d = GetRampMouthDirection(m);
		(void)Command<Commands::BuildRail>::Do(flags, m - TileOffsByDiagDir(d), type(TileX(m) - F, TileY(m) - F), DiagDirToDiagTrack(d), false);
		UpdateSignalsInBuffer();
	}
	for (MapLevel level : {MapLevel::Surface, MapLevel::Underground}) {
		for (uint y = 0; y < S; y++) {
			for (uint x = 0; x < S; x++) {
				const TileIndex tile = At(x, y);
				auto lay = [&](Track t) {
					if (level == MapLevel::Surface) {
						(void)Command<Commands::BuildRail>::Do(flags, tile, type(x, y), t, false);
					} else {
						(void)Command<Commands::BuildUndergroundRail>::Do(flags, tile, type(x, y), t);
					}
					UpdateSignalsInBuffer();
				};
				const bool line = y % 3 == 0;
				const bool column = x % 3 == 1;
				if (line || random() % 9 == 0) lay(Track::X);
				if (column || random() % 9 == 0) lay(Track::Y);
				if (line && column) {
					for (Track t : {Track::Upper, Track::Lower, Track::Left, Track::Right}) {
						if (random() % 2 == 0) lay(t);
					}
				}
			}
		}
	}
	std::vector<TileIndex> depots;
	for (uint y = 0; y < S; y += 3) {
		for (bool west : {true, false}) {
			const TileIndex tile = west ? At(0, y) - TileDiffXY(1, 0) : At(S - 1, y) + TileDiffXY(1, 0);
			if (Command<Commands::BuildRailDepot>::Do(flags, tile, RAILTYPE_RAIL, west ? DiagDirection::SW : DiagDirection::NE).Succeeded()) depots.push_back(tile);
			UpdateSignalsInBuffer();
		}
	}
	std::vector<StationID> stations;
	for (uint i = 0; i < 60 && stations.size() < 4; i++) {
		const TileIndex tile = At(random() % (S - 2), 3 * (random() % 6));
		if (!IsPlainRailTile(tile)) continue;
		if (Command<Commands::BuildRailStation>::Do(flags, tile, RAILTYPE_RAIL, Axis::X, 1, 2, STAT_CLASS_DFLT, 0, StationID::Invalid(), false).Succeeded()) stations.push_back(GetStationIndex(tile));
		UpdateSignalsInBuffer();
	}

	std::vector<MapLocation> places = AllRail();
	std::vector<TileIndex> above;
	for (MapLocation at : places) {
		if (at.level == MapLevel::Surface && IsPlainRailTile(at.tile)) above.push_back(at.tile);
	}
	for (MapLocation at : places) {
		const TrackBits bits = TrackdirBitsToTrackBits(GetRailTrackStatus(at).trackdirs);
		const bool ramp = at.level != MapLevel::Surface && GetUndergroundPiece(at)->kind == UndergroundKind::Ramp;
		if (at.level == MapLevel::Surface && !IsPlainRailTile(at.tile)) continue;
		if (random() % (ramp ? 3 : 9) != 0 || bits.Count() != 1) continue;
		const Track t = FindFirstTrack(bits);
		const Trackdir td = random() % 2 == 0 ? TrackToTrackdir(t) : ReverseTrackdir(TrackToTrackdir(t));
		const SignalType st = std::array{SignalType::Block, SignalType::PathOneWay, SignalType::Path}[random() % 3];
		const uint8_t sides = SignalAlongTrackdir(td);
		if (at.level == MapLevel::Surface) {
			(void)Command<Commands::BuildSignal>::Do(NET_FLAGS, at.tile, t, st, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, sides);
		} else {
			(void)Command<Commands::BuildUndergroundSignal>::Do(NET_FLAGS, at.tile, t, st, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, sides);
		}
		UpdateSignalsInBuffer();
	}
	for (MapLocation at : places) {
		const TrackBits bits = TrackdirBitsToTrackBits(GetRailTrackStatus(at).trackdirs);
		if (random() % 8 == 0) TryReserveRailTrack(at, FindFirstTrack(bits));
		if (!HasSignalsAt(at)) continue;
		for (Trackdir td : GetRailTrackStatus(at).trackdirs) {
			if (HasSignalOnTrackdirAt(at, td)) SetSignalStateAt(at, td, random() % 3 == 0 ? SignalState::Red : SignalState::Green);
		}
	}

	Train *train = game.BuildTrain(depots.front(), STEAM_ENGINE, 0);
	LayDepot(TileXY(120, 120), DiagDirection::SW, RAILTYPE_ELECTRIC);
	UpdateSignalsInBuffer();
	Train *electric = game.BuildTrain(TileXY(120, 120), ELECTRIC_ENGINE, 0);

	struct Question {
		TileIndex origin;
		DiagDirection heading;
		Order order;
		TileIndex dest;
		Train *who;
	};
	std::vector<Question> questions;
	for (uint i = 0; i < 80; i++) {
		Question q;
		q.who = i % 5 == 4 ? electric : train;
		std::tie(q.origin, q.heading) = AnyStraight(random, above);
		if (i % 2 == 0 && !stations.empty()) {
			const StationID station = stations[random() % stations.size()];
			q.order.MakeGoToStation(station);
			q.dest = Station::Get(station)->train_station.tile;
		} else {
			q.dest = depots[random() % depots.size()];
			q.order.MakeGoToDepot(GetDepotIndex(q.dest), {});
		}
		questions.push_back(q);
	}

	uint handed = 0;
	uint found = 0;
	uint reserved = 0;
	uint waited = 0;
	uint lost = 0;
	uint spurious = 0;
	auto ask = [&](const Question &q) {
		Stand(q.who, q.origin, q.heading);
		q.who->current_order = q.order;
		q.who->dest_tile = q.dest;
		const TileIndex next = TileAddByDiagDir(q.origin, q.heading);
		const Trackdir forward = DiagDirToDiagTrackdir(q.heading);

		bool path_found = false;
		bool levels_found = false;
		const Track track = YapfTrainChooseTrack(q.who, next, q.heading, TRACK_BIT_ALL, path_found, false, nullptr, nullptr);
		const Trackdir levels = YapfLevelsChooseRailTrack(q.who, levels_found);
		handed += path_found != levels_found || track != (levels != Trackdir::Invalid ? TrackdirToTrack(levels) : FindFirstTrack(TRACK_BIT_ALL));
		const bool turns = YapfTrainCheckReverse(q.who);
		handed += turns != YapfLevelsCheckReverse(q.who, OnSurface(q.origin), forward, OnSurface(q.origin), ReverseTrackdir(forward), 1);
		const DepotAnswer depot = Answer(YapfTrainFindNearestDepot(q.who, 0));
		const PBSTileInfo end = FollowTrainReservation(q.who);
		handed += depot != Answer(YapfLevelsFindNearestDepot(q.who, end.GetLocation(), end.trackdir, OnSurface(q.origin), ReverseTrackdir(forward), 0, YAPF_INFINITE_PENALTY));

		const ReserveAnswer choice = AskReserving(q.who, next, q.heading, false, places);
		handed += !(choice == AskReserving(q.who, next, q.heading, true, places));
		const bool override_railtype = q.who == electric;
		const ReserveAnswer wait = AskSafePlace(q.who, q.origin, forward, override_railtype, false, places);
		handed += !(wait == AskSafePlace(q.who, q.origin, forward, override_railtype, true, places));
		return std::tuple{track, path_found, turns, depot, choice, wait};
	};

	YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
	std::vector<decltype(ask(questions[0]))> warm;
	for (const Question &q : questions) warm.push_back(ask(q));
	for (size_t i = questions.size(); i-- > 0;) warm[i] = ask(questions[i]);

	uint history = 0;
	for (size_t i = 0; i < questions.size(); i++) {
		YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
		const auto cold = ask(questions[i]);
		history += !(cold == warm[i]);
		const auto &[track, path_found, turns, depot, choice, wait] = cold;
		reserved += choice.okay;
		waited += wait.found;
		const PBSTileInfo end = FollowTrainReservation(questions[i].who);
		if (end.level != MapLevel::Surface) continue;
		const bool reach = Reachable(questions[i].who, end.tile, end.trackdir);
		lost += reach && !path_found;
		spurious += !reach && path_found;
		found += path_found;
	}

	CHECK(handed == 0);
	CHECK(history == 0);
	CHECK(lost == 0);
	CHECK(spurious == 0);
	CHECK(found > 0);
	/* The comparisons of reservations say nothing if none was ever made. */
	CHECK(reserved + waited > 0);
}

/*
 * The same lattice of junctions and signals laid on the surface and underground, reached through mouths in place of
 * plain track: the way down and up is the only difference, so depots are as far but for the climb, and the same track
 * of the lattice is reserved, to a depot, to a choice and to a place to wait.
 */
TEST_CASE("A lattice underground is searched and reserved as on the surface", "[underground][search][webs][station-search]")
{
	const uint seed = GENERATE(range(1u, 16u));
	const bool no90 = GENERATE(false, true);
	/* With stations on the lines, some of them reserved by nobody's train. */
	const bool platforms = GENERATE(false, true);
	CAPTURE(platforms);
	const DiagDirection down = GENERATE(DiagDirection::SW, DiagDirection::SE);
	CAPTURE(seed, no90, to_underlying(down));
	constexpr uint LEN = 13, WID = 13, L0 = 60;
	const bool x_axis = down == DiagDirection::SW;
	auto At = [&](uint along, uint across) { return x_axis ? TileXY(L0 + along, L0 + across) : TileXY(L0 + across, L0 + along); };

	using Path = std::map<TileIndex, TrackBits>;
	std::array<std::vector<uint>, 2> lengths;
	std::array<std::vector<Path>, 2> paths;
	std::array<std::vector<std::pair<bool, bool>>, 2> made;
	std::array<std::vector<Path>, 2> station_paths;
	std::array<std::vector<std::pair<bool, bool>>, 2> station_made;
	for (int below = 0; below < 2; below++) {
		TrainGame game;
		game.Flatten(0);
		std::mt19937 random{seed};
		_settings_game.pf.forbid_90_deg = no90;
		/* With platforms no climb may count: the station penalty brings other ways within the cost of one, a way
		 * to turn in a depot behind a mouth among them, and the two webs would differ by more than their level. */
		if (platforms) _settings_game.pf.yapf.rail_slope_penalty = 0;
		const MapLevel level = below != 0 ? MapLevel::Underground : MapLevel::Surface;
		const Axis axis = x_axis ? Axis::X : Axis::Y;
		std::vector<TileIndex> tiles;
		for (uint c = 0; c < WID; c++) {
			for (uint a = 0; a < LEN; a++) {
				const bool line = c % 3 == 0;
				const bool column = a % 3 == 0;
				if (line) BuildNetTrack(level, At(a, c), AxisToTrack(axis));
				if (column) BuildNetTrack(level, At(a, c), AxisToTrack(OtherAxis(axis)));
				if (line && column) {
					for (Track t : {Track::Upper, Track::Lower, Track::Left, Track::Right}) {
						if (random() % 2 == 0) BuildNetTrack(level, At(a, c), t);
					}
				}
				if (line || column) tiles.push_back(At(a, c));
			}
		}
		std::vector<StationID> stations;
		if (platforms) {
			NewTown(TileXY(20, 20), "Borowice");
			/* One platform on each line, between two of its crossings, of one tile or two. */
			for (uint c = 0; c < WID; c += 3) {
				const uint from = 1 + 3 * (random() % 4);
				const uint8_t length = 1 + random() % 2;
				const TileIndex first = At(from, c), last = At(from + length - 1, c);
				const CommandCost cost = level == MapLevel::Surface ?
						Command<Commands::BuildRailStation>::Do(NET_FLAGS, std::min(first, last), RAILTYPE_RAIL, axis, 1, length, STAT_CLASS_DFLT, 0, StationID::Invalid(), true) :
						Command<Commands::BuildUndergroundRailStation>::Do(NET_FLAGS, std::min(first, last), RAILTYPE_RAIL, axis, 1, length, StationID::Invalid(), true);
				INFO(cost.GetErrorMessage().base());
				REQUIRE(cost.Succeeded());
				stations.push_back(GetRailStationAt({level, first}));
			}
		}
		/* Mouths, or plain track in their place, then streets with depots: an entry on each line, an exit on some. */
		std::vector<TileIndex> in;
		for (uint c = 0; c < WID; c += 3) {
			const TileIndex m1 = At(0, c) - TileOffsByDiagDir(down);
			const TileIndex m2 = At(LEN - 1, c) + TileOffsByDiagDir(down);
			if (below != 0) {
				LayMouth(m1, down);
				LayMouth(m2, ReverseDiagDir(down));
			} else {
				BuildNetTrack(level, m1, AxisToTrack(axis));
				BuildNetTrack(level, m2, AxisToTrack(axis));
			}
			const TileIndex s1 = m1 - TileOffsByDiagDir(down);
			const TileIndex s2 = m2 + TileOffsByDiagDir(down);
			BuildNetTrack(MapLevel::Surface, s1, AxisToTrack(axis));
			BuildNetTrack(MapLevel::Surface, s2, AxisToTrack(axis));
			LayDepot(s1 - TileOffsByDiagDir(down), down);
			in.push_back(s1);
			if (c % 2 == 0) LayDepot(s2 + TileOffsByDiagDir(down), ReverseDiagDir(down));
		}
		UpdateSignalsInBuffer();
		for (TileIndex tile : tiles) {
			const uint r = random(), r2 = random(), r3 = random(), r4 = random();
			const TrackBits bits = TrackdirBitsToTrackBits(GetRailTrackStatus({level, tile}).trackdirs);
			if (r % 4 != 0 || bits.Count() != 1 || IsRailStationPlatformAt({level, tile})) continue;
			const Track t = FindFirstTrack(bits);
			const Trackdir td = r2 % 2 == 0 ? TrackToTrackdir(t) : ReverseTrackdir(TrackToTrackdir(t));
			LayNetSignal(level, tile, td, static_cast<SignalType>(r3 % to_underlying(SignalType::End)), r4 % 2 == 0);
		}
		for (TileIndex tile : tiles) {
			const uint r = random(), r2 = random();
			const MapLocation at{level, tile};
			const TrackBits bits = TrackdirBitsToTrackBits(GetRailTrackStatus(at).trackdirs);
			if (r % 7 == 0) {
				if (IsRailStationPlatformAt(at)) {
					SetWholePlatformReservationAt(at, true);
				} else {
					TryReserveRailTrack(at, FindFirstTrack(bits));
				}
			}
			if (!HasSignalsAt(at)) continue;
			const Trackdir along = TrackToTrackdir(FindFirstTrack(bits));
			if (HasSignalOnTrackdirAt(at, along)) SetSignalStateAt(at, along, r2 % 3 == 0 ? SignalState::Red : SignalState::Green);
			if (HasSignalOnTrackdirAt(at, ReverseTrackdir(along))) SetSignalStateAt(at, ReverseTrackdir(along), (r2 >> 8) % 3 == 0 ? SignalState::Red : SignalState::Green);
		}
		YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
		Train *train = game.BuildTrain(in.front() - TileOffsByDiagDir(down), STEAM_ENGINE, 0);
		const std::vector<MapLocation> places = AllRail();
		/* What of the lattice an answer newly reserved. */
		const Held before = TakeHeld(places);
		auto on_lattice = [&](const Held &held) {
			Path path;
			for (const auto &[at, bits] : held.tracks) {
				if (at.level != level || std::ranges::find(tiles, at.tile) == tiles.end()) continue;
				const auto old = before.tracks.find(at);
				if (old == before.tracks.end() || old->second != bits) path.emplace(at.tile, bits);
			}
			return path;
		};
		for (TileIndex s : in) {
			Stand(train, s, down);
			const FindDepotData depot = YapfLevelsFindNearestDepot(train, OnSurface(s), DiagDirToDiagTrackdir(down), OnSurface(INVALID_TILE), Trackdir::Invalid, 0, 0);
			lengths[below].push_back(depot.best_length);

			/* The depot behind the exit of the first line. */
			const TileIndex dest = At(LEN - 1, 0) + TileOffsByDiagDir(down) * 3;
			train->current_order.MakeGoToDepot(GetDepotIndex(dest), {});
			train->dest_tile = dest;
			const ReserveAnswer choice = AskReserving(train, TileAddByDiagDir(s, down), down, false, places);
			const ReserveAnswer wait = AskSafePlace(train, s, DiagDirToDiagTrackdir(down), false, false, places);
			paths[below].push_back(on_lattice(choice.held));
			paths[below].push_back(on_lattice(wait.held));
			made[below].emplace_back(choice.okay, wait.found);

			for (StationID station : stations) {
				train->current_order.MakeGoToStation(station);
				train->dest_tile = OrderTile(station);
				const ReserveAnswer to_station = AskReserving(train, TileAddByDiagDir(s, down), down, false, places);
				station_paths[below].push_back(on_lattice(to_station.held));
				station_made[below].emplace_back(to_station.okay, to_station.found);
			}
		}
	}

	for (size_t i = 0; i < lengths[0].size(); i++) {
		CAPTURE(i);
		CHECK((lengths[0][i] == UINT_MAX) == (lengths[1][i] == UINT_MAX));
		/* One climb of one step, where a way down leads up again, unless climbs cost nothing. */
		if (lengths[0][i] != UINT_MAX) CHECK(static_cast<int>(lengths[1][i] - lengths[0][i]) == (platforms ? 0 : 200));
		CHECK(made[0][i] == made[1][i]);
		CHECK(paths[0][2 * i] == paths[1][2 * i]);
		CHECK(paths[0][2 * i + 1] == paths[1][2 * i + 1]);
	}
	CHECK(station_made[0] == station_made[1]);
	REQUIRE(station_paths[0].size() == station_paths[1].size());
	for (size_t i = 0; i < station_paths[0].size(); i++) {
		CAPTURE(i);
		CHECK(station_paths[0][i] == station_paths[1][i]);
	}
}

TEST_CASE("Reservations follow a piece, a signal and a ramp that are removed and built", "[underground][search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	AddWayRound(town);
	town.at.OrderStation(town.below);
	_settings_game.pf.yapf.rail_look_ahead_max_signals = 0;
	const TileIndex under = TownLine::T(60, TownLine::Y + 3);
	const TileIndex up = TownLine::T(65, TownLine::Y + 3);
	const Trackdir against = DiagDirToDiagTrackdir(DiagDirection::NE);
	const DiagDirection exit = GetRailDepotDirection(town.at.depot);
	const TileIndex next = town.at.depot + TileOffsByDiagDir(exit);

	/* The reservation of the game's search, asked twice so that the second time uses what the first one kept. */
	auto ask = [&] {
		const std::vector<MapLocation> places = AllRail();
		const ReserveAnswer first = AskReserving(town.at.train, next, exit, false, places);
		const ReserveAnswer second = AskReserving(town.at.train, next, exit, false, places);
		CHECK(first == second);
		CHECK(first == AskReserving(town.at.train, next, exit, true, places));
		CHECK(first.okay);
		bool under_ground = false;
		for (const auto &[at, bits] : first.held.tracks) under_ground |= at.level == MapLevel::Underground;
		UpdateSignalsInBuffer();
		return std::pair{under_ground, first.target};
	};

	const auto through = ask();
	CHECK(through.first);
	LayNetSignal(MapLevel::Underground, under, against, SignalType::PathOneWay);
	const auto round = ask();
	CHECK_FALSE(round.first);
	REQUIRE(Command<Commands::RemoveUndergroundSignal>::Do(NET_FLAGS, under, Track::X).Succeeded());
	CHECK(ask() == through);
	REQUIRE(Command<Commands::RemoveUndergroundRail>::Do(NET_FLAGS, under, Track::X).Succeeded());
	CHECK(ask() == round);
	BuildNetTrack(MapLevel::Underground, under, Track::X);
	CHECK(ask() == through);
	UpdateSignalsInBuffer();
	REQUIRE(Command<Commands::LandscapeClear>::Do(NET_FLAGS, up).Succeeded());
	CHECK(ask() == round);
	LayMouth(up, DiagDirection::NE);
	CHECK(ask() == through);
}

namespace {

/** A platform of three tiles on the plane of the side branch of a town line. */
StationID TownStationBelow()
{
	return BuildBelow(TownLine::T(58, TownLine::Y + 3), 3);
}

/** Whether the front of a train is on a platform underground of a station. */
bool AtBelow(const Train *train, StationID station)
{
	const Train *front = train->GetMovingFront();
	return front->level == MapLevel::Underground && GetRailStationAt(front->GetLocation()) == station;
}

} // namespace

TEST_CASE("A train finds a station underground through a ramp", "[underground][search][station-search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	const StationID station = TownStationBelow();
	/* Signals on the way: none, block or path signals in the street before the ramp. */
	const int signals = GENERATE(0, 1, 2);
	CAPTURE(signals);
	if (signals != 0) {
		LayNetSignal(MapLevel::Surface, TownLine::T(53, TownLine::Y + 3), DiagDirToDiagTrackdir(DiagDirection::SW),
				signals == 1 ? SignalType::Block : SignalType::PathOneWay);
	}

	SECTION("the search takes the way down") {
		town.at.OrderStation(station);
		bool found = false;
		CHECK(town.at.Choose(&found) == town.turn);
		CHECK(found);
	}
	SECTION("a train runs there from its depot") {
		AddOrder(town.at.train, StationOrder(station));
		CHECK(Runs(game, town.at.train, [&] { return AtBelow(town.at.train, station); }));
		CHECK_FALSE(town.at.train->vehicle_flags.Test(VehicleFlag::PathfinderLost));
	}
	SECTION("a train with its back to it turns round") {
		/* In the street past the second ramp, heading away. */
		town.at.OrderStation(station);
		Stand(town.at.train, TownLine::T(70, TownLine::Y + 3), DiagDirection::SW);
		CHECK(YapfTrainCheckReverse(town.at.train));
		Stand(town.at.train, TownLine::T(70, TownLine::Y + 3), DiagDirection::NE);
		CHECK_FALSE(YapfTrainCheckReverse(town.at.train));
	}
}

TEST_CASE("A train below finds a platform underground ahead of it and behind it", "[underground][search][station-search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	const StationID station = TownStationBelow();
	town.at.OrderStation(station);
	Train *train = town.at.train;
	/* On the plane between the second ramp and the platforms. */
	const TileIndex at = TownLine::T(62, TownLine::Y + 3);
	for (DiagDirection heading : {DiagDirection::NE, DiagDirection::SW}) {
		CAPTURE(to_underlying(heading));
		Stand(train, at, heading);
		train->level = MapLevel::Underground;
		CHECK(YapfTrainCheckReverse(train) == (heading == DiagDirection::SW));
	}
}

TEST_CASE("The answer follows platforms underground that are removed and built in a running game", "[underground][search][station-search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	const StationID station = TownStationBelow();
	town.at.OrderStation(station);
	bool found = false;
	CHECK(town.at.Choose(&found) == town.turn);
	CHECK(found);

	REQUIRE(Command<Commands::RemoveFromUndergroundRailStation>::Do(NET_FLAGS, TownLine::T(58, TownLine::Y + 3), TownLine::T(60, TownLine::Y + 3), true).Succeeded());
	town.at.Choose(&found);
	CHECK_FALSE(found);

	CHECK(TownStationBelow() != StationID::Invalid());
	town.at.OrderStation(GetRailStationAt({MapLevel::Underground, TownLine::T(58, TownLine::Y + 3)}));
	CHECK(town.at.Choose(&found) == town.turn);
	CHECK(found);
}

TEST_CASE("A train skips a station underground that has no platform left", "[underground][search][station-search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	const StationID station = TownStationBelow();
	AddOrder(town.at.train, StationOrder(station));
	AddOrder(town.at.train, StationOrder(town.below));
	REQUIRE(Command<Commands::RemoveFromUndergroundRailStation>::Do(NET_FLAGS, TownLine::T(58, TownLine::Y + 3), TownLine::T(60, TownLine::Y + 3), true).Succeeded());
	REQUIRE(Station::Get(station)->train_station.tile == INVALID_TILE);
	CHECK(Runs(game, town.at.train, [&] { return town.at.train->last_station_visited == town.below; }));
}

TEST_CASE("A second train takes the free platform underground beside a taken one, or waits", "[underground][search][station-search]")
{
	const uint8_t tracks = GENERATE(uint8_t{1}, uint8_t{2});
	CAPTURE(tracks);
	TrainGame game;
	game.Flatten(0);
	NewTown(TileXY(20, 20), "Borowice");
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };
	const Trackdir along = DiagDirToDiagTrackdir(DiagDirection::SW);

	LayDepot(T(50), DiagDirection::SW);
	LayPath(MapLevel::Surface, {T(50), T(53)});
	LayNetSignal(MapLevel::Surface, T(52), along, SignalType::PathOneWay);
	LayMouth(T(53), DiagDirection::SW);
	LayPath(MapLevel::Underground, {T(53), T(58)});
	if (tracks == 2) {
		BuildNetTrack(MapLevel::Underground, T(55), TrackBetween(DiagDirection::NE, DiagDirection::SE));
		LayPath(MapLevel::Underground, {T(55), T(55, 61), T(58, 61)});
	}
	const StationID station = BuildBelow(T(58), 4, StationID::Invalid(), tracks);
	UpdateSignalsInBuffer();

	Train *first = game.BuildTrain(T(50));
	AddOrder(first, StationOrder(station));
	game.Start(first);
	StopTrainWhen(game, first, [&] { return first->GetMovingFront()->tile == T(61) || first->GetMovingFront()->tile == T(61, 61); });
	REQUIRE(AtBelow(first, station));
	const uint taken = TileY(first->GetMovingFront()->tile);
	for (uint x = 58; x < 62; x++) CHECK(HasPlatformReservationAt({MapLevel::Underground, T(x, taken)}));

	Train *second = game.BuildTrain(T(50));
	AddOrder(second, StationOrder(station));
	if (tracks == 2) {
		const uint free = taken == 60 ? 61 : 60;
		CHECK(Runs(game, second, [&] { return second->GetMovingFront()->tile == T(61, free) && AtBelow(second, station); }));
		for (uint x = 58; x < 62; x++) CHECK(HasPlatformReservationAt({MapLevel::Underground, T(x, free)}));
	} else {
		CHECK_FALSE(Runs(game, second, [&] { return second->GetMovingFront()->level == MapLevel::Underground; }, 3000));
	}
	CHECK_FALSE(first->vehstatus.Test(VehState::Crashed));
	CHECK_FALSE(second->vehstatus.Test(VehState::Crashed));
}

#ifdef UNIX
namespace {

/** The rounds and the open and closed nodes of every search a call makes, read from the game's debug output. */
template <class Tcall>
std::vector<std::string> SearchSizes(Tcall call)
{
	std::FILE *output = std::tmpfile();
	REQUIRE(output != nullptr);
	std::fflush(stderr);
	const int saved = dup(fileno(stderr));
	dup2(fileno(output), fileno(stderr));
	SetDebugString("yapf=3", [](std::string_view) {});
	call();
	SetDebugString("yapf=0", [](std::string_view) {});
	std::fflush(stderr);
	dup2(saved, fileno(stderr));
	close(saved);

	std::vector<std::string> sizes;
	std::rewind(output);
	std::array<char, 512> buffer;
	while (std::fgets(buffer.data(), buffer.size(), output) != nullptr) {
		const std::string_view line{buffer.data()};
		const size_t from = line.find(" - ");
		const size_t to = line.find(" - CHR");
		if (line.find("[YAPF") == std::string_view::npos || from == std::string_view::npos || to == std::string_view::npos) continue;
		sizes.emplace_back(line.substr(from, to - from));
	}
	std::fclose(output);
	return sizes;
}

} // namespace

/* The surface search aims at the platforms on the surface, whatever a station has underground. */
TEST_CASE("Platforms underground do not change the search of a train that can reach no ramp", "[underground][search][station-search]")
{
	TrainGame game;
	game.Flatten(0);
	NewTown(TileXY(20, 20), "Borowice");
	_settings_game.station.distant_join_stations = true;
	_settings_game.station.station_spread = 32;
	auto T = [](uint x, uint y = 80) { return TileXY(x, y); };
	/* A junction with a long way and a short one to the station, and nothing that leads down. */
	LayDepot(T(40), DiagDirection::SW);
	LayPath(MapLevel::Surface, {T(40), T(72)});
	BuildNetTrack(MapLevel::Surface, T(44), TrackBetween(DiagDirection::NE, DiagDirection::SE));
	LayPath(MapLevel::Surface, {T(44), T(44, 84), T(60, 84), T(60, 80), T(61, 80)});
	const StationID station = LayStation(T(66), Axis::X);
	Junction at{game};
	at.Build(T(40));
	at.OrderStation(station);

	auto ask = [&] {
		YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
		at.Choose();
		YapfTrainCheckReverse(at.train);
	};
	Stand(at.train, T(42), DiagDirection::SW);
	const auto before = SearchSizes(ask);
	REQUIRE(before.size() == 2);

	/* Lower platforms nearer to the train than the upper one, which no track leads to. */
	BuildBelow(T(46, 90), 3, station);
	CHECK(SearchSizes(ask) == before);
}
#endif /* UNIX */

TEST_CASE("A train that can reach only the lower part of a station finds it", "[underground][search][station-search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	_settings_game.station.distant_join_stations = true;
	_settings_game.station.station_spread = 32;
	/* The upper part stands on a line of its own, the lower one on the side branch. */
	LayPath(MapLevel::Surface, {TownLine::T(54, 74), TownLine::T(64, 74)});
	const StationID station = LayStation(TownLine::T(58, 74), Axis::X);
	BuildBelow(TownLine::T(58, TownLine::Y + 3), 3, station);
	town.at.OrderStation(station);
	bool found = false;
	CHECK(town.at.Choose(&found) == town.turn);
	CHECK(found);
}

/*
 * The surface part of a station lies far to one side, a platform below near the other way at a junction: a search that
 * aimed at the surface part would go to the platform on its side though it is the farther one.
 */
TEST_CASE("The search over both levels aims at both levels of a station and takes its nearer platform", "[underground][search][station-search]")
{
	TrainGame game;
	game.Flatten(0);
	NewTown(TileXY(20, 20), "Borowice");
	_settings_game.station.distant_join_stations = true;
	_settings_game.station.station_spread = 48;
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };

	LayPath(MapLevel::Surface, {T(48, 90), T(54, 90)});
	const StationID station = LayStation(T(50, 90), Axis::X);
	LayDepot(T(40), DiagDirection::SW);
	LayPath(MapLevel::Surface, {T(40), T(45)});
	LayMouth(T(45), DiagDirection::SW);
	LayPath(MapLevel::Underground, {T(45), T(50)});
	BuildNetTrack(MapLevel::Underground, T(50), TrackBetween(DiagDirection::NE, DiagDirection::NW));
	BuildNetTrack(MapLevel::Underground, T(50), TrackBetween(DiagDirection::NE, DiagDirection::SE));
	LayPath(MapLevel::Underground, {T(50), T(50, 57)});
	LayPath(MapLevel::Underground, {T(50), T(50, 68)});
	/* A spur off the short way, so that the search judges that way before it sees the platform on it. */
	BuildNetTrack(MapLevel::Underground, T(50, 58), TrackBetween(DiagDirection::SE, DiagDirection::SW));
	BuildNetTrack(MapLevel::Underground, T(51, 58), Track::X);
	for (uint y : {55, 66}) {
		REQUIRE(Command<Commands::BuildUndergroundRailStation>::Do(NET_FLAGS, T(50, y), RAILTYPE_RAIL, Axis::Y, 1, 3, station, false).Succeeded());
	}
	UpdateSignalsInBuffer();

	Train *train = game.BuildTrain(T(40));
	AddOrder(train, StationOrder(station));
	REQUIRE(Runs(game, train, [&] { return AtBelow(train, station); }));
	CHECK(TileY(train->GetMovingFront()->tile) < 60);
}

/* A platform too short for the train costs what it costs on the surface, so the train takes the longer one. */
TEST_CASE("A train takes the platform underground that fits it", "[underground][search][station-search]")
{
	TrainGame game;
	game.Flatten(0);
	NewTown(TileXY(20, 20), "Borowice");
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };

	LayDepot(T(50), DiagDirection::SW);
	LayPath(MapLevel::Surface, {T(50), T(53)});
	LayMouth(T(53), DiagDirection::SW);
	LayPath(MapLevel::Underground, {T(53), T(58)});
	BuildNetTrack(MapLevel::Underground, T(55), TrackBetween(DiagDirection::NE, DiagDirection::SE));
	LayPath(MapLevel::Underground, {T(55), T(55, 61), T(58, 61)});
	/* Straight on one tile, round the corner three. */
	const StationID station = BuildBelow(T(58), 1);
	REQUIRE(Command<Commands::BuildUndergroundRailStation>::Do(NET_FLAGS, T(58, 61), RAILTYPE_RAIL, Axis::X, 1, 3, station, false).Succeeded());
	UpdateSignalsInBuffer();

	Train *train = game.BuildTrain(T(50));
	AddOrder(train, StationOrder(station));
	REQUIRE(Runs(game, train, [&] { return AtBelow(train, station); }));
	CHECK(TileY(train->GetMovingFront()->tile) == 61);
}

/* Case 6 of the other fork's station tests, adapted: the destination is the station, not the tile its sign is at. */
TEST_CASE("A train finds a platform underground though the station's sign stands far from it", "[underground][search][station-search]")
{
	TrainGame game;
	game.Flatten(0);
	TownLine town{game};
	const StationID station = TownStationBelow();
	/* Behind the train and off any track. */
	Station::Get(station)->xy = TileXY(20, TownLine::Y - 10);
	town.at.OrderStation(station);
	/* The daily look at where the order leads finds no tile on the surface and keeps the sign. */
	town.at.train->OnNewEconomyDay();
	CHECK(town.at.train->dest_tile == Station::Get(station)->xy);
	bool found = false;
	CHECK(town.at.Choose(&found) == town.turn);
	CHECK(found);
}
