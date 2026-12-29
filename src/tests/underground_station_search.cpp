/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_station_search.cpp How trains find, pass and reserve the platforms of stations underground. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_station_util.h"
#include "underground_net_util.h"

#include "../company_func.h"
#include "../pathfinder/follow_track.hpp"
#include "../underground/underground_map.h"

#include "../safeguards.h"

namespace {

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

/** A line whose plane carries platforms from a number of tiles past the ramp down. */
struct PlatformLine : TrainLine {
	static constexpr uint BEFORE = 3; ///< Plane tiles between the ramp and the platforms.

	PlatformLine(TrainGame &game, DiagDirection down) : TrainLine{down, 4}
	{
		this->plane = 12;
		this->Build(game);
		NewTown(TileXY(20, 20), "Borowice");
	}

	/** The index of the platform tile \c i tiles along the line. */
	uint Platform(uint i) const { return this->MouthDown() + this->height + 1 + BEFORE + i; }

	StationID Station(uint from, uint length, bool adjacent = false) const
	{
		return Platforms(this->Tile(this->Platform(from)), this->Tile(this->Platform(from + length - 1)), StationID::Invalid(), adjacent);
	}
};

/** A path signal on a tile of a line, on whichever level the line is there, facing those who go down the line. */
void PathSignal(const TrainLine &line, uint i)
{
	LayNetSignal(line.At(i).level, line.Tile(i), DiagDirToDiagTrackdir(line.down), SignalType::PathOneWay);
}

/** Whether any track underground is reserved, anywhere. */
bool AnyReservedBelow()
{
	return std::ranges::any_of(GetUndergroundPieces(), [](const auto &entry) { return entry.second.rail.reservation.Any(); });
}

/** How many of the four platform tiles from Platform(0) on are reserved. */
uint ReservedTiles(const PlatformLine &line)
{
	uint reserved = 0;
	for (uint i = 0; i < 4; i++) reserved += HasPlatformReservationAt(line.At(line.Platform(i))) ? 1 : 0;
	return reserved;
}

/**
 * A train whose path leads over a platform of four tiles to a signal further on, standing on the surface.
 * @param signal The tile of that signal; by default two tiles past the platform, on the plane.
 */
Train *TrainBeforePlatform(TrainGame &game, const PlatformLine &line, uint signal = 0)
{
	_settings_game.pf.reserve_paths = true;
	PathSignal(line, 3);
	PathSignal(line, signal != 0 ? signal : line.Platform(6));
	UpdateSignalsInBuffer();
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	StopTrainWhen(game, train, [&] { return train->GetMovingFront()->track != Track::Depot && line.IndexOf(train->GetMovingFront()->tile) == 5; });
	return train;
}

void Go(Train *train)
{
	train->vehstatus.Reset(VehState::Stopped);
}

} // namespace

TEST_CASE("The follower passes a platform underground in one step", "[underground][station-search]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));
	TrainGame game;
	PlatformLine line{game, down};
	line.Station(0, 4);
	const Trackdir along = DiagDirToDiagTrackdir(down);
	CFollowTrackRailLevels ft(_current_company, RailTypes{RAILTYPE_RAIL});

	/* From the tile before, from the platform itself and from the far side. */
	const std::array<std::tuple<uint, Trackdir, uint, int>, 3> steps{{
		{line.Platform(0) - 1, along, line.Platform(3), 3},
		{line.Platform(1), along, line.Platform(3), 1},
		{line.Platform(3) + 1, ReverseTrackdir(along), line.Platform(0), 3},
	}};
	for (const auto &[from, trackdir, to, skipped] : steps) {
		CAPTURE(from, to);
		REQUIRE(ft.Follow(line.At(from), trackdir));
		CHECK(ft.is_station);
		CHECK(MapLocation{ft.new_level, ft.new_tile} == line.At(to));
		CHECK(ft.tiles_skipped == skipped);
		CHECK(ft.new_td_bits == TrackdirBits{trackdir});
	}

	/* The plain track past the platform is one tile a step again. */
	REQUIRE(ft.Follow(line.At(line.Platform(3)), along));
	CHECK_FALSE(ft.is_station);
	CHECK(ft.tiles_skipped == 0);
}

TEST_CASE("Platforms of two stations underground that meet end on their own", "[underground][station-search]")
{
	TrainGame game;
	PlatformLine line{game, DiagDirection::SW};
	line.Station(0, 2);
	line.Station(2, 2, true);
	CFollowTrackRailLevels ft(_current_company, RailTypes{RAILTYPE_RAIL});

	REQUIRE(ft.Follow(line.At(line.Platform(0) - 1), DiagDirToDiagTrackdir(line.down)));
	CHECK(ft.new_tile == line.Tile(line.Platform(1)));
	CHECK(ft.tiles_skipped == 1);
}

TEST_CASE("A reservation anywhere on a platform underground masks it", "[underground][station-search]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const uint held = GENERATE(0u, 1u, 3u);
	CAPTURE(to_underlying(down), held);
	TrainGame game;
	PlatformLine line{game, down};
	line.Station(0, 4);
	CFollowTrackFreeRailLevels ft(_current_company, RailTypes{RAILTYPE_RAIL});
	const Trackdir along = DiagDirToDiagTrackdir(down);

	REQUIRE(ft.Follow(line.At(line.Platform(0) - 1), along));
	CHECK(ft.MaskReservedTracks());

	SetPlatformReservationAt(line.At(line.Platform(held)), true);
	REQUIRE(ft.Follow(line.At(line.Platform(0) - 1), along));
	CHECK_FALSE(ft.MaskReservedTracks());
	CHECK(ft.err == CFollowTrackFreeRailLevels::ErrorCode::Reserved);
}

TEST_CASE("A path reserves a whole platform underground and releases it behind the train", "[underground][station-search]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));
	TrainGame game;
	PlatformLine line{game, down};
	line.Station(0, 4);
	Train *train = TrainBeforePlatform(game, line);
	REQUIRE(FollowTrainReservation(train).GetLocation() == line.At(line.Platform(6) - 1));
	CHECK(ReservedTiles(line) == 4);

	Go(train);
	game.RunUntil([&] {
		const Train *front = train->GetMovingFront();
		return front->level == MapLevel::Underground && line.IndexOf(front->tile) == line.Platform(1);
	}, [&] { line.Check(train); });
	CHECK(ReservedTiles(line) == 4);
	game.RunUntil([&] {
		const Train *back = train->GetMovingBack();
		return back->level == MapLevel::Underground && line.IndexOf(back->tile) == line.Platform(4);
	});
	CHECK(ReservedTiles(line) == 0);
}

TEST_CASE("A train without signals leaves no platform underground reserved behind it", "[underground][station-search]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));
	TrainGame game;
	PlatformLine line{game, down};
	line.Station(0, 4);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	game.RunUntil([&] { return line.Inside(train, line.Last()); }, [&] { line.Check(train); });
	CHECK_FALSE(AnyReservedBelow());
}

TEST_CASE("A train turns round at a platform underground and leaves nothing reserved", "[underground][station-search]")
{
	TrainGame game;
	NewTown(TileXY(20, 20), "Borowice");
	TrainLine line{.down = DiagDirection::SW, .height = 2, .end = LineEnd::Underground};
	line.Build(game);
	Platforms(line.Tile(line.Last() - 3), line.Tile(line.Last()));
	const bool reserve = GENERATE(false, true);
	_settings_game.pf.reserve_paths = reserve;
	CAPTURE(reserve);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	bool below = false;
	game.RunUntil([&] { return below && line.Inside(train, 0); }, [&] { below |= train->GetMovingFront()->level == MapLevel::Underground && line.IndexOf(train->GetMovingFront()->tile) == line.Last(); });
	CHECK_FALSE(AnyReservedBelow());
}

TEST_CASE("A train crashed on a platform underground leaves nothing reserved when it is cleared away", "[underground][station-search]")
{
	/* Where the front of the train is when it crashes: on the platform's second tile, or just past the platform. */
	const uint stop = GENERATE(1u, 3u, 4u);
	CAPTURE(stop);
	TrainGame game;
	PlatformLine line{game, DiagDirection::SW};
	line.Station(0, 4);
	Train *train = TrainBeforePlatform(game, line);
	Go(train);
	StopTrainWhen(game, train, [&] {
		const Train *front = train->GetMovingFront();
		return front->level == MapLevel::Underground && line.IndexOf(front->tile) == line.Platform(stop);
	});
	REQUIRE(AnyReservedBelow());
	const VehicleID id = train->index;
	train->Crash(false);
	game.RunUntil([&] { return Train::GetIfValid(id) == nullptr; });
	CHECK_FALSE(AnyReservedBelow());
}

TEST_CASE("A company gone bankrupt leaves nothing reserved on the platforms it had underground", "[underground][station-search]")
{
	TrainGame game;
	PlatformLine line{game, DiagDirection::SW};
	line.Station(0, 4);
	TrainBeforePlatform(game, line);
	REQUIRE(AnyReservedBelow());
	/* As the game does it: nobody plays the company that goes. */
	_local_company = COMPANY_SPECTATOR;
	ChangeOwnershipOfCompanyItems(game.company->index, INVALID_OWNER);
	CHECK_FALSE(AnyReservedBelow());
}

/* A tile left reserved by nobody behind the train hides it from the walk that starts in the middle of what is reserved. */
TEST_CASE("A path that passes a platform underground holds every tile of it", "[underground][station-search]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const uint tile_of_platform = GENERATE(0u, 1u, 3u);
	const int tool = GENERATE(range(0, 5));
	CAPTURE(to_underlying(down), tile_of_platform, tool);
	TrainGame game;
	PlatformLine line{game, down};
	line.Station(0, 4);
	Train *train = TrainBeforePlatform(game, line);
	const uint behind = line.IndexOf(train->GetMovingBack()->tile) - 1;
	REQUIRE(TryReserveRailTrack(line.At(behind), line.GetTrack()));
	const TileIndex tile = line.Tile(line.Platform(tile_of_platform));
	REQUIRE(GetTrainForReservation({MapLevel::Underground, tile}, line.GetTrack()) == nullptr);

	const auto pieces = GetUndergroundPieces();
	auto command = [&](DoCommandFlags flags) -> CommandCost {
		switch (tool) {
			case 0: return Command<Commands::RemoveFromUndergroundRailStation>::Do(flags, tile, tile, false);
			case 1: return Command<Commands::RemoveFromUndergroundRailStation>::Do(flags, tile, tile, true);
			case 2: return Command<Commands::ClearUndergroundArea>::Do(flags, tile, tile, false);
			case 3: return Command<Commands::ConvertUndergroundRail>::Do(flags, tile, tile, RAILTYPE_ELECTRIC, false);
			default: return Command<Commands::BuildUndergroundRailStation>::Do(flags, tile, RAILTYPE_RAIL, OtherAxis(DiagDirToAxis(down)), 1, 1, StationID::Invalid(), false);
		}
	};
	for (DoCommandFlags flags : {DoCommandFlags{}, DoCommandFlags{DoCommandFlag::Execute}}) {
		const CommandCost cost = command(flags);
		CHECK(cost.Failed());
		CHECK(cost.GetErrorMessage() == STR_ERROR_TRAIN_IN_THE_WAY);
		CHECK(GetUndergroundPieces() == pieces);
	}
}

/*
 * A tile left reserved by nobody right behind the platform, as a train leaves one that turned round before a one-way
 * signal there: neither end of what is reserved together has the train, and its path starts ahead of these tiles.
 */
TEST_CASE("A train on a platform underground holds the tiles behind it", "[underground][station-search]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const int tool = GENERATE(range(0, 4));
	CAPTURE(to_underlying(down), tool);
	TrainGame game;
	PlatformLine line{game, down};
	line.Station(0, 6);
	Train *train = TrainBeforePlatform(game, line, line.Platform(8));
	Go(train);
	StopTrainWhen(game, train, [&] {
		const Train *front = train->GetMovingFront();
		return front->level == MapLevel::Underground && line.IndexOf(front->tile) == line.Platform(4);
	});
	REQUIRE(FollowTrainReservation(train).GetLocation() == line.At(line.Platform(7)));
	REQUIRE(TryReserveRailTrack(line.At(line.Platform(0) - 1), line.GetTrack()));
	const TileIndex tile = line.Tile(line.Platform(0));
	REQUIRE(GetTrainForReservation({MapLevel::Underground, tile}, line.GetTrack()) == nullptr);

	const auto pieces = GetUndergroundPieces();
	auto command = [&](DoCommandFlags flags) -> CommandCost {
		switch (tool) {
			case 0: return Command<Commands::RemoveFromUndergroundRailStation>::Do(flags, tile, tile, false);
			case 1: return Command<Commands::RemoveFromUndergroundRailStation>::Do(flags, tile, tile, true);
			case 2: return Command<Commands::ConvertUndergroundRail>::Do(flags, tile, tile, RAILTYPE_ELECTRIC, false);
			default: return Command<Commands::BuildUndergroundRailStation>::Do(flags, tile, RAILTYPE_RAIL, OtherAxis(DiagDirToAxis(down)), 1, 1, StationID::Invalid(), false);
		}
	};
	for (DoCommandFlags flags : {DoCommandFlags{}, DoCommandFlags{DoCommandFlag::Execute}}) {
		const CommandCost cost = command(flags);
		CHECK(cost.Failed());
		CHECK(cost.GetErrorMessage() == STR_ERROR_TRAIN_IN_THE_WAY);
		CHECK(GetUndergroundPieces() == pieces);
	}
}

/* The path of a train on a platform below is freed and reserved again around a station built on the surface. */
TEST_CASE("Building a surface station in the path of a train on a platform underground keeps the platform held", "[underground][station-search]")
{
	/* The front on the platform, or past it with the end of the train still on it. */
	const uint stop = GENERATE(1u, 4u);
	CAPTURE(stop);
	TrainGame game;
	PlatformLine line{game, DiagDirection::SW};
	line.Station(0, 4);
	/* The path goes on up the far ramp to a signal in the street there. */
	const uint far = line.MouthUp() + 4;
	auto build = [&](uint8_t length) {
		const CommandCost cost = Command<Commands::BuildRailStation>::Do(STATION_EXECUTE, line.Tile(far), RAILTYPE_RAIL, Axis::X, 1, length, STAT_CLASS_DFLT, 0, StationID::Invalid(), false);
		INFO(cost.GetErrorMessage().base());
		REQUIRE(cost.Succeeded());
	};
	build(1);
	Train *train = TrainBeforePlatform(game, line, far + 3);
	Go(train);
	StopTrainWhen(game, train, [&] {
		const Train *front = train->GetMovingFront();
		return front->level == MapLevel::Underground && line.IndexOf(front->tile) == line.Platform(stop);
	});
	REQUIRE(ReservedTiles(line) == 4);
	REQUIRE(GetReservedTrackbits(line.At(far)).Any());

	/* A station built longer over a tile of the path frees the path and reserves it again. */
	build(2);
	CHECK(ReservedTiles(line) == 4);
	CHECK(HasStationReservation(line.Tile(far)));
}

/* With the way on taken there is no path to reserve again, and the platform under the train is held all the same. */
TEST_CASE("Building a surface station in the path of a train keeps its platform underground held though no path is left", "[underground][station-search]")
{
	TrainGame game;
	PlatformLine line{game, DiagDirection::SW};
	line.Station(0, 4);
	const uint far = line.MouthUp() + 4;
	auto build = [&](uint8_t length) {
		REQUIRE(Command<Commands::BuildRailStation>::Do(STATION_EXECUTE, line.Tile(far), RAILTYPE_RAIL, Axis::X, 1, length, STAT_CLASS_DFLT, 0, StationID::Invalid(), false).Succeeded());
	};
	build(1);
	Train *train = TrainBeforePlatform(game, line, far + 3);
	Go(train);
	StopTrainWhen(game, train, [&] {
		const Train *front = train->GetMovingFront();
		return front->level == MapLevel::Underground && line.IndexOf(front->tile) == line.Platform(1);
	});
	REQUIRE(ReservedTiles(line) == 4);
	/* Another train's path begins at the red signal the path ends before. */
	REQUIRE(TryReserveRailTrack(line.At(far + 3), line.GetTrack()));
	SetSignalStateAt(line.At(far + 3), DiagDirToDiagTrackdir(line.down), SignalState::Red);

	build(2);
	REQUIRE_FALSE(HasStationReservation(line.Tile(far)));
	CHECK(ReservedTiles(line) == 4);
}

/* The train is at neither end of what is reserved: the platform is walked for it, as one on the surface. */
TEST_CASE("The train that holds a platform underground is found from any tile of it", "[underground][station-search]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));
	TrainGame game;
	PlatformLine line{game, down};
	line.Station(0, 6);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	StopTrainWhen(game, train, [&] {
		const Train *front = train->GetMovingFront();
		return front->level == MapLevel::Underground && line.IndexOf(front->tile) == line.Platform(3);
	});
	SetWholePlatformReservationAt(line.At(line.Platform(0)), true);

	Vehicle *found = nullptr;
	FollowTrainReservation(train, &found);
	CHECK(found == train);
	for (uint i = 0; i < 6; i++) {
		CAPTURE(i);
		CHECK(GetTrainForReservation(line.At(line.Platform(i)), line.GetTrack()) == train);
	}
}

/* As on the surface, a train that turns round holds the platform ahead of it even where it gets no path further. */
TEST_CASE("A train that turns round on a platform underground holds the platform ahead of it", "[underground][station-search]")
{
	TrainGame game;
	NewTown(TileXY(20, 20), "Borowice");
	TrainLine line{.down = DiagDirection::SW, .height = 2, .end = LineEnd::Underground};
	line.Build(game);
	Platforms(line.Tile(line.Last() - 3), line.Tile(line.Last()));
	_settings_game.pf.reserve_paths = true;
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	StopTrainWhen(game, train, [&] {
		const Train *front = train->GetMovingFront();
		return front->level == MapLevel::Underground && line.IndexOf(front->tile) == line.Last() - 1;
	});
	/* Nothing of the platform held, and the way off it taken. */
	SetWholePlatformReservationAt(line.At(line.Last()), false);
	REQUIRE(TryReserveRailTrack(line.At(line.Last() - 4), line.GetTrack()));

	REQUIRE(Command<Commands::ReverseTrainDirection>::Do(STATION_EXECUTE, train->index, false).Succeeded());
	REQUIRE(train->GetMovingFront()->GetVehicleTrackdir() == ReverseTrackdir(DiagDirToDiagTrackdir(line.down)));
	/* The train of two tiles stands on the middle of the platform; the tile ahead of it is the first of the platform. */
	CHECK(HasPlatformReservationAt(line.At(line.Last() - 3)));
}

/* The path ahead is given up as a whole, the platform on it too. */
TEST_CASE("A train that turns round before a platform underground on its path leaves it free", "[underground][station-search]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));
	TrainGame game;
	PlatformLine line{game, down};
	line.Station(0, 4);
	Train *train = TrainBeforePlatform(game, line);
	REQUIRE(ReservedTiles(line) == 4);
	REQUIRE(Command<Commands::ReverseTrainDirection>::Do(STATION_EXECUTE, train->index, false).Succeeded());
	CHECK_FALSE(AnyReservedBelow());
}
