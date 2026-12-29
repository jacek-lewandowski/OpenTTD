/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_road.cpp Underground roads and tramways, and road ramps: building, removing, converting and what their mouths take. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../landscape_cmd.h"
#include "../rail_cmd.h"
#include "../road.h"
#include "../road_cmd.h"
#include "../road_internal.h"
#include "../road_map.h"
#include "../town_map.h"
#include "../underground/underground_ramp.h"
#include "../water_map.h"
#include "../table/strings.h"
#include "underground_ramp_util.h"
#include "../safeguards.h"

extern RoadTypeInfo _roadtypes[ROADTYPE_END];
extern RoadTypes _roadtypes_road;

namespace {

constexpr auto Execute = DoCommandFlag::Execute;
constexpr auto Quote = DoCommandFlag::QueryCost;
/** A posted build command also asks with Auto, so nothing is dynamited for it. */
constexpr DoCommandFlags Player{DoCommandFlag::Execute, DoCommandFlag::Auto};
constexpr std::array<DiagDirection, 4> DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};
constexpr std::array<RoadType, 2> BOTH{ROADTYPE_ROAD, ROADTYPE_TRAM};

Money CompanyMoney()
{
	return Company::Get(_current_company)->money;
}

RoadBits Bits(TileIndex tile, RoadTramType rtt)
{
	const UndergroundPiece *piece = PieceAt(tile);
	return piece == nullptr ? RoadBits{} : piece->road[to_underlying(rtt)].bits;
}

Money PiecePrice(RoadType rt)
{
	return RoadBuildCost(rt) + _price[Price::BuildTunnel] / 2;
}

/** A full road tile of a ramp costs its surface price and one tunnel price. */
Money RampTilePrice(RoadType rt)
{
	return 2 * RoadBuildCost(rt) + _price[Price::BuildTunnel];
}

Money RampKindClearPrice(RoadType rt)
{
	return 2 * RoadClearCost(rt) + _price[Price::ClearTunnel];
}

CommandCost Build(TileIndex tile, RoadType rt, RoadBits bits, DoCommandFlags flags = Execute)
{
	return Command<Commands::BuildUndergroundRoad>::Do(flags, tile, rt, bits);
}

CommandCost Remove(TileIndex tile, RoadTramType rtt, RoadBits bits, DoCommandFlags flags = Execute)
{
	return Command<Commands::RemoveUndergroundRoad>::Do(flags, tile, rtt, bits);
}

CommandCost Drag(TileIndex start, TileIndex end, RoadType rt, Axis axis, DoCommandFlags flags = Execute)
{
	return Command<Commands::BuildUndergroundRoadLong>::Do(flags, end, start, rt, axis, false, true);
}

CommandCost RemoveDrag(TileIndex start, TileIndex end, RoadType rt, Axis axis, DoCommandFlags flags = Execute)
{
	return Command<Commands::RemoveUndergroundRoadLong>::Do(flags, end, start, rt, axis, false, true);
}

CommandCost BuildRoadRamp(const TestRamp &ramp, RoadType rt, DoCommandFlags flags = Execute)
{
	return Command<Commands::BuildRamp>::Do(flags, ramp.mouth, ramp.down, TransportType::Road, INVALID_RAILTYPE, rt);
}

CommandCost BuildSurface(TileIndex tile, RoadType rt, RoadBits bits, DoCommandFlags flags = Player, DisallowedRoadDirections drd = {})
{
	return Command<Commands::BuildRoad>::Do(flags, tile, bits, rt, drd, TownID::Invalid());
}

/** The surface remove tool used on the mouth. */
CommandCost RemoveOnSurface(const TestRamp &ramp, RoadType rt, DoCommandFlags flags = Execute)
{
	return ExtractCommandCost(Command<Commands::RemoveRoadLong>::Do(flags, ramp.mouth, ramp.mouth, rt, DiagDirToAxis(ramp.down), false, true));
}

/** The half of the mouth tile that faces away from the hill, where a road can reach it. */
RoadBits OuterBit(const TestRamp &ramp)
{
	return DiagDirToRoadBits(ReverseDiagDir(ramp.down));
}

/** A second road type, dearer than the plain one, which the company has. */
RoadType AddRoadType()
{
	const RoadType rt{2};
	_roadtypes[rt] = _roadtypes[ROADTYPE_ROAD];
	_roadtypes[rt].cost_multiplier = _roadtypes[ROADTYPE_ROAD].cost_multiplier * 2;
	_roadtypes[rt].powered_roadtypes = RoadTypes{ROADTYPE_ROAD, rt};
	/* As plain rail engines run on electric track, so that building the plain type keeps the dearer one. */
	_roadtypes[ROADTYPE_ROAD].powered_roadtypes.Set(rt);
	_roadtypes_road.Set(rt);
	Company::Get(_current_company)->avail_roadtypes.Set(rt);
	return rt;
}

} // namespace

TEST_CASE("Underground road and tramway are charged as quoted and leave the surface alone", "[underground][road]")
{
	UndergroundFixture fixture;
	const RoadType rt = GENERATE(from_range(BOTH));
	const RoadTramType rtt = GetRoadTramType(rt);
	CAPTURE(to_underlying(rt));
	const std::array<TileIndex, 3> tiles{TileXY(20, 20), TileXY(20, 21), TileXY(20, 22)};
	MakeHouseTile(tiles[0], TownID{0}, 0, 0, HouseID{0}, 0, false);
	MakeSea(tiles[1]);
	SetTileHeight(tiles[2], 12);
	const auto surface = MapArrays();

	for (TileIndex tile : tiles) {
		Money money = CompanyMoney();
		CommandCost quote = Build(tile, rt, ROAD_X, Quote);
		REQUIRE(quote.Succeeded());
		CHECK(quote.GetCost() == 2 * PiecePrice(rt));
		CHECK(PieceAt(tile) == nullptr);
		REQUIRE(Build(tile, rt, ROAD_X).Succeeded());
		CHECK(CompanyMoney() == money - quote.GetCost());
		CHECK(Bits(tile, rtt) == ROAD_X);
		CHECK(Build(tile, rt, ROAD_X).GetErrorMessage() == STR_ERROR_ALREADY_BUILT);
		CHECK(Build(tile, rt, ROAD_ALL, Quote).GetCost() == 2 * PiecePrice(rt));
		REQUIRE(Build(tile, rt, ROAD_ALL).Succeeded());

		money = CompanyMoney();
		const RoadBits half{RoadBit::NW};
		quote = Remove(tile, rtt, half, Quote);
		REQUIRE(quote.Succeeded());
		CHECK(quote.GetCost() == RoadClearCost(rt) + _price[Price::ClearTunnel] / 2);
		REQUIRE(Remove(tile, rtt, half).Succeeded());
		CHECK(CompanyMoney() == money - quote.GetCost());
		CHECK(Bits(tile, rtt) == RoadBits{ROAD_ALL}.Reset(half));
		REQUIRE(Remove(tile, rtt, ROAD_ALL).Succeeded());
		CHECK(PieceAt(tile) == nullptr);
	}
	CHECK(MapArrays() == surface);
}

TEST_CASE("Underground road is refused at no cost where something else is in the way", "[underground][road]")
{
	UndergroundFixture fixture;
	const TileIndex tile = TileXY(20, 20);
	REQUIRE(Build(tile, ROADTYPE_ROAD, ROAD_X).Succeeded());
	const auto pieces = GetUndergroundPieces();
	const CompanyID owner = _current_company;

	auto refused = [&](CommandCost result, StringID message) {
		CHECK(result.Failed());
		CHECK(result.GetErrorMessage() == message);
		CHECK(GetUndergroundPieces() == pieces);
	};
	refused(Command<Commands::BuildUndergroundRail>::Do(Execute, tile, RAILTYPE_RAIL, Track::Y), STR_ERROR_MUST_REMOVE_ROAD_FIRST);
	refused(Remove(tile, RoadTramType::Tram, ROAD_ALL), STR_ERROR_THERE_IS_NO_TRAMWAY);
	refused(Remove(tile, RoadTramType::Road, ROAD_Y), STR_ERROR_THERE_IS_NO_ROAD);
	_current_company = fixture.MakeCompany()->index;
	refused(Build(tile, ROADTYPE_ROAD, ROAD_Y), STR_ERROR_OWNED_BY);
	refused(Remove(tile, RoadTramType::Road, ROAD_X), STR_ERROR_OWNED_BY);
	refused(Command<Commands::ClearUndergroundArea>::Do(Execute, tile, tile, false), STR_ERROR_OWNED_BY);

	/* Road and tram on one tile have their own owners. */
	REQUIRE(Build(tile, ROADTYPE_TRAM, ROAD_X).Succeeded());
	CHECK(PieceAt(tile)->road[to_underlying(RoadTramType::Tram)].owner == _current_company);
	CHECK(PieceAt(tile)->road[to_underlying(RoadTramType::Road)].owner == owner);
	/* Dynamite takes the tile whole or leaves it. */
	CHECK(Command<Commands::ClearUndergroundArea>::Do(Execute, tile, tile, false).GetErrorMessage() == STR_ERROR_OWNED_BY);
	CHECK(Bits(tile, RoadTramType::Tram) == ROAD_X);
	_current_company = owner;

	SECTION("an owner that is a town does not stop the game") {
		MakeUndergroundPiece({MapLevel::Underground, tile}).road[to_underlying(RoadTramType::Road)].owner = OWNER_TOWN;
		CHECK(Remove(tile, RoadTramType::Road, ROAD_X).GetErrorMessage() == STR_ERROR_OWNED_BY);
	}
	SECTION("road without an owner is anyone's") {
		MakeUndergroundPiece({MapLevel::Underground, tile}).road[to_underlying(RoadTramType::Road)].owner = OWNER_NONE;
		CHECK(Remove(tile, RoadTramType::Road, ROAD_X).Succeeded());
	}
	SECTION("underground track") {
		const TileIndex rail = TileXY(22, 20);
		REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, rail, RAILTYPE_RAIL, Track::X).Succeeded());
		CHECK(Build(rail, ROADTYPE_ROAD, ROAD_X).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
	}
	SECTION("a type the company does not have") {
		Company::Get(_current_company)->avail_roadtypes = RoadTypes{ROADTYPE_ROAD};
		CHECK(Build(TileXY(22, 20), ROADTYPE_TRAM, ROAD_X).Failed());
		CHECK(PieceAt(TileXY(22, 20)) == nullptr);
	}
	SECTION("no money") {
		Company::Get(_current_company)->money = 1;
		CHECK(Build(TileXY(22, 20), ROADTYPE_ROAD, ROAD_X).Failed());
		CHECK(PieceAt(TileXY(22, 20)) == nullptr);
	}
}

TEST_CASE("Underground road is dragged, converted and dynamited", "[underground][road]")
{
	UndergroundFixture fixture;
	const TileIndex start = TileXY(20, 20);
	const TileIndex end = TileXY(24, 20);

	CommandCost quote = Drag(start, end, ROADTYPE_ROAD, Axis::X, Quote);
	REQUIRE(quote.Succeeded());
	/* The ends meet nothing, so only the halves towards the drag are built. */
	CHECK(quote.GetCost() == 8 * PiecePrice(ROADTYPE_ROAD));
	Money money = CompanyMoney();
	REQUIRE(Drag(start, end, ROADTYPE_ROAD, Axis::X).Succeeded());
	CHECK(CompanyMoney() == money - quote.GetCost());
	CHECK(Bits(start, RoadTramType::Road) == RoadBits{RoadBit::SW});
	CHECK(Bits(end, RoadTramType::Road) == RoadBits{RoadBit::NE});
	CHECK(Bits(TileXY(22, 20), RoadTramType::Road) == ROAD_X);

	/* A drag that goes on from its end joins it with a whole piece. */
	REQUIRE(Build(end, ROADTYPE_ROAD, ROAD_X).Succeeded());
	REQUIRE(Drag(TileXY(25, 20), TileXY(27, 20), ROADTYPE_ROAD, Axis::X).Succeeded());
	CHECK(Bits(TileXY(25, 20), RoadTramType::Road) == ROAD_X);
	CHECK(Bits(TileXY(27, 20), RoadTramType::Road) == RoadBits{RoadBit::NE});

	/* A drag stops at the first obstacle after something was built. */
	REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, TileXY(22, 22), RAILTYPE_RAIL, Track::Y).Succeeded());
	REQUIRE(Drag(TileXY(20, 22), TileXY(24, 22), ROADTYPE_ROAD, Axis::X).Succeeded());
	CHECK(PieceAt(TileXY(21, 22)) != nullptr);
	CHECK(PieceAt(TileXY(23, 22)) == nullptr);

	const RoadType dearer = AddRoadType();
	money = CompanyMoney();
	CommandCost convert = Command<Commands::ConvertUndergroundRoad>::Do(Quote, start, TileXY(22, 20), dearer, false);
	REQUIRE(convert.Succeeded());
	CHECK(convert.GetCost() == 5 * RoadConvertCost(ROADTYPE_ROAD, dearer));
	REQUIRE(Command<Commands::ConvertUndergroundRoad>::Do(Execute, start, TileXY(22, 20), dearer, false).Succeeded());
	CHECK(CompanyMoney() == money - convert.GetCost());
	CHECK(PieceAt(TileXY(21, 20))->road[to_underlying(RoadTramType::Road)].type == dearer);
	CHECK(PieceAt(TileXY(24, 20))->road[to_underlying(RoadTramType::Road)].type == ROADTYPE_ROAD);
	CHECK(Command<Commands::ConvertUndergroundRoad>::Do(Execute, start, TileXY(22, 20), dearer, false).GetErrorMessage() == STR_ERROR_NO_SUITABLE_ROAD);
	/* Building the plain type over the dearer one keeps the dearer. */
	REQUIRE(Build(start, ROADTYPE_ROAD, ROAD_X).Succeeded());
	CHECK(PieceAt(start)->road[to_underlying(RoadTramType::Road)].type == dearer);

	REQUIRE(Drag(start, TileXY(21, 20), ROADTYPE_TRAM, Axis::X).Succeeded());
	REQUIRE(RemoveDrag(start, TileXY(27, 20), ROADTYPE_ROAD, Axis::X).Succeeded());
	CHECK(Bits(TileXY(24, 20), RoadTramType::Road).None());
	CHECK(Bits(start, RoadTramType::Tram) == RoadBits{RoadBit::SW});
	REQUIRE(Command<Commands::ClearUndergroundArea>::Do(Execute, start, TileXY(27, 22), false).Succeeded());
	CHECK(GetUndergroundPieces().empty());
}

TEST_CASE("A road or tram ramp takes one tile more than its height, at the stated price", "[underground][road]")
{
	UndergroundFixture fixture;
	const uint height = GENERATE(0, 2, 12, 53);
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const RoadType rt = GENERATE(from_range(BOTH));
	const RoadType other = rt == ROADTYPE_ROAD ? ROADTYPE_TRAM : ROADTYPE_ROAD;
	const RoadTramType rtt = GetRoadTramType(rt);
	const RoadTramType other_rtt = GetRoadTramType(other);
	CAPTURE(height, to_underlying(down), to_underlying(rt));
	const TestRamp ramp = MakeTestRamp(down, height);
	ShapeHill(ramp);
	const auto before = MapArrays();
	Company::Get(_current_company)->money = 100000000;
	const Money tiles = height + 1;
	const RoadBits along = AxisToRoadBits(DiagDirToAxis(down));

	CommandCost quote = BuildRoadRamp(ramp, rt, Quote);
	REQUIRE(quote.Succeeded());
	CHECK(quote.GetCost() == tiles * RampTilePrice(rt) + _price[Price::BuildTunnel]);
	CHECK(GetUndergroundPieces().empty());
	Money money = CompanyMoney();
	REQUIRE(BuildRoadRamp(ramp, rt).Succeeded());
	CHECK(CompanyMoney() == money - quote.GetCost());
	REQUIRE(GetUndergroundPieces().size() == height + 1);
	for (uint i = 0; i <= height; i++) {
		const UndergroundPiece *piece = PieceAt(ramp.Tile(i));
		REQUIRE(piece != nullptr);
		CHECK(piece->kind == UndergroundKind::Ramp);
		CHECK(piece->ramp_top == height - i);
		CHECK(piece->rail.tracks.None());
		CHECK(piece->road[to_underlying(rtt)].bits == along);
		CHECK(piece->road[to_underlying(rtt)].type == rt);
		CHECK(piece->road[to_underlying(rtt)].owner == _current_company);
		CHECK(piece->road[to_underlying(other_rtt)].bits.None());
	}
	auto changed = MapArrays();
	changed[ramp.mouth.base()] = before[ramp.mouth.base()];
	CHECK(changed == before);
	CHECK(AreRampsWhole());
	CHECK(IsUndergroundSupported());
	const auto one = GetUndergroundPieces();

	/* The last kind goes only with the ramp. */
	CHECK(RemoveOnSurface(ramp, rt).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	CHECK(Remove(ramp.Tile(height), rtt, ROAD_ALL).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	CHECK(Build(ramp.Tile(height), rt, along).GetErrorMessage() == STR_ERROR_ALREADY_BUILT);
	CHECK(GetUndergroundPieces() == one);

	/* The second kind is added from the mouth or from below, for the tiles and no second tunnel price. */
	const bool from_mouth = GENERATE(true, false);
	CAPTURE(from_mouth);
	auto add = [&](DoCommandFlags flags) {
		return from_mouth ? BuildSurface(ramp.mouth, other, OuterBit(ramp), DoCommandFlags{flags}.Set(DoCommandFlag::Auto)) : Build(ramp.Tile(height), other, along, flags);
	};
	quote = add(Quote);
	REQUIRE(quote.Succeeded());
	CHECK(quote.GetCost() == tiles * RampTilePrice(other));
	CHECK(GetUndergroundPieces() == one);
	money = CompanyMoney();
	REQUIRE(add(Execute).Succeeded());
	CHECK(CompanyMoney() == money - quote.GetCost());
	for (uint i = 0; i <= height; i++) {
		CHECK(Bits(ramp.Tile(i), rtt) == along);
		CHECK(Bits(ramp.Tile(i), other_rtt) == along);
	}
	CHECK(AreRampsWhole());
	CHECK(IsUndergroundSupported());
	const auto both = GetUndergroundPieces();

	/* Each remove tool takes its own kind off the whole ramp, from either level. */
	const bool remove_from_mouth = GENERATE(true, false);
	CAPTURE(remove_from_mouth);
	auto remove = [&](DoCommandFlags flags) {
		return remove_from_mouth ? RemoveOnSurface(ramp, rt, flags) : Remove(ramp.Tile(height), rtt, ROAD_ALL, flags);
	};
	quote = remove(Quote);
	REQUIRE(quote.Succeeded());
	CHECK(quote.GetCost() == tiles * RampKindClearPrice(rt));
	CHECK(GetUndergroundPieces() == both);
	money = CompanyMoney();
	REQUIRE(remove(Execute).Succeeded());
	CHECK(CompanyMoney() == money - quote.GetCost());
	REQUIRE(GetUndergroundPieces().size() == height + 1);
	for (uint i = 0; i <= height; i++) {
		CHECK(Bits(ramp.Tile(i), rtt).None());
		CHECK(Bits(ramp.Tile(i), other_rtt) == along);
	}
	CHECK(AreRampsWhole());

	/* Dynamite takes what is left. */
	money = CompanyMoney();
	REQUIRE(Command<Commands::LandscapeClear>::Do(Execute, ramp.mouth).Succeeded());
	CHECK(CompanyMoney() == money - (height + 2) * _price[Price::ClearTunnel]);
	CHECK(GetUndergroundPieces().empty());
	CHECK(IsTileType(ramp.mouth, TileType::Clear));
}

TEST_CASE("A ramp with road and tram belongs to each owner by kind", "[underground][road]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 3);
	ShapeHill(ramp);
	const CompanyID owner = _current_company;
	const CompanyID rival = fixture.MakeCompany()->index;
	REQUIRE(BuildRoadRamp(ramp, ROADTYPE_ROAD).Succeeded());

	/* As in a tunnel, another company may add the other kind, but touches nothing of the owner's. */
	_current_company = rival;
	CHECK(RemoveOnSurface(ramp, ROADTYPE_ROAD).GetErrorMessage() == STR_ERROR_OWNED_BY);
	REQUIRE(BuildSurface(ramp.mouth, ROADTYPE_TRAM, OuterBit(ramp)).Succeeded());
	const auto pieces = GetUndergroundPieces();
	CHECK(RemoveOnSurface(ramp, ROADTYPE_ROAD).GetErrorMessage() == STR_ERROR_OWNED_BY);
	CHECK(Command<Commands::LandscapeClear>::Do(Execute, ramp.mouth).GetErrorMessage() == STR_ERROR_OWNED_BY);
	CHECK(Command<Commands::ClearUndergroundArea>::Do(Execute, ramp.Tile(1), ramp.Tile(1), false).GetErrorMessage() == STR_ERROR_OWNED_BY);
	_current_company = owner;
	CHECK(RemoveOnSurface(ramp, ROADTYPE_TRAM).GetErrorMessage() == STR_ERROR_OWNED_BY);
	CHECK(Command<Commands::LandscapeClear>::Do(Execute, ramp.mouth).GetErrorMessage() == STR_ERROR_OWNED_BY);
	CHECK(GetUndergroundPieces() == pieces);
	CHECK(RemoveOnSurface(ramp, ROADTYPE_ROAD).Succeeded());
}

TEST_CASE("Road commands and rail commands leave ramps of the other sort alone", "[underground][road]")
{
	UndergroundFixture fixture;
	const TestRamp road = MakeTestRamp(DiagDirection::SW, 3);
	ShapeHill(road);
	const TestRamp rail{TileXY(4, 40), DiagDirection::SW, 3};
	RaiseEdge(rail.mouth, rail.down, 4);
	REQUIRE(BuildRoadRamp(road, ROADTYPE_ROAD).Succeeded());
	REQUIRE(BuildTestRamp(rail).Succeeded());
	const auto pieces = GetUndergroundPieces();
	const auto surface = MapArrays();
	const Money money = CompanyMoney();

	CHECK(Build(rail.Tile(1), ROADTYPE_ROAD, ROAD_X).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	CHECK(BuildSurface(rail.mouth, ROADTYPE_ROAD, OuterBit(rail)).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	CHECK(RemoveOnSurface(rail, ROADTYPE_ROAD).GetErrorMessage() == STR_ERROR_THERE_IS_NO_ROAD);
	CHECK(Command<Commands::ConvertRoad>::Do(Execute, rail.mouth, rail.mouth, ROADTYPE_ROAD, false).Failed());
	/* Across the ramp, on the mouth or below, nothing can be added. */
	CHECK(Build(road.Tile(1), ROADTYPE_TRAM, ROAD_Y).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	CHECK(BuildSurface(road.mouth, ROADTYPE_TRAM, ROAD_Y).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	CHECK(BuildSurface(road.mouth, ROADTYPE_ROAD, OuterBit(road)).GetErrorMessage() == STR_ERROR_ALREADY_BUILT);
	CHECK(Command<Commands::BuildUndergroundRail>::Do(Execute, road.Tile(1), RAILTYPE_RAIL, Track::X).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	CHECK(Command<Commands::BuildRail>::Do(Player, road.mouth, RAILTYPE_RAIL, Track::X, false).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	CHECK(Command<Commands::RemoveRail>::Do(Execute, road.mouth, Track::X).Failed());
	CHECK(Command<Commands::ConvertRail>::Do(Execute, road.mouth, road.mouth, RAILTYPE_ELECTRIC, false).Failed());
	CHECK(Command<Commands::ConvertUndergroundRail>::Do(Execute, road.mouth, road.Tile(3), RAILTYPE_ELECTRIC, false).Failed());
	CHECK(GetUndergroundPieces() == pieces);
	CHECK(MapArrays() == surface);
	CHECK(CompanyMoney() == money);
}

TEST_CASE("A drag over a ramp adds or takes its kind once", "[underground][road]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 3);
	ShapeHill(ramp);
	REQUIRE(BuildRoadRamp(ramp, ROADTYPE_ROAD).Succeeded());

	/* From the lower end along the plane. */
	REQUIRE(Drag(ramp.Tile(4), ramp.Tile(5), ROADTYPE_ROAD, Axis::X).Succeeded());
	CHECK(Bits(ramp.Tile(4), RoadTramType::Road) == ROAD_X);

	/* The ramp's tiles once, the plane's two as ever. */
	CommandCost quote = Drag(ramp.Tile(1), ramp.Tile(5), ROADTYPE_TRAM, Axis::X, Quote);
	REQUIRE(quote.Succeeded());
	CHECK(quote.GetCost() == 4 * RampTilePrice(ROADTYPE_TRAM) + 3 * PiecePrice(ROADTYPE_TRAM));
	Money money = CompanyMoney();
	REQUIRE(Drag(ramp.Tile(1), ramp.Tile(5), ROADTYPE_TRAM, Axis::X).Succeeded());
	CHECK(CompanyMoney() == money - quote.GetCost());
	CHECK(Bits(ramp.mouth, RoadTramType::Tram) == ROAD_X);

	quote = RemoveDrag(ramp.mouth, ramp.Tile(5), ROADTYPE_TRAM, Axis::X, Quote);
	REQUIRE(quote.Succeeded());
	CHECK(quote.GetCost() == 4 * RampKindClearPrice(ROADTYPE_TRAM) + 3 * (RoadClearCost(ROADTYPE_TRAM) + _price[Price::ClearTunnel] / 2));
	money = CompanyMoney();
	REQUIRE(RemoveDrag(ramp.mouth, ramp.Tile(5), ROADTYPE_TRAM, Axis::X).Succeeded());
	CHECK(CompanyMoney() == money - quote.GetCost());
	CHECK(Bits(ramp.mouth, RoadTramType::Tram).None());
	CHECK(Bits(ramp.Tile(4), RoadTramType::Tram).None());
}

TEST_CASE("Converting any tile of a road ramp converts all of it", "[underground][road]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SE, 4);
	ShapeHill(ramp);
	REQUIRE(BuildRoadRamp(ramp, ROADTYPE_ROAD).Succeeded());
	const RoadType dearer = AddRoadType();
	const Money price = 5 * 2 * RoadConvertCost(ROADTYPE_ROAD, dearer);
	const bool from_mouth = GENERATE(true, false);
	auto convert = [&](DoCommandFlags flags) {
		return from_mouth ? Command<Commands::ConvertRoad>::Do(flags, ramp.mouth, ramp.mouth, dearer, false) :
				Command<Commands::ConvertUndergroundRoad>::Do(flags, ramp.Tile(2), ramp.Tile(3), dearer, false);
	};
	CHECK(convert(Quote).GetCost() == price);
	CHECK(PieceAt(ramp.mouth)->road[to_underlying(RoadTramType::Road)].type == ROADTYPE_ROAD);
	REQUIRE(convert(Execute).Succeeded());
	for (uint i = 0; i <= 4; i++) CHECK(PieceAt(ramp.Tile(i))->road[to_underlying(RoadTramType::Road)].type == dearer);
	CHECK(convert(Execute).GetErrorMessage() == STR_ERROR_NO_SUITABLE_ROAD);
	CHECK(AreRampsWhole());
}

TEST_CASE("A road meets the mouth of its ramp as it meets a tunnel mouth", "[underground][road]")
{
	UndergroundFixture fixture;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const RoadType rt = GENERATE(from_range(BOTH));
	const RoadTramType rtt = GetRoadTramType(rt);
	CAPTURE(to_underlying(down), to_underlying(rt));
	const TestRamp ramp{TileXY(32, 32), down, 2};
	ShapeHill(ramp);
	REQUIRE(BuildRoadRamp(ramp, rt).Succeeded());
	const TileIndex front = ramp.mouth - TileOffsByDiagDir(down);
	const RoadBits towards = DiagDirToRoadBits(down);

	CHECK(GetAnyRoadBits(ramp.mouth, rtt) == OuterBit(ramp));
	CHECK(GetAnyRoadBits(ramp.mouth, rtt, true) == AxisToRoadBits(DiagDirToAxis(down)));
	CHECK(GetAnyRoadBits(ramp.mouth, rtt == RoadTramType::Road ? RoadTramType::Tram : RoadTramType::Road).None());
	CHECK(GetTileRailType(ramp.mouth) == INVALID_RAILTYPE);
	/* A town that tidies up keeps the piece that leads into the mouth. */
	CHECK(CleanUpRoadBits(front, towards) == towards);

	/* A drag that ends in front of the mouth reaches it with a whole piece. */
	const TileIndex start = front - TileOffsByDiagDir(down);
	REQUIRE(Command<Commands::BuildRoadLong>::Do(Player, front, start, rt, DiagDirToAxis(down), {}, false, false, false).Succeeded());
	CHECK(GetRoadBits(front, rtt) == AxisToRoadBits(DiagDirToAxis(down)));
}

TEST_CASE("A road or tram mouth is protected as a rail mouth is, and takes no one-way", "[underground][road]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 2);
	ShapeHill(ramp);
	REQUIRE(BuildRoadRamp(ramp, ROADTYPE_ROAD).Succeeded());
	const auto surface = MapArrays();
	const auto pieces = GetUndergroundPieces();

	CHECK(Command<Commands::LandscapeClear>::Do(Player, ramp.mouth).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	CHECK(BuildSurface(ramp.mouth, ROADTYPE_ROAD, OuterBit(ramp), Player, DisallowedRoadDirection::Northbound).Failed());
	CHECK(MapArrays() == surface);
	CHECK(GetUndergroundPieces() == pieces);
}

TEST_CASE("A road or tram ramp is refused like a rail ramp", "[underground][road]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 3);
	ShapeHill(ramp);
	const RoadType rt = GENERATE(from_range(BOTH));
	const auto before = MapArrays();

	SECTION("a type the company does not have") {
		Company::Get(_current_company)->avail_roadtypes = {};
		CHECK(BuildRoadRamp(ramp, rt).Failed());
		CHECK(GetUndergroundPieces().empty());
	}
	SECTION("underground road on the way") {
		REQUIRE(Build(ramp.Tile(2), rt, ROAD_Y).Succeeded());
		CHECK(BuildRoadRamp(ramp, rt).GetErrorMessage() == STR_ERROR_UNDERGROUND_IN_THE_WAY);
	}
	SECTION("a rail ramp on the tile") {
		REQUIRE(BuildTestRamp(ramp).Succeeded());
		CHECK(BuildRoadRamp(ramp, rt).GetErrorMessage() == STR_ERROR_ANOTHER_RAMP_IN_THE_WAY);
		return;
	}
	CHECK(MapArrays() == before);
}
