/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_track.cpp Building, removing, dragging and converting underground track. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../command_func.h"
#include "../rail_map.h"
#include "../road_map.h"
#include "../station_map.h"
#include "../town_map.h"
#include "../underground/underground_cmd.h"
#include "../water_map.h"
#include "../table/strings.h"
#include "underground_test_util.h"
#include "../safeguards.h"

namespace {

constexpr auto Execute = DoCommandFlag::Execute;
constexpr auto Quote = DoCommandFlag::QueryCost;

Money CompanyMoney(CompanyID company = _current_company)
{
	return Company::Get(company)->money;
}

const UndergroundPiece *Piece(TileIndex tile)
{
	return GetUndergroundPiece({MapLevel::Underground, tile});
}

TrackBits Tracks(TileIndex tile)
{
	return Piece(tile) == nullptr ? TrackBits{} : Piece(tile)->rail.tracks;
}

auto Pieces()
{
	return GetUndergroundPieces();
}

} // namespace

TEST_CASE("Underground track is charged as quoted and leaves the surface alone", "[underground][track]")
{
	UndergroundFixture fixture;
	const std::array<TileIndex, 5> tiles{TileXY(20, 20), TileXY(20, 21), TileXY(20, 22), TileXY(20, 23), TileXY(20, 24)};
	MakeRoadNormal(tiles[0], ROAD_X, ROADTYPE_ROAD, INVALID_ROADTYPE, TownID::Invalid(), _current_company, INVALID_OWNER);
	MakeHouseTile(tiles[1], TownID{0}, 0, 0, HouseID{0}, 0, false);
	MakeRailNormal(tiles[2], _current_company, Track::Y, RAILTYPE_RAIL);
	MakeRailStation(tiles[3], _current_company, StationID{0}, Axis::X, 0, RAILTYPE_RAIL);
	MakeSea(tiles[4]);
	const auto surface = MapArrays();

	for (TileIndex tile : tiles) {
		Money money = CompanyMoney();
		auto quote = Command<Commands::BuildUndergroundRail>::Do(Quote, tile, RAILTYPE_RAIL, Track::X);
		REQUIRE(quote.Succeeded());
		CHECK(quote.GetCost() == RailBuildCost(RAILTYPE_RAIL) + _price[Price::BuildTunnel]);
		CHECK(Piece(tile) == nullptr);
		REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, tile, RAILTYPE_RAIL, Track::X).Succeeded());
		CHECK(CompanyMoney() == money - quote.GetCost());
		REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, tile, RAILTYPE_RAIL, Track::Upper).Succeeded());
		CHECK(Tracks(tile) == TrackBits{Track::X, Track::Upper});
		CHECK(Command<Commands::BuildUndergroundRail>::Do(Execute, tile, RAILTYPE_RAIL, Track::Upper).GetErrorMessage() == STR_ERROR_ALREADY_BUILT);

		money = CompanyMoney();
		quote = Command<Commands::RemoveUndergroundRail>::Do(Quote, tile, Track::X);
		REQUIRE(quote.Succeeded());
		CHECK(quote.GetCost() == RailClearCost(RAILTYPE_RAIL) + _price[Price::ClearTunnel]);
		REQUIRE(Command<Commands::RemoveUndergroundRail>::Do(Execute, tile, Track::X).Succeeded());
		CHECK(CompanyMoney() == money - quote.GetCost());
		CHECK(Tracks(tile) == Track::Upper);
		REQUIRE(Command<Commands::RemoveUndergroundRail>::Do(Execute, tile, Track::Upper).Succeeded());
		CHECK(Piece(tile) == nullptr);
	}
	CHECK(MapArrays() == surface);
}

TEST_CASE("A thousand underground pieces under houses, water and mountains leave the map as it was", "[underground][track]")
{
	UndergroundFixture fixture;
	std::vector<TileIndex> tiles;
	for (uint x = 1; x <= 40; x++) {
		for (uint y = 1; y <= 25; y++) {
			const TileIndex tile = TileXY(x, y);
			if (x % 3 == 0) {
				MakeHouseTile(tile, TownID{0}, 0, 0, HouseID{0}, 0, false);
			} else if (x % 3 == 1) {
				MakeSea(tile);
			} else {
				SetTileHeight(tile, 12);
			}
			tiles.push_back(tile);
		}
	}
	REQUIRE(tiles.size() == 1000);
	const auto surface = MapArrays();

	for (TileIndex tile : tiles) REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, tile, RAILTYPE_RAIL, Track::X).Succeeded());
	CHECK(GetUndergroundPieces().size() == 1000);
	CHECK(MapArrays() == surface);
	for (TileIndex tile : tiles) REQUIRE(Command<Commands::RemoveUndergroundRail>::Do(Execute, tile, Track::X).Succeeded());
	CHECK(GetUndergroundPieces().empty());
	CHECK(MapArrays() == surface);
}

TEST_CASE("Underground track that is refused costs nothing and changes nothing", "[underground][track]")
{
	UndergroundFixture fixture;
	const CompanyID owner = _current_company;
	const CompanyID other = fixture.MakeCompany()->index;
	const TileIndex track = TileXY(10, 10);
	const TileIndex road = TileXY(10, 12);
	REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, track, RAILTYPE_RAIL, Track::X).Succeeded());
	MakeUndergroundPiece({MapLevel::Underground, road}).road[to_underlying(RoadTramType::Road)] = {ROAD_X, ROADTYPE_ROAD, owner};

	const auto pieces = Pieces();
	const Money money = CompanyMoney(owner);
	const Money other_money = CompanyMoney(other);
	auto unchanged = [&]() { return Pieces() == pieces && CompanyMoney(owner) == money && CompanyMoney(other) == other_money; };

	/* Rail and road on one tile. */
	CHECK(Command<Commands::BuildUndergroundRail>::Do(Execute, road, RAILTYPE_RAIL, Track::X).GetErrorMessage() == STR_ERROR_MUST_REMOVE_ROAD_FIRST);
	CHECK(unchanged());

	/* A type the company does not have. */
	CHECK(Command<Commands::BuildUndergroundRail>::Do(Execute, TileXY(10, 14), RAILTYPE_MONO, Track::X).Failed());
	CHECK(Command<Commands::ConvertUndergroundRail>::Do(Execute, track, track, RAILTYPE_MONO, false).Failed());
	CHECK(unchanged());

	/* Another company's piece. */
	_current_company = other;
	CHECK(Command<Commands::BuildUndergroundRail>::Do(Execute, track, RAILTYPE_RAIL, Track::Y).GetErrorMessage() == STR_ERROR_OWNED_BY);
	CHECK(Command<Commands::RemoveUndergroundRail>::Do(Execute, track, Track::X).GetErrorMessage() == STR_ERROR_OWNED_BY);
	CHECK(Command<Commands::ConvertUndergroundRail>::Do(Execute, track, track, RAILTYPE_ELECTRIC, false).GetErrorMessage() == STR_ERROR_OWNED_BY);
	CHECK(Command<Commands::ClearUndergroundArea>::Do(Execute, track, track, false).GetErrorMessage() == STR_ERROR_OWNED_BY);
	CHECK(unchanged());
	_current_company = owner;

	/* Not enough money. */
	Company::Get(owner)->money = 0;
	CHECK(Command<Commands::BuildUndergroundRail>::Do(Execute, TileXY(10, 14), RAILTYPE_RAIL, Track::X).Failed());
	CHECK(Pieces() == pieces);
}

TEST_CASE("Dragged underground track follows autorail and stops at the first obstacle", "[underground][track]")
{
	UndergroundFixture fixture;
	const TileIndex start = TileXY(5, 5);
	const TileIndex end = TileXY(12, 5);

	const Money money = CompanyMoney();
	auto quote = Command<Commands::BuildUndergroundRailLong>::Do(Quote, end, start, RAILTYPE_RAIL, Track::X);
	REQUIRE(quote.Succeeded());
	CHECK(quote.GetCost() == 8 * (RailBuildCost(RAILTYPE_RAIL) + _price[Price::BuildTunnel]));
	CHECK(GetUndergroundPieces().empty());
	REQUIRE(Command<Commands::BuildUndergroundRailLong>::Do(Execute, end, start, RAILTYPE_RAIL, Track::X).Succeeded());
	CHECK(CompanyMoney() == money - quote.GetCost());
	CHECK(GetUndergroundPieces().size() == 8);

	/* A diagonal drag alternates the two halves. */
	REQUIRE(Command<Commands::BuildUndergroundRailLong>::Do(Execute, TileXY(19, 21), TileXY(20, 20), RAILTYPE_RAIL, Track::Upper).Succeeded());
	CHECK(Tracks(TileXY(20, 20)) == Track::Upper);
	CHECK(Tracks(TileXY(19, 20)) == Track::Lower);
	CHECK(Tracks(TileXY(19, 21)) == Track::Upper);

	/* Road at (8, 8): the drag stops there. */
	MakeUndergroundPiece({MapLevel::Underground, TileXY(8, 8)}).road[to_underlying(RoadTramType::Road)] = {ROAD_Y, ROADTYPE_ROAD, _current_company};
	REQUIRE(Command<Commands::BuildUndergroundRailLong>::Do(Execute, TileXY(12, 8), TileXY(5, 8), RAILTYPE_RAIL, Track::X).Succeeded());
	CHECK(Tracks(TileXY(7, 8)) == Track::X);
	CHECK(Tracks(TileXY(9, 8)) == TrackBits{});

	/* Track that is all there already is an error on one tile and passed over in a longer drag, as with autorail. */
	CHECK(Command<Commands::BuildUndergroundRailLong>::Do(Execute, start, start, RAILTYPE_RAIL, Track::X).GetErrorMessage() == STR_ERROR_ALREADY_BUILT);
	CHECK(Command<Commands::BuildUndergroundRailLong>::Do(Execute, TileXY(13, 5), start, RAILTYPE_RAIL, Track::X).GetCost() == RailBuildCost(RAILTYPE_RAIL) + _price[Price::BuildTunnel]);
	REQUIRE(Command<Commands::RemoveUndergroundRail>::Do(Execute, TileXY(13, 5), Track::X).Succeeded());

	quote = Command<Commands::RemoveUndergroundRailLong>::Do(Quote, end, start, Track::X);
	REQUIRE(quote.Succeeded());
	CHECK(quote.GetCost() == 8 * (RailClearCost(RAILTYPE_RAIL) + _price[Price::ClearTunnel]));
	REQUIRE(Command<Commands::RemoveUndergroundRailLong>::Do(Execute, end, start, Track::X).Succeeded());
	for (uint x = 5; x <= 12; x++) CHECK(Piece(TileXY(x, 5)) == nullptr);
}

TEST_CASE("Underground track converts by area, and a second track can upgrade it", "[underground][track]")
{
	UndergroundFixture fixture;
	const TileIndex first = TileXY(5, 5);
	const TileIndex second = TileXY(6, 5);
	REQUIRE(Command<Commands::BuildUndergroundRailLong>::Do(Execute, second, first, RAILTYPE_RAIL, Track::X).Succeeded());

	Money money = CompanyMoney();
	auto quote = Command<Commands::ConvertUndergroundRail>::Do(Quote, first, second, RAILTYPE_ELECTRIC, false);
	REQUIRE(quote.Succeeded());
	CHECK(quote.GetCost() == 2 * RailConvertCost(RAILTYPE_RAIL, RAILTYPE_ELECTRIC));
	CHECK(Piece(first)->rail.type == RAILTYPE_RAIL);
	REQUIRE(Command<Commands::ConvertUndergroundRail>::Do(Execute, first, second, RAILTYPE_ELECTRIC, false).Succeeded());
	CHECK(CompanyMoney() == money - quote.GetCost());
	CHECK(Piece(first)->rail.type == RAILTYPE_ELECTRIC);
	CHECK(Piece(second)->rail.type == RAILTYPE_ELECTRIC);
	CHECK(Command<Commands::ConvertUndergroundRail>::Do(Execute, first, second, RAILTYPE_ELECTRIC, false).Failed());

	/* With electric track switched off it passes for plain rail and is left alone, as on the surface. */
	{
		AutoRestoreBackup<bool> elrails(_settings_game.vehicle.disable_elrails, true);
		CHECK(Command<Commands::ConvertUndergroundRail>::Do(Execute, first, second, RAILTYPE_RAIL, false).GetErrorMessage() == STR_ERROR_NO_SUITABLE_RAILROAD_TRACK);
		CHECK(Piece(first)->rail.type == RAILTYPE_ELECTRIC);
	}

	const TileIndex plain = TileXY(5, 9);
	REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, plain, RAILTYPE_RAIL, Track::X).Succeeded());
	money = CompanyMoney();
	quote = Command<Commands::BuildUndergroundRail>::Do(Quote, plain, RAILTYPE_ELECTRIC, Track::Y);
	REQUIRE(quote.Succeeded());
	REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, plain, RAILTYPE_ELECTRIC, Track::Y).Succeeded());
	CHECK(Piece(plain)->rail.type == RAILTYPE_ELECTRIC);
	CHECK(CompanyMoney() == money - quote.GetCost());
	CHECK(quote.GetCost() == RailBuildCost(RAILTYPE_ELECTRIC) + _price[Price::BuildTunnel] + RailConvertCost(RAILTYPE_RAIL, RAILTYPE_ELECTRIC));
}

TEST_CASE("Dynamite from below takes all underground track in its area", "[underground][track]")
{
	UndergroundFixture fixture;
	CHECK(Command<Commands::ClearUndergroundArea>::Do(Execute, TileXY(5, 5), TileXY(9, 9), false).GetErrorMessage() == STR_ERROR_NOTHING_UNDERGROUND_HERE);

	REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, TileXY(5, 5), RAILTYPE_RAIL, Track::Upper).Succeeded());
	REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, TileXY(5, 5), RAILTYPE_RAIL, Track::Lower).Succeeded());
	REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, TileXY(9, 9), RAILTYPE_RAIL, Track::X).Succeeded());
	REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, TileXY(10, 9), RAILTYPE_RAIL, Track::X).Succeeded());

	const Money money = CompanyMoney();
	auto quote = Command<Commands::ClearUndergroundArea>::Do(Quote, TileXY(5, 5), TileXY(9, 9), false);
	REQUIRE(quote.Succeeded());
	CHECK(quote.GetCost() == 3 * (RailClearCost(RAILTYPE_RAIL) + _price[Price::ClearTunnel]));
	REQUIRE(Command<Commands::ClearUndergroundArea>::Do(Execute, TileXY(5, 5), TileXY(9, 9), false).Succeeded());
	CHECK(CompanyMoney() == money - quote.GetCost());
	CHECK(Piece(TileXY(5, 5)) == nullptr);
	CHECK(Piece(TileXY(9, 9)) == nullptr);
	CHECK(Tracks(TileXY(10, 9)) == Track::X);
}
