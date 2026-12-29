/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_tools.cpp What the ramp tool decides before the click: the way down, and a preview that is the command's own answer. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../clear_map.h"
#include "../landscape_cmd.h"
#include "../object_base.h"
#include "../rail_map.h"
#include "../road_map.h"
#include "../town.h"
#include "../town_map.h"
#include "../tree_map.h"
#include "../underground/underground_ramp_gui.h"
#include "../vehicle_func.h"
#include "../table/strings.h"
#include "underground_ramp_util.h"
#include "../safeguards.h"

namespace {

constexpr auto Quote = DoCommandFlag::QueryCost;
constexpr std::array<DiagDirection, 4> DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

/** A map at one height with a town, the tile of a mouth and its neighbours. */
struct ToolFixture : UndergroundFixture {
	AutoRestoreBackup<Money> terraform{_price[Price::Terraform], Money{1000}};
	AutoRestoreBackup<Money> foundation{_price[Price::BuildFoundation], Money{10}};
	AutoRestoreBackup<uint8_t> limit{_settings_game.construction.map_height_limit, 60};
	AutoRestoreBackup<bool> autoslope{_settings_game.construction.autoslope, true};
	AutoRestoreBackup<bool> slopes{_settings_game.construction.build_on_slopes, true};
	AutoRestoreBackup<uint8_t> tolerance{_settings_game.difficulty.town_council_tolerance, TOWN_COUNCIL_TOLERANT};

	TileIndex mouth;
	DiagDirection down;
	Town *town;
	CompanyID rival;

	ToolFixture(DiagDirection down, uint height) : mouth(MakeTestRamp(down, height).mouth), down(down)
	{
		for (TileIndex tile : Map::Iterate()) SetTileHeight(tile, height);
		this->rival = this->MakeCompany()->index;
		REQUIRE(Town::CanAllocateItem());
		this->town = Town::Create(TileXY(40, 40));
		RebuildTownKdtree();
		ResetVehicleHash();
	}

	~ToolFixture()
	{
		ResetVehicleHash();
		_cleared_object_areas.clear();
	}

	TileIndex At(DiagDirection side) const { return this->mouth + TileOffsByDiagDir(side); }
	TileIndex Street() const { return this->At(ReverseDiagDir(this->down)); }
	TileIndex Ahead(int i) const { return this->mouth + i * TileOffsByDiagDir(this->down); }

	void Road(TileIndex tile, DiagDirection towards, Owner owner)
	{
		MakeRoadNormal(tile, AxisToRoadBits(DiagDirToAxis(towards)), ROADTYPE_ROAD, INVALID_ROADTYPE, this->town->index, owner, OWNER_NONE);
	}

	void Rail(TileIndex tile, DiagDirection towards, Owner owner)
	{
		MakeRailNormal(tile, owner, TrackBits{DiagDirToDiagTrack(towards)}, RAILTYPE_RAIL);
	}

	void HousesAround()
	{
		for (TileIndex tile : {this->Ahead(1), this->At(ChangeDiagDir(this->down, DiagDirDiff::Right90)), this->At(ChangeDiagDir(this->down, DiagDirDiff::Left90))}) {
			MakeHouseTile(tile, this->town->index, 0, 0, HouseID{0}, 0, false);
		}
	}

	RampPlan Preview() const
	{
		return PreviewRamp(this->mouth, this->down, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE);
	}

	CommandCost Build(DoCommandFlags flags) const
	{
		return Command<Commands::BuildRamp>::Do(flags, this->mouth, this->down, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE);
	}

	/** The preview, which must leave everything as it was. */
	RampPlan CheckedPreview() const
	{
		const Company *company = Company::Get(_current_company);
		const auto before = MapArrays();
		const auto pieces = GetUndergroundPieces();
		const Money money = company->money;
		const int rating = this->town->ratings[_current_company];
		const uint32_t terraform_limit = company->terraform_limit;
		const uint32_t clear_limit = company->clear_limit;
		_cleared_object_areas.clear();
		_cleared_object_areas.emplace_back(TileIndex{0}, TileArea(TileIndex{0}, 1, 1));

		const RampPlan plan = this->Preview();

		CHECK(MapArrays() == before);
		CHECK(GetUndergroundPieces() == pieces);
		CHECK(company->money == money);
		CHECK(this->town->ratings[_current_company] == rating);
		CHECK(company->terraform_limit == terraform_limit);
		CHECK(company->clear_limit == clear_limit);
		CHECK(_cleared_object_areas.size() == 1);
		_cleared_object_areas.clear();
		return plan;
	}

	/** What the preview says of a ramp that fits is what the command then does. */
	void CheckFits()
	{
		const RampPlan plan = this->CheckedPreview();
		REQUIRE(plan.result.Succeeded());
		CHECK(plan.blocked == INVALID_TILE);
		CHECK(plan.price == plan.result.GetCost());

		const Money money = Company::Get(_current_company)->money;
		REQUIRE(this->Build(DoCommandFlag::Execute).Succeeded());
		CHECK(Company::Get(_current_company)->money == money - plan.price);
		CHECK(GetUndergroundPieces().size() == plan.run.size());
		for (TileIndex tile : plan.run) CHECK(PieceAt(tile) != nullptr);
	}

	/** What the preview says of a ramp that does not fit is what the command says, and the tile it marks. */
	RampPlan CheckBlocked(StringID message, TileIndex tile)
	{
		const RampPlan plan = this->CheckedPreview();
		REQUIRE(plan.result.Failed());
		const CommandCost quote = this->Build(Quote);
		REQUIRE(quote.Failed());
		CHECK(plan.result.GetErrorMessage() == quote.GetErrorMessage());
		if (message != INVALID_STRING_ID) CHECK(quote.GetErrorMessage() == message);
		CHECK(plan.blocked == tile);
		return plan;
	}
};

} // namespace

TEST_CASE("The preview of a ramp that fits is what the command builds and charges", "[underground][tools]")
{
	const uint height = GENERATE(0, 2, 12);
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const uint land = GENERATE(0, 1, 2);
	CAPTURE(height, to_underlying(down), land);
	ToolFixture f(down, height);
	f.town->ratings[_current_company] = RATING_ROAD_NEEDED_NEUTRAL;
	f.town->have_ratings.Set(_current_company);

	if (land == 0) {
		RaiseEdge(f.mouth, down, height + 1);
		const RampPlan plan = f.CheckedPreview();
		CHECK(!plan.raise.has_value());
		CHECK(plan.run.size() == height + 1);
	} else if (land == 1) {
		const RampPlan plan = f.CheckedPreview();
		CHECK(plan.raise == std::optional<bool>{true});
		CHECK(plan.street == INVALID_TILE);
		CHECK(plan.run.size() == height + 1);
	} else {
		if (height == 0) return;
		f.HousesAround();
		f.Road(f.Street(), down, OWNER_TOWN);
		const RampPlan plan = f.CheckedPreview();
		CHECK(plan.raise == std::optional<bool>{false});
		CHECK(plan.street == f.Street());
		CHECK(plan.run.size() == height);
	}
	f.CheckFits();
}

TEST_CASE("The preview shows the whole run and marks the first tile in the way", "[underground][tools]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(down));
	ToolFixture f(down, 4);

	SECTION("underground track on the run") {
		for (int i : {2, 3}) {
			REQUIRE(Command<Commands::BuildUndergroundRail>::Do(DoCommandFlag::Execute, f.Ahead(i), RAILTYPE_RAIL, Track::X).Succeeded());
		}
		const RampPlan plan = f.CheckBlocked(STR_ERROR_UNDERGROUND_IN_THE_WAY, f.Ahead(2));
		CHECK(plan.run.size() == 5);
		CHECK(plan.price > 0);
	}
	SECTION("a building on the mouth") {
		MakeHouseTile(f.mouth, f.town->index, 0, 0, HouseID{0}, 0, false);
		const RampPlan plan = f.CheckBlocked(INVALID_STRING_ID, f.mouth);
		CHECK(plan.run.size() == 5);
	}
	SECTION("a slope that leads elsewhere") {
		RaiseEdge(f.mouth, ReverseDiagDir(down), 5);
		const RampPlan plan = f.CheckBlocked(STR_ERROR_SITE_UNSUITABLE_FOR_RAMP, f.mouth);
		CHECK(plan.run.size() == 1);
		CHECK(plan.price == 0);
	}
	SECTION("another company's road that would have to sink") {
		f.HousesAround();
		f.Road(f.Street(), down, f.rival);
		f.CheckBlocked(STR_ERROR_OWNED_BY, f.Street());
	}
}

TEST_CASE("The preview takes nothing over from the command before it and lowers no rating", "[underground][tools]")
{
	ToolFixture f(DiagDirection::NE, 2);

	SECTION("a road an earlier command listed as cleared still lies behind the mouth") {
		f.Road(f.Ahead(1), DiagDirection::SE, OWNER_TOWN);
		_cleared_object_areas.emplace_back(f.Ahead(1), TileArea(f.Ahead(1), 1, 1));
		_cleared_object_areas.back().first_tile = INVALID_TILE;
		const RampPlan plan = f.Preview();
		CHECK(plan.raise == std::optional<bool>{false});
	}
	SECTION("trees on the mouth") {
		MakeTree(f.mouth, TREE_TEMPERATE, 3, TreeGrowthStage::Grown, TreeGround::Grass, 3);
		f.town->ratings[_current_company] = 0;
		f.town->have_ratings.Set(_current_company);
		CHECK(f.CheckedPreview().result.Succeeded());
		CHECK(f.town->ratings[_current_company] == 0);
		f.CheckFits();
	}
}

TEST_CASE("The preview shows the price to a company that cannot pay it", "[underground][tools]")
{
	ToolFixture f(DiagDirection::NE, 2);
	Company::Get(_current_company)->money = 0;
	const RampPlan plan = f.CheckedPreview();
	CHECK(plan.result.Succeeded());
	CHECK(plan.price > 0);
}

TEST_CASE("The way down is the slope's, else from the one way that leads there, else from the edge pointed at", "[underground][tools]")
{
	const DiagDirection side = GENERATE(from_range(DIRECTIONS));
	CAPTURE(to_underlying(side));
	ToolFixture f(DiagDirection::NE, 2);
	const DiagDirection turned = ChangeDiagDir(side, DiagDirDiff::Right90);
	/* Points at the middle of an edge of the tile: NE is x = 0 and SE is y = 15. */
	const DiagDirectionIndexArray<Point> near{Point{1, 8}, Point{8, 14}, Point{14, 8}, Point{8, 1}};
	auto rail_way = [&](Point fract) { return ChooseRampDirection(f.mouth, TransportType::Rail, fract); };
	auto road_way = [&](Point fract) { return ChooseRampDirection(f.mouth, TransportType::Road, fract); };

	/* Nothing leads there: the way in is at the edge nearest to the pointer. */
	CHECK(rail_way(near[side]) == ReverseDiagDir(side));

	f.Road(f.At(side), side, OWNER_TOWN);
	CHECK(road_way(near[turned]) == ReverseDiagDir(side));
	/* A road is no way to a rail ramp. */
	CHECK(rail_way(near[turned]) == ReverseDiagDir(turned));

	f.Rail(f.At(turned), turned, _current_company);
	CHECK(rail_way(near[side]) == ReverseDiagDir(turned));
	CHECK(road_way(near[turned]) == ReverseDiagDir(side));

	/* Two roads: the pointer decides. */
	f.Road(f.At(ReverseDiagDir(side)), side, OWNER_TOWN);
	CHECK(road_way(near[turned]) == ReverseDiagDir(turned));

	/* A road that passes by does not lead there. */
	DoClearSquare(f.At(ReverseDiagDir(side)));
	f.Road(f.At(side), turned, OWNER_TOWN);
	CHECK(road_way(near[turned]) == ReverseDiagDir(turned));

	/* A street that ends half way before the tile leads there too: it is completed when it sinks. */
	DoClearSquare(f.At(side));
	MakeRoadNormal(f.At(side), DiagDirToRoadBits(side), ROADTYPE_ROAD, INVALID_ROADTYPE, f.town->index, OWNER_TOWN, OWNER_NONE);
	CHECK(road_way(near[turned]) == ReverseDiagDir(side));

	/* A slope leaves no choice. */
	RaiseEdge(f.mouth, turned, 3);
	CHECK(rail_way(near[side]) == turned);
}
