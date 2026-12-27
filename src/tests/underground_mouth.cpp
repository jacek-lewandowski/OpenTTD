/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_mouth.cpp The mouth of a ramp is a tile of its own, which surface actions meet as an occupied one. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../bridge.h"
#include "../bridge_map.h"
#include "../landscape_cmd.h"
#include "../newgrf_airport.h"
#include "../newgrf_object.h"
#include "../newgrf_roadstop.h"
#include "../newgrf_station.h"
#include "../newgrf_commons.h"
#include "../rail_cmd.h"
#include "../road_cmd.h"
#include "../signal_func.h"
#include "../smallmap_gui.h"
#include "../station_cmd.h"
#include "../terraform_cmd.h"
#include "../tile_cmd.h"
#include "../tree_cmd.h"
#include "../tunnelbridge_cmd.h"
#include "../underground/underground_cmd.h"
#include "../water_cmd.h"
#include "../water_map.h"
#include "../waypoint_cmd.h"
#include "../table/strings.h"
#include "underground_ramp_util.h"
#include "../safeguards.h"

extern RoadTypeInfo _roadtypes[ROADTYPE_END];

namespace {

constexpr auto Execute = DoCommandFlag::Execute;

struct MouthFixture : UndergroundFixture {
	TestRamp ramp = MakeTestRamp(DiagDirection::SW, 0);
	AutoRestoreBackup<uint8_t> limit{_settings_game.construction.map_height_limit, 60};

	MouthFixture()
	{
		ShapeHill(this->ramp);
		REQUIRE(BuildTestRamp(this->ramp).Succeeded());
		Company::Get(_current_company)->avail_roadtypes = RoadTypes{ROADTYPE_ROAD};
	}
};

/** What stations, airports and objects need before they can be built, and building on slopes as players have it. */
struct BuildingFixture : UndergroundFixture {
	AutoRestoreBackup<bool> slopes{_settings_game.construction.build_on_slopes, true};
	AutoRestoreBackup<uint8_t> spread{_settings_game.station.station_spread, 12};
	AutoRestoreBackup<uint8_t> limit{_settings_game.construction.map_height_limit, 60};

	BuildingFixture()
	{
		StationClass::Reset();
		RoadStopClass::Reset();
		AirportClass::Reset();
		AirportSpec::ResetAirports();
		ObjectClass::Reset();
		ResetObjects();
		Company::Get(_current_company)->avail_roadtypes = RoadTypes{ROADTYPE_ROAD};
	}
};

} // namespace

TEST_CASE("The mouth holds only the way down and the snow", "[underground][mouth]")
{
	UndergroundFixture fixture;
	const DiagDirection down = GENERATE(DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW);
	const TestRamp ramp = MakeTestRamp(down, 2);
	ShapeHill(ramp);
	REQUIRE(BuildTestRamp(ramp).Succeeded());

	Tile tile{ramp.mouth};
	CHECK(static_cast<TileType>(GB(tile.type(), 4, 4)) == TileType::RampMouth);
	CHECK(to_underlying(TileType::RampMouth) == 11);
	CHECK(tile.m1() == OWNER_NONE.base());
	CHECK(tile.m2() == 0);
	CHECK(tile.m3() == 0);
	CHECK(tile.m4() == 0);
	CHECK(tile.m5() == to_underlying(down));
	CHECK(tile.m6() == 0);
	CHECK(tile.m7() == 0);
	CHECK(tile.m8() == 0);
}

TEST_CASE("A mouth gets snow as a tunnel mouth does, and add-ons hear of it", "[underground][mouth]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 3);
	ShapeHill(ramp);
	REQUIRE(BuildTestRamp(ramp).Succeeded());
	AutoRestoreBackup<LandscapeType> landscape(_settings_game.game_creation.landscape, LandscapeType::Arctic);
	AutoRestoreBackup<uint8_t> line(_settings_game.game_creation.snow_line_height, 5);
	auto loop = [&]() { _tile_type_procs[TileType::RampMouth]->tile_loop_proc(ramp.mouth); };

	loop();
	CHECK_FALSE(HasRampMouthSnowOrDesert(ramp.mouth));
	CHECK(GetTerrainType(ramp.mouth) == 0);

	_settings_game.game_creation.snow_line_height = 1;
	loop();
	CHECK(HasRampMouthSnowOrDesert(ramp.mouth));
	CHECK(GetTerrainType(ramp.mouth) == 4);

	_settings_game.game_creation.snow_line_height = 5;
	loop();
	CHECK_FALSE(HasRampMouthSnowOrDesert(ramp.mouth));
}

TEST_CASE("Surface actions refuse a mouth and leave it as it is", "[underground][mouth]")
{
	MouthFixture fixture;
	const TileIndex mouth = fixture.ramp.mouth;
	const auto before = MapArrays();
	const auto pieces = GetUndergroundPieces();
	const Money money = Company::Get(_current_company)->money;
	auto check = [&](CommandCost result) {
		CHECK(result.Failed());
		CAPTURE(result.GetErrorMessage().base(), STR_ERROR_MUST_REMOVE_RAMP_FIRST.base());
		CHECK(result.GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
		CAPTURE(result.GetErrorMessage().base(), STR_ERROR_MUST_REMOVE_RAMP_FIRST.base());
	};

	SECTION("raising a corner") {
		check(std::get<0>(Command<Commands::TerraformLand>::Do(Execute, mouth, SLOPE_N, true)));
	}
	SECTION("lowering a corner") {
		check(std::get<0>(Command<Commands::TerraformLand>::Do(Execute, mouth + TileDiffXY(1, 0), SLOPE_N, false)));
	}
	SECTION("building track") {
		check(Command<Commands::BuildRail>::Do(DoCommandFlags{Execute, DoCommandFlag::Auto}, mouth, RAILTYPE_RAIL, Track::X, false));
	}
	SECTION("building road") {
		check(Command<Commands::BuildRoad>::Do(DoCommandFlags{Execute, DoCommandFlag::Auto}, mouth, ROAD_X, ROADTYPE_ROAD, DisallowedRoadDirections{}, TownID::Invalid()));
	}
	SECTION("planting") {
		check(Command<Commands::PlantTree>::Do(DoCommandFlags{Execute, DoCommandFlag::Auto}, mouth, mouth, UINT8_MAX, false));
	}
	SECTION("a tunnel starting on it") {
		/* The mouth's slope is one a tunnel could start on. */
		check(Command<Commands::BuildTunnel>::Do(DoCommandFlags{Execute, DoCommandFlag::Auto}, mouth, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE));
	}
	SECTION("building a depot") {
		/* The depot asks for its slope first, so it may answer as it does on any slope. */
		CHECK(Command<Commands::BuildRailDepot>::Do(DoCommandFlags{Execute, DoCommandFlag::Auto}, mouth, RAILTYPE_RAIL, DiagDirection::NE).Failed());
	}
	SECTION("bulldozing with Auto") {
		check(Command<Commands::LandscapeClear>::Do(DoCommandFlags{Execute, DoCommandFlag::Auto}, mouth));
	}
	CHECK(MapArrays() == before);
	CHECK(GetUndergroundPieces() == pieces);
	CHECK(Company::Get(_current_company)->money == money);
}

TEST_CASE("Stations, stops, waypoints, depots, canals and locks refuse a mouth whichever way it faces", "[underground][mouth]")
{
	BuildingFixture fixture;
	const DiagDirection down = GENERATE(DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW);
	const TestRamp ramp = MakeTestRamp(down, 2);
	ShapeHill(ramp);
	REQUIRE(BuildTestRamp(ramp).Succeeded());
	const TileIndex mouth = ramp.mouth;
	const auto before = MapArrays();
	const auto pieces = GetUndergroundPieces();
	const Money money = Company::Get(_current_company)->money;
	constexpr DoCommandFlags flags{Execute, DoCommandFlag::Auto};
	int asked = 0;
	auto check = [&](CommandCost result) {
		CHECK(result.Failed());
		CAPTURE(result.GetErrorMessage().base(), ++asked);
		CHECK(result.GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	};

	for (Axis axis : {Axis::X, Axis::Y}) {
		CAPTURE(axis);
		check(Command<Commands::BuildRailStation>::Do(flags, mouth, RAILTYPE_RAIL, axis, 1, 1, STAT_CLASS_DFLT, 0, NEW_STATION, false));
		check(Command<Commands::BuildShipDepot>::Do(flags, mouth, axis));
		check(Command<Commands::BuildShipDepot>::Do(flags, mouth - TileOffsByAxis(axis), axis));
	}
	for (DiagDirection dir : EnumRange(DiagDirection::End)) {
		CAPTURE(dir);
		check(Command<Commands::BuildRailDepot>::Do(flags, mouth, RAILTYPE_RAIL, dir));
		check(Command<Commands::BuildRoadDepot>::Do(flags, mouth, ROADTYPE_ROAD, dir));
		for (RoadStopType type : {RoadStopType::Bus, RoadStopType::Truck}) {
			check(Command<Commands::BuildRoadStop>::Do(flags, mouth, 1, 1, type, false, dir, ROADTYPE_ROAD, ROADSTOP_CLASS_DFLT, 0, NEW_STATION, false));
			check(Command<Commands::BuildRoadStop>::Do(flags, mouth, 1, 1, type, true, dir, ROADTYPE_ROAD, ROADSTOP_CLASS_DFLT, 0, NEW_STATION, false));
		}
	}
	check(Command<Commands::BuildAirport>::Do(flags, mouth, AT_SMALL, 0, NEW_STATION, false));
	check(Command<Commands::BuildCanal>::Do(flags, mouth, mouth, WaterClass::Canal, false));
	/* A lock takes its direction from the slope, which the mouth has. */
	check(Command<Commands::BuildLock>::Do(flags, mouth));
	for (Axis axis : {Axis::X, Axis::Y}) {
		CAPTURE(axis);
		check(Command<Commands::BuildRailWaypoint>::Do(flags, mouth, axis, 1, 1, STAT_CLASS_WAYP, 0, NEW_STATION, false));
		check(Command<Commands::BuildRoadWaypoint>::Do(flags, mouth, axis, 1, 1, ROADSTOP_CLASS_WAYP, 0, NEW_STATION, false));
	}

	CHECK(MapArrays() == before);
	CHECK(GetUndergroundPieces() == pieces);
	CHECK(Company::Get(_current_company)->money == money);
}

TEST_CASE("A tunnel mouth and a plain slope answer stations and depots as before", "[underground][mouth]")
{
	BuildingFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 2);
	ShapeHill(ramp);
	AutoRestoreBackup<uint16_t> length(_settings_game.construction.max_tunnel_length, 64);
	const bool tunnel = GENERATE(false, true);
	CAPTURE(tunnel);
	if (tunnel) {
		/* The far end of the hill slopes back down, so that a tunnel comes out there. */
		RaiseEdge(ramp.Tile(4), DiagDirection::NE, 3);
		for (uint i = 1; i < 4; i++) {
			RaiseEdge(ramp.Tile(i), DiagDirection::NE, 3);
			RaiseEdge(ramp.Tile(i), DiagDirection::SW, 3);
		}
		const CommandCost built = Command<Commands::BuildTunnel>::Do(DoCommandFlags{Execute, DoCommandFlag::Auto}, ramp.mouth, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE);
		CAPTURE(built.GetErrorMessage().base());
		REQUIRE(built.Succeeded());
		/* A posted command empties the signal buffer itself; left full it would be read on the next test's map. */
		UpdateSignalsInBuffer();
	}
	constexpr DoCommandFlags flags{Execute, DoCommandFlag::Auto};
	/* The slope faces along X, so a station along X and a depot facing NE are refused for the slope; a tunnel
	 * mouth has its own answer, which is never the ramp's. */
	const auto station = Command<Commands::BuildRailStation>::Do(flags, ramp.mouth, RAILTYPE_RAIL, Axis::X, 1, 1, STAT_CLASS_DFLT, 0, NEW_STATION, false);
	const auto depot = Command<Commands::BuildRailDepot>::Do(flags, ramp.mouth, RAILTYPE_RAIL, DiagDirection::NE);
	CHECK(station.Failed());
	CHECK(depot.Failed());
	CHECK(station.GetErrorMessage() != STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	CHECK(depot.GetErrorMessage() != STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	if (!tunnel) {
		CHECK(station.GetErrorMessage() == STR_ERROR_FLAT_LAND_REQUIRED);
		CHECK(depot.GetErrorMessage() == STR_ERROR_LAND_SLOPED_IN_WRONG_DIRECTION);
	}
}

TEST_CASE("Water beside a mouth stops there", "[underground][mouth]")
{
	MouthFixture fixture;
	const TileIndex mouth = fixture.ramp.mouth;
	/* The sea on the low side of the mouth and beside it, both at the mouth's lower height. */
	const std::array<TileIndex, 3> sea{mouth + TileDiffXY(-1, 0), mouth + TileDiffXY(0, 1), mouth + TileDiffXY(0, -1)};
	for (TileIndex tile : sea) MakeSea(tile);
	const auto before = MapArrays()[mouth.base()];
	for (int i = 0; i < 4; i++) {
		for (TileIndex tile : sea) _tile_type_procs[TileType::Water]->tile_loop_proc(tile);
	}
	CHECK(MapArrays()[mouth.base()] == before);
}

TEST_CASE("A bridge may pass over a mouth, and nothing of the surface runs through it", "[underground][mouth]")
{
	MouthFixture fixture;
	const TileIndex mouth = fixture.ramp.mouth;
	const TileTypeProcs *procs = _tile_type_procs[TileType::RampMouth];

	CHECK(procs->check_build_above_proc(mouth, Execute, Axis::X, 1).Succeeded());
	CHECK(procs->check_build_above_proc(mouth, Execute, Axis::Y, 1).Succeeded());
	/* A mouth is the end of the line for a search of the surface alone. */
	CHECK(GetTileTrackStatus(mouth, TransportType::Rail, RoadTramType::Road).trackdirs.None());
	CHECK(GetTileRailType(mouth) == RAILTYPE_RAIL);
}

TEST_CASE("A bridge is built over a mouth and right in front of it", "[underground][mouth]")
{
	MouthFixture fixture;
	ResetBridges();
	AutoRestoreBackup<uint8_t> height(_settings_game.construction.max_bridge_height, 12);
	AutoRestoreBackup<uint16_t> length(_settings_game.construction.max_bridge_length, 64);
	const TileIndex mouth = fixture.ramp.mouth;
	const auto pieces = GetUndergroundPieces();
	Company::Get(_current_company)->money = 100000000;

	auto build = [](TileIndex start, TileIndex end) {
		return Command<Commands::BuildBridge>::Do(DoCommandFlags{Execute, DoCommandFlag::Auto}, end, start, TransportType::Rail, 0, RAILTYPE_RAIL, INVALID_ROADTYPE);
	};
	SECTION("over it") {
		const TileIndex start = mouth + TileDiffXY(0, -2);
		const TileIndex end = mouth + TileDiffXY(0, 2);
		/* Both heads on flat ground at height 1, which the mouth rises to. */
		for (TileIndex head : {start, end}) {
			RaiseEdge(head, DiagDirection::NE, 1);
			RaiseEdge(head, DiagDirection::SW, 1);
		}
		CommandCost result = build(start, end);
		CAPTURE(result.GetErrorMessage().base());
		REQUIRE(result.Succeeded());
		CHECK(IsBridgeAbove(mouth));
		CHECK(IsRampMouthTile(mouth));
		CHECK(GetRampMouthDirection(mouth) == DiagDirection::SW);
	}
	SECTION("starting in front of it") {
		const TileIndex start = mouth + TileDiffXY(-1, 0);
		const TileIndex end = mouth + TileDiffXY(-3, 0);
		CommandCost result = build(start, end);
		CAPTURE(result.GetErrorMessage().base());
		REQUIRE(result.Succeeded());
		CHECK(IsBridgeTile(start));
		CHECK(IsRampMouthTile(mouth));
	}
	CHECK(GetUndergroundPieces() == pieces);
}

TEST_CASE("The mouth tells what it is and whose", "[underground][mouth]")
{
	MouthFixture fixture;
	TileDesc td{};
	_tile_type_procs[TileType::RampMouth]->get_tile_desc_proc(fixture.ramp.mouth, td);
	CHECK(td.str == STR_LAI_RAMP_DESCRIPTION_RAILROAD);
	CHECK(td.owner[0] == _current_company);
	CHECK(td.railtype == GetRailTypeInfo(RAILTYPE_RAIL)->strings.name);
}

TEST_CASE("Add-ons see a mouth as a tunnel end", "[underground][mouth]")
{
	MouthFixture fixture;
	CHECK(GB(GetNearbyTileInformation(fixture.ramp.mouth, true), 24, 4) == to_underlying(TileType::TunnelBridge));
}

TEST_CASE("The small map's routes show the mouth of a road or tram ramp as the road it carries", "[underground][mouth]")
{
	BuildingFixture fixture;
	Company::Get(_current_company)->avail_roadtypes = RoadTypes{ROADTYPE_ROAD, ROADTYPE_TRAM};
	/* Colours of their own, so that the test tells road from tramway. */
	AutoRestoreBackup<PixelColour> road_colour(_roadtypes[ROADTYPE_ROAD].map_colour, PixelColour{10});
	AutoRestoreBackup<PixelColour> tram_colour(_roadtypes[ROADTYPE_TRAM].map_colour, PixelColour{20});
	const bool road = GENERATE(true, false);
	const bool tram = road ? GENERATE(false, true) : true;
	CAPTURE(road, tram);
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 2);
	ShapeHill(ramp);
	const RoadType first = road ? ROADTYPE_ROAD : ROADTYPE_TRAM;
	REQUIRE(Command<Commands::BuildRamp>::Do(Execute, ramp.mouth, ramp.down, TransportType::Road, INVALID_RAILTYPE, first).Succeeded());
	if (road && tram) REQUIRE(Command<Commands::BuildUndergroundRoad>::Do(Execute, ramp.mouth, ROADTYPE_TRAM, ROAD_X).Succeeded());

	/* The same road on the surface, which the mouth must look like; road wins over tramway, as there. */
	const TileIndex street = TileXY(20, 20);
	REQUIRE(Command<Commands::BuildRoad>::Do(Execute, street, ROAD_X, first, DisallowedRoadDirections{}, TownID::Invalid()).Succeeded());

	CHECK(GetSmallMapRoutesPixels(ramp.mouth, TileType::Road) == GetSmallMapRoutesPixels(street, TileType::Road));
}
