/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_block.cpp Block signals and presignals across the levels, with trains the game moves. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_train_util.h"
#include "../landscape_cmd.h"
#include "../company_func.h"
#include "../economy_func.h"
#include "../safeguards.h"

namespace {

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};
constexpr DoCommandFlags EXECUTE{DoCommandFlag::Execute};

/** Build a signal at a tile of a line, facing the trains that come from tile 0, or both ways. */
void BuildSignal(const TrainLine &line, uint i, SignalType type = SignalType::Block, bool two_way = false)
{
	CAPTURE(i);
	const Trackdir trackdir = DiagDirToDiagTrackdir(line.down);
	const uint8_t sides = two_way ? SignalOnTrack(line.GetTrack()) : SignalAlongTrackdir(trackdir);
	const CommandCost cost = line.Below(i) ?
			Command<Commands::BuildUndergroundSignal>::Do(EXECUTE, line.Tile(i), line.GetTrack(), type, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, sides) :
			Command<Commands::BuildSignal>::Do(EXECUTE, line.Tile(i), line.GetTrack(), type, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, sides);
	REQUIRE(cost.Succeeded());
	UpdateSignalsInBuffer();
}

/** What the signal at a tile shows to the trains that come from tile 0. */
SignalState SignalAt(const TrainLine &line, uint i)
{
	return GetSignalStateAt(line.At(i), DiagDirToDiagTrackdir(line.down));
}

/** The tile of the line the front of a train is on. */
uint Front(const TrainLine &line, const Train *train)
{
	return line.IndexOf(train->GetMovingFront()->tile);
}

/** Send a train off and stand it once its front reaches a tile. */
void Park(TrainGame &game, const TrainLine &line, Train *train, uint i)
{
	game.Start(train);
	StopTrainWhen(game, train, [&] { return train->GetMovingFront()->track != Track::Depot && Front(line, train) >= i; });
}

/**
 * Let a train run into a red signal and watch it: it must never pass the tile in front of the signal, and in the end
 * stand there.
 */
void CheckHeldAt(const TrainLine &line, const Train *train, uint signal)
{
	for (uint tick = 0; tick < 4000; tick++) {
		CallVehicleTicks();
		line.Check(train);
		if (train->GetMovingFront()->track != Track::Depot) REQUIRE(Front(line, train) < signal);
	}
	REQUIRE(train->GetMovingFront()->track != Track::Depot);
	CHECK(Front(line, train) == signal - 1);
	CHECK(train->cur_speed == 0);
	CHECK(SignalAt(line, signal) == SignalState::Red);
}

} // namespace

TEST_CASE("A block signal holds a second train while one is in the block behind it, across mouths", "[underground][block]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* Where the signal stands and where the first train waits, in the line of height 4: mouths at 9 and 28. */
	const auto [signal, ahead] = GENERATE(table<uint, uint>({
		{5, 18},  /* on the surface, the train below on the plane */
		{5, 33},  /* on the surface, the train past both mouths */
		{9 + 2, 18},  /* on the ramp down */
		{18, 33},  /* on the plane, the train above ground */
		{26, 33},  /* on the ramp up */
		{31, 34},  /* above, behind the second mouth */
	}));
	CAPTURE(down, signal, ahead);

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	Train *first = game.BuildTrain(line.Tile(0));
	Park(game, line, first, ahead);
	BuildSignal(line, signal);
	CHECK(SignalAt(line, signal) == SignalState::Red);

	Train *second = game.BuildTrain(line.Tile(0));
	game.Start(second);
	CheckHeldAt(line, second, signal);

	first->vehstatus.Reset(VehState::Stopped);
	game.RunUntil([&] { return Front(line, second) > signal; }, [&] { line.Check(second); });
	CHECK(line.Inside(first, line.Last()));
}

TEST_CASE("A train waits in its depot while the block that runs on through a mouth is taken", "[underground][block]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(down);

	TrainGame game;
	TrainLine line{down, 4};
	line.street = 1; // the depot stands right before the mouth
	line.Build(game);
	Train *first = game.BuildTrain(line.Tile(0));
	Park(game, line, first, 12);
	Train *second = game.BuildTrain(line.Tile(0));
	game.Start(second);
	for (uint tick = 0; tick < 2000; tick++) {
		CallVehicleTicks();
		REQUIRE(line.Inside(second, 0));
	}

	first->vehstatus.Reset(VehState::Stopped);
	game.RunUntil([&] { return second->GetMovingFront()->track != Track::Depot; });
}

TEST_CASE("On ramps of 13 tiles with signals a train follows before the one ahead has left", "[underground][block]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(down);

	TrainGame game;
	TrainLine line{down, 12};
	line.Build(game);
	const uint mouth = line.MouthDown(), up = line.MouthUp();
	const std::vector<uint> signals{mouth - 3, mouth + 3, mouth + 6, mouth + 9, mouth + 15, up - 9, up - 6, up - 3, up + 3};
	for (uint signal : signals) BuildSignal(line, signal);

	auto blocks = [&](const Train *train) {
		std::set<size_t> taken;
		for (const Train *u = train; u != nullptr; u = u->Next()) {
			if (u->track != Track::Depot) taken.insert(std::ranges::count_if(signals, [&](uint s) { return s <= line.IndexOf(u->tile); }));
		}
		return taken;
	};
	auto on_ramp = [&](const Train *train, uint from) {
		for (const Train *u = train; u != nullptr; u = u->Next()) {
			const uint i = line.IndexOf(u->tile);
			if (u->track != Track::Depot && i >= from && i < from + line.height + 1) return true;
		}
		return false;
	};

	Train *first = game.BuildTrain(line.Tile(0));
	game.Start(first);
	game.RunUntil([&] { return first->GetMovingFront()->track != Track::Depot; });
	Train *second = game.BuildTrain(line.Tile(0));
	game.Start(second);

	bool followed_down = false, followed_up = false;
	game.RunUntil([&] { return line.Inside(second, line.Last()); }, [&] {
		line.Check(first);
		line.Check(second);
		std::set<size_t> shared, a = blocks(first), b = blocks(second);
		/* The depot at the far end is no block of the track. */
		std::ranges::set_intersection(a, b, std::inserter(shared, shared.begin()));
		REQUIRE(shared.empty());
		if (on_ramp(first, mouth) && on_ramp(second, mouth)) followed_down = true;
		if (on_ramp(first, up - line.height) && on_ramp(second, up - line.height)) followed_up = true;
	});
	CHECK(followed_down);
	CHECK(followed_up);
}

TEST_CASE("Presignals see across mouths", "[underground][block]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const auto [entry, exit, ahead] = GENERATE(table<uint, uint, uint>({
		{5, 18, 33},   /* entry above, exit below */
		{26, 31, 34},  /* entry below, exit above */
	}));
	CAPTURE(down, entry, exit);

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	Train *first = game.BuildTrain(line.Tile(0));
	Park(game, line, first, ahead);
	BuildSignal(line, exit, SignalType::Exit);
	BuildSignal(line, entry, SignalType::Entry);
	CHECK(SignalAt(line, exit) == SignalState::Red);

	Train *second = game.BuildTrain(line.Tile(0));
	game.Start(second);
	CheckHeldAt(line, second, entry);

	first->vehstatus.Reset(VehState::Stopped);
	game.RunUntil([&] { return Front(line, second) > exit; }, [&] { line.Check(second); });
}

TEST_CASE("A train at a two-way signal before a mouth turns back for a train waiting in the mouth", "[underground][block]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(down);

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	const uint signal = line.MouthDown() - 1;
	BuildSignal(line, signal, SignalType::Block, true);

	/* A train standing before the signal keeps the block there taken, so the one from below stops in the mouth. */
	Train *above = game.BuildTrain(line.Tile(0));
	Park(game, line, above, 4);
	Train *below = game.BuildTrain(line.Tile(line.Last()));
	game.Start(below);
	game.RunUntil([&] { return below->GetMovingFront()->tile == line.Tile(line.MouthDown()) && below->cur_speed == 0; });
	REQUIRE(below->GetMovingFront()->level == MapLevel::Underground);
	above->vehstatus.Reset(VehState::Stopped);

	const bool reversed = above->flags.Test(VehicleRailFlag::Reversed);
	game.RunUntil([&] { return above->flags.Test(VehicleRailFlag::Reversed) != reversed; }, [&] {
		REQUIRE(Front(line, above) < signal);
		REQUIRE(Front(line, below) == line.MouthDown());
	}, 600);
}

TEST_CASE("A one-way signal below turns back a train that comes from behind it", "[underground][block]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* On the ramp down and on the plane. */
	const uint signal = GENERATE(11U, 18U);
	CAPTURE(down, signal);

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	/* It faces the trains that come from the far depot. */
	const Trackdir against = DiagDirToDiagTrackdir(ReverseDiagDir(down));
	REQUIRE(Command<Commands::BuildUndergroundSignal>::Do(EXECUTE, line.Tile(signal), line.GetTrack(), SignalType::Block, SignalVariant::Electric,
			false, false, false, SignalType::Block, SignalType::Block, 0, SignalAlongTrackdir(against)).Succeeded());

	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	bool left = false;
	game.RunUntil([&] { return left && line.Inside(train, 0); }, [&] {
		line.Check(train);
		if (train->GetMovingFront()->track == Track::Depot) return;
		left = true;
		REQUIRE(Front(line, train) < signal);
	});
}

TEST_CASE("Force proceed passes one red signal below", "[underground][block]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(down);

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	Train *first = game.BuildTrain(line.Tile(0));
	Park(game, line, first, 33);
	/* A red entry signal before an empty block, so that the train has somewhere to go when it passes. */
	BuildSignal(line, 21, SignalType::Exit);
	BuildSignal(line, 16, SignalType::Entry);

	Train *second = game.BuildTrain(line.Tile(0));
	game.Start(second);
	CheckHeldAt(line, second, 16);
	REQUIRE(Command<Commands::ForceTrainProceed>::Do(EXECUTE, second->index).Succeeded());
	CheckHeldAt(line, second, 21);
}

TEST_CASE("Building and removing underground brings the signals of both levels up to date", "[underground][block]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(down);

	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	Train *first = game.BuildTrain(line.Tile(0));
	Park(game, line, first, 33);
	BuildSignal(line, 5);
	REQUIRE(SignalAt(line, 5) == SignalState::Red);

	/* A signal below ends the block of the surface signal, and going brings the blocks together. */
	BuildSignal(line, 18);
	CHECK(SignalAt(line, 18) == SignalState::Red);
	CHECK(SignalAt(line, 5) == SignalState::Green);
	REQUIRE(Command<Commands::RemoveUndergroundSignal>::Do(EXECUTE, line.Tile(18), line.GetTrack()).Succeeded());
	UpdateSignalsInBuffer();
	CHECK(SignalAt(line, 5) == SignalState::Red);

	/* A gap in the plane. */
	REQUIRE(Command<Commands::RemoveUndergroundRail>::Do(EXECUTE, line.Tile(20), line.GetTrack()).Succeeded());
	UpdateSignalsInBuffer();
	CHECK(SignalAt(line, 5) == SignalState::Green);
	REQUIRE(Command<Commands::BuildUndergroundRail>::Do(EXECUTE, line.Tile(20), RAILTYPE_RAIL, line.GetTrack()).Succeeded());
	UpdateSignalsInBuffer();
	CHECK(SignalAt(line, 5) == SignalState::Red);

	/* A gap in the surface track right in front of the second mouth. */
	const uint street = line.MouthUp() + 1;
	REQUIRE(Command<Commands::RemoveRail>::Do(EXECUTE, line.Tile(street), line.GetTrack()).Succeeded());
	UpdateSignalsInBuffer();
	CHECK(SignalAt(line, 5) == SignalState::Green);
	REQUIRE(Command<Commands::BuildRail>::Do(EXECUTE, line.Tile(street), RAILTYPE_RAIL, line.GetTrack(), false).Succeeded());
	UpdateSignalsInBuffer();
	CHECK(SignalAt(line, 5) == SignalState::Red);

	/* The whole ramp down, and the ramp up. */
	const std::array<std::pair<uint, DiagDirection>, 2> ramps{{{line.MouthDown(), down}, {line.MouthUp(), ReverseDiagDir(down)}}};
	for (const auto &[mouth, way] : ramps) {
		CAPTURE(mouth);
		REQUIRE(Command<Commands::LandscapeClear>::Do(EXECUTE, line.Tile(mouth)).Succeeded());
		UpdateSignalsInBuffer();
		CHECK(SignalAt(line, 5) == SignalState::Green);
		REQUIRE(BuildTestRamp({line.Tile(mouth), way, line.height}, EXECUTE).Succeeded());
		UpdateSignalsInBuffer();
		CHECK(SignalAt(line, 5) == SignalState::Red);
	}
}

TEST_CASE("A wreck cleared below frees its block", "[underground][block]")
{
	TrainGame game;
	TrainLine line{DiagDirection::SW, 4};
	line.Build(game);
	Train *first = game.BuildTrain(line.Tile(0));
	Park(game, line, first, 20);
	BuildSignal(line, 5);
	REQUIRE(SignalAt(line, 5) == SignalState::Red);

	const VehicleID wreck = first->index;
	first->Crash();
	game.RunUntil([&] { return Train::GetIfValid(wreck) == nullptr; });
	CHECK(SignalAt(line, 5) == SignalState::Green);
}

TEST_CASE("Signals underground that change hands are brought up to date", "[underground][block]")
{
	TrainGame game;
	TrainLine line{DiagDirection::SW, 4};
	line.Build(game);
	BuildSignal(line, 18);
	SetSignalStateAt(line.At(18), DiagDirToDiagTrackdir(line.down), SignalState::Red);

	REQUIRE(Company::CanAllocateItem());
	const CompanyID buyer = Company::Create()->index;
	AutoRestoreBackup local(_local_company, COMPANY_SPECTATOR);
	ChangeOwnershipOfCompanyItems(game.company->index, buyer);
	CHECK(SignalAt(line, 18) == SignalState::Green);
}
