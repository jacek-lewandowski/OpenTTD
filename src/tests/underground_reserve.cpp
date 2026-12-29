/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_reserve.cpp Reserved paths run through a mouth, with the game's own bits. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_line_util.h"
#include "underground_net_util.h"
#include "underground_train_util.h"
#include "../pbs.h"
#include "../safeguards.h"

namespace {

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

/** Forget the trains a test has looked up before one of them is deleted. */
std::array<VehicleID, 2> Ids(const Train *first, const Train *second) { return {first->index, second->index}; }

} // namespace

TEST_CASE("The track reserved under a moving train follows it through both mouths and is released behind it", "[underground][reserve]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* Turned around as a whole, or backing up as it stands. */
	const bool flip = GENERATE(false, true);
	TrainGame game;
	_settings_game.difficulty.train_flip_reverse_allowed = flip ? TrainFlipReversingAllowed::All : TrainFlipReversingAllowed::None;
	TrainLine line{down, 4};
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	auto look = [&] { CheckReservedUnder(line, {train}); };
	auto front_at = [&](uint i) { return train->GetMovingFront()->track != Track::Depot && train->GetMovingFront()->tile == line.Tile(i); };

	SECTION("there and back") {
		game.RunUntil([&] { return line.Inside(train, line.Last()); }, look);
		game.RunUntil([&] { return line.Inside(train, 0); }, look);
	}
	SECTION("turned round on the way") {
		const uint at = GENERATE_COPY(line.MouthDown(), line.MouthDown() + 2, line.MouthDown() + 8, line.MouthUp());
		CAPTURE(at);
		game.RunUntil([&] { return front_at(at); }, look);
		REQUIRE(Command<Commands::ReverseTrainDirection>::Do(DoCommandFlag::Execute, train->index, false).Succeeded());
		look();
		game.RunUntil([&] { return line.Inside(train, 0); }, look);
	}
}

TEST_CASE("Wrecks below keep their track reserved until they are cleared away", "[underground][reserve]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* They meet on the plane, or with the line ending at a ramp's foot, on the ramp. */
	const uint plane = GENERATE(16U, 0U);
	TrainGame game;
	TrainLine line{down, plane == 0 ? 12U : 2U};
	line.plane = plane;
	line.Build(game);

	Train *first = game.BuildTrain(line.Tile(0));
	Train *second = game.BuildTrain(line.Tile(line.Last()));
	const auto ids = Ids(first, second);
	game.ForceStart(first);
	game.ForceStart(second);
	game.RunUntil([&] { return first->vehstatus.Test(VehState::Crashed); });
	REQUIRE(second->vehstatus.Test(VehState::Crashed));
	REQUIRE((first->level != MapLevel::Surface && second->level != MapLevel::Surface));

	/* A wreck goes away a part at a time, and each part releases what no other part stands on. */
	auto look = [&] { CheckReservedUnder(line, {Train::GetIfValid(ids[0]), Train::GetIfValid(ids[1])}); };
	look();
	game.RunUntil([&] { return Train::GetIfValid(ids[0]) == nullptr && Train::GetIfValid(ids[1]) == nullptr; }, look);
}

TEST_CASE("A train waits in its depot while a path is reserved in the mouth right in front", "[underground][reserve]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TrainGame game;
	TrainLine line{down, 2};
	line.street = 0;
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	CHECK(TryPathReserve(train));
	SetDepotReservation(line.Tile(0), false);
	LayReservation(line.At(line.MouthDown()), line.GetTrack());
	CHECK_FALSE(TryPathReserve(train));
}

TEST_CASE("A reserved path is followed through a mouth from either end", "[underground][reserve]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TrainGame game;
	TrainLine line{down, 3};
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);

	const uint mouth = line.MouthDown();
	const uint far = mouth + line.height + 4; // On the plane.
	const Trackdir forward = DiagDirToDiagTrackdir(down);
	const Track track = line.GetTrack();
	auto front_at = [&](uint i) { return train->GetMovingFront()->track != Track::Depot && train->GetMovingFront()->tile == line.Tile(i); };

	auto reserve = [&](uint from, uint to) {
		for (uint i = from; i <= to; i++) REQUIRE(TryReserveRailTrack(line.At(i), track));
	};
	/* Freeing the path ahead of the train frees it to its far end, and no track under the train. */
	auto free_ahead = [&](uint from, uint to) {
		FreeTrainTrackReservation(train);
		for (uint i = from; i <= to; i++) {
			CAPTURE(i);
			CHECK(GetReservedTrackbits(line.At(i)).None());
		}
		CheckReservedUnder(line, {train});
	};

	SECTION("from the surface down") {
		const uint at = mouth - 2;
		game.RunUntil([&] { return front_at(at); });
		reserve(at + 1, far);
		/* Neither twice nor across the path. */
		CHECK_FALSE(TryReserveRailTrack(line.At(mouth), track));

		const PBSTileInfo end = FollowTrainReservation(train);
		CHECK(end.GetLocation() == line.At(far));
		CHECK(end.trackdir == forward);
		for (uint i : {at, mouth, mouth + 2, far}) {
			CAPTURE(i);
			CHECK(GetTrainForReservation(line.At(i), track) == train);
		}

		/* A search for a depot goes on from the end of the path, and so does reserving, up to the next place to wait. */
		CHECK(train->FindClosestDepot().location == line.Tile(line.Last()));
		CHECK(TryPathReserve(train, false, false));
		CHECK(FollowTrainReservation(train).GetLocation() == line.At(line.Last()));

		free_ahead(at + 1, line.Last() - 1);
	}
	SECTION("from below up") {
		game.RunUntil([&] { return front_at(far); });
		REQUIRE(Command<Commands::ReverseTrainDirection>::Do(DoCommandFlag::Execute, train->index, false).Succeeded());
		/* It stops first; turned around it looks back up, with its front still on the plane. */
		game.RunUntil([&] { return train->GetMovingFront()->GetMovingDirection() != DiagDirToDir(down); });
		const uint front = line.IndexOf(train->GetMovingFront()->tile);
		REQUIRE(front > mouth + line.height);
		REQUIRE(train->GetMovingFront()->level == MapLevel::Underground);
		uint tail = front;
		for (const Train *u = train; u != nullptr; u = u->Next()) tail = std::max(tail, line.IndexOf(u->tile));
		uint head = tail;
		for (const Train *u = train; u != nullptr; u = u->Next()) head = std::min(head, line.IndexOf(u->tile));
		const uint at = mouth - 2;
		reserve(at, head - 1);

		const PBSTileInfo end = FollowTrainReservation(train);
		CHECK(end.GetLocation() == line.At(at));
		CHECK(end.trackdir == ReverseTrackdir(forward));
		for (uint i : {at, mouth, mouth + 2, tail}) {
			CAPTURE(i);
			CHECK(GetTrainForReservation(line.At(i), track) == train);
		}
		free_ahead(at, head - 1);
	}
}

TEST_CASE("Safe and free waiting places are judged across a mouth", "[underground][reserve]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TrainGame game;
	TrainLine line{down, 3};
	line.end = LineEnd::Underground;
	line.Build(game);
	const Train *train = game.BuildTrain(line.Tile(0));

	const uint mouth = line.MouthDown();
	const Trackdir forward = DiagDirToDiagTrackdir(down);
	const Trackdir back = ReverseTrackdir(forward);
	const Track track = line.GetTrack();

	/* The path goes on below, so the tile in front of the mouth ends no line, and the mouth ends none upwards. */
	CHECK_FALSE(IsSafeWaitingPosition(train, line.At(mouth - 1), forward, false));
	CHECK_FALSE(IsSafeWaitingPosition(train, line.At(mouth - 1), forward, true));
	CHECK_FALSE(IsSafeWaitingPosition(train, line.At(mouth), back, true));
	/* The line's end below is one, where ends count. */
	CHECK(IsSafeWaitingPosition(train, line.At(line.Last()), forward, true));
	CHECK_FALSE(IsSafeWaitingPosition(train, line.At(line.Last()), forward, false));

	for (const auto &[from, td, next] : {std::tuple{mouth - 1, forward, mouth}, std::tuple{mouth, back, mouth - 1}, std::tuple{mouth, forward, mouth + 1}}) {
		CAPTURE(from, next);
		CHECK(IsWaitingPositionFree(train, line.At(from), td));
		REQUIRE(TryReserveRailTrack(line.At(next), track));
		CHECK_FALSE(IsWaitingPositionFree(train, line.At(from), td));
		UnreserveRailTrack(line.At(next), track);
		REQUIRE(TryReserveRailTrack(line.At(from), track));
		CHECK_FALSE(IsWaitingPositionFree(train, line.At(from), td));
		UnreserveRailTrack(line.At(from), track);
	}
}

TEST_CASE("A train that reserves its paths still passes through both mouths", "[underground][reserve]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* Every train reserves, or one that meets a path signal in front of the mouth. */
	const bool signal = GENERATE(false, true);
	TrainGame game;
	_settings_game.pf.reserve_paths = !signal;
	TrainLine line{down, 2};
	line.Build(game);
	if (signal) {
		REQUIRE(Command<Commands::BuildSignal>::Do(DoCommandFlag::Execute, line.Tile(3), line.GetTrack(), SignalType::Path, SignalVariant::Electric, false, false, false,
				SignalType::Block, SignalType::Block, 0, 0).Succeeded());
	}
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	for (int i = 0; i < 2; i++) {
		game.RunUntil([&] { return line.Inside(train, line.Last()); }, [&] { line.Check(train); });
		game.RunUntil([&] { return line.Inside(train, 0); }, [&] { line.Check(train); });
	}
}

TEST_CASE("Signals below end and free a reserved path and say where a train may wait", "[underground][reserve]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* On the ramp or on the plane. */
	const uint behind = GENERATE(2U, 6U);
	TrainGame game;
	TrainLine line{down, 3};
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);

	const uint mouth = line.MouthDown();
	const uint signal = mouth + behind;
	const uint far = mouth + line.height + 6;
	const uint at = mouth - 2;
	const Trackdir forward = DiagDirToDiagTrackdir(down);
	const Trackdir back = ReverseTrackdir(forward);
	const Track track = line.GetTrack();
	const MapLocation here = line.At(signal);
	const MapLocation before = line.At(signal - 1);

	game.RunUntil([&] { return train->GetMovingFront()->track != Track::Depot && train->GetMovingFront()->tile == line.Tile(at); });
	auto reserve = [&] {
		for (uint i = at + 1; i <= far; i++) REQUIRE(TryReserveRailTrack(line.At(i), track));
	};
	/* Which tiles of the path are still reserved: none, or those from one tile to its end. */
	auto reserved_from = [&](uint first) {
		for (uint i = at + 1; i <= far; i++) {
			CAPTURE(i);
			CHECK(GetReservedTrackbits(line.At(i)) == (i >= first ? TrackBits{track} : TrackBits{}));
		}
	};

	SECTION("a block signal") {
		LayNetSignal(MapLevel::Underground, line.Tile(signal), forward, SignalType::Block);
		reserve();
		CHECK(FollowTrainReservation(train).GetLocation() == here);
		CHECK(IsSafeWaitingPosition(train, here, forward, false));
		FreeTrainTrackReservation(train);
		reserved_from(signal + 1);
		CHECK(IsWaitingPositionFree(train, here, forward));
	}
	SECTION("a green path signal") {
		LayNetSignal(MapLevel::Underground, line.Tile(signal), forward, SignalType::PathOneWay);
		SetSignalStateAt(here, forward, SignalState::Green);
		reserve();
		CHECK(FollowTrainReservation(train).GetLocation() == line.At(far));
		CHECK(GetTrainForReservation(line.At(far), track) == train);
		CHECK_FALSE(IsSafeWaitingPosition(train, here, forward, false));
		CHECK(IsSafeWaitingPosition(train, before, forward, false));
		FreeTrainTrackReservation(train);
		CHECK(GetSignalStateAt(here, forward) == SignalState::Red);
		reserved_from(far + 1);
	}
	SECTION("a red path signal, which no path of this train passes") {
		LayNetSignal(MapLevel::Underground, line.Tile(signal), forward, SignalType::PathOneWay);
		SetSignalStateAt(here, forward, SignalState::Red);
		reserve();
		FreeTrainTrackReservation(train);
		reserved_from(signal);
	}
	SECTION("the back of a one-way path signal") {
		LayNetSignal(MapLevel::Underground, line.Tile(signal), back, SignalType::PathOneWay);
		reserve();
		CHECK(FollowTrainReservation(train).GetLocation() == before);
		CHECK(IsSafeWaitingPosition(train, before, forward, true));
		CHECK_FALSE(IsSafeWaitingPosition(train, before, forward, false));
		/* The train of a path is looked for against one-way signals as well. */
		CHECK(GetTrainForReservation(line.At(far), track) == train);
		/* As on the surface, freeing goes past the back of a path signal. */
		FreeTrainTrackReservation(train);
		reserved_from(far + 1);
	}
}
