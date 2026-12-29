/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_line_cases.cpp Cases of a train on a line with ramps that no other file of the underground asks. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_net_util.h"
#include "../bridge.h"
#include "../clear_map.h"
#include "../tunnelbridge_cmd.h"
#include "../vehicle_cmd.h"
#include "../water.h"
#include "../water_map.h"
#include "../safeguards.h"

namespace {

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};
constexpr DoCommandFlags EXECUTE{DoCommandFlag::Execute};

bool FrontAt(const TrainLine &line, const Train *train, uint i)
{
	return train->GetMovingFront()->track != Track::Depot && train->GetMovingFront()->tile == line.Tile(i);
}

} // namespace

TEST_CASE("A train below sent to a depot turns round when only its end has a way to one", "[underground][train]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));

	TrainGame game;
	TrainLine line{down, 3};
	line.end = LineEnd::Underground;
	line.plane = 20;
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	game.RunUntil([&] { return FrontAt(line, train, line.MouthDown() + 10); });
	REQUIRE(train->GetMovingBack()->level == MapLevel::Underground);

	const ClosestDepot depot = train->FindClosestDepot();
	REQUIRE(depot.found);
	CHECK(depot.location == line.Tile(0));
	CHECK(depot.reverse);

	REQUIRE(Command<Commands::SendVehicleToDepot>::Do(EXECUTE, train->index, DepotCommandFlags{}, VehicleListIdentifier{}).Succeeded());
	CHECK(train->dest_tile == line.Tile(0));
	uint farthest = 0;
	game.RunUntil([&] { return line.Inside(train, 0); }, [&] {
		if (train->GetMovingFront()->track != Track::Depot) farthest = std::max(farthest, line.IndexOf(train->GetMovingFront()->tile));
	});
	/* It did not go on to the end of the line first. */
	CHECK(farthest < line.Last() - 2);
	CHECK(train->vehstatus.Test(VehState::Stopped));
	CHECK(train->level == MapLevel::Surface);
}

TEST_CASE("A flood above a train below leaves the train as it was", "[underground][apart]")
{
	TrainGame game;
	TrainLine line{DiagDirection::SW, 0};
	line.plane = 16;
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	StopTrainWhen(game, train, [&] { return FrontAt(line, train, line.MouthDown() + 9); });
	REQUIRE(train->GetMovingBack()->level == MapLevel::Underground);

	std::vector<std::tuple<int, int, int, TileIndex>> before;
	for (const Train *u = train; u != nullptr; u = u->Next()) before.emplace_back(u->x_pos, u->y_pos, u->z_pos, u->tile);

	const TileIndex above = train->tile;
	const TileIndex sea = above + TileDiffXY(0, 1);
	MakeSea(sea);
	TileLoop_Water(sea);
	REQUIRE(IsTileType(above, TileType::Water));
	for (uint i = 0; i < 100; i++) CallVehicleTicks();

	std::vector<std::tuple<int, int, int, TileIndex>> after;
	for (const Train *u = train; u != nullptr; u = u->Next()) {
		CHECK_FALSE(u->vehstatus.Test(VehState::Crashed));
		CHECK(u->level == MapLevel::Underground);
		after.emplace_back(u->x_pos, u->y_pos, u->z_pos, u->tile);
	}
	CHECK(after == before);
	CHECK(GetRailTrackStatus(train->GetLocation()).trackdirs.Any());
	train->vehstatus.Reset(VehState::Stopped);
	game.RunUntil([&] { return line.Inside(train, line.Last()); });
}

TEST_CASE("A train over a bridge and through a tunnel above a line underground moves as without it", "[underground][apart]")
{
	using Step = std::tuple<int, int, int, uint16_t, uint8_t>;
	auto run = [](bool under) {
		TrainGame game;
		ResetBridges();
		AutoRestoreBackup<uint8_t> height(_settings_game.construction.max_bridge_height, 12);
		AutoRestoreBackup<uint16_t> length(_settings_game.construction.max_bridge_length, 64);
		game.company->money = 100000000;
		game.Flatten(0);
		/* A ridge for the tunnel, one level high. */
		for (uint x = 61; x <= 64; x++) {
			for (uint y = 0; y < TrainGame::SIZE; y++) SetTileHeight(TileXY(x, y), 1);
		}
		auto T = [](uint x) { return TileXY(x, 60); };
		auto rail = [&](uint from, uint to) {
			for (uint x = from; x <= to; x++) REQUIRE(Command<Commands::BuildRail>::Do(EXECUTE, T(x), RAILTYPE_RAIL, Track::X, false).Succeeded());
		};
		REQUIRE(Command<Commands::BuildRailDepot>::Do(EXECUTE, T(40), RAILTYPE_RAIL, DiagDirection::SW).Succeeded());
		rail(41, 49);
		const CommandCost bridge = Command<Commands::BuildBridge>::Do(EXECUTE, T(54), T(50), TransportType::Rail, 0, RAILTYPE_RAIL, INVALID_ROADTYPE);
		CAPTURE(bridge.GetErrorMessage().base());
		REQUIRE(bridge.Succeeded());
		rail(55, 59);
		REQUIRE(Command<Commands::BuildTunnel>::Do(EXECUTE, T(60), TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE).Succeeded());
		REQUIRE(IsTileType(T(64), TileType::TunnelBridge));
		rail(65, 69);
		REQUIRE(Command<Commands::BuildRailDepot>::Do(EXECUTE, T(70), RAILTYPE_RAIL, DiagDirection::NE).Succeeded());
		if (under) {
			for (uint x = 45; x <= 67; x++) REQUIRE(Command<Commands::BuildUndergroundRail>::Do(EXECUTE, T(x), RAILTYPE_RAIL, Track::X).Succeeded());
		}

		Train *train = game.BuildTrain(T(40));
		game.Start(train);
		std::vector<Step> steps;
		game.RunUntil([&] { return train->track == Track::Depot && train->tile == T(70) && train->Last()->tile == T(70); }, [&] {
			for (const Train *u = train; u != nullptr; u = u->Next()) {
				REQUIRE(u->level == MapLevel::Surface);
				steps.emplace_back(u->x_pos, u->y_pos, u->z_pos, train->cur_speed, train->progress);
			}
		});
		return steps;
	};

	CHECK(run(true) == run(false));
}

TEST_CASE("A path signal below is green again once a train has left its block", "[underground][pbs]")
{
	TrainGame game;
	TrainLine line{DiagDirection::SW, 2};
	line.plane = 20;
	line.Build(game);
	const Trackdir along = DiagDirToDiagTrackdir(line.down);
	const uint first = line.MouthDown() + 5;
	const uint second = first + 6;
	LayNetSignal(MapLevel::Underground, line.Tile(first), along, SignalType::PathOneWay);
	LayNetSignal(MapLevel::Underground, line.Tile(second), along, SignalType::PathOneWay);

	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	bool green = false;
	bool red = false;
	game.RunUntil([&] { return line.Inside(train, line.Last()); }, [&] {
		const SignalState state = GetSignalStateAt(line.At(first), along);
		(state == SignalState::Green ? green : red) = true;
	});
	CHECK(green);
	CHECK(red);
	/* As on the surface: a path signal before a plain block that is empty shows green. */
	CHECK(GetSignalStateAt(line.At(first), along) == SignalState::Green);
	CHECK(GetSignalStateAt(line.At(second), along) == SignalState::Green);
}

TEST_CASE("A path signal below clears before a train reaches it and it does not brake", "[underground][pbs]")
{
	TrainGame game;
	TrainLine line{DiagDirection::SW, 2};
	line.plane = 30;
	line.Build(game);
	const Trackdir along = DiagDirToDiagTrackdir(line.down);
	const uint signal = line.MouthDown() + 20;
	LayNetSignal(MapLevel::Underground, line.Tile(signal), along, SignalType::PathOneWay);

	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	game.RunUntil([&] { return FrontAt(line, train, signal - 6); });
	const uint16_t speed = train->cur_speed;
	uint16_t slowest = speed;
	bool green_before = false;
	game.RunUntil([&] { return FrontAt(line, train, signal + 1); }, [&] {
		slowest = std::min(slowest, train->cur_speed);
		if (FrontAt(line, train, signal - 1)) green_before |= GetSignalStateAt(line.At(signal), along) == SignalState::Green;
		CHECK_FALSE(train->flags.Test(VehicleRailFlag::Stuck));
	});
	CHECK(green_before);
	CHECK(speed > 30);
	CHECK(slowest >= speed);
}

TEST_CASE("Turning round below gives up the path that lay ahead", "[underground][pbs]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));

	TrainGame game;
	_settings_game.pf.reserve_paths = true;
	_settings_game.difficulty.train_flip_reverse_allowed = TrainFlipReversingAllowed::All;
	TrainLine line{down, 4};
	line.plane = 16;
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	const uint at = line.MouthDown() + 8;
	game.RunUntil([&] { return FrontAt(line, train, at); });
	REQUIRE(GetReservedTrackbits(line.At(at + 3)).Test(line.GetTrack()));

	REQUIRE(Command<Commands::ReverseTrainDirection>::Do(EXECUTE, train->index, false).Succeeded());
	const Direction before = DiagDirToDir(down);
	game.RunUntil([&] { return train->GetMovingFront()->GetMovingDirection() != before; });
	uint farthest = 0;
	for (const Train *u = train; u != nullptr; u = u->Next()) farthest = std::max(farthest, line.IndexOf(u->tile));
	for (uint i = farthest + 1; i < line.Last(); i++) {
		CAPTURE(i);
		CHECK(GetReservedTrackbits(line.At(i)).None());
	}
}

TEST_CASE("Trains turn round and come back over curves below", "[underground][train]")
{
	const auto flip = GENERATE(TrainFlipReversingAllowed::All, TrainFlipReversingAllowed::None);
	CAPTURE(to_underlying(flip));

	TrainGame game;
	game.Flatten(0);
	_settings_game.difficulty.train_flip_reverse_allowed = flip;
	auto T = [](uint x, uint y) { return TileXY(x, y); };
	const TileIndex near = T(40, 60);
	const TileIndex far = T(76, 80);
	LayDepot(near, DiagDirection::SW);
	LayPath(MapLevel::Surface, {near, T(46, 60)});
	LayMouth(T(46, 60), DiagDirection::SW);
	/* Tight and wide bends of all four kinds. */
	LayPath(MapLevel::Underground, {T(46, 60), T(52, 60), T(52, 61), T(53, 61), T(53, 70), T(50, 70), T(50, 80), T(70, 80)});
	LayMouth(T(70, 80), DiagDirection::NE);
	LayPath(MapLevel::Surface, {T(70, 80), far});
	LayDepot(far, DiagDirection::NE);

	Train *train = game.BuildTrain(near);
	for (TileIndex depot : {far, near}) {
		Order order;
		order.MakeGoToDepot(GetDepotIndex(depot), OrderDepotTypeFlag::PartOfOrders);
		REQUIRE(Command<Commands::InsertOrder>::Do(EXECUTE, train->index, train->GetNumOrders(), order).Succeeded());
	}
	game.Start(train);

	std::set<TileIndex> turned; // the bends a train has turned round on
	auto look = [&] {
		for (const Train *u = train; u != nullptr; u = u->Next()) {
			REQUIRE_FALSE(u->vehstatus.Test(VehState::Crashed));
			if (u->track == Track::Depot) continue;
			REQUIRE(u->tile == TileVirtXY(u->x_pos, u->y_pos));
			REQUIRE(TrackdirBitsToTrackBits(GetRailTrackStatus(u->GetLocation()).trackdirs).All(u->track));
			REQUIRE(u->z_pos == GetRailZ(u->GetLocation(), u->x_pos, u->y_pos));
		}
	};
	/* On the first way there it turns round on each bend, runs back over the ones behind it and is sent on again. */
	uint wait = 0;
	bool back = false;
	game.RunUntil([&] { return train->track == Track::Depot && train->tile == far; }, [&] {
		look();
		if (wait > 0 && --wait > 0) return;
		const Train *front = train->GetMovingFront();
		const bool bend = front->level == MapLevel::Underground && front->track != Track::X && front->track != Track::Y;
		if (!back && (!bend || turned.contains(front->tile))) return;
		if (!back) turned.insert(front->tile);
		REQUIRE(Command<Commands::ReverseTrainDirection>::Do(EXECUTE, train->index, false).Succeeded());
		back = !back;
		wait = 150;
	});
	CHECK(turned.size() == 6);
	for (uint trip = 0; trip < 5; trip++) {
		const TileIndex to = trip % 2 == 0 ? near : far;
		game.RunUntil([&] { return train->track == Track::Depot && train->tile == to; }, look);
	}
}

TEST_CASE("A signal below whose block ends on a curve is green again behind a train", "[underground][block][pbs]")
{
	const SignalType type = GENERATE(SignalType::Block, SignalType::PathOneWay);
	CAPTURE(to_underlying(type));

	TrainGame game;
	game.Flatten(0);
	auto T = [](uint x, uint y) { return TileXY(x, y); };
	LayDepot(T(40, 60), DiagDirection::SW);
	LayPath(MapLevel::Surface, {T(40, 60), T(46, 60)});
	LayMouth(T(46, 60), DiagDirection::SW);
	LayPath(MapLevel::Underground, {T(46, 60), T(60, 60), T(60, 90)});
	const Trackdir along = DiagDirToDiagTrackdir(DiagDirection::SW);
	const MapLocation bend{MapLevel::Underground, T(60, 60)};
	const Track track = TrackBetween(DiagDirection::NE, DiagDirection::SE);
	Trackdir round = TrackToTrackdir(track);
	if (TrackdirToExitdir(round) != DiagDirection::SE) round = ReverseTrackdir(round);
	const MapLocation first{MapLevel::Underground, T(50, 60)};
	LayNetSignal(first.level, first.tile, along, type);
	LayNetSignal(bend.level, bend.tile, round, type);

	Train *train = game.BuildTrain(T(40, 60));
	game.Start(train);
	auto at = [&](TileIndex tile) { return [&, tile] { return train->GetMovingFront()->tile == tile; }; };
	game.RunUntil(at(T(58, 60)));
	CHECK(GetSignalStateAt(first, along) == SignalState::Red);
	game.RunUntil([&] { return train->GetMovingBack()->GetLocation() == bend; });
	CHECK(GetSignalStateAt(bend, round) == SignalState::Red);
	game.RunUntil([&] { return train->GetMovingBack()->tile == T(60, 62); });
	CHECK(GetSignalStateAt(first, along) == SignalState::Green);
}

TEST_CASE("A train on the outermost row of a map without free edges meets no map beyond it", "[underground][train]")
{
	TrainGame game;
	game.Flatten(0);
	_settings_game.construction.freeform_edges = false;
	const bool x_axis = GENERATE(true, false);
	CAPTURE(x_axis);
	auto T = [x_axis](uint i) { return x_axis ? TileXY(i, 0) : TileXY(0, i); };
	for (uint i = 0; i < Map::MaxX(); i++) MakeClear(T(i), ClearGround::Grass, 3);
	LayDepot(T(40), x_axis ? DiagDirection::SW : DiagDirection::SE);
	LayPath(MapLevel::Surface, {T(40), T(60)});
	LayDepot(T(60), x_axis ? DiagDirection::NE : DiagDirection::NW);
	Train *train = game.BuildTrain(T(40));
	game.Start(train);
	game.RunUntil([&] { return train->Last()->track == Track::Depot && train->tile == T(60); });
}
