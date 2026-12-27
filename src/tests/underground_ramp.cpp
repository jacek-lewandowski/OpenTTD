/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_ramp.cpp Ramps: what they take, what they cost, what is in their way and how they go. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../clear_map.h"
#include "../landscape_cmd.h"
#include "../rail_cmd.h"
#include "../rail_map.h"
#include "../terraform_cmd.h"
#include "../tunnelbridge_cmd.h"
#include "../table/strings.h"
#include "underground_ramp_util.h"
#include "../safeguards.h"

namespace {

constexpr auto Execute = DoCommandFlag::Execute;
constexpr auto Quote = DoCommandFlag::QueryCost;
constexpr std::array<DiagDirection, 4> DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

Money CompanyMoney()
{
	return Company::Get(_current_company)->money;
}

Money BuildPrice(uint height)
{
	return (height + 1) * (_price[Price::BuildTunnel] + RailBuildCost(RAILTYPE_RAIL)) + _price[Price::BuildTunnel];
}

Money RemovePrice(uint height)
{
	return (height + 2) * _price[Price::ClearTunnel];
}

/** The map arrays with one tile blanked, to compare everything else. */
auto ArraysBut(TileIndex tile)
{
	auto arrays = MapArrays();
	arrays[tile.base()] = {};
	return arrays;
}

} // namespace

TEST_CASE("A ramp takes one tile more than its height, at the stated price, and dynamite takes all of it", "[underground][ramp]")
{
	UndergroundFixture fixture;
	const uint height = GENERATE(0, 2, 12, 53);
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(height, to_underlying(down));
	const TestRamp ramp = MakeTestRamp(down, height);
	ShapeHill(ramp);
	const auto before = MapArrays();
	const auto around = ArraysBut(ramp.mouth);

	auto quote = BuildTestRamp(ramp, Quote);
	REQUIRE(quote.Succeeded());
	CHECK(quote.GetCost() == BuildPrice(height));
	CHECK(GetUndergroundPieces().empty());
	CHECK(MapArrays() == before);

	Money money = CompanyMoney();
	REQUIRE(BuildTestRamp(ramp).Succeeded());
	CHECK(CompanyMoney() == money - quote.GetCost());
	REQUIRE(GetUndergroundPieces().size() == height + 1);
	for (uint i = 0; i <= height; i++) {
		const UndergroundPiece *piece = PieceAt(ramp.Tile(i));
		REQUIRE(piece != nullptr);
		CHECK(piece->kind == UndergroundKind::Ramp);
		CHECK(piece->ramp_down == down);
		CHECK(piece->ramp_top == height - i);
		CHECK(piece->rail.tracks == DiagDirToDiagTrack(down));
		CHECK(piece->rail.type == RAILTYPE_RAIL);
		CHECK(piece->rail.owner == _current_company);
	}
	CHECK(ArraysBut(ramp.mouth) == around);

	const auto built = MapArrays();
	const auto pieces = GetUndergroundPieces();

	SECTION("from above") {
		money = CompanyMoney();
		auto removal = Command<Commands::LandscapeClear>::Do(Quote, ramp.mouth);
		REQUIRE(removal.Succeeded());
		CHECK(removal.GetCost() == RemovePrice(height));
		CHECK(GetUndergroundPieces() == pieces);
		CHECK(MapArrays() == built);
		REQUIRE(Command<Commands::LandscapeClear>::Do(Execute, ramp.mouth).Succeeded());
		CHECK(CompanyMoney() == money - removal.GetCost());
	}
	SECTION("from below, at the lower end") {
		money = CompanyMoney();
		auto removal = Command<Commands::ClearUndergroundArea>::Do(Quote, ramp.Tile(height), ramp.Tile(height), false);
		REQUIRE(removal.Succeeded());
		CHECK(removal.GetCost() == RemovePrice(height));
		REQUIRE(Command<Commands::ClearUndergroundArea>::Do(Execute, ramp.Tile(height), ramp.Tile(height), false).Succeeded());
		CHECK(CompanyMoney() == money - removal.GetCost());
	}
	SECTION("from below, the whole run in one area, counted once") {
		money = CompanyMoney();
		auto removal = Command<Commands::ClearUndergroundArea>::Do(Quote, ramp.mouth, ramp.Tile(height), false);
		REQUIRE(removal.Succeeded());
		CHECK(removal.GetCost() == RemovePrice(height));
		REQUIRE(Command<Commands::ClearUndergroundArea>::Do(Execute, ramp.mouth, ramp.Tile(height), false).Succeeded());
		CHECK(CompanyMoney() == money - removal.GetCost());
	}
	CHECK(GetUndergroundPieces().empty());
	CHECK(ArraysBut(ramp.mouth) == around);
	CHECK(IsTileType(ramp.mouth, TileType::Clear));
	CHECK(TileHeight(ramp.mouth) == before[ramp.mouth.base()][1]);
}

TEST_CASE("Dynamite takes the ramps the clearing limit allows, and quotes just those", "[underground][ramp]")
{
	UndergroundFixture fixture;
	LoadEnglish();
	const TestRamp first{TileXY(10, 10), DiagDirection::SW, 2};
	const TestRamp second{TileXY(10, 20), DiagDirection::SW, 2};
	ShapeHill(first);
	RaiseEdge(second.mouth, second.down, second.height + 1);
	REQUIRE(BuildTestRamp(first).Succeeded());
	REQUIRE(BuildTestRamp(second).Succeeded());
	Company *company = Company::Get(_current_company);
	const uint left = GENERATE(0u, 1u, 2u);
	CAPTURE(left);
	company->clear_limit = left << 16;

	const CommandCost quote = Command<Commands::ClearUndergroundArea>::Do(Quote, second.mouth, first.mouth, false);
	const CommandCost done = Command<Commands::ClearUndergroundArea>::Do(Execute, second.mouth, first.mouth, false);
	/* A posted command stops the game if the two differ. */
	CHECK(quote.Succeeded() == done.Succeeded());
	CHECK(quote.GetCost() == done.GetCost());
	CHECK(done.Succeeded() == (left > 0));
	if (left == 0) CHECK(done.GetErrorMessage() == STR_ERROR_CLEARING_LIMIT_REACHED);
	CHECK(IsRampMouthTile(first.mouth) == (left < 1));
	CHECK(IsRampMouthTile(second.mouth) == (left < 2));
}

TEST_CASE("Another company's ramp in the dragged area uses up none of the clearing limit", "[underground][ramp]")
{
	UndergroundFixture fixture;
	LoadEnglish();
	/* The other company's ramp is the first one dynamite comes to. */
	const TestRamp other{TileXY(10, 5), DiagDirection::SW, 2};
	const TestRamp first{TileXY(10, 10), DiagDirection::SW, 2};
	const TestRamp second{TileXY(10, 20), DiagDirection::SW, 2};
	ShapeHill(other);
	RaiseEdge(first.mouth, first.down, first.height + 1);
	RaiseEdge(second.mouth, second.down, second.height + 1);
	{
		AutoRestoreBackup<CompanyID> builder(_current_company, fixture.MakeCompany()->index);
		REQUIRE(BuildTestRamp(other).Succeeded());
		FlushSignalUpdates();
	}
	REQUIRE(BuildTestRamp(first).Succeeded());
	REQUIRE(BuildTestRamp(second).Succeeded());
	Company *company = Company::Get(_current_company);
	const uint left = GENERATE(1u, 2u, 3u);
	CAPTURE(left);
	company->clear_limit = left << 16;

	const CommandCost quote = Command<Commands::ClearUndergroundArea>::Do(Quote, second.mouth, other.mouth, false);
	CHECK(company->clear_limit == left << 16);
	const CommandCost done = Command<Commands::ClearUndergroundArea>::Do(Execute, second.mouth, other.mouth, false);
	/* A posted command stops the game if the two differ. */
	CHECK(quote.Succeeded());
	CHECK(done.Succeeded());
	CHECK(quote.GetCost() == done.GetCost());
	CHECK(IsRampMouthTile(other.mouth));
	CHECK_FALSE(IsRampMouthTile(first.mouth));
	CHECK(IsRampMouthTile(second.mouth) == (left < 2));
	CHECK(company->clear_limit >> 16 == left - std::min(left, 2u));
}

TEST_CASE("A step of earth stays over a ramp however far the land above it is lowered", "[underground][ramp]")
{
	UndergroundFixture fixture;
	AutoRestoreBackup<uint8_t> limit(_settings_game.construction.map_height_limit, 60);
	const uint height = GENERATE(2, 12);
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(height, to_underlying(down));
	TestRamp ramp = MakeTestRamp(down, height);
	ShapeHill(ramp);
	REQUIRE(BuildTestRamp(ramp).Succeeded());
	Company::Get(_current_company)->money = 100000000;

	/* Lower every corner around the run until nothing moves any more. */
	const TileArea area = TileArea(ramp.mouth, ramp.Tile(height)).Expand(2);
	for (bool lowered = true; lowered; ) {
		lowered = false;
		Company::Get(_current_company)->terraform_limit = UINT32_MAX;
		for (TileIndex tile : area) {
			auto [result, money, error_tile] = Command<Commands::TerraformLand>::Do(Execute, tile, SLOPE_N, false);
			if (result.Succeeded()) lowered = true;
		}
	}

	/* The land did come down, and the mouth kept its corners. */
	CHECK(TileHeight(area.tile) < height);
	CHECK(GetTileZ(ramp.mouth) == static_cast<int>(height));
	CHECK(GetTileMaxZ(ramp.mouth) == static_cast<int>(height) + 1);
	for (uint i = 1; i <= height; i++) {
		CAPTURE(i);
		CHECK(GetTileZ(ramp.Tile(i)) >= static_cast<int>(height - i) + 1);
	}
}

TEST_CASE("A ramp is refused where its mouth cannot be, and nothing changes", "[underground][ramp]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 3);
	ShapeHill(ramp);
	const Money money = CompanyMoney();
	auto refused = [&](StringID message) {
		const auto before = MapArrays();
		const auto pieces = GetUndergroundPieces();
		CommandCost result = BuildTestRamp(ramp);
		CHECK(result.Failed());
		if (message != INVALID_STRING_ID) CHECK(result.GetErrorMessage() == message);
		CHECK(MapArrays() == before);
		CHECK(GetUndergroundPieces() == pieces);
		CHECK(CompanyMoney() == money);
	};

	SECTION("a slope facing another way") {
		RaiseEdge(ramp.mouth, DiagDirection::SW, 3);
		RaiseEdge(ramp.mouth, DiagDirection::NE, 4);
		refused(STR_ERROR_SITE_UNSUITABLE_FOR_RAMP);
	}
	SECTION("water") {
		MakeSea(ramp.mouth);
		refused(STR_ERROR_CAN_T_BUILD_ON_WATER);
	}
	SECTION("track on the tile") {
		MakeRailNormal(ramp.mouth, _current_company, Track::X, RAILTYPE_RAIL);
		refused(INVALID_STRING_ID);
	}
	SECTION("a type the company does not have") {
		const auto before = MapArrays();
		CHECK(BuildTestRamp(ramp, Execute, RAILTYPE_MONO).Failed());
		CHECK(MapArrays() == before);
		CHECK(GetUndergroundPieces().empty());
	}
	SECTION("track underground on the way") {
		REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, ramp.Tile(2), RAILTYPE_RAIL, Track::Y).Succeeded());
		Company::Get(_current_company)->money = money;
		refused(STR_ERROR_UNDERGROUND_IN_THE_WAY);
	}
	SECTION("track underground below the mouth") {
		REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, ramp.mouth, RAILTYPE_RAIL, Track::Y).Succeeded());
		Company::Get(_current_company)->money = money;
		refused(STR_ERROR_UNDERGROUND_IN_THE_WAY);
	}
	SECTION("another ramp across the run") {
		const TestRamp other{TileXY(6, 29), DiagDirection::SE, 3};
		RaiseEdge(other.mouth, other.down, 4);
		REQUIRE(BuildTestRamp(other).Succeeded());
		Company::Get(_current_company)->money = money;
		refused(STR_ERROR_ANOTHER_RAMP_IN_THE_WAY);
	}
	SECTION("a ramp on its own mouth") {
		REQUIRE(BuildTestRamp(ramp).Succeeded());
		Company::Get(_current_company)->money = money;
		refused(STR_ERROR_ANOTHER_RAMP_IN_THE_WAY);
	}
}

TEST_CASE("A ramp is refused at the edge of the map", "[underground][ramp]")
{
	UndergroundFixture fixture;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TestRamp ramp{TileXY(32, 32), down, 5};
	switch (down) {
		case DiagDirection::NE: ramp.mouth = TileXY(5, 32); break;
		case DiagDirection::SW: ramp.mouth = TileXY(Map::MaxX() - 5, 32); break;
		case DiagDirection::NW: ramp.mouth = TileXY(32, 5); break;
		default: ramp.mouth = TileXY(32, Map::MaxY() - 5); break;
	}
	ShapeHill(ramp);
	CHECK(BuildTestRamp(ramp).GetErrorMessage() == STR_ERROR_RAMP_THROUGH_MAP_BORDER);
	CHECK(GetUndergroundPieces().empty());
}

/*
 * Land for a ramp going south-west at height 5 along row 20 and a tunnel going south-east at height 2 across it:
 * steps down to 2 on both sides of the row, where the tunnel's ends are.
 */
TEST_CASE("A tunnel and a ramp are refused at the two heights of a ramp tile, whichever comes first", "[underground][ramp]")
{
	UndergroundFixture fixture;
	for (TileIndex tile : Map::Iterate()) {
		const int y = TileY(tile);
		SetTileHeight(tile, Clamp(std::min(y - 13, 28 - y), 2, 5));
	}
	const TestRamp ramp{TileXY(10, 20), DiagDirection::SW, 5};
	RaiseEdge(ramp.mouth, ramp.down, 6);
	AutoRestoreBackup<uint16_t> length(_settings_game.construction.max_tunnel_length, 64);
	Company::Get(_current_company)->money = 100000000;
	/* Ramp tile k falls from 5 - k to 4 - k, so a tunnel at height 2 meets tiles 2 and 3. */
	const uint k = GENERATE(1, 2, 3, 4);
	CAPTURE(k);
	const bool meets = k == 2 || k == 3;
	const TileIndex entrance = TileXY(10 + k, 15);
	auto build_tunnel = [&]() { return Command<Commands::BuildTunnel>::Do(Execute, entrance, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE); };

	SECTION("the tunnel first") {
		CommandCost tunnel = build_tunnel();
		CAPTURE(tunnel.GetErrorMessage().base(), STR_ERROR_SITE_UNSUITABLE_FOR_TUNNEL.base());
		REQUIRE(tunnel.Succeeded());
		CommandCost result = BuildTestRamp(ramp);
		CHECK(result.Failed() == meets);
		if (meets) CHECK(result.GetErrorMessage() == STR_ERROR_ANOTHER_TUNNEL_IN_THE_WAY);
		CHECK(GetUndergroundPieces().size() == (meets ? 0 : 6));
	}
	SECTION("the ramp first") {
		REQUIRE(BuildTestRamp(ramp).Succeeded());
		CommandCost result = build_tunnel();
		CHECK(result.Failed() == meets);
		if (meets) CHECK(result.GetErrorMessage() == STR_ERROR_ANOTHER_TUNNEL_IN_THE_WAY);
		CHECK(IsTileType(entrance, TileType::TunnelBridge) == !meets);
	}
}

TEST_CASE("Track commands leave a ramp whole", "[underground][ramp]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 3);
	ShapeHill(ramp);
	REQUIRE(BuildTestRamp(ramp).Succeeded());
	const auto pieces = GetUndergroundPieces();
	const Money money = CompanyMoney();

	for (uint i = 0; i <= 3; i++) {
		CHECK(Command<Commands::BuildUndergroundRail>::Do(Execute, ramp.Tile(i), RAILTYPE_RAIL, Track::Y).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
		CHECK(Command<Commands::BuildUndergroundRail>::Do(Execute, ramp.Tile(i), RAILTYPE_RAIL, Track::X).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
		CHECK(Command<Commands::RemoveUndergroundRail>::Do(Execute, ramp.Tile(i), Track::X).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	}
	CHECK(Command<Commands::RemoveUndergroundRailLong>::Do(Execute, ramp.Tile(3), ramp.mouth, Track::X).Failed());
	CHECK(GetUndergroundPieces() == pieces);
	CHECK(CompanyMoney() == money);

	/* Track may join the lower end and lie beside the ramp and behind its mouth; none of it becomes part of the ramp. */
	for (TileIndex tile : {ramp.Tile(4), ramp.Tile(1) + TileDiffXY(0, 1), ramp.mouth + TileDiffXY(-1, 0)}) {
		REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, tile, RAILTYPE_RAIL, Track::X).Succeeded());
		CHECK(PieceAt(tile)->kind == UndergroundKind::Plain);
	}
	for (const auto &[location, piece] : pieces) CHECK(*GetUndergroundPiece(location) == piece);
	/* A drag towards the ramp stops in front of it. */
	REQUIRE(Command<Commands::BuildUndergroundRailLong>::Do(Execute, ramp.mouth, ramp.Tile(6), RAILTYPE_RAIL, Track::X).Succeeded());
	CHECK(PieceAt(ramp.Tile(5)) != nullptr);
	for (const auto &[location, piece] : pieces) CHECK(*GetUndergroundPiece(location) == piece);

	/* Another company's ramp stays. */
	const CompanyID owner = _current_company;
	_current_company = fixture.MakeCompany()->index;
	CHECK(Command<Commands::LandscapeClear>::Do(Execute, ramp.mouth).GetErrorMessage() == STR_ERROR_OWNED_BY);
	CHECK(Command<Commands::ClearUndergroundArea>::Do(Execute, ramp.Tile(1), ramp.Tile(1), false).GetErrorMessage() == STR_ERROR_OWNED_BY);
	CHECK(Command<Commands::ConvertUndergroundRail>::Do(Execute, ramp.Tile(1), ramp.Tile(1), RAILTYPE_ELECTRIC, false).GetErrorMessage() == STR_ERROR_OWNED_BY);
	_current_company = owner;
	CHECK(IsRampMouthTile(ramp.mouth));
	CHECK(PieceAt(ramp.mouth)->rail.type == RAILTYPE_RAIL);

	/* A ramp that has the type already does not hide why the track beside it stays. */
	MakeUndergroundPiece({MapLevel::Underground, ramp.Tile(1) + TileDiffXY(0, 1)}).rail = {Track::X, RAILTYPE_ELECTRIC, fixture.MakeCompany()->index};
	CHECK(Command<Commands::ConvertUndergroundRail>::Do(Execute, ramp.Tile(1) + TileDiffXY(0, 1), ramp.Tile(1), RAILTYPE_RAIL, false).GetErrorMessage() == STR_ERROR_OWNED_BY);
}

TEST_CASE("Converting any tile of a ramp converts all of it", "[underground][ramp]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SE, 4);
	ShapeHill(ramp);
	REQUIRE(BuildTestRamp(ramp).Succeeded());
	const Money price = 5 * RailConvertCost(RAILTYPE_RAIL, RAILTYPE_ELECTRIC);

	SECTION("from the mouth, on the surface") {
		CHECK(Command<Commands::ConvertRail>::Do(Quote, ramp.mouth, ramp.mouth, RAILTYPE_ELECTRIC, false).GetCost() == price);
		CHECK(PieceAt(ramp.mouth)->rail.type == RAILTYPE_RAIL);
		REQUIRE(Command<Commands::ConvertRail>::Do(Execute, ramp.mouth, ramp.mouth, RAILTYPE_ELECTRIC, false).Succeeded());
	}
	SECTION("from below, one tile") {
		CHECK(Command<Commands::ConvertUndergroundRail>::Do(Quote, ramp.Tile(2), ramp.Tile(2), RAILTYPE_ELECTRIC, false).GetCost() == price);
		REQUIRE(Command<Commands::ConvertUndergroundRail>::Do(Execute, ramp.Tile(2), ramp.Tile(2), RAILTYPE_ELECTRIC, false).Succeeded());
	}
	SECTION("from below, the whole run, counted once") {
		CHECK(Command<Commands::ConvertUndergroundRail>::Do(Quote, ramp.mouth, ramp.Tile(4), RAILTYPE_ELECTRIC, false).GetCost() == price);
		REQUIRE(Command<Commands::ConvertUndergroundRail>::Do(Execute, ramp.mouth, ramp.Tile(4), RAILTYPE_ELECTRIC, false).Succeeded());
	}
	for (uint i = 0; i <= 4; i++) CHECK(PieceAt(ramp.Tile(i))->rail.type == RAILTYPE_ELECTRIC);
	CHECK(IsRampMouthTile(ramp.mouth));
}
