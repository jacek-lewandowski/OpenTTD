/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_readers.cpp What serves trains asks about the level a train is on. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_train_util.h"
#include "../economy_func.h"
#include "../landscape_cmd.h"
#include "../newgrf_station.h"
#include "../news_func.h"
#include "../news_gui.h"
#include "../order_cmd.h"
#include "../station_base.h"
#include "../station_cmd.h"
#include "../viewport_func.h"
#include "../window_func.h"
#include "../safeguards.h"

namespace {

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

} // namespace

TEST_CASE("A platform beside a mouth is told that track leads on", "[underground][readers]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TrainGame game;
	TrainLine line{down, 2};
	line.Build(game);
	NewTown(TileXY(20, 20), "Borowice");
	const TileIndex platform = line.Tile(line.MouthDown() - 1);
	REQUIRE(Command<Commands::LandscapeClear>::Do(DoCommandFlag::Execute, platform).Succeeded());
	REQUIRE(Command<Commands::BuildRailStation>::Do(DoCommandFlag::Execute, platform, RAILTYPE_RAIL, DiagDirToAxis(down), 1, 1, STAT_CLASS_DFLT, 0, StationID::Invalid(), false).Succeeded());

	const StationSpec spec{};
	StationResolverObject object(&spec, Station::GetByTile(platform), platform);
	bool available = true;
	const uint32_t info = object.station_scope.GetVariable(0x45, 0, available);
	/* The same platform with plain track where the mouth is. */
	REQUIRE(Command<Commands::LandscapeClear>::Do(DoCommandFlag::Execute, line.Tile(line.MouthDown())).Succeeded());
	for (TileIndex tile : Map::Iterate()) SetTileHeight(tile, line.height);
	REQUIRE(Command<Commands::BuildRail>::Do(DoCommandFlag::Execute, line.Tile(line.MouthDown()), RAILTYPE_RAIL, line.GetTrack(), false).Succeeded());
	StationResolverObject plain(&spec, Station::GetByTile(platform), platform);
	CHECK(info == plain.station_scope.GetVariable(0x45, 0, available));
}

TEST_CASE("A train whose front is below loads nothing from a station above it", "[underground][readers]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TrainGame game;
	TrainLine line{down, 3};
	line.plane = 16;
	line.Build(game);
	NewTown(TileXY(20, 20), "Borowice");
	const uint plane = line.MouthDown() + line.height + 1;
	const TileIndex platform = line.Tile(plane + 8);
	REQUIRE(Command<Commands::BuildRailStation>::Do(DoCommandFlag::Execute, platform, RAILTYPE_RAIL, DiagDirToAxis(down), 1, 1, STAT_CLASS_DFLT, 0, StationID::Invalid(), false).Succeeded());
	Station *st = Station::GetByTile(platform);

	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	StopTrainWhen(game, train, [&] { return train->track != Track::Depot && train->tile == platform; });
	REQUIRE(train->level != MapLevel::Surface);

	/* As a train that turned round while it was loading, with its front left below. */
	train->current_order.MakeLoading(false);
	train->last_station_visited = st->index;
	train->load_unload_ticks = 1;
	train->vehstatus.Reset(VehState::Stopped);
	st->loading_vehicles.push_back(train);
	LoadUnloadStation(st);
	CHECK(train->vehicle_flags.Test(VehicleFlag::LoadingFinished));
	CHECK(train->load_unload_ticks == 1);
	st->loading_vehicles.clear();
}

TEST_CASE("News of a crash below and going to a vehicle lead to the level it is on", "[underground][readers]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	AutoRestoreBackup mode(_game_mode, GameMode::Normal);
	TrainGame game;
	TrainLine line{down, 2};
	line.Build(game);
	Train *first = game.BuildTrain(line.Tile(0));
	Train *second = game.BuildTrain(line.Tile(line.Last()));
	const Window *main = GetMainWindow();

	game.Start(first);
	game.RunUntil([&] { return first->track != Track::Depot && first->level != MapLevel::Surface; });
	ScrollMainWindowToThing(first);
	CHECK(main->viewport->level == MapLevel::Underground);
	/* A station, a town and the like are above. */
	ScrollMainWindowToThing(line.Tile(0));
	CHECK(main->viewport->level == MapLevel::Surface);

	game.ForceStart(second);
	game.RunUntil([&] { return first->vehstatus.Test(VehState::Crashed); });
	REQUIRE_FALSE(GetNews().empty());
	CHECK(GetNews().front().level == MapLevel::Underground);
	InitNewsItemStructs();
}
