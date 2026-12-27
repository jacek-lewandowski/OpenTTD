/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_crash.cpp Trains that crash or break down underground, and what a disaster reaches. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_train_util.h"
#include "../disaster_vehicle.h"
#include "../effectvehicle_base.h"
#include "../safeguards.h"

namespace {

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

size_t Effects()
{
	size_t count = 0;
	for ([[maybe_unused]] const EffectVehicle *effect : EffectVehicle::Iterate()) count++;
	return count;
}

} // namespace

TEST_CASE("Trains that meet underground crash and nothing shows on the surface", "[underground][crash]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* They meet on the plane, or with the line ending at a ramp's foot, on the ramp. */
	const uint plane = GENERATE(16U, 0U);
	TrainGame game;
	/* The smoke of running, which a train makes on the surface, is not what is counted here. */
	_settings_game.vehicle.smoke_amount = 0;
	TrainLine line{down, plane == 0 ? 12U : 2U};
	line.plane = plane;
	line.Build(game);
	Train *first = game.BuildTrain(line.Tile(0));
	Train *second = game.BuildTrain(line.Tile(line.Last()));
	const VehicleID ids[] = {first->index, second->index};
	game.ForceStart(first);
	game.ForceStart(second);
	game.RunUntil([&] { return first->vehstatus.Test(VehState::Crashed); }, [&] { REQUIRE(Effects() == 0); });
	REQUIRE(second->vehstatus.Test(VehState::Crashed));
	REQUIRE((first->level != MapLevel::Surface && second->level != MapLevel::Surface));
	game.RunUntil([&] { return Train::GetIfValid(ids[0]) == nullptr && Train::GetIfValid(ids[1]) == nullptr; }, [&] { REQUIRE(Effects() == 0); });
}

TEST_CASE("A train is hit at a mouth by one that is still on the other level", "[underground][crash]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* The first train stands with its rear just past a mouth: gone down by the first, or come up out of the second. */
	const bool up = GENERATE(false, true);
	TrainGame game;
	TrainLine line{down, 2};
	line.Build(game);
	Train *first = game.BuildTrain(line.Tile(0));
	game.Start(first);
	const TileIndex mouth = line.Tile(up ? line.MouthUp() : line.MouthDown());
	const MapLevel behind = up ? MapLevel::Underground : MapLevel::Surface;
	const MapLevel ahead = up ? MapLevel::Surface : MapLevel::Underground;
	bool there = false;
	StopTrainWhen(game, first, [&] {
		const Train *rear = first->GetMovingBack();
		if (up) {
			there |= rear->tile == mouth && rear->level == MapLevel::Underground;
			return there && rear->level == MapLevel::Surface;
		}
		return rear->track != Track::Depot && rear->level == MapLevel::Underground;
	});

	Train *second = game.BuildTrain(line.Tile(0));
	game.ForceStart(second);
	game.RunUntil([&] { return second->vehstatus.Test(VehState::Crashed); });
	CHECK(first->vehstatus.Test(VehState::Crashed));
	CHECK(first->GetMovingBack()->level == ahead);
	/* It is found at once, not only when the second train has followed onto the level of the first. */
	CHECK(second->GetMovingFront()->level == behind);
}

TEST_CASE("A train that breaks down underground stands, recovers and shows no smoke", "[underground][crash]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* On the surface, on a ramp and on the plane. */
	const uint at = GENERATE(3U, 10U, 16U);
	TrainGame game;
	/* The smoke of running, which a train makes on the surface, is not what is counted here. */
	_settings_game.vehicle.smoke_amount = 0;
	TrainLine line{down, 3};
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	game.RunUntil([&] { return train->track != Track::Depot && train->tile == line.Tile(at); });
	const bool below = train->level != MapLevel::Surface;
	REQUIRE(below == line.Below(at));

	train->breakdown_ctr = 2;
	train->breakdown_delay = 20;
	size_t smoke = 0;
	game.RunUntil([&] { return train->breakdown_ctr == 1; }, [&] { smoke = std::max(smoke, Effects()); });
	const int x = train->x_pos, y = train->y_pos;
	game.RunUntil([&] { return train->breakdown_ctr == 0; }, [&] {
		smoke = std::max(smoke, Effects());
		REQUIRE((train->x_pos == x && train->y_pos == y));
	});
	CHECK((smoke == 0) == below);
	game.RunUntil([&] { return line.Inside(train, line.Last()); }, [&] { line.Check(train); });
}

TEST_CASE("The big disaster from the sky reaches no train below", "[underground][crash]")
{
	TrainGame game;
	TrainLine line{DiagDirection::SW, 2};
	line.plane = 16;
	line.Build(game);
	NewTown(TileXY(20, 20), "Borowice");
	const uint plane = line.MouthDown() + line.height + 1;
	/* Plain rail right over the plane, which is all the disaster looks at. */
	for (uint i = plane; i < plane + line.plane; i++) {
		REQUIRE(Command<Commands::BuildRail>::Do(DoCommandFlag::Execute, line.Tile(i), RAILTYPE_RAIL, line.GetTrack(), false).Succeeded());
	}
	Train *below = game.BuildTrain(line.Tile(0));
	game.Start(below);
	StopTrainWhen(game, below, [&] { return below->track != Track::Depot && below->tile == line.Tile(plane + 8); });
	REQUIRE(below->level != MapLevel::Surface);

	auto land = [](TileIndex at) {
		REQUIRE(Vehicle::CanAllocateItem(5));
		DisasterVehicle *ufo = DisasterVehicle::Create(TileX(at) * TILE_SIZE, TileY(at) * TILE_SIZE, Direction::SW, ST_BIG_UFO);
		ufo->dest_tile = at;
		ufo->age = TimerGameCalendar::Date{5};
		const VehicleID id = ufo->index;
		for (uint ticks = 0; ticks < 2000; ticks++) {
			DisasterVehicle *now = DisasterVehicle::GetIfValid(id);
			if (now == nullptr || now->state == 2 || !now->Tick()) break;
		}
		return id;
	};

	SECTION("it picks no train that is below") {
		CHECK(DisasterVehicle::GetIfValid(land(line.Tile(2))) == nullptr);
	}
	SECTION("it stops the trains around it but not those below") {
		/* A train on plain rail of the surface, beside the one below. */
		const TileIndex beside = line.Tile(plane + 2) + 4 * TileOffsByDiagDir(DiagDirection::SE);
		const TileIndex depot = beside - TileOffsByDiagDir(line.down);
		REQUIRE(Command<Commands::BuildRailDepot>::Do(DoCommandFlag::Execute, depot, RAILTYPE_RAIL, line.down).Succeeded());
		for (uint i = 0; i < 8; i++) {
			REQUIRE(Command<Commands::BuildRail>::Do(DoCommandFlag::Execute, beside + i * TileOffsByDiagDir(line.down), RAILTYPE_RAIL, line.GetTrack(), false).Succeeded());
		}
		Train *above = game.BuildTrain(depot);
		game.Start(above);
		StopTrainWhen(game, above, [&] { return above->track != Track::Depot && above->tile == beside + 4 * TileOffsByDiagDir(line.down); });
		const DisasterVehicle *ufo = DisasterVehicle::GetIfValid(land(beside));
		REQUIRE(ufo != nullptr);
		REQUIRE(ufo->state == 2);
		CHECK(above->breakdown_ctr == 5);
		for (const Train *u = below; u != nullptr; u = u->Next()) CHECK(u->breakdown_ctr == 0);
	}
}
