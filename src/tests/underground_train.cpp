/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_train.cpp Trains move underground: the game ticks them over a line with ramps.
 *
 * Adapted from the movement tests of JeroXFIN/OpenTTD at 27262f973c; the commit that copied them names the file.
 */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_train_util.h"
#include "../newgrf_engine.h"
#include "../order_cmd.h"
#include "../pbs.h"
#include "../road_cmd.h"
#include "../road_map.h"
#include "../station_base.h"
#include "../station_cmd.h"
#include "../station_func.h"
#include "../vehicle_func.h"
#include "../tunnelbridge_map.h"
#include "../safeguards.h"

namespace {

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

/** The number of the tile the front of a moving train is on. */
uint FrontAt(const TrainLine &line, const Train *train)
{
	return line.IndexOf(train->GetMovingFront()->tile);
}

/** Whether the train moves away from the first depot. */
bool Outbound(const TrainLine &line, const Train *train)
{
	return train->GetMovingFront()->GetMovingDirection() == DiagDirToDir(line.down);
}

bool AllBelow(const Train *train)
{
	for (const Train *u = train; u != nullptr; u = u->Next()) {
		if (u->level == MapLevel::Surface) return false;
	}
	return true;
}

bool AnyBelow(const Train *train)
{
	for (const Train *u = train; u != nullptr; u = u->Next()) {
		if (u->level != MapLevel::Surface) return true;
	}
	return false;
}

/** Start a train in the first depot and tick it until it is back there after it has been at the far end. */
void RoundTrip(TrainGame &game, const TrainLine &line, Train *train)
{
	game.Start(train);
	bool far = false, straddled = false, all_below = false;
	game.RunUntil([&] { return far && line.Inside(train, 0); }, [&] {
		line.Check(train);
		straddled |= AnyBelow(train) && !AllBelow(train);
		all_below |= AllBelow(train);
		far |= line.end == LineEnd::Depot ? line.Inside(train, line.Last()) : !Outbound(line, train);
	});
	CHECK(straddled);
	if (line.plane > 3) CHECK(all_below);
}

} // namespace

TEST_CASE("A train goes down, runs below, comes up and comes back", "[underground][train]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const uint height = GENERATE(0U, 2U, 12U, 53U);
	const bool electric = GENERATE(false, true);
	TrainGame game;
	TrainLine line{down, height, electric ? RAILTYPE_ELECTRIC : RAILTYPE_RAIL};
	line.Build(game);

	Train *train = game.BuildTrain(line.Tile(0), electric ? ELECTRIC_ENGINE : STEAM_ENGINE);
	RoundTrip(game, line, train);
}

TEST_CASE("A train leaves a depot right into a mouth and comes back", "[underground][train]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TrainGame game;
	TrainLine line{down, 2};
	line.street = 0;
	line.Build(game);

	Train *train = game.BuildTrain(line.Tile(0));
	RoundTrip(game, line, train);
}

TEST_CASE("A train reverses at the mouth, on the ramp and on the plane", "[underground][train]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* Turned around as a whole, or backing up as it stands. */
	const bool flip = GENERATE(false, true);
	TrainGame game;
	_settings_game.difficulty.train_flip_reverse_allowed = flip ? TrainFlipReversingAllowed::All : TrainFlipReversingAllowed::None;
	TrainLine line{down, 4};
	line.Build(game);
	const uint at = GENERATE_COPY(line.MouthDown(), line.MouthDown() + 1, line.MouthDown() + 3, line.MouthDown() + 6, line.MouthUp() - 1, line.MouthUp());
	CAPTURE(at);

	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	game.RunUntil([&] { return train->GetMovingFront()->track != Track::Depot && FrontAt(line, train) == at; }, [&] { line.Check(train); });
	REQUIRE(Command<Commands::ReverseTrainDirection>::Do(DoCommandFlag::Execute, train->index, false).Succeeded());
	game.RunUntil([&] { return !Outbound(line, train); }, [&] { line.Check(train); });
	game.RunUntil([&] { return line.Inside(train, 0); }, [&] {
		line.Check(train);
		if (!line.Inside(train, 0)) CHECK_FALSE(Outbound(line, train));
	});
}

TEST_CASE("A train turns back where a line ends", "[underground][train]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TrainGame game;
	TrainLine line{down, 2};

	SECTION("in the open, after it has come up") { line.end = LineEnd::OpenEnd; }
	SECTION("on the plane") { line.end = LineEnd::Underground; }
	SECTION("at the lower end of a ramp") {
		line.end = LineEnd::Underground;
		line.plane = 0;
		line.height = 6;
	}
	line.Build(game);

	Train *train = game.BuildTrain(line.Tile(0));
	RoundTrip(game, line, train);
}

TEST_CASE("A train below meets and triggers nothing above", "[underground][train]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* Passing the station or stopping there, as ordered. */
	const bool via = GENERATE(false, true);

	using Step = std::tuple<int, int, uint, uint16_t>;
	/* The same line and order, with the station and the rest above the line or beside it. */
	auto run = [&](bool above) {
		TrainGame game;
		TrainLine line{down, 3};
		line.plane = 16;
		line.Build(game);

		const DiagDirection side = ChangeDiagDir(down, DiagDirDiff::Right90);
		auto place = [&](uint i) { return above ? line.Tile(i) : line.Tile(i) + 6 * TileOffsByDiagDir(side); };
		constexpr DoCommandFlags flags{DoCommandFlag::Execute};
		const uint plane = line.MouthDown() + line.height + 1;
		const Track track = line.GetTrack();
		const Axis axis = DiagDirToAxis(down);

		NewTown(TileXY(20, 20), "Borowice");
		REQUIRE(Command<Commands::BuildRailDepot>::Do(flags, place(plane), RAILTYPE_RAIL, down).Succeeded());
		const TileIndex platform = std::min(place(plane + 2), place(plane + 3));
		REQUIRE(Command<Commands::BuildRailStation>::Do(flags, platform, RAILTYPE_RAIL, axis, 1, 2, STAT_CLASS_DFLT, 0, StationID::Invalid(), false).Succeeded());
		REQUIRE(Command<Commands::BuildRail>::Do(flags, place(plane + 5), RAILTYPE_RAIL, track, false).Succeeded());
		REQUIRE(Command<Commands::BuildRoad>::Do(flags, place(plane + 5), AxisToRoadBits(OtherAxis(axis)), ROADTYPE_ROAD, {}, TownID::Invalid()).Succeeded());
		REQUIRE(Command<Commands::BuildRail>::Do(flags, place(plane + 7), RAILTYPE_RAIL, track, false).Succeeded());
		REQUIRE(Command<Commands::BuildSignal>::Do(flags, place(plane + 7), track, SignalType::Block, SignalVariant::Electric, false, false, false,
				SignalType::Block, SignalType::Block, 0, 0).Succeeded());
		MakeRailTunnel(place(plane + 9), game.company->index, down, RAILTYPE_RAIL);
		REQUIRE(Command<Commands::BuildRoad>::Do(flags, place(plane + 11), AxisToRoadBits(axis), ROADTYPE_ROAD, {}, TownID::Invalid()).Succeeded());

		Train *train = game.BuildTrain(line.Tile(0));
		const StationID station = GetStationIndex(platform);
		Order order;
		order.MakeGoToStation(station);
		if (via) order.SetNonStopType(OrderNonStopFlag::GoVia);
		REQUIRE(Command<Commands::InsertOrder>::Do(flags, train->index, 0, order).Succeeded());
		const auto signals = GetPresentSignals(place(plane + 7));
		const auto states = GetSignalStates(place(plane + 7));
		game.Start(train);

		std::vector<Step> steps;
		game.RunUntil([&] { return line.Inside(train, line.Last()); }, [&] {
			line.Check(train);
			steps.emplace_back(train->x_pos, train->y_pos, train->cur_speed, train->progress);
			if (!above) return;
			REQUIRE_FALSE(IsCrossingBarred(place(plane + 5)));
			REQUIRE(GetPresentSignals(place(plane + 7)) == signals);
			REQUIRE(GetSignalStates(place(plane + 7)) == states);
			REQUIRE_FALSE(HasDepotReservation(place(plane)));
			REQUIRE(train->last_station_visited != station);
			REQUIRE(train->current_order.IsType(OT_GOTO_STATION));
			for (uint i = plane; i <= plane + 11; i++) {
				REQUIRE_FALSE(HasVehicleOnTile(OnSurface(place(i)), [](const Vehicle *v) { return v->type == VehicleType::Train; }));
			}
		});
		return steps;
	};

	CHECK(run(true) == run(false));
}

TEST_CASE("A level crossing in front of a mouth", "[underground][train]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const bool flip = GENERATE(false, true);
	/* A train that reserves its paths holds the crossing from further off. */
	const bool reserves = GENERATE(false, true);
	TrainGame game;
	_settings_game.pf.reserve_paths = reserves;
	_settings_game.difficulty.train_flip_reverse_allowed = flip ? TrainFlipReversingAllowed::All : TrainFlipReversingAllowed::None;
	TrainLine line{down, 2};
	line.plane = 16;
	line.Build(game);
	const uint crossing = line.MouthDown() - 1;
	REQUIRE(Command<Commands::BuildRoad>::Do(DoCommandFlag::Execute, line.Tile(crossing), AxisToRoadBits(OtherAxis(DiagDirToAxis(down))), ROADTYPE_ROAD, {}, TownID::Invalid()).Succeeded());
	REQUIRE(IsLevelCrossingTile(line.Tile(crossing)));
	Train *train = game.BuildTrain(line.Tile(0));
	uint barred_up = 0;

	auto look = [&] {
		line.Check(train);
		const Train *front = train->GetMovingFront();
		const bool barred = IsCrossingBarred(line.Tile(crossing));
		bool on = false;
		bool to_come = false; // a part that still has to cross, on its way down
		for (const Train *u = train; u != nullptr; u = u->Next()) {
			on |= u->tile == line.Tile(crossing) && u->level == MapLevel::Surface;
			to_come |= u->track != Track::Depot && u->level == MapLevel::Surface && line.IndexOf(u->tile) < crossing;
		}
		/* The front is in the mouth on its way out. A tick may end at the edge it has just crossed. */
		const uint along = DiagDirToAxis(down) == Axis::X ? front->x_pos & TILE_UNIT_MASK : front->y_pos & TILE_UNIT_MASK;
		const bool inward = down == DiagDirection::SW || down == DiagDirection::SE;
		const bool leaving = !Outbound(line, train) && FrontAt(line, train) == line.MouthDown() && (inward ? along : TILE_SIZE - 1 - along) < TILE_SIZE - 4;
		if (on || leaving) REQUIRE(barred);
		if (leaving) {
			barred_up++;
			/* Barring ahead of a train also reserves the crossing, which keeps the barrier down by itself. Without
			 * that, a look at the barrier has to find the train in the mouth. */
			const bool reserved = HasCrossingReservation(line.Tile(crossing));
			SetCrossingReservation(line.Tile(crossing), false);
			UpdateLevelCrossing(line.Tile(crossing), false);
			REQUIRE(IsCrossingBarred(line.Tile(crossing)));
			SetCrossingReservation(line.Tile(crossing), reserved);
		}
		/* On its way back such a train holds the crossing from below with the path it has reserved. */
		const bool path_back = reserves && !Outbound(line, train);
		if (AllBelow(train) && !path_back && !(!Outbound(line, train) && FrontAt(line, train) == line.MouthDown())) REQUIRE_FALSE(barred);
		if (!on && !(reserves && to_come) && train->track != Track::Depot && AnyBelow(train) && Outbound(line, train)) REQUIRE_FALSE(barred);
	};

	game.Start(train);
	auto coming_up_barred = [&] {
		return !Outbound(line, train) && train->GetMovingFront()->level != MapLevel::Surface &&
				FrontAt(line, train) == line.MouthDown() && IsCrossingBarred(line.Tile(crossing));
	};
	SECTION("open again after a train has turned round in the mouth and gone back down") {
		game.RunUntil(coming_up_barred, look);
		REQUIRE(Command<Commands::ReverseTrainDirection>::Do(DoCommandFlag::Execute, train->index, false).Succeeded());
		game.RunUntil([&] { return Outbound(line, train); }, look);
		game.RunUntil([&] { return AllBelow(train); }, look);
		CHECK_FALSE(HasCrossingReservation(line.Tile(crossing)));
	}
	SECTION("open again after a train that crashed in the mouth is gone") {
		game.RunUntil(coming_up_barred, look);
		const VehicleID id = train->index;
		train->Crash(false);
		game.RunUntil([&] { return Train::GetIfValid(id) == nullptr; });
		CHECK_FALSE(HasCrossingReservation(line.Tile(crossing)));
		/* As on the surface, a crash leaves the barrier down until something looks at it again. */
		UpdateLevelCrossing(line.Tile(crossing), false);
	}
	SECTION("barred for a train that comes up, open for one that goes down and runs below") {
		game.RunUntil([&] { return line.Inside(train, line.Last()); }, look);
		CHECK_FALSE(IsCrossingBarred(line.Tile(crossing)));
		game.RunUntil([&] { return line.Inside(train, 0); }, look);
		CHECK(barred_up > 0);
	}
	SECTION("barred for a train that has reversed in the mouth and comes out again") {
		game.RunUntil([&] { return train->GetMovingFront()->level != MapLevel::Surface; }, look);
		REQUIRE(Command<Commands::ReverseTrainDirection>::Do(DoCommandFlag::Execute, train->index, false).Succeeded());
		game.RunUntil([&] { return !Outbound(line, train); }, look);
		game.RunUntil([&] { return line.Inside(train, 0); }, look);
	}
	CHECK_FALSE(IsCrossingBarred(line.Tile(crossing)));
}

TEST_CASE("A long heavy train takes as long on a ramp as on a slope of the surface", "[underground][train]")
{
	const bool original = GENERATE(false, true);
	constexpr uint HEIGHT = 12;       // A ramp of 13 tiles.
	constexpr uint SLOPE = HEIGHT + 1;

	/* Ticks down and up, each from the front reaching the slope until the whole train has left it behind. */
	auto run = [&](bool underground) {
		TrainGame game;
		_settings_game.vehicle.train_acceleration_model = original ? AccelerationModel::Original : AccelerationModel::Realistic;
		TrainLine line{DiagDirection::SW, HEIGHT, RAILTYPE_ELECTRIC};
		line.plane = 20;
		if (underground) {
			line.Build(game);
		} else {
			/* The same tiles on the surface: down one step on each of 13, across, and up again. */
			line.start = TileXY(60, TrainGame::SIZE / 2);
			const uint top = TileX(line.Tile(line.MouthDown()));
			const uint bottom = top + SLOPE;
			const uint rise = bottom + line.plane;
			for (TileIndex tile : Map::Iterate()) {
				const uint x = TileX(tile);
				SetTileHeight(tile, x <= top || x >= rise + SLOPE ? SLOPE : x < bottom ? bottom - x : x <= rise ? 0 : x - rise);
			}
			constexpr DoCommandFlags flags{DoCommandFlag::Execute};
			REQUIRE(Command<Commands::BuildRailDepot>::Do(flags, line.Tile(0), line.railtype, line.down).Succeeded());
			const uint last = line.street * 2 + 2 * SLOPE + line.plane + 1;
			for (uint i = 1; i < last; i++) REQUIRE(Command<Commands::BuildRail>::Do(flags, line.Tile(i), line.railtype, line.GetTrack(), false).Succeeded());
		}

		Train *train = game.BuildTrain(line.Tile(0), ELECTRIC_ENGINE, 12);
		game.Start(train);
		auto at = [&](uint i) {
			return game.RunUntil([&] { return train->track != Track::Depot && TileX(train->tile) >= TileX(line.Tile(i)); });
		};
		const uint clear = 8; // The train is 7 tiles long.
		at(line.MouthDown());
		const uint down = at(line.MouthDown() + SLOPE + clear);
		at(line.MouthDown() + SLOPE + line.plane);
		const uint up = at(line.MouthDown() + 2 * SLOPE + line.plane + clear - 1);
		return std::pair{down, up};
	};

	const auto [down, up] = run(true);
	const auto [surface_down, surface_up] = run(false);
	CAPTURE(down, surface_down, up, surface_up);
	CHECK(std::abs(static_cast<int>(down) - static_cast<int>(surface_down)) * 50 <= static_cast<int>(surface_down));
	CHECK(std::abs(static_cast<int>(up) - static_cast<int>(surface_up)) * 50 <= static_cast<int>(surface_up));
}

TEST_CASE("Add-on trains are told the rail under them, not what stands above", "[underground][train]")
{
	TrainGame game;
	TrainLine line{DiagDirection::SW, 2, RAILTYPE_ELECTRIC};
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0), ELECTRIC_ENGINE);
	game.Start(train);

	auto ask = [&](uint8_t variable, uint32_t parameter) {
		VehicleResolverObject object(train->engine_type, train, VehicleResolverObject::WagonOverride::None);
		bool available = true;
		return object.GetScope()->GetVariable(variable, parameter, available);
	};
	game.RunUntil([&] { return !AnyBelow(train) && train->track != Track::Depot; });
	const uint32_t type = ask(0x4A, 0), compatible = ask(0x63, RAILTYPE_ELECTRIC), flags = ask(0xFE, 0);
	CHECK(type == (0x300U | RAILTYPE_ELECTRIC));
	CHECK(compatible == 0x0F);

	game.RunUntil([&] { return AllBelow(train); });
	CHECK(ask(0x4A, 0) == type);
	CHECK(ask(0x63, RAILTYPE_ELECTRIC) == compatible);
	/* Bits 5 and 6 say whether the part has power. */
	CHECK((ask(0xFE, 0) & 0x60) == (flags & 0x60));
}

TEST_CASE("A train below finds a depot and keeps its service visit", "[underground][train]")
{
	TrainGame game;
	TrainLine line{DiagDirection::SW, 2};
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);

	game.RunUntil([&] { return AllBelow(train); });
	const ClosestDepot depot = train->FindClosestDepot();
	CHECK(depot.found);
	CHECK(depot.location == line.Tile(line.Last()));

	/* Due for service and on its way to a depot: the search from below finds one and must not end the visit. */
	_settings_game.pf.yapf.maximum_go_to_depot_penalty = 100 * 100;
	_settings_game.order.no_servicing_if_no_breakdowns = false;
	game.company->settings.vehicle.servint_trains = 150;
	train->SetServiceInterval(150);
	train->date_of_last_service = TimerGameEconomy::date - 1000;
	train->current_order.MakeGoToDepot(GetDepotIndex(line.Tile(0)), OrderDepotTypeFlag::Service);
	REQUIRE(train->NeedsAutomaticServicing());
	train->OnNewEconomyDay();
	CHECK(train->current_order.IsType(OT_GOTO_DEPOT));
}

TEST_CASE("Trains that crash below leave the rail above alone", "[underground][train]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TrainGame game;
	TrainLine line{down, 2};
	line.plane = 16;
	line.Build(game);

	/* Rail above the whole plane, reserved, as a surface train would hold it. */
	const uint plane = line.MouthDown() + line.height + 1;
	for (uint i = plane; i < plane + line.plane; i++) {
		REQUIRE(Command<Commands::BuildRail>::Do(DoCommandFlag::Execute, line.Tile(i), RAILTYPE_RAIL, line.GetTrack(), false).Succeeded());
		REQUIRE(TryReserveRailTrack(line.Tile(i), line.GetTrack()));
	}

	Train *first = game.BuildTrain(line.Tile(0));
	Train *second = game.BuildTrain(line.Tile(line.Last()));
	const VehicleID ids[] = {first->index, second->index};
	game.ForceStart(first);
	game.ForceStart(second);
	game.RunUntil([&] { return first->vehstatus.Test(VehState::Crashed); });
	CHECK(second->vehstatus.Test(VehState::Crashed));
	CHECK(AnyBelow(first));
	CHECK(AnyBelow(second));
	/* The wrecks go away, a part at a time. */
	game.RunUntil([&] { return Train::GetIfValid(ids[0]) == nullptr && Train::GetIfValid(ids[1]) == nullptr; });
	for (uint i = plane; i < plane + line.plane; i++) {
		CHECK(GetReservedTrackbits(line.Tile(i)) == TrackBits{line.GetTrack()});
	}
}
