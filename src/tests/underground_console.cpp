/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_console.cpp The console command that builds underground. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../network/network.h"
#include "../openttd.h"
#include "../underground/draw_test.h"
#include "../underground/underground_console.h"
#include "../object_base.h"
#include "../town_map.h"
#include "mock_environment.h"
#include "underground_ramp_util.h"
#include "../safeguards.h"

namespace {

struct ConsoleFixture : UndergroundFixture {
	AutoRestoreBackup<CompanyID> local_backup{_local_company, _current_company};
	AutoRestoreBackup<GameMode> mode_backup{_game_mode, GameMode::Normal};
	AutoRestoreBackup<PauseModes> pause_backup{_pause_mode, PauseModes{}};
	AutoRestoreBackup<bool> network_backup{_networking, false};
	AutoRestoreBackup<CommandPauseLevel> level_backup{_settings_game.construction.command_pause_level, CommandPauseLevel::AllActions};

	ConsoleFixture()
	{
		MockEnvironment::Instance();
		/* A start script runs while no company is acting. */
		_current_company = OWNER_NONE;
	}
};

void Run(std::vector<std::string_view> argv)
{
	REQUIRE(ConUnderground(argv));
}

auto Finances()
{
	const Company *company = Company::Get(_local_company);
	return std::tuple{company->money, company->yearly_expenses, company->last_build_coordinate};
}

} // namespace

TEST_CASE("The console builds and removes underground for free without touching the finances", "[underground][console]")
{
	ConsoleFixture fixture;
	Company::Get(_local_company)->money = 0;
	const auto before = Finances();

	Run({"underground", "rail", "5", "5", "8", "5", "free"});
	CHECK(GetUndergroundPieces().size() == 4);
	CHECK(Finances() == before);
	CHECK(_current_company == OWNER_NONE);

	Run({"underground", "remove", "5", "5", "free"});
	CHECK(GetUndergroundPieces().size() == 3);
	CHECK(Finances() == before);
}

TEST_CASE("The console builds a ramp, paid or free", "[underground][console]")
{
	ConsoleFixture fixture;
	LoadEnglish();
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 2);
	ShapeHill(ramp);
	const std::string x = fmt::format("{}", TileX(ramp.mouth));
	const std::string y = fmt::format("{}", TileY(ramp.mouth));
	const auto before = Finances();

	Run({"underground", "ramp", x, y, "sw", "rail", "free"});
	CHECK(IsRampMouthTile(ramp.mouth));
	CHECK(GetUndergroundPieces().size() == 3);
	CHECK(Finances() == before);

	Run({"underground", "remove", x, y, "free"});
	CHECK(GetUndergroundPieces().empty());
	CHECK(Finances() == before);

	const Money money = Company::Get(_local_company)->money;
	Run({"underground", "ramp", x, y, "SW", "rail"});
	CHECK(GetUndergroundPieces().size() == 3);
	CHECK(Company::Get(_local_company)->money == money - 3 * (_price[Price::BuildTunnel] + RailBuildCost(RAILTYPE_RAIL)) - _price[Price::BuildTunnel]);
}

TEST_CASE("The console builds road and tramway, and their ramps", "[underground][console]")
{
	ConsoleFixture fixture;
	LoadEnglish();
	const auto before = Finances();
	const uint road = to_underlying(RoadTramType::Road);
	const uint tram = to_underlying(RoadTramType::Tram);

	Run({"underground", "road", "5", "5", "8", "5", "free"});
	Run({"underground", "tram", "5", "7", "5", "7", "y", "free"});
	CHECK(GetUndergroundPieces().size() == 5);
	CHECK(GetUndergroundPiece({MapLevel::Underground, TileXY(6, 5)})->road[road].bits == ROAD_X);
	CHECK(GetUndergroundPiece({MapLevel::Underground, TileXY(5, 7)})->road[tram].bits == ROAD_Y);

	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 2);
	ShapeHill(ramp);
	const std::string x = fmt::format("{}", TileX(ramp.mouth));
	const std::string y = fmt::format("{}", TileY(ramp.mouth));
	Run({"underground", "ramp", x, y, "sw", "tram", "free"});
	REQUIRE(IsRampMouthTile(ramp.mouth));
	CHECK(PieceAt(ramp.mouth)->road[tram].bits == ROAD_X);
	CHECK(Finances() == before);
}

/* A free command runs inside another, so it has to check all of it first and start from a clean slate itself. */
TEST_CASE("A free console ramp that is refused changes nothing, whatever an earlier command cleared", "[underground][console]")
{
	ConsoleFixture fixture;
	LoadEnglish();
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 2);
	ShapeHill(ramp);
	MakeHouseTile(ramp.mouth, TownID{0}, 0, 0, HouseID{0}, 0, false);
	_cleared_object_areas.emplace_back(TileIndex{0}, TileArea(ramp.mouth, 1, 1));
	const auto surface = MapArrays();
	const std::string x = fmt::format("{}", TileX(ramp.mouth));
	const std::string y = fmt::format("{}", TileY(ramp.mouth));

	Run({"underground", "ramp", x, y, "sw", "rail", "free"});
	CHECK(MapArrays() == surface);
	CHECK(GetUndergroundPieces().empty());
}

/* A free command is not tested by the game first, and one that shapes land must not stop half way. */
TEST_CASE("A free console ramp on flat ground shapes the land, or changes nothing", "[underground][console]")
{
	ConsoleFixture fixture;
	LoadEnglish();
	AutoRestoreBackup<uint8_t> limit(_settings_game.construction.map_height_limit, 60);
	for (TileIndex tile : Map::Iterate()) SetTileHeight(tile, 2);
	const TileIndex mouth = TileXY(20, 20);
	const auto before = Finances();

	SECTION("free land") {
		Run({"underground", "ramp", "20", "20", "sw", "rail", "free"});
		REQUIRE(IsRampMouthTile(mouth));
		CHECK(GetTileSlope(mouth) == SLOPE_SW);
		CHECK(GetUndergroundPieces().size() == 3);
	}
	SECTION("underground track on the run") {
		Run({"underground", "rail", "21", "20", "21", "20", "y", "free"});
		REQUIRE(GetUndergroundPieces().size() == 1);
		const auto surface = MapArrays();
		Run({"underground", "ramp", "20", "20", "sw", "rail", "free"});
		CHECK(MapArrays() == surface);
		CHECK(GetUndergroundPieces().size() == 1);
	}
	CHECK(Company::Get(_local_company)->money == std::get<0>(before));
}

TEST_CASE("The console pays like a player without 'free'", "[underground][console]")
{
	ConsoleFixture fixture;
	LoadEnglish();
	const Money money = Company::Get(_local_company)->money;
	Run({"underground", "rail", "5", "5", "5", "8"});
	CHECK(GetUndergroundPieces().size() == 4);
	CHECK(Company::Get(_local_company)->money == money - 4 * (RailBuildCost(RAILTYPE_RAIL) + _price[Price::BuildTunnel]));
}

TEST_CASE("The console refuses 'free' in a network game, and building while paused", "[underground][console]")
{
	ConsoleFixture fixture;
	const auto before = Finances();

	_networking = true;
	Run({"underground", "rail", "5", "5", "8", "5", "free"});
	CHECK(GetUndergroundPieces().empty());
	_networking = false;

	_pause_mode = PauseMode::Normal;
	_settings_game.construction.command_pause_level = CommandPauseLevel::NoConstruction;
	Run({"underground", "rail", "5", "5", "8", "5"});
	CHECK(GetUndergroundPieces().empty());
	CHECK(Finances() == before);
}

TEST_CASE("The drawing test reports the median, the shortest and the longest redraw", "[underground][console]")
{
	CHECK(DrawTestSummary({3000, 1000, 9000}) == "drawtest: 3 frames, viewport drawing ms: median 3.000, shortest 1.000, longest 9.000");
	CHECK(DrawTestSummary({4000, 1000, 9000, 2000}) == "drawtest: 4 frames, viewport drawing ms: median 3.000, shortest 1.000, longest 9.000");
}

TEST_CASE("The console builds underground signals, and says what it does not understand", "[underground][console]")
{
	ConsoleFixture fixture;
	Run({"underground", "rail", "5", "5", "8", "5", "free"});
	const auto before = Finances();
	Run({"underground", "signal", "6", "5", "x", "oneway", "free"});
	const UndergroundPiece *piece = GetUndergroundPiece({MapLevel::Underground, TileXY(6, 5)});
	CHECK(piece->rail.signals.Count() == 1);
	CHECK(static_cast<SignalType>(GB(piece->rail.signal_types, 0, 3)) == SignalType::PathOneWay);
	CHECK(Finances() == before);
	std::vector<std::string_view> unknown{"underground", "signal", "6", "5", "x", "red"};
	CHECK_FALSE(ConUnderground(unknown));
}
