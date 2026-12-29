/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_station_train.cpp Trains that stop, load and leave at platforms, underground as on the surface. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_station_util.h"
#include "underground_net_util.h"

#include "../economy_func.h"
#include "../house.h"
#include "../order_cmd.h"
#include "../order_base.h"
#include "../station_func.h"
#include "../town_cmd.h"
#include "../roadveh.h"
#include "../timer/timer_game_tick.h"
#include "../timer/timer_game_economy.h"
#include "../timer/timer_manager.h"
#include "../road_cmd.h"

#include "../safeguards.h"

extern void OnTick_Station();

namespace {

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

/**
 * A straight line from a depot to platforms, which lie at the same tiles on either level: on the surface, or on the
 * plane past a ramp down.
 */
struct StopLine : TrainLine {
	static constexpr uint FIRST = 17; ///< The first platform tile, past the depot, the street, the ramp and three tiles.
	MapLevel level;

	StopLine(TrainGame &game, MapLevel level, DiagDirection down, uint tiles) : TrainLine{down, 4}, level(level)
	{
		this->end = LineEnd::Underground;
		this->plane = FIRST - 14 + tiles + 6;
		if (level == MapLevel::Underground) {
			this->Build(game);
		} else {
			this->BuildAbove(game);
		}
		NewTown(TileXY(20, 20), "Borowice");
	}

	/** The same line with no ramp: rail all the way from the depot. */
	void BuildAbove(TrainGame &game)
	{
		const uint length = this->Last() + 1;
		const uint near = (TrainGame::SIZE - length) / 2;
		const uint from = this->down == DiagDirection::SW || this->down == DiagDirection::SE ? near : TrainGame::SIZE - 1 - near;
		this->start = DiagDirToAxis(this->down) == Axis::X ? TileXY(from, TrainGame::SIZE / 2) : TileXY(TrainGame::SIZE / 2, from);
		game.Flatten(this->height);
		REQUIRE(Command<Commands::BuildRailDepot>::Do(NET_FLAGS, this->Tile(0), this->railtype, this->down).Succeeded());
		for (uint i = 1; i <= this->Last(); i++) BuildNetTrack(MapLevel::Surface, this->Tile(i), this->GetTrack());
	}

	MapLocation Spot(uint i) const { return {this->level, this->Tile(i)}; }

	/** A platform of one track, from the i-th tile past FIRST on. */
	StationID Station(uint tiles, uint i = 0) const
	{
		const TileIndex first = this->Tile(FIRST + i);
		const TileIndex last = this->Tile(FIRST + i + tiles - 1);
		if (this->level == MapLevel::Underground) return Platforms(first, last);
		const CommandCost cost = Command<Commands::BuildRailStation>::Do(STATION_EXECUTE, std::min(first, last), this->railtype,
				DiagDirToAxis(this->down), 1, static_cast<uint8_t>(tiles), STAT_CLASS_DFLT, 0, StationID::Invalid(), true);
		INFO(cost.GetErrorMessage().base());
		REQUIRE(cost.Succeeded());
		return GetStationIndex(first);
	}

	/** How far the train's front stands past the edge of the platform it entered by, in the game's units of a tile. */
	int FrontAt(const Train *train) const
	{
		const Train *front = train->GetMovingFront();
		const TileIndex entry = this->Tile(FIRST);
		switch (this->down) {
			case DiagDirection::SW: return front->x_pos - static_cast<int>(TileX(entry) * TILE_SIZE);
			case DiagDirection::NE: return static_cast<int>(TileX(entry) * TILE_SIZE + TILE_SIZE - 1) - front->x_pos;
			case DiagDirection::SE: return front->y_pos - static_cast<int>(TileY(entry) * TILE_SIZE);
			case DiagDirection::NW: return static_cast<int>(TileY(entry) * TILE_SIZE + TILE_SIZE - 1) - front->y_pos;
			default: NOT_REACHED();
		}
	}
};

Order To(StationID station, OrderStopLocation at = OrderStopLocation::FarEnd, OrderNonStopFlags non_stop = {})
{
	Order order;
	order.MakeGoToStation(station);
	order.SetStopLocation(at);
	order.SetNonStopType(non_stop);
	return order;
}

void Add(const Vehicle *vehicle, Order order)
{
	REQUIRE(Command<Commands::InsertOrder>::Do(NET_FLAGS, vehicle->index, vehicle->GetNumOrders(), order).Succeeded());
}

bool Loading(const Train *train)
{
	return train->current_order.IsType(OT_LOADING);
}

/** A train of so many vehicles with one order, run until it loads. */
Train *TrainLoading(TrainGame &game, const StopLine &line, uint vehicles, const Order &order)
{
	Train *train = game.BuildTrain(line.Tile(0), STEAM_ENGINE, vehicles - 1);
	Add(train, order);
	game.Start(train);
	game.RunUntil([&] { return Loading(train); });
	return train;
}

/** Where a train comes to stand, by its vehicles and the tiles of the platform, for the three places an order names. */
struct StopCase {
	uint vehicles;
	uint tiles;
	std::array<int, 3> front; ///< Near end, middle, far end.
};

constexpr EngineID BUS{116}; ///< MPS Regal Bus, the first bus of the temperate climate.

CargoType Passengers()
{
	return GetCargoTypeByLabel(CT_PASSENGERS);
}

/** Passengers who come to a station's doors and wait there, as those of the houses around it would. */
void Wait(StationID station, uint amount)
{
	const Source town{Station::Get(station)->town->index, SourceType::Town};
	MoveGoodsToStation(Passengers(), amount, town, {Station::Get(station)});
}

/**
 * Houses beside a platform, on the surface above it, so that the station takes passengers as the game finds out for
 * itself. They stand past the row \c y + 2, where a test lays its road.
 */
void Houses(StationID station)
{
	/* What loading the add-ons does for houses. */
	InitializeBuildingCounts();
	HouseSpec *spec = HouseSpec::Get(HouseID{0});
	spec->accepts_cargo[0] = Passengers();
	spec->cargo_acceptance[0] = 8;
	_settings_game.economy.place_houses = PlaceHouses::Allowed;
	Station *st = Station::Get(station);
	const TileIndex first = st->underground_platforms.tile;
	for (uint i = 0; i < 4; i++) {
		REQUIRE(Command<Commands::PlaceHouse>::Do(NET_FLAGS, first + TileDiffXY(i, 3), HouseID{0}, false, false).Succeeded());
	}
	UpdateStationAcceptance(st, false);
	/* The goods were set up after the game's prices, so what a ride pays is worked out once more. */
	RecomputePrices();
	REQUIRE(st->goods[Passengers()].status.Test(GoodsEntry::State::Acceptance));
}

uint Waiting(StationID station)
{
	return Station::Get(station)->goods[Passengers()].TotalCount();
}

uint Carried(const Vehicle *vehicle)
{
	uint carried = 0;
	for (const Vehicle *u = vehicle; u != nullptr; u = u->Next()) carried += u->cargo.StoredCount();
	return carried;
}

/** A bus of the current company, stopped in a road depot, with the orders given. */
RoadVehicle *BuildBus(TrainGame &game, TileIndex depot, std::initializer_list<Order> orders)
{
	Engine *engine = Engine::Get(BUS);
	engine->company_avail.Set(game.company->index);
	/* Loading the add-ons gives each engine its goods, which the test game does only for trains. */
	engine->info.cargo_type = Passengers();
	auto [cost, id, capacity, mail, cargo] = Command<Commands::BuildVehicle>::Do(NET_FLAGS, depot, BUS, false, INVALID_CARGO, ClientID{});
	INFO(cost.GetErrorMessage().base());
	REQUIRE(cost.Succeeded());
	RoadVehicle *bus = RoadVehicle::Get(id);
	for (const Order &order : orders) Add(bus, order);
	REQUIRE(Command<Commands::StartStopVehicle>::Do(NET_FLAGS, id, false).Succeeded());
	return bus;
}

/** A road depot at the first tile and road from it along x to the tile before the last one given. */
void LayRoad(TileIndex depot, uint tiles)
{
	REQUIRE(Command<Commands::BuildRoadDepot>::Do(NET_FLAGS, depot, ROADTYPE_ROAD, DiagDirection::SW).Succeeded());
	for (uint i = 1; i <= tiles; i++) {
		REQUIRE(Command<Commands::BuildRoad>::Do(NET_FLAGS, depot + TileDiffXY(i, 0), ROAD_X, ROADTYPE_ROAD, {}, TownID::Invalid()).Succeeded());
	}
}

} // namespace

TEST_CASE("A train stops at the place its order names", "[underground][station-train]")
{
	/* Each vehicle is 8 units long and a tile 16; the front stands half a vehicle behind the place. */
	const StopCase stop = GENERATE(values<StopCase>({
			{1, 1, {4, 8, 12}},
			{1, 2, {4, 16, 28}},
			{1, 5, {4, 40, 76}},
			{3, 1, {12, 12, 12}},
			{3, 2, {20, 24, 28}},
			{3, 5, {20, 48, 76}},
			{4, 2, {28, 28, 28}},
			{7, 2, {28, 28, 28}},
			{7, 5, {52, 64, 76}},
			{7, 7, {52, 80, 108}},
	}));
	const MapLevel level = GENERATE(MapLevel::Surface, MapLevel::Underground);
	const auto at = GENERATE(OrderStopLocation::NearEnd, OrderStopLocation::Middle, OrderStopLocation::FarEnd);
	/* One case in each direction is enough; the others run one way. */
	const DiagDirection down = stop.vehicles == 3 && stop.tiles == 5 ? GENERATE(from_range(DIRECTIONS)) : DiagDirection::SW;
	CAPTURE(stop.vehicles, stop.tiles, to_underlying(level), to_underlying(at), to_underlying(down));
	TrainGame game;
	StopLine line{game, level, down, stop.tiles};
	const StationID station = line.Station(stop.tiles);
	Train *train = TrainLoading(game, line, stop.vehicles, To(station, at));

	CHECK(line.FrontAt(train) == stop.front[to_underlying(at)]);
	CHECK(train->GetMovingFront()->level == level);
	CHECK(train->cur_speed == 0);
	CHECK(train->last_station_visited == station);
	CHECK(Station::Get(station)->had_vehicle_of_type.Test(StationVehicleType::Train));
	CHECK(Station::Get(station)->loading_vehicles.front() == train);

	/* It stands while it loads and then goes on past the platform. */
	const int stood = line.FrontAt(train);
	game.RunUntil([&] { return !Loading(train); }, [&] { if (Loading(train)) CHECK(line.FrontAt(train) == stood); });
	game.RunUntil([&] { return line.FrontAt(train) > static_cast<int>(stop.tiles * TILE_SIZE) + 8; });
}

TEST_CASE("A train that will stop brakes into a platform underground as above", "[underground][station-train]")
{
	const MapLevel level = GENERATE(MapLevel::Surface, MapLevel::Underground);
	const bool stops = GENERATE(true, false);
	CAPTURE(to_underlying(level), stops);
	TrainGame game;
	_settings_game.vehicle.train_acceleration_model = AccelerationModel::Realistic;
	StopLine line{game, level, DiagDirection::SW, 5};
	const StationID station = line.Station(5);
	Train *train = game.BuildTrain(line.Tile(0));
	Add(train, To(station, OrderStopLocation::FarEnd, stops ? OrderNonStopFlags{} : OrderNonStopFlags{OrderNonStopFlag::GoVia}));
	game.Start(train);
	game.RunUntil([&] { return line.FrontAt(train) == 4 * TILE_SIZE; });
	train->cur_speed = 20;

	/* On the last tile before its stop a train is held to 25, the steam engine otherwise to its own speed. */
	CHECK(train->GetCurrentMaxSpeed() == (stops ? 25 : train->gcache.cached_max_track_speed));
}

TEST_CASE("A train about to stop at a platform underground looks no further", "[underground][station-train]")
{
	const MapLevel level = GENERATE(MapLevel::Surface, MapLevel::Underground);
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(level), to_underlying(down));
	TrainGame game;
	StopLine line{game, level, down, 4};
	const StationID station = line.Station(4);
	/* A signal right past the platform, so a path ends on it. */
	LayNetSignal(level, line.Tile(StopLine::FIRST + 4), DiagDirToDiagTrackdir(down), SignalType::PathOneWay);
	Train *train = TrainLoading(game, line, 3, To(station));

	CHECK_FALSE(GetReservedTrackbits(line.Spot(StopLine::FIRST + 5)).Any());
	CHECK(FollowTrainReservation(train).GetLocation() == line.Spot(StopLine::FIRST + 3));
}

TEST_CASE("A train goes on to its next order as it passes a platform underground it goes via", "[underground][station-train]")
{
	const MapLevel level = GENERATE(MapLevel::Surface, MapLevel::Underground);
	CAPTURE(to_underlying(level));
	TrainGame game;
	StopLine line{game, level, DiagDirection::SW, 8};
	const StationID via = line.Station(2);
	const StationID next = line.Station(2, 5);
	Train *train = game.BuildTrain(line.Tile(0));
	Add(train, To(via, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop, OrderNonStopFlag::GoVia}));
	Add(train, To(next, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop}));
	game.Start(train);
	game.RunUntil([&] { return Loading(train); });

	CHECK(train->last_station_visited == next);
	CHECK(Station::Get(via)->loading_vehicles.empty());
	CHECK_FALSE(Station::Get(via)->had_vehicle_of_type.Test(StationVehicleType::Train));
}

TEST_CASE("A train too fast to be seen on a short platform underground still goes on to its next order", "[underground][station-train]")
{
	const MapLevel level = GENERATE(MapLevel::Surface, MapLevel::Underground);
	CAPTURE(to_underlying(level));
	TrainGame game;
	_settings_game.vehicle.train_acceleration_model = AccelerationModel::Original;
	StopLine line{game, level, DiagDirection::SW, 8};
	const StationID via = line.Station(1);
	const StationID next = line.Station(2, 5);
	Train *train = game.BuildTrain(line.Tile(0));
	Add(train, To(via, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop, OrderNonStopFlag::GoVia}));
	Add(train, To(next, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop}));
	game.Start(train);
	game.RunUntil([&] { return line.FrontAt(train) == -4; });
	/* Faster than any engine, so that one tick takes the front over the whole tile. */
	train->gcache.cached_max_track_speed = train->tcache.cached_max_curve_speed = UINT16_MAX;
	train->cur_speed = 6000;
	CallVehicleTicks();

	REQUIRE(line.FrontAt(train) >= static_cast<int>(TILE_SIZE));
	CHECK(train->current_order.GetDestination() == next);
}

TEST_CASE("A train reversed on its way into a platform underground slows for its stop as above", "[underground][station-train]")
{
	const MapLevel level = GENERATE(MapLevel::Surface, MapLevel::Underground);
	CAPTURE(to_underlying(level));
	TrainGame game;
	_settings_game.vehicle.train_acceleration_model = AccelerationModel::Original;
	StopLine line{game, level, DiagDirection::SW, 5};
	const StationID station = line.Station(5);
	Train *train = game.BuildTrain(line.Tile(0));
	Add(train, To(station));
	game.Start(train);
	game.RunUntil([&] { return line.FrontAt(train) == 28; });
	for (Train *u = train; u != nullptr; u = u->Next()) u->vehstatus.Reset(VehState::TrainSlowing);
	REQUIRE(Command<Commands::ReverseTrainDirection>::Do(NET_FLAGS, train->index, false).Succeeded());

	/* What was its end is in the last tile of its new way now, short of the stop there. */
	CHECK(train->GetMovingFront()->vehstatus.Test(VehState::TrainSlowing));
}

TEST_CASE("A train stops on its way at a platform underground unless it goes non-stop", "[underground][station-train]")
{
	const MapLevel level = GENERATE(MapLevel::Surface, MapLevel::Underground);
	const bool non_stop = GENERATE(false, true);
	CAPTURE(to_underlying(level), non_stop);
	TrainGame game;
	StopLine line{game, level, DiagDirection::SW, 12};
	const StationID between = line.Station(4);
	const StationID end = line.Station(2, 8);
	Train *train = TrainLoading(game, line, 3, To(end, OrderStopLocation::FarEnd, non_stop ? OrderNonStopFlags{OrderNonStopFlag::NonStop} : OrderNonStopFlags{}));

	if (non_stop) {
		CHECK(train->last_station_visited == end);
		CHECK_FALSE(Station::Get(between)->had_vehicle_of_type.Test(StationVehicleType::Train));
	} else {
		/* In the middle, as where no order names a place. */
		CHECK(train->last_station_visited == between);
		CHECK(line.FrontAt(train) == 64 - (64 - 24) / 2 - 4);
	}
}

TEST_CASE("A train reversed while it loads underground stays if it stays at the platform", "[underground][station-train]")
{
	const MapLevel level = GENERATE(MapLevel::Surface, MapLevel::Underground);
	const uint tiles = GENERATE(5u, 1u);
	CAPTURE(to_underlying(level), tiles);
	TrainGame game;
	StopLine line{game, level, DiagDirection::SW, tiles};
	const StationID station = line.Station(tiles);
	Train *train = TrainLoading(game, line, 5, To(station));
	REQUIRE(Command<Commands::ReverseTrainDirection>::Do(NET_FLAGS, train->index, false).Succeeded());

	/* The longer train has its far end off the platform of one tile, and leaves. */
	CHECK(Loading(train) == (tiles == 5));
	CHECK(Station::Get(station)->loading_vehicles.empty() == (tiles != 5));
}

TEST_CASE("A long train at a short platform underground waits longer to load, as above", "[underground][station-train]")
{
	const MapLevel level = GENERATE(MapLevel::Surface, MapLevel::Underground);
	CAPTURE(to_underlying(level));
	TrainGame game;
	_settings_game.order.station_length_loading_penalty = true;
	StopLine line{game, level, DiagDirection::SW, 2};
	const StationID station = line.Station(2);
	Train *train = TrainLoading(game, line, 7, To(station));
	CallVehicleTicks();

	/* 24 units over a platform of 32: the 20 ticks of an empty stop, doubled, and an eighth of that for each unit. */
	CHECK(train->load_unload_ticks == 40 + 24 * 40 / 8);
}

TEST_CASE("A train below asks no station graphics of the tiles over it", "[underground][station-train]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));
	TrainGame game;
	StopLine line{game, MapLevel::Underground, down, 3};
	const StationID station = line.Station(3);
	/* As a station has them that has a part above with add-on graphics; the tiles over the platform have none. */
	Station *st = Station::Get(station);
	st->cached_anim_triggers = StationAnimationTriggers{}.Set();
	st->cached_cargo_triggers = CargoTypes{Passengers()};
	/* Someone boards, so the train is told of loading too. */
	_settings_game.order.selectgoods = false;
	Wait(station, 20);
	Train *train = TrainLoading(game, line, 3, To(station));
	game.RunUntil([&] { return !Loading(train); });
	CHECK(Carried(train) > 0);
}

TEST_CASE("Trains longer than their platform take three tracks underground", "[underground][station-train]")
{
	TrainGame game;
	game.Flatten(0);
	NewTown(TileXY(20, 20), "Borowice");
	auto T = [](uint x, uint y = 60) { return TileXY(x, y); };
	LayDepot(T(50), DiagDirection::SW);
	LayPath(MapLevel::Surface, {T(50), T(53)});
	LayNetSignal(MapLevel::Surface, T(52), DiagDirToDiagTrackdir(DiagDirection::SW), SignalType::PathOneWay);
	LayMouth(T(53), DiagDirection::SW);
	LayPath(MapLevel::Underground, {T(53), T(62)});
	BuildNetTrack(MapLevel::Underground, T(55), TrackBetween(DiagDirection::NE, DiagDirection::SE));
	LayPath(MapLevel::Underground, {T(55), T(55, 61), T(62, 61)});
	BuildNetTrack(MapLevel::Underground, T(55, 61), TrackBetween(DiagDirection::NW, DiagDirection::SE));
	LayPath(MapLevel::Underground, {T(55, 61), T(55, 62), T(62, 62)});
	REQUIRE(Command<Commands::BuildUndergroundRailStation>::Do(NET_FLAGS, T(60), RAILTYPE_RAIL, Axis::X, 3, 2, StationID::Invalid(), false).Succeeded());
	const StationID station = GetRailStationAt({MapLevel::Underground, T(60)});
	UpdateSignalsInBuffer();

	std::set<uint> rows;
	std::vector<Train *> trains;
	for (uint i = 0; i < 3; i++) {
		Train *train = game.BuildTrain(T(50), STEAM_ENGINE, 6);
		Add(train, To(station));
		game.Start(train);
		game.RunUntil([&] { return Loading(train); }, [&] {
			for (const Train *other : trains) REQUIRE_FALSE(other->vehstatus.Test(VehState::Crashed));
		});
		train->vehstatus.Set(VehState::Stopped);
		trains.push_back(train);
		const Train *front = train->GetMovingFront();
		CHECK(front->level == MapLevel::Underground);
		/* The far end of the platform, its tiles 60 and 61. */
		CHECK(front->x_pos == static_cast<int>(60 * TILE_SIZE) + 28);
		rows.insert(TileY(front->tile));
	}
	CHECK(rows == std::set<uint>{60, 61, 62});
}

TEST_CASE("A train serving two stations underground earns money over a year", "[underground][station-train]")
{
	TrainGame game;
	_settings_game.order.selectgoods = false;
	StopLine line{game, MapLevel::Underground, DiagDirection::SW, 44};
	const StationID west = line.Station(4);
	const StationID east = line.Station(4, 40);
	Houses(west);
	Houses(east);
	Train *train = game.BuildTrain(line.Tile(0));
	Add(train, To(west, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop}));
	Add(train, To(east, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop}));
	game.Start(train);

	const Money before = game.company->money;
	Money revenue = 0;
	std::map<StationID, uint> calls;
	bool was_loading = false;
	for (uint tick = 0; tick < 365 * Ticks::DAY_TICKS; tick++) {
		if (tick % Ticks::DAY_TICKS == 0) {
			Wait(west, 20);
			Wait(east, 20);
		}
		TimerManager<TimerGameEconomy>::Elapsed({});
		TimerManager<TimerGameTick>::Elapsed(1);
		OnTick_Station();
		CallVehicleTicks();
		REQUIRE_FALSE(train->vehstatus.Test(VehState::Crashed));
		if (Loading(train) && !was_loading) {
			calls[train->last_station_visited]++;
			REQUIRE(train->GetMovingFront()->level == MapLevel::Underground);
			REQUIRE(GetRailStationAt(train->GetMovingFront()->GetLocation()) == train->last_station_visited);
		}
		was_loading = Loading(train);
	}
	for (const Expenses &year : game.company->yearly_expenses) revenue -= year[ExpensesType::TrainRevenue];
	CargoArray delivered = game.company->cur_economy.delivered_cargo;
	for (const auto &economy : std::span(game.company->old_economy).first(game.company->num_valid_stat_ent)) delivered[Passengers()] += economy.delivered_cargo[Passengers()];

	CAPTURE(calls[west], calls[east], delivered[Passengers()], revenue);
	CHECK(calls[west] >= 5);
	CHECK(calls[east] >= 5);
	CHECK(delivered[Passengers()] >= 100);
	CHECK(revenue > 0);
	CHECK(game.company->money > before);
	CHECK(train->GetNumOrders() == 2);
}

TEST_CASE("A company is bought or goes bankrupt while its train loads underground", "[underground][station-train]")
{
	TrainGame game;
	_settings_game.order.selectgoods = false;
	StopLine line{game, MapLevel::Underground, DiagDirection::SW, 24};
	const StationID west = line.Station(4);
	const StationID east = line.Station(4, 20);
	Wait(west, 20);
	const CompanyID seller = game.company->index;
	REQUIRE(Company::CanAllocateItem());
	Company *buyer = Company::Create();
	buyer->avail_railtypes = game.company->avail_railtypes;
	Order full = To(west, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop});
	full.SetLoadType(OrderLoadType::FullLoadAny);
	Train *train = TrainLoading(game, line, 3, full);
	Add(train, To(east, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop}));
	game.RunUntil([&] { return Carried(train) > 0; });
	REQUIRE(Loading(train));
	const MapLocation platform{MapLevel::Underground, train->GetMovingFront()->tile};

	SECTION("bought: it goes on loading for its new company, and serves both stations") {
		ChangeOwnershipOfCompanyItems(seller, buyer->index);
		_current_company = buyer->index;
		UpdateSignalsInBuffer();
		CHECK(train->owner == buyer->index);
		CHECK(Loading(train));
		CHECK(Station::Get(west)->loading_vehicles.size() == 1);
		CHECK(HasWholePlatformReservationAt(platform));
		const uint aboard = Carried(train);
		Wait(west, 200);
		game.RunUntil([&] { return !Loading(train); });
		CHECK(Carried(train) > aboard);
		game.RunUntil([&] { return Loading(train) && train->last_station_visited == east; });
		CHECK(train->GetMovingFront()->level == MapLevel::Underground);
		CHECK_FALSE(HasWholePlatformReservationAt(platform));
		CHECK(Station::Get(west)->loading_vehicles.empty());
		CHECK(game.company->infrastructure.station == 0);
		CHECK(buyer->infrastructure.station == 8);
	}
	SECTION("bankrupt: the train, the platforms and what it held are gone") {
		AutoRestoreBackup other_player{_local_company, COMPANY_SPECTATOR};
		ChangeOwnershipOfCompanyItems(seller, INVALID_OWNER);
		UpdateSignalsInBuffer();
		CHECK(Train::Iterate().begin() == Train::Iterate().end());
		CHECK(GetUndergroundPieces().empty());
		for (StationID station : {west, east}) {
			CHECK(Station::Get(station)->loading_vehicles.empty());
			CHECK(Station::Get(station)->facilities.None());
			CHECK(Station::Get(station)->underground_platforms.IsEmpty());
		}
		CHECK(game.company->infrastructure.station == 0);
	}
}

TEST_CASE("Passengers change from a bus above to the train underground at one station", "[underground][station-train]")
{
	TrainGame game;
	_settings_game.order.selectgoods = false;
	StopLine line{game, MapLevel::Underground, DiagDirection::SW, 24};
	const StationID hub = line.Station(4);
	const StationID far = line.Station(4, 20);
	const uint x = TileX(line.Tile(StopLine::FIRST));
	const uint y = TileY(line.Tile(StopLine::FIRST));
	/* The same station has a platform on the surface beside the one below, and a bus stop. */
	REQUIRE(BuildSurfaceRail(x, y + 1, 2, hub)->index == hub);
	LayRoad(TileXY(x - 6, y + 2), 8);
	REQUIRE(BuildBusStop(x + 1, y + 2, hub, STATION_EXECUTE, false).Succeeded());
	REQUIRE(BuildBusStop(x - 4, y + 2, StationID::Invalid()).Succeeded());
	const StationID outer = GetStationIndex(TileXY(x - 4, y + 2));
	REQUIRE(outer != hub);
	REQUIRE(Station::Get(hub)->GetPartLevels() == MapLevels{MapLevel::Surface, MapLevel::Underground});
	Houses(far);
	Wait(outer, 20);
	const uint sent = Waiting(outer);
	REQUIRE(sent > 0);
	REQUIRE(sent <= 31); // All fit in the bus.

	Order transfer = To(hub, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop});
	transfer.SetUnloadType(OrderUnloadType::Transfer);
	transfer.SetLoadType(OrderLoadType::NoLoad);
	Order board = To(outer, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop});
	BuildBus(game, TileXY(x - 6, y + 2), {board, transfer});
	game.RunUntil([&] { return Waiting(hub) == sent; });

	Train *train = game.BuildTrain(line.Tile(0));
	Add(train, To(hub, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop}));
	Add(train, To(far, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop}));
	game.Start(train);
	game.RunUntil([&] { return train->last_station_visited == hub && !Loading(train) && Carried(train) > 0; });
	CHECK(Waiting(hub) == 0);
	CHECK(Carried(train) == sent);

	game.RunUntil([&] { return train->last_station_visited == far && !Loading(train) && Carried(train) == 0; });
	CHECK(game.company->cur_economy.delivered_cargo[Passengers()] == sent);
	CHECK(game.company->yearly_expenses[0][ExpensesType::TrainRevenue] < 0);
}

TEST_CASE("Trains of one level never stop at a station of the other one above or below them", "[underground][station-train]")
{
	TrainGame game;
	StopLine line{game, MapLevel::Underground, DiagDirection::SW, 24};
	const StationID under = line.Station(4);
	const StationID under_end = line.Station(4, 20);
	/* A line on the surface right over the one below, from its own depot, with a station over each platform. */
	REQUIRE(Command<Commands::BuildRailDepot>::Do(NET_FLAGS, line.Tile(11), RAILTYPE_RAIL, line.down).Succeeded());
	for (uint i = 12; i <= line.Last(); i++) BuildNetTrack(MapLevel::Surface, line.Tile(i), line.GetTrack());
	auto above = [&](uint i) {
		REQUIRE(Command<Commands::BuildRailStation>::Do(STATION_EXECUTE, line.Tile(StopLine::FIRST + i), RAILTYPE_RAIL, Axis::X, 1, 4,
				STAT_CLASS_DFLT, 0, StationID::Invalid(), true).Succeeded());
		return GetStationIndex(line.Tile(StopLine::FIRST + i));
	};
	const StationID over = above(0);
	const StationID over_end = above(20);
	REQUIRE(std::set<StationID>{under, under_end, over, over_end}.size() == 4);

	/* Each train stops wherever it passes a station of its level, so a call at the other level would show. */
	Train *below = game.BuildTrain(line.Tile(0));
	Add(below, To(under_end));
	Train *high = game.BuildTrain(line.Tile(11));
	Add(high, To(over_end));
	game.Start(below);
	game.Start(high);
	std::set<StationID> called_below, called_above;
	for (uint tick = 0; tick < 6000; tick++) {
		CallVehicleTicks();
		if (Loading(below)) called_below.insert(below->last_station_visited);
		if (Loading(high)) called_above.insert(high->last_station_visited);
	}
	CHECK(called_below == std::set<StationID>{under, under_end});
	CHECK(called_above == std::set<StationID>{over, over_end});
}

TEST_CASE("A bus above a platform underground loads nothing from the station below", "[underground][station-train]")
{
	TrainGame game;
	_settings_game.order.selectgoods = false;
	StopLine line{game, MapLevel::Underground, DiagDirection::SW, 4};
	const StationID under = line.Station(4);
	const uint x = TileX(line.Tile(StopLine::FIRST));
	const uint y = TileY(line.Tile(StopLine::FIRST));
	LayRoad(TileXY(x - 3, y), 7);
	REQUIRE(BuildBusStop(x + 1, y, StationID::Invalid()).Succeeded());
	const StationID stop = GetStationIndex(TileXY(x + 1, y));
	REQUIRE(stop != under);
	Wait(under, 20);
	const uint waiting = Waiting(under);
	REQUIRE(waiting > 0);

	RoadVehicle *bus = BuildBus(game, TileXY(x - 3, y), {To(stop, OrderStopLocation::FarEnd, {OrderNonStopFlag::NonStop})});
	game.RunUntil([&] { return bus->current_order.IsType(OT_LOADING); });
	CHECK(bus->last_station_visited == stop);
	game.RunUntil([&] { return !bus->current_order.IsType(OT_LOADING); });
	CHECK(Carried(bus) == 0);
	CHECK(Waiting(under) == waiting);
}
