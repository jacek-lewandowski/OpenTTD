/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_pbs.cpp Path signals across the levels, with trains the game moves and reserves paths for. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_net_util.h"
#include "../order_cmd.h"
#include "../underground/underground_map.h"
#include <filesystem>
#include "../safeguards.h"

namespace {

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

/**
 * A search compared with and without its cache writes both runs into the working directory where they differ; the
 * search for a place to wait does so whenever the way it looked at is held. Take away what a case has made.
 */
struct RemoveSearchDumps {
	static constexpr std::array NAMES{"yapf1.txt", "yapf2.txt"};
	std::array<bool, NAMES.size()> there{std::filesystem::exists(NAMES[0]), std::filesystem::exists(NAMES[1])};

	~RemoveSearchDumps()
	{
		std::error_code ignored;
		for (size_t i = 0; i < NAMES.size(); i++) {
			if (!this->there[i]) std::filesystem::remove(NAMES[i], ignored);
		}
	}
};

/** A path signal on a tile of a line, on whichever level the line is there, facing those who go along the trackdir. */
void PathSignal(const TrainLine &line, uint i, Trackdir trackdir, SignalType type = SignalType::PathOneWay)
{
	CAPTURE(i);
	LayNetSignal(line.At(i).level, line.Tile(i), trackdir, type);
}

/** The tile of the line the front of a train is on. */
uint Front(const TrainLine &line, const Train *train)
{
	return line.IndexOf(train->GetMovingFront()->tile);
}

bool OutOfDepot(const Train *train) { return train->GetMovingFront()->track != Track::Depot; }

/** Every part of a train out of a depot stands on reserved track, and no train has crashed. */
void CheckReservedUnderParts(const Train *train)
{
	for (const Train *u = train; u != nullptr; u = u->Next()) {
		REQUIRE_FALSE(u->vehstatus.Test(VehState::Crashed));
		if (u->track == Track::Depot) continue;
		CAPTURE(TileX(u->tile), TileY(u->tile), to_underlying(u->level));
		REQUIRE(GetReservedTrackbits(u->GetLocation()).Any(u->track));
	}
}

/** Whether the path of a train goes on to a tile of the line. */
bool Reaches(const TrainLine &line, const Train *train, uint i)
{
	return GetReservedTrackbits(line.At(i)).Test(line.GetTrack()) && FollowTrainReservation(train).okay;
}

/** A train that stands, its front at a tile, waiting for a path. */
void CheckWaits(const TrainLine &line, const Train *train, uint at)
{
	for (uint tick = 0; tick < 3000; tick++) {
		CallVehicleTicks();
		line.Check(train);
	}
	REQUIRE(OutOfDepot(train));
	CHECK(Front(line, train) == at);
	CHECK(train->cur_speed == 0);
	CHECK(train->flags.Test(VehicleRailFlag::Stuck));
}

/** Where a path signal holds a train or ends its path: on the plane, on the ramp down, or at the mouth. */
enum class Spot : uint8_t { Plane, Ramp, Mouth };

/** The tile of the signal; with a Mouth one, the path ends in the mouth. */
uint SignalAt(const TrainLine &line, Spot spot)
{
	return line.MouthDown() + (spot == Spot::Mouth ? 1 : spot == Spot::Ramp ? 2 : line.height + 3);
}

/**
 * A train that has passed a path signal on the surface, standing, with its path ending before the signals below.
 * @param signals Tiles of the signals below, the first of which ends the path.
 */
Train *TrainBeforeSignals(TrainGame &game, TrainLine &line, const std::vector<std::pair<uint, SignalType>> &signals)
{
	line.street = 14;
	line.Build(game);
	const Trackdir along = DiagDirToDiagTrackdir(line.down);
	PathSignal(line, 3, along);
	for (const auto &[at, type] : signals) PathSignal(line, at, along, type);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	StopTrainWhen(game, train, [&] { return OutOfDepot(train) && Front(line, train) == 5; });
	REQUIRE(FollowTrainReservation(train).GetLocation() == line.At(signals.front().first - 1));
	return train;
}

/** Every record below is one a savegame keeps, and no track is reserved that is not there. */
void CheckPiecesSound()
{
	for (const auto &[location, piece] : GetUndergroundPieces()) {
		CAPTURE(TileX(location.tile), TileY(location.tile));
		CHECK(IsUndergroundPieceSound(location.level, piece));
	}
}

/** Do a command as a test run, which changes nothing, and then for good, at the same cost. */
template <class Tcommand>
CommandCost TestThenDo(Tcommand command)
{
	const auto pieces = GetUndergroundPieces();
	const CommandCost test = command(DoCommandFlags{});
	CHECK(GetUndergroundPieces() == pieces);
	const CommandCost done = command(DoCommandFlags{DoCommandFlag::Execute});
	CHECK(done.Succeeded() == test.Succeeded());
	CHECK(done.GetCost() == test.GetCost());
	UpdateSignalsInBuffer();
	return done;
}

} // namespace

TEST_CASE("A train waits at a path signal before a ramp, reserves its way through and goes", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* Downwards from the first depot or upwards from the far one, with one-way or two-way signals. */
	const bool back = GENERATE(false, true);
	const SignalType type = GENERATE(SignalType::PathOneWay, SignalType::Path);
	CAPTURE(to_underlying(down), back, to_underlying(type));

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	const Trackdir along = DiagDirToDiagTrackdir(down);
	const Trackdir travel = back ? ReverseTrackdir(along) : along;
	/* The signal before the ramp the train goes down, and one behind the ramp it comes up, where its path ends. */
	const uint first = back ? line.MouthUp() + 2 : line.MouthDown() - 2;
	const uint second = back ? line.MouthDown() - 2 : line.MouthUp() + 2;
	PathSignal(line, first, travel, type);
	PathSignal(line, second, travel, type);
	const uint held = line.MouthDown() + line.height + 3; // on the plane
	REQUIRE(TryReserveRailTrack(line.At(held), line.GetTrack()));

	Train *train = game.BuildTrain(line.Tile(back ? line.Last() : 0));
	game.Start(train);
	auto step = [&](uint i, uint n) { return back ? i - n : i + n; };
	const uint before = back ? first + 1 : first - 1;
	game.RunUntil([&] { return OutOfDepot(train) && Front(line, train) == before && train->cur_speed == 0; });
	CheckWaits(line, train, before);
	CHECK(GetSignalStateAt(line.At(first), travel) == SignalState::Red);
	/* Nothing of the way past the signal is taken while the path is not whole. */
	for (uint n = 0; n <= 20; n++) {
		const uint i = step(first, n);
		if (i != held) CHECK(GetReservedTrackbits(line.At(i)).None());
	}

	UnreserveRailTrack(line.At(held), line.GetTrack());
	game.RunUntil([&] { return !train->flags.Test(VehicleRailFlag::Stuck); });
	/* The path goes through both mouths to the tile in front of the second signal, while the train is still above. */
	CHECK(train->GetMovingFront()->level == MapLevel::Surface);
	const uint end = back ? second + 1 : second - 1;
	CHECK(FollowTrainReservation(train).GetLocation() == line.At(end));
	for (uint i = std::min(first, end); i <= std::max(first, end); i++) {
		CAPTURE(i);
		CHECK(GetReservedTrackbits(line.At(i)) == TrackBits{line.GetTrack()});
	}
	CHECK(GetSignalStateAt(line.At(first), travel) == SignalState::Green);

	game.RunUntil([&] { return line.Inside(train, back ? 0 : line.Last()); }, [&] {
		line.Check(train);
		CheckReservedUnderParts(train);
	});
}

TEST_CASE("The next train follows through a ramp when the one ahead has made room", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* With path signals before the ramp only, or also below. */
	const bool below = GENERATE(false, true);
	CAPTURE(to_underlying(down), below);

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	const Trackdir along = DiagDirToDiagTrackdir(down);
	PathSignal(line, line.MouthDown() - 2, along);
	if (below) PathSignal(line, line.MouthDown() + line.height + 4, along);
	PathSignal(line, line.MouthUp() + 2, along);

	Train *first = game.BuildTrain(line.Tile(0));
	game.Start(first);
	game.RunUntil([&] { return OutOfDepot(first); });
	Train *second = game.BuildTrain(line.Tile(0));
	game.Start(second);

	bool waited = false;
	game.RunUntil([&] { return line.Inside(first, line.Last()) && line.Inside(second, line.Last()); }, [&] {
		for (const Train *train : {first, second}) {
			line.Check(train);
			CheckReservedUnderParts(train);
		}
		waited |= second->flags.Test(VehicleRailFlag::Stuck);
	});
	CHECK(waited);
}

TEST_CASE("On ramps of 13 tiles with path signals a train follows before the one ahead has left", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));

	TrainGame game;
	TrainLine line{down, 12};
	line.Build(game);
	const uint mouth = line.MouthDown(), up = line.MouthUp();
	for (uint signal : {mouth - 3, mouth + 3, mouth + 6, mouth + 9, mouth + 15, up - 9, up - 6, up - 3, up + 3}) {
		PathSignal(line, signal, DiagDirToDiagTrackdir(down));
	}
	auto on_ramp = [&](const Train *train, uint from) {
		for (const Train *u = train; u != nullptr; u = u->Next()) {
			const uint i = line.IndexOf(u->tile);
			if (u->track != Track::Depot && i >= from && i < from + line.height + 1) return true;
		}
		return false;
	};

	Train *first = game.BuildTrain(line.Tile(0));
	game.Start(first);
	game.RunUntil([&] { return OutOfDepot(first); });
	Train *second = game.BuildTrain(line.Tile(0));
	game.Start(second);

	bool followed_down = false, followed_up = false;
	game.RunUntil([&] { return line.Inside(second, line.Last()); }, [&] {
		for (const Train *train : {first, second}) {
			line.Check(train);
			CheckReservedUnderParts(train);
		}
		followed_down |= on_ramp(first, mouth) && on_ramp(second, mouth);
		followed_up |= on_ramp(first, up - line.height) && on_ramp(second, up - line.height);
	});
	CHECK(followed_down);
	CHECK(followed_up);
}

TEST_CASE("A train held below by a path signal goes on when the way is free", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* The signal on the plane or on the ramp down. */
	const uint behind = GENERATE(2U, 6U);
	CAPTURE(to_underlying(down), behind);

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	const uint signal = line.MouthDown() + behind;
	PathSignal(line, signal, DiagDirToDiagTrackdir(down));
	const uint held = line.MouthUp() - 1; // on the ramp up
	REQUIRE(TryReserveRailTrack(line.At(held), line.GetTrack()));

	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	game.RunUntil([&] { return OutOfDepot(train) && Front(line, train) == signal - 1 && train->cur_speed == 0; });
	CheckWaits(line, train, signal - 1);

	UnreserveRailTrack(line.At(held), line.GetTrack());
	game.RunUntil([&] { return !train->flags.Test(VehicleRailFlag::Stuck); });
	CHECK(Reaches(line, train, line.MouthUp() + 3));
	/* Passed, the signal is red again, while the train is still on its tile. */
	game.RunUntil([&] { return Front(line, train) == signal + 1; });
	CHECK(GetSignalStateAt(line.At(signal), DiagDirToDiagTrackdir(down)) == SignalState::Red);
	game.RunUntil([&] { return line.Inside(train, line.Last()); }, [&] {
		line.Check(train);
		CheckReservedUnderParts(train);
	});
}

TEST_CASE("A train does not leave a depot before a ramp while the way through it is taken", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* The mouth right in front of the depot or some rail between. */
	const uint street = GENERATE(0U, 3U);
	CAPTURE(to_underlying(down), street);

	TrainGame game;
	_settings_game.pf.reserve_paths = true;
	TrainLine line{down, 4};
	line.street = street;
	line.Build(game);
	const uint held = line.MouthDown() + line.height + 3;
	REQUIRE(TryReserveRailTrack(line.At(held), line.GetTrack()));

	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	for (uint tick = 0; tick < 2000; tick++) {
		CallVehicleTicks();
		REQUIRE(line.Inside(train, 0));
	}
	for (uint i = 1; i < held; i++) CHECK(GetReservedTrackbits(line.At(i)).None());

	UnreserveRailTrack(line.At(held), line.GetTrack());
	game.RunUntil([&] { return OutOfDepot(train); });
	CHECK(GetReservedTrackbits(line.At(held)).Test(line.GetTrack()));
	game.RunUntil([&] { return line.Inside(train, line.Last()); }, [&] {
		line.Check(train);
		CheckReservedUnderParts(train);
	});
}

TEST_CASE("A train that reserves its paths turns round below and keeps a path", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const bool flip = GENERATE(false, true);
	CAPTURE(to_underlying(down), flip);

	TrainGame game;
	_settings_game.pf.reserve_paths = true;
	_settings_game.difficulty.train_flip_reverse_allowed = flip ? TrainFlipReversingAllowed::All : TrainFlipReversingAllowed::None;
	TrainLine line{down, 4};
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	game.RunUntil([&] { return OutOfDepot(train) && Front(line, train) == line.MouthDown() + 8; });
	REQUIRE(Command<Commands::ReverseTrainDirection>::Do(DoCommandFlag::Execute, train->index, false).Succeeded());
	/* It stops first; in the tick it turns round, its path already leads back to the depot. */
	const Direction before = DiagDirToDir(down);
	game.RunUntil([&] { return train->GetMovingFront()->GetMovingDirection() != before; });
	CHECK(train->GetMovingFront()->level == MapLevel::Underground);
	CHECK(Reaches(line, train, 1));
	game.RunUntil([&] { return line.Inside(train, 0); }, [&] {
		line.Check(train);
		CheckReservedUnderParts(train);
	});
}

TEST_CASE("A surface command that frees the path of a train below leaves it with a path", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));

	TrainGame game;
	_settings_game.pf.reserve_paths = true;
	TrainLine line{down, 4};
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	StopTrainWhen(game, train, [&] { return OutOfDepot(train) && Front(line, train) == line.MouthDown() + 7; });
	REQUIRE(Reaches(line, train, line.MouthUp() + 3));

	/* A signal on the reserved path takes it away and lets the train find its path again, which now ends before it. */
	const uint signal = line.MouthUp() + 3;
	PathSignal(line, signal, DiagDirToDiagTrackdir(down));
	CHECK(FollowTrainReservation(train).GetLocation() == line.At(signal - 1));
	CHECK(FollowTrainReservation(train).okay);
	CHECK_FALSE(train->flags.Test(VehicleRailFlag::Stuck));
}

/*
 * A line under the ground that splits in two on the plane and joins again, between a depot on each side. Height 0, so
 * a ramp is its mouth alone.
 */
TEST_CASE("A train takes the other way below when the first is held", "[underground][pbs]")
{
	TrainGame game;
	game.Flatten(0);
	/* The signal before the mouth, or right before the split. */
	const bool below = GENERATE(false, true);
	/* As a game that looks for desyncs searches: once with the cache, and once without it to reserve. */
	extern EnumIndexArray<Severity, Facility, Facility::End> _debug_level;
	AutoRestoreBackup debug(_debug_level);
	const RemoveSearchDumps dumps;
	const bool checks = GENERATE(false, true);
	if (checks) _debug_level[Facility::Desync] = Severity::Warning;
	CAPTURE(below, checks);
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };
	const Trackdir along = DiagDirToDiagTrackdir(DiagDirection::SW);
	const Track turn_off = TrackBetween(DiagDirection::NE, DiagDirection::SE);
	const Track turn_on = TrackBetween(DiagDirection::SE, DiagDirection::SW);

	const TileIndex depot = T(40);
	LayDepot(depot, DiagDirection::SW);
	LayPath(MapLevel::Surface, {depot, T(46)});
	LayMouth(T(46), DiagDirection::SW);
	LayPath(MapLevel::Underground, {T(46), T(66)});
	BuildNetTrack(MapLevel::Underground, T(52), turn_off);
	LayPath(MapLevel::Underground, {T(52), T(52, 61), T(60, 61), T(60)});
	BuildNetTrack(MapLevel::Underground, T(60), turn_on);
	LayMouth(T(66), DiagDirection::NE);
	const TileIndex far_depot = T(72);
	LayPath(MapLevel::Surface, {T(66), far_depot});
	LayDepot(far_depot, DiagDirection::NE);
	LayNetSignal(below ? MapLevel::Underground : MapLevel::Surface, below ? T(50) : T(43), along, SignalType::PathOneWay);
	LayNetSignal(MapLevel::Underground, T(63), along, SignalType::PathOneWay);

	Train *train = game.BuildTrain(depot, STEAM_ENGINE, 2);
	const MapLocation straight{MapLevel::Underground, T(56)};
	const MapLocation side{MapLevel::Underground, T(56, 61)};
	/* One way is free, the other held by someone else; or both are held. */
	const int held = GENERATE(0, 1, 2);
	CAPTURE(held);
	/* As much of a way as a waiting train holds: a single held tile does not turn the game's search away. */
	auto hold = [&](uint y, bool take) {
		for (uint x = 54; x < 58; x++) {
			const MapLocation at{MapLevel::Underground, T(x, y)};
			if (take) {
				REQUIRE(TryReserveRailTrack(at, Track::X));
			} else {
				UnreserveRailTrack(at, Track::X);
			}
		}
	};
	if (held != 1) hold(60, true);
	if (held != 0) hold(61, true);

	game.Start(train);
	bool on_straight = false, on_side = false;
	auto look = [&] {
		CheckReservedUnderParts(train);
		for (const Train *u = train; u != nullptr; u = u->Next()) {
			on_straight |= u->track != Track::Depot && u->GetLocation() == straight;
			on_side |= u->track != Track::Depot && u->GetLocation() == side;
		}
	};
	if (held == 2) {
		const TileIndex wait = below ? T(49) : T(42);
		game.RunUntil([&] { return train->flags.Test(VehicleRailFlag::Stuck); });
		for (uint tick = 0; tick < 2000; tick++) {
			CallVehicleTicks();
			look();
		}
		CHECK(train->GetMovingFront()->tile == wait);
		CHECK(train->cur_speed == 0);
		hold(61, false);
	}
	game.RunUntil([&] { return train->GetMovingFront()->tile == far_depot && train->GetMovingFront()->track == Track::Depot; }, look);
	CHECK(on_straight == (held == 1));
	CHECK(on_side == (held != 1));
}

TEST_CASE("A signal removed in front of a mouth lets the path that ends in the mouth go on", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	const Trackdir back = ReverseTrackdir(DiagDirToDiagTrackdir(down));
	/* In front of the mouth the train comes up out of, facing it; its path ends in the mouth. */
	const uint signal = line.MouthDown() - 1;
	PathSignal(line, signal, back);
	PathSignal(line, line.MouthUp() + 2, back);

	Train *train = game.BuildTrain(line.Tile(line.Last()));
	game.Start(train);
	StopTrainWhen(game, train, [&] { return OutOfDepot(train) && Front(line, train) == line.MouthDown() + 7; });
	REQUIRE(FollowTrainReservation(train).GetLocation() == line.At(line.MouthDown()));

	REQUIRE(Command<Commands::RemoveSignal>::Do(DoCommandFlag::Execute, line.Tile(signal), line.GetTrack()).Succeeded());
	UpdateSignalsInBuffer();
	CHECK(FollowTrainReservation(train).GetLocation() == line.At(0));
}

/* The last tile before a mouth is a junction: one way goes down, one stays above. */
TEST_CASE("A train with a choice of ways in front of a mouth reserves the one it takes", "[underground][pbs]")
{
	TrainGame game;
	game.Flatten(0);
	const bool below = GENERATE(false, true);
	CAPTURE(below);
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };

	const TileIndex depot = T(40);
	LayDepot(depot, DiagDirection::SW);
	LayPath(MapLevel::Surface, {depot, T(46)});
	BuildNetTrack(MapLevel::Surface, T(45), TrackBetween(DiagDirection::NE, DiagDirection::SE));
	LayMouth(T(46), DiagDirection::SW);
	LayPath(MapLevel::Underground, {T(46), T(56)});
	LayMouth(T(56), DiagDirection::NE);
	const TileIndex far_depot = T(62);
	LayPath(MapLevel::Surface, {T(56), far_depot});
	LayDepot(far_depot, DiagDirection::NE);
	const TileIndex side_depot = T(45, 66);
	LayPath(MapLevel::Surface, {T(45), side_depot});
	LayDepot(side_depot, DiagDirection::NW);
	LayNetSignal(MapLevel::Surface, T(42), DiagDirToDiagTrackdir(DiagDirection::SW), SignalType::PathOneWay);

	Train *train = game.BuildTrain(depot, STEAM_ENGINE, 2);
	const TileIndex dest = below ? far_depot : side_depot;
	Order order;
	order.MakeGoToDepot(GetDepotIndex(dest), OrderDepotTypeFlag::PartOfOrders);
	REQUIRE(Command<Commands::InsertOrder>::Do(NET_FLAGS, train->index, train->GetNumOrders(), order).Succeeded());
	game.Start(train);
	game.RunUntil([&] { return train->GetMovingFront()->tile == dest && train->GetMovingFront()->track == Track::Depot; },
			[&] { CheckReservedUnderParts(train); });
}

/* A block signal below, and past the second mouth a path signal: the train enters a path block below. */
TEST_CASE("A train that enters a path block below reserves its way at once", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	const uint block = line.MouthDown() + line.height + 3; // on the plane
	LayNetSignal(MapLevel::Underground, line.Tile(block), DiagDirToDiagTrackdir(down), SignalType::Block);
	/* A two-way path signal makes the block a path block from either side. */
	PathSignal(line, line.MouthUp() + 3, DiagDirToDiagTrackdir(down), SignalType::Path);

	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	game.RunUntil([&] { return OutOfDepot(train) && Front(line, train) == block + 1; });
	CHECK(train->GetMovingFront()->level == MapLevel::Underground);
	CHECK(Reaches(line, train, line.MouthUp() + 2));
}

/* The line below passes right under the depot the train is ordered to, which it reaches only after coming up. */
TEST_CASE("A train right under its destination depot still reserves its way on", "[underground][pbs]")
{
	TrainGame game;
	game.Flatten(0);
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };

	const TileIndex depot = T(40);
	LayDepot(depot, DiagDirection::SW);
	LayPath(MapLevel::Surface, {depot, T(46)});
	LayMouth(T(46), DiagDirection::SW);
	LayPath(MapLevel::Underground, {T(46), T(70)});
	LayMouth(T(70), DiagDirection::NE);
	const TileIndex dest = T(56);
	LayPath(MapLevel::Surface, {T(70), T(74), T(74, 64), T(56, 64), dest});
	LayDepot(dest, DiagDirection::SE);
	const MapLocation signal{MapLevel::Underground, T(57)};
	LayNetSignal(signal.level, signal.tile, DiagDirToDiagTrackdir(DiagDirection::SW), SignalType::PathOneWay);

	Train *train = game.BuildTrain(depot, STEAM_ENGINE, 2);
	Order order;
	order.MakeGoToDepot(GetDepotIndex(dest), OrderDepotTypeFlag::PartOfOrders);
	REQUIRE(Command<Commands::InsertOrder>::Do(NET_FLAGS, train->index, train->GetNumOrders(), order).Succeeded());
	game.Start(train);
	/* The look-ahead of the tile under the depot, not the arrival at the signal, makes the path. */
	game.RunUntil([&] { return OutOfDepot(train) && train->GetMovingFront()->tile == dest; });
	REQUIRE(train->GetMovingFront()->level == MapLevel::Underground);
	CHECK(GetReservedTrackbits(signal).Test(Track::X));
	CHECK(GetSignalStateAt(signal, DiagDirToDiagTrackdir(DiagDirection::SW)) == SignalState::Green);
	game.RunUntil([&] { return train->GetMovingFront()->tile == dest && train->GetMovingFront()->track == Track::Depot; },
			[&] { CheckReservedUnderParts(train); });
}

TEST_CASE("A train waiting at a red path signal goes past it when told to", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* On the surface, on the ramp down, or on the plane. */
	const int where = GENERATE(0, 1, 2);
	CAPTURE(to_underlying(down), where);

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	const uint signal = where == 0 ? 6 : SignalAt(line, where == 1 ? Spot::Ramp : Spot::Plane);
	PathSignal(line, signal, DiagDirToDiagTrackdir(down));
	REQUIRE(TryReserveRailTrack(line.At(line.MouthUp() - 1), line.GetTrack()));

	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	game.RunUntil([&] { return OutOfDepot(train) && Front(line, train) == signal - 1 && train->cur_speed == 0 && train->flags.Test(VehicleRailFlag::Stuck); });
	REQUIRE(Command<Commands::ForceTrainProceed>::Do(DoCommandFlag::Execute, train->index).Succeeded());
	/* One press is enough. */
	game.RunUntil([&] { return Front(line, train) >= signal; }, 600U);
}

TEST_CASE("A signal removed below where a path ends lets the path go on", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const Spot spot = GENERATE(Spot::Plane, Spot::Ramp, Spot::Mouth);
	CAPTURE(to_underlying(down), to_underlying(spot));

	TrainGame game;
	TrainLine line{down, 4};
	const uint signal = line.street = 14;
	const uint at = SignalAt(line, spot);
	CAPTURE(signal, at);
	Train *train = TrainBeforeSignals(game, line, {{at, SignalType::PathOneWay}});

	REQUIRE(TestThenDo([&](DoCommandFlags flags) { return Command<Commands::RemoveUndergroundSignal>::Do(flags, line.Tile(at), line.GetTrack()); }).Succeeded());
	CHECK(FollowTrainReservation(train).GetLocation() == line.At(line.Last()));
	train->vehstatus.Reset(VehState::Stopped);
	game.RunUntil([&] { return line.Inside(train, line.Last()); }, [&] {
		line.Check(train);
		CheckReservedUnderParts(train);
	});
}

/* Two lines join below; a second train must not be given the junction that the first still runs to. */
TEST_CASE("A signal removed before a junction below leaves no train without its path", "[underground][pbs]")
{
	/* The same net once on the surface, as the game's own answer. */
	const MapLevel level = GENERATE(MapLevel::Underground, MapLevel::Surface);
	const uint release = GENERATE(54U, 55U);
	CAPTURE(to_underlying(level), release);

	TrainGame game;
	game.Flatten(0);
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };
	LayDepot(T(40), DiagDirection::SW);
	LayDepot(T(30, 64), DiagDirection::SW);
	LayPath(MapLevel::Surface, {T(40), T(46)});
	LayPath(MapLevel::Surface, {T(30, 64), T(46, 64)});
	for (TileIndex mouth : {T(46), T(46, 64)}) {
		if (level == MapLevel::Underground) {
			LayMouth(mouth, DiagDirection::SW);
		} else {
			BuildNetTrack(level, mouth, Track::X);
		}
	}
	LayPath(level, {T(46), T(90)});
	LayPath(level, {T(46, 64), T(56, 64), T(56)});
	BuildNetTrack(level, T(56), TrackBetween(DiagDirection::SE, DiagDirection::SW));
	if (level == MapLevel::Underground) {
		LayMouth(T(90), DiagDirection::NE);
	} else {
		BuildNetTrack(level, T(90), Track::X);
	}
	LayPath(MapLevel::Surface, {T(90), T(96)});
	LayDepot(T(96), DiagDirection::NE);
	const Trackdir along = DiagDirToDiagTrackdir(DiagDirection::SW);
	LayNetSignal(MapLevel::Surface, T(42), along, SignalType::PathOneWay);
	LayNetSignal(MapLevel::Surface, T(32, 64), along, SignalType::PathOneWay);
	LayNetSignal(level, T(54), along, SignalType::PathOneWay);
	LayNetSignal(level, T(54, 64), along, SignalType::PathOneWay);

	Train *first = game.BuildTrain(T(40));
	Train *second = game.BuildTrain(T(30, 64));
	game.Start(first);
	game.RunUntil([&] { return OutOfDepot(first) && first->GetMovingFront()->tile == T(48); });
	if (level == MapLevel::Underground) {
		REQUIRE(Command<Commands::RemoveUndergroundSignal>::Do(NET_FLAGS, T(54), Track::X).Succeeded());
	} else {
		REQUIRE(Command<Commands::RemoveSignal>::Do(NET_FLAGS, T(54), Track::X).Succeeded());
	}
	UpdateSignalsInBuffer();
	game.Start(second);

	/* The first train is held right before the junction until the second is near its own signal or waits. */
	bool stopped = false, released = false;
	for (uint tick = 0; tick < 8000; tick++) {
		if (!stopped && first->GetMovingFront()->tile == T(53)) {
			first->vehstatus.Set(VehState::Stopped);
			first->cur_speed = 0;
			stopped = true;
		}
		if (stopped && !released && (second->GetMovingFront()->tile == T(release, 64) || (OutOfDepot(second) && second->flags.Test(VehicleRailFlag::Stuck)))) {
			first->vehstatus.Reset(VehState::Stopped);
			released = true;
		}
		CallVehicleTicks();
		REQUIRE_FALSE(first->vehstatus.Test(VehState::Crashed));
		REQUIRE_FALSE(second->vehstatus.Test(VehState::Crashed));
	}
	CHECK(released);
}

TEST_CASE("Track removed below where a path ends leaves nothing reserved that is gone", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* By the tool of one piece, by a drag from there on, or by dynamite. On the plane: a ramp goes as a whole. */
	const int tool = GENERATE(0, 1, 2);
	CAPTURE(to_underlying(down), tool);

	TrainGame game;
	TrainLine line{down, 4};
	line.street = 14;
	const uint at = SignalAt(line, Spot::Plane);
	Train *train = TrainBeforeSignals(game, line, {{at, SignalType::PathOneWay}});
	const TileIndex from = line.Tile(at), to = line.Tile(at + 3);

	REQUIRE(TestThenDo([&](DoCommandFlags flags) {
		if (tool == 0) return Command<Commands::RemoveUndergroundRail>::Do(flags, from, line.GetTrack());
		if (tool == 1) return Command<Commands::RemoveUndergroundRailLong>::Do(flags, to, from, line.GetTrack());
		return Command<Commands::ClearUndergroundArea>::Do(flags, from, to, false);
	}).Succeeded());

	const uint last = tool == 0 ? at : at + 3;
	for (uint i = at; i <= last; i++) {
		CAPTURE(i);
		CHECK(GetRailTrackStatus(line.At(i)).trackdirs.None());
	}
	/* Nothing stays reserved where the path no longer comes, neither on the track removed nor past it. */
	for (uint i = at; i <= line.Last(); i++) {
		CAPTURE(i);
		CHECK(GetReservedTrackbits(line.At(i)).None());
	}
	CheckPiecesSound();
	CHECK(FollowTrainReservation(train).GetLocation() == line.At(at - 1));
	CHECK(FollowTrainReservation(train).okay);
}

/* A path that grows past the first signal taken away reaches the track of the next one. */
TEST_CASE("Signals dragged away below go as the test run said", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* The second signal ends a path on its own tile if it is a block signal. */
	const SignalType second = GENERATE(SignalType::PathOneWay, SignalType::Block);
	CAPTURE(to_underlying(down), to_underlying(second));

	TrainGame game;
	TrainLine line{down, 4};
	line.street = 14;
	const uint at = SignalAt(line, Spot::Plane);
	Train *train = TrainBeforeSignals(game, line, {{at, SignalType::PathOneWay}, {at + 3, second}});

	REQUIRE(TestThenDo([&](DoCommandFlags flags) { return Command<Commands::RemoveUndergroundSignalLong>::Do(flags, line.Tile(at), line.Tile(at + 3), line.GetTrack(), false); }).Succeeded());
	CHECK_FALSE(HasSignalsAt(line.At(at)));
	CHECK_FALSE(HasSignalsAt(line.At(at + 3)));
	CHECK(FollowTrainReservation(train).GetLocation() == line.At(line.Last()));
}

TEST_CASE("Track below that a train's path runs through is not removed, converted or given signals", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));

	TrainGame game;
	_settings_game.pf.reserve_paths = true;
	TrainLine line{down, 4};
	line.Build(game);
	const uint at = SignalAt(line, Spot::Plane);
	LayNetSignal(MapLevel::Underground, line.Tile(at + 2), DiagDirToDiagTrackdir(down), SignalType::Block);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	StopTrainWhen(game, train, [&] { return OutOfDepot(train) && Front(line, train) == 3; });
	REQUIRE(Reaches(line, train, at + 2));

	const auto pieces = GetUndergroundPieces();
	const TileIndex tile = line.Tile(at), signal = line.Tile(at + 2), mouth = line.Tile(line.MouthDown());
	const Track track = line.GetTrack();
	const Track across = DiagDirToDiagTrack(ChangeDiagDir(down, DiagDirDiff::Right90));
	auto kept = [&](const CommandCost &result) {
		CHECK(result.GetErrorMessage() == STR_ERROR_TRAIN_IN_THE_WAY);
		CHECK(GetUndergroundPieces() == pieces);
	};
	constexpr DoCommandFlags flags{DoCommandFlag::Execute};
	kept(Command<Commands::BuildUndergroundSignal>::Do(flags, tile, track, SignalType::Block, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, 0));
	kept(Command<Commands::BuildUndergroundSignal>::Do(flags, signal, track, SignalType::PathOneWay, SignalVariant::Electric, true, false, false, SignalType::Block, SignalType::Block, 0, 0));
	kept(Command<Commands::RemoveUndergroundSignal>::Do(flags, signal, track));
	kept(Command<Commands::RemoveUndergroundRail>::Do(flags, tile, track));
	kept(Command<Commands::BuildUndergroundRail>::Do(flags, tile, RAILTYPE_RAIL, across));
	kept(Command<Commands::ConvertUndergroundRail>::Do(flags, tile, tile, RAILTYPE_ELECTRIC, false));
	kept(Command<Commands::ConvertUndergroundRail>::Do(flags, mouth, mouth, RAILTYPE_ELECTRIC, false));
	kept(Command<Commands::LandscapeClear>::Do(flags, mouth));
}

/*
 * A tile left reserved by nobody right behind a train, as a turn at a one-way signal leaves it, makes the train's own
 * tiles the middle of what is reserved together, where GetTrainForReservation does not look.
 */
TEST_CASE("A path below is held though a tile left reserved behind its train hides the train", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const int tool = GENERATE(range(0, 8));
	/* The front of the train: on the surface before the mouth, or on the ramp with the stray tile below too. */
	const bool below = GENERATE(false, true);
	CAPTURE(to_underlying(down), tool, below);

	TrainGame game;
	_settings_game.pf.reserve_paths = true;
	TrainLine line{down, 4};
	line.Build(game);
	const uint at = SignalAt(line, Spot::Plane);
	LayNetSignal(MapLevel::Underground, line.Tile(at + 2), DiagDirToDiagTrackdir(down), SignalType::Block);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	const uint front = below ? line.MouthDown() + 3 : 3;
	StopTrainWhen(game, train, [&] { return OutOfDepot(train) && Front(line, train) == front; });
	REQUIRE(Reaches(line, train, at + 2));

	const Track track = line.GetTrack();
	const uint behind = line.IndexOf(train->GetMovingBack()->tile) - 1;
	REQUIRE(TryReserveRailTrack(line.At(behind), track));
	REQUIRE(GetTrainForReservation(line.At(at), track) == nullptr);

	const auto pieces = GetUndergroundPieces();
	const TileIndex tile = line.Tile(at), signal = line.Tile(at + 2), mouth = line.Tile(line.MouthDown());
	const Track across = DiagDirToDiagTrack(ChangeDiagDir(down, DiagDirDiff::Right90));
	const CommandCost result = TestThenDo([&](DoCommandFlags flags) {
		switch (tool) {
			case 0: return Command<Commands::BuildUndergroundSignal>::Do(flags, tile, track, SignalType::Block, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, 0);
			case 1: return Command<Commands::RemoveUndergroundSignal>::Do(flags, signal, track);
			case 2: return Command<Commands::BuildUndergroundRail>::Do(flags, tile, RAILTYPE_RAIL, across);
			case 3: return Command<Commands::RemoveUndergroundRail>::Do(flags, tile, track);
			case 4: return Command<Commands::ConvertUndergroundRail>::Do(flags, tile, tile, RAILTYPE_ELECTRIC, false);
			case 5: return Command<Commands::ClearUndergroundArea>::Do(flags, tile, tile, false);
			case 6: return Command<Commands::ConvertUndergroundRail>::Do(flags, mouth, mouth, RAILTYPE_ELECTRIC, false);
			default: return Command<Commands::LandscapeClear>::Do(flags, mouth);
		}
	});
	CHECK(result.GetErrorMessage() == STR_ERROR_TRAIN_IN_THE_WAY);
	CHECK(GetUndergroundPieces() == pieces);

	/* A tile that no path runs over is still changed, with a train's path elsewhere. */
	const uint far = at + 5;
	REQUIRE(TryReserveRailTrack(line.At(far), track));
	CHECK(Command<Commands::RemoveUndergroundRail>::Do(DoCommandFlag::Execute, line.Tile(far), track).Succeeded());
	CHECK(GetRailTrackStatus(line.At(far)).trackdirs.None());
	CheckPiecesSound();
}

/* A game may leave a tile reserved that no train is found for; on the surface the player changes it all the same. */
TEST_CASE("Track below that is reserved for no train is changed, and the reservation goes", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const int tool = GENERATE(range(0, 8));
	CAPTURE(to_underlying(down), tool);

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	const uint at = tool >= 6 ? line.MouthDown() + 2 : SignalAt(line, Spot::Plane);
	const TileIndex tile = line.Tile(at), mouth = line.Tile(line.MouthDown());
	const Track track = line.GetTrack();
	const Track across = DiagDirToDiagTrack(ChangeDiagDir(down, DiagDirDiff::Right90));
	if (tool == 1) LayNetSignal(MapLevel::Underground, tile, DiagDirToDiagTrackdir(down), SignalType::Block);
	REQUIRE(TryReserveRailTrack(line.At(at), track));

	const CommandCost result = TestThenDo([&](DoCommandFlags flags) {
		switch (tool) {
			case 0: return Command<Commands::BuildUndergroundSignal>::Do(flags, tile, track, SignalType::Block, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, 0);
			case 1: return Command<Commands::RemoveUndergroundSignal>::Do(flags, tile, track);
			case 2: return Command<Commands::BuildUndergroundRail>::Do(flags, tile, RAILTYPE_RAIL, across);
			case 3: return Command<Commands::RemoveUndergroundRail>::Do(flags, tile, track);
			case 4: return Command<Commands::ConvertUndergroundRail>::Do(flags, tile, tile, RAILTYPE_ELECTRIC, false);
			case 5: return Command<Commands::ClearUndergroundArea>::Do(flags, tile, tile, false);
			case 6: return Command<Commands::ConvertUndergroundRail>::Do(flags, mouth, mouth, RAILTYPE_ELECTRIC, false);
			default: return Command<Commands::LandscapeClear>::Do(flags, mouth);
		}
	});
	CHECK(result.Succeeded());
	CHECK(GetReservedTrackbits(line.At(at)).None());
	CheckPiecesSound();
}

/* A turn on the plane, so that the train stands on a corner track with room for a parallel one beside it. */
TEST_CASE("Track below is not built across a train, with or without a reservation under it", "[underground][pbs]")
{
	const bool reserved = GENERATE(true, false);
	CAPTURE(reserved);

	TrainGame game;
	game.Flatten(0);
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };
	const TileIndex turn = T(50);
	LayDepot(T(40), DiagDirection::SW);
	LayPath(MapLevel::Surface, {T(40), T(46)});
	LayMouth(T(46), DiagDirection::SW);
	LayPath(MapLevel::Underground, {T(46), turn, T(50, 70)});
	const Track own = TrackBetween(DiagDirection::NE, DiagDirection::SE);
	const Track beside = TrackBetween(DiagDirection::SW, DiagDirection::NW);
	const Trackdir along = TrackExitdirToTrackdir(own, DiagDirection::SE);
	LayNetSignal(MapLevel::Underground, turn, along, SignalType::Block);

	Train *train = game.BuildTrain(T(40), STEAM_ENGINE, 0);
	game.Start(train);
	StopTrainWhen(game, train, [&] { return OutOfDepot(train) && train->GetMovingFront()->tile == turn; });
	const MapLocation at{MapLevel::Underground, turn};
	REQUIRE(GetReservedTrackbits(at) == TrackBits{own});
	/* A game can leave a train with nothing reserved under it. */
	if (!reserved) UnreserveRailTrack(at, own);
	const TrackBits held = GetReservedTrackbits(at);

	auto kept = [](const CommandCost &result) { CHECK(result.GetErrorMessage() == STR_ERROR_TRAIN_IN_THE_WAY); };
	const auto pieces = GetUndergroundPieces();
	/* Signals are not changed under it either. */
	kept(TestThenDo([&](DoCommandFlags flags) { return Command<Commands::BuildUndergroundSignal>::Do(flags, turn, own, SignalType::Path, SignalVariant::Electric, true, false, false, SignalType::Block, SignalType::Block, 0, 0); }));
	kept(TestThenDo([&](DoCommandFlags flags) { return Command<Commands::RemoveUndergroundSignal>::Do(flags, turn, own); }));
	CHECK(GetUndergroundPieces() == pieces);

	for (Track across : {Track::X, Track::Y}) {
		CAPTURE(to_underlying(across));
		/* The train is the reason given, before the signal that leaves no room for crossing track. */
		kept(TestThenDo([&](DoCommandFlags flags) { return Command<Commands::BuildUndergroundRail>::Do(flags, turn, RAILTYPE_RAIL, across); }));
	}
	CHECK(GetUndergroundPieces() == pieces);

	CHECK(TestThenDo([&](DoCommandFlags flags) { return Command<Commands::BuildUndergroundRail>::Do(flags, turn, RAILTYPE_RAIL, beside); }).Succeeded());
	CHECK(GetUndergroundPiece(at)->rail.tracks == TrackBits{own, beside});
	CHECK(GetReservedTrackbits(at) == held);
	CheckPiecesSound();
}

/* A train on the surface is no train below it. */
TEST_CASE("Track is built below a standing surface train", "[underground][pbs]")
{
	TrainGame game;
	game.Flatten(0);
	const TileIndex under = TileXY(50, 60);
	LayDepot(TileXY(50, 55), DiagDirection::SE);
	LayPath(MapLevel::Surface, {TileXY(50, 55), TileXY(50, 65)});
	BuildNetTrack(MapLevel::Underground, under, Track::X);

	Train *train = game.BuildTrain(TileXY(50, 55), STEAM_ENGINE, 0);
	game.Start(train);
	StopTrainWhen(game, train, [&] { return OutOfDepot(train) && train->GetMovingFront()->tile == under; });
	CHECK(TestThenDo([&](DoCommandFlags flags) { return Command<Commands::BuildUndergroundRail>::Do(flags, under, RAILTYPE_RAIL, Track::Y); }).Succeeded());
}
