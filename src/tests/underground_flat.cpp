/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_flat.cpp Ramps on flat ground: which way the land is shaped, and whose road may go down with it. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../clear_map.h"
#include "../landscape_cmd.h"
#include "../object_base.h"
#include "../rail_map.h"
#include "../road_map.h"
#include "../roadveh.h"
#include "../town.h"
#include "../town_map.h"
#include "../tree_map.h"
#include "../underground/underground_ramp.h"
#include "../vehicle_func.h"
#include "../table/strings.h"
#include "underground_ramp_util.h"
#include "../pathfinder/yapf/yapf_costcache.hpp"
#include "../safeguards.h"

namespace {

constexpr auto Execute = DoCommandFlag::Execute;
constexpr auto Quote = DoCommandFlag::QueryCost;
constexpr std::array<DiagDirection, 4> DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

/** Flat ground at one height, with a mouth that has room for a long ramp, the tile the way comes from and the tiles around. */
struct FlatFixture : UndergroundFixture {
	AutoRestoreBackup<Money> terraform{_price[Price::Terraform], Money{1000}};
	AutoRestoreBackup<Money> foundation{_price[Price::BuildFoundation], Money{10}};
	AutoRestoreBackup<uint8_t> limit{_settings_game.construction.map_height_limit, 60};
	AutoRestoreBackup<bool> autoslope{_settings_game.construction.autoslope, true};
	AutoRestoreBackup<bool> slopes{_settings_game.construction.build_on_slopes, true};
	AutoRestoreBackup<uint8_t> tolerance{_settings_game.difficulty.town_council_tolerance, TOWN_COUNCIL_TOLERANT};

	TileIndex mouth;
	DiagDirection down;
	uint height;
	Town *town;
	CompanyID rival;

	FlatFixture(DiagDirection down, uint height) : mouth(MakeTestRamp(down, height).mouth), down(down), height(height)
	{
		for (TileIndex tile : Map::Iterate()) SetTileHeight(tile, height);
		this->rival = this->MakeCompany()->index;
		REQUIRE(Town::CanAllocateItem());
		this->town = Town::Create(TileXY(40, 40));
		RebuildTownKdtree();
		ResetVehicleHash();
	}

	~FlatFixture()
	{
		ResetVehicleHash();
		_cleared_object_areas.clear();
	}

	/** The tile the way into the mouth comes from. */
	TileIndex Street() const { return this->mouth - TileOffsByDiagDir(this->down); }
	TileIndex Beyond() const { return this->mouth + TileOffsByDiagDir(this->down); }
	TileIndex Beside(DiagDirDiff turn) const { return this->mouth + TileOffsByDiagDir(ChangeDiagDir(this->down, turn)); }
	RoadBits Along() const { return AxisToRoadBits(DiagDirToAxis(this->down)); }

	void House(TileIndex tile) { MakeHouseTile(tile, this->town->index, 0, 0, HouseID{0}, 0, false); }

	/** Houses behind and on both sides, so that the far edge cannot rise. */
	void HousesAround()
	{
		this->House(this->Beyond());
		this->House(this->Beside(DiagDirDiff::Right90));
		this->House(this->Beside(DiagDirDiff::Left90));
	}

	void Road(Owner owner, RoadBits bits)
	{
		MakeRoadNormal(this->Street(), bits, ROADTYPE_ROAD, INVALID_ROADTYPE, this->town->index, owner, OWNER_NONE);
	}

	void Rating(int rating)
	{
		this->town->ratings[_current_company] = rating;
		this->town->have_ratings.Set(_current_company);
	}

	CommandCost Build(DoCommandFlags flags = Execute)
	{
		return Command<Commands::BuildRamp>::Do(flags, this->mouth, this->down, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE);
	}

	Money RampPrice(uint h) const { return (h + 1) * (_price[Price::BuildTunnel] + RailBuildCost(RAILTYPE_RAIL)) + _price[Price::BuildTunnel]; }

	/** A quote that changes nothing, and a build that charges it. */
	Money BuildAsQuoted()
	{
		const auto before = MapArrays();
		const int rating = this->town->ratings[_current_company];
		CommandCost quote = this->Build(Quote);
		REQUIRE(quote.Succeeded());
		CHECK(MapArrays() == before);
		CHECK(GetUndergroundPieces().empty());

		const Money money = Company::Get(_current_company)->money;
		CommandCost built = this->Build();
		REQUIRE(built.Succeeded());
		CHECK(built.GetCost() == quote.GetCost());
		CHECK(Company::Get(_current_company)->money == money - quote.GetCost());
		CHECK(this->town->ratings[_current_company] == rating);
		return quote.GetCost();
	}

	/** The command refuses, and land, pieces, money, rating and the list of cleared objects stay. */
	void Refused(StringID message)
	{
		const auto before = MapArrays();
		const auto pieces = GetUndergroundPieces();
		const Money money = Company::Get(_current_company)->money;
		const int rating = this->town->ratings[_current_company];
		for (DoCommandFlags flags : {DoCommandFlags{Quote}, DoCommandFlags{Execute}}) {
			CommandCost result = this->Build(flags);
			REQUIRE(result.Failed());
			if (message != INVALID_STRING_ID) CHECK(result.GetErrorMessage() == message);
		}
		CHECK(MapArrays() == before);
		CHECK(GetUndergroundPieces() == pieces);
		CHECK(Company::Get(_current_company)->money == money);
		CHECK(this->town->ratings[_current_company] == rating);

		/* Within another command the game does not empty the list, so the ramp has to leave it as it found it. */
		RecursiveCommandCounter nested{};
		_cleared_object_areas.clear();
		_cleared_object_areas.emplace_back(TileIndex{0}, TileArea(TileIndex{0}, 1, 1));
		CHECK(this->Build(Quote).Failed());
		CHECK(_cleared_object_areas.size() == 1);
		_cleared_object_areas.clear();
	}

	/** The mouth is a slope up the way down, with its way in at a height. */
	void CheckMouth(uint way_in)
	{
		REQUIRE(IsRampMouthTile(this->mouth));
		const auto [slope, z] = GetTileSlopeZ(this->mouth);
		CHECK(slope == InclinedSlope(this->down));
		CHECK(z == static_cast<int>(way_in));
		CHECK(GetUndergroundPieces().size() == way_in + 1);
		CHECK(PieceAt(this->mouth)->ramp_top == way_in);
		/* What the check after loading asks of every ramp. */
		CHECK(AreRampsWhole());
	}
};

} // namespace

TEST_CASE("With free land around, the far edge of a flat tile rises into a mouth", "[underground][flat]")
{
	const uint height = GENERATE(0, 2, 12, 53);
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(height, to_underlying(down));
	FlatFixture f(down, height);
	f.Road(OWNER_TOWN, f.Along());
	const auto street = MapArrays()[f.Street().base()];

	CHECK(f.BuildAsQuoted() == f.RampPrice(height) + 2 * _price[Price::Terraform]);
	f.CheckMouth(height);
	CHECK(MapArrays()[f.Street().base()] == street);
	CHECK(GetTileSlope(f.Street()) == SLOPE_FLAT);
}

TEST_CASE("With houses behind and beside, the near edge and the street sink", "[underground][flat]")
{
	const uint height = GENERATE(1, 2, 12, 53);
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(height, to_underlying(down));
	FlatFixture f(down, height);
	f.HousesAround();
	f.Rating(RATING_ROAD_NEEDED_NEUTRAL);

	const uint whose = GENERATE(0, 1, 2);
	const Owner road_owner = whose == 0 ? Owner{_current_company} : (whose == 1 ? OWNER_TOWN : OWNER_NONE);
	CAPTURE(road_owner.base());
	f.Road(road_owner, f.Along());

	const Money price = f.BuildAsQuoted();
	CHECK(price >= f.RampPrice(height - 1) + 2 * _price[Price::Terraform]);
	f.CheckMouth(height - 1);
	CHECK(IsNormalRoadTile(f.Street()));
	CHECK(GetRoadOwner(f.Street(), RoadTramType::Road) == road_owner);
	CHECK(GetAllRoadBits(f.Street()) == f.Along());
	const auto [slope, z] = GetTileSlopeZ(f.Street());
	CHECK(slope == InclinedSlope(ReverseDiagDir(down)));
	CHECK(z == static_cast<int>(height - 1));
	CHECK(IsTileType(f.Beyond(), TileType::House));
}

TEST_CASE("A street that comes down to the tile goes flat when the near edge sinks", "[underground][flat]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	FlatFixture f(down, 2);
	f.HousesAround();
	f.Road(OWNER_NONE, f.Along());
	/* The far end of the street is a step lower than the tile. */
	const TileIndex before = f.Street() - TileOffsByDiagDir(down);
	RaiseEdge(before, down, 1);
	RaiseEdge(before, ReverseDiagDir(down), 1);
	REQUIRE(GetTileSlope(f.Street()) == InclinedSlope(down));

	f.BuildAsQuoted();
	f.CheckMouth(1);
	CHECK(GetTileSlopeZ(f.Street()) == std::make_tuple(SLOPE_FLAT, 1));
	CHECK(GetAllRoadBits(f.Street()) == f.Along());
}

TEST_CASE("The route search hears of track that goes flat when the near edge sinks", "[underground][flat]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	FlatFixture f(down, 2);
	f.HousesAround();
	MakeRailNormal(f.Street(), _current_company, DiagDirToDiagTrack(down), RAILTYPE_RAIL);
	/* The far end of the track is a step lower than the tile. */
	const TileIndex before = f.Street() - TileOffsByDiagDir(down);
	RaiseEdge(before, down, 1);
	RaiseEdge(before, ReverseDiagDir(down), 1);
	REQUIRE(GetTileSlope(f.Street()) == InclinedSlope(down));
	const int changes = CSegmentCostCacheBase::s_rail_change_counter;

	f.BuildAsQuoted();
	REQUIRE(GetTileSlope(f.Street()) == SLOPE_FLAT);
	/* Its cached costs hold the slope; a player who joins would not have them. */
	CHECK(CSegmentCostCacheBase::s_rail_change_counter > changes);
}

TEST_CASE("The end of a street goes down as a whole tile", "[underground][flat]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	FlatFixture f(down, 2);
	f.HousesAround();
	const bool near_half = GENERATE(true, false);
	const DiagDirection side = near_half ? down : ReverseDiagDir(down);
	CAPTURE(to_underlying(down), to_underlying(side));
	f.Road(Owner{_current_company}, DiagDirToRoadBits(side));
	Company *company = Company::Get(_current_company);
	company->infrastructure.road[ROADTYPE_ROAD] = 1;

	const Money price = f.BuildAsQuoted();
	CHECK(price >= f.RampPrice(1) + 2 * _price[Price::Terraform] + RoadBuildCost(ROADTYPE_ROAD));
	CHECK(GetAllRoadBits(f.Street()) == f.Along());
	CHECK(company->infrastructure.road[ROADTYPE_ROAD] == 2);
}

TEST_CASE("A road or tram ramp shapes flat ground like a rail ramp", "[underground][flat]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const RoadType type = GENERATE(ROADTYPE_ROAD, ROADTYPE_TRAM);
	CAPTURE(to_underlying(down), type);
	FlatFixture f(down, 2);
	f.HousesAround();
	f.Road(OWNER_NONE, f.Along());

	REQUIRE(Command<Commands::BuildRamp>::Do(Execute, f.mouth, down, TransportType::Road, INVALID_RAILTYPE, type).Succeeded());
	f.CheckMouth(1);
	CHECK(PieceAt(f.mouth)->road[to_underlying(GetRoadTramType(type))].type == type);
	CHECK(GetTileSlope(f.Street()) == InclinedSlope(ReverseDiagDir(down)));
}

TEST_CASE("Straight track of the builder goes down like a road", "[underground][flat]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	FlatFixture f(down, 2);
	f.HousesAround();
	MakeRailNormal(f.Street(), _current_company, DiagDirToDiagTrack(down), RAILTYPE_RAIL);

	f.BuildAsQuoted();
	f.CheckMouth(1);
	CHECK(IsPlainRailTile(f.Street()));
	CHECK(GetTrackBits(f.Street()) == DiagDirToDiagTrack(down));
	CHECK(GetTileSlope(f.Street()) == InclinedSlope(ReverseDiagDir(down)));
}

TEST_CASE("Another company's road or track never goes down", "[underground][flat]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	FlatFixture f(down, 2);
	f.HousesAround();
	f.Rating(RATING_MAXIMUM);

	SECTION("road") {
		f.Road(f.rival, f.Along());
		f.Refused(STR_ERROR_OWNED_BY);
	}
	SECTION("track") {
		MakeRailNormal(f.Street(), f.rival, DiagDirToDiagTrack(down), RAILTYPE_RAIL);
		f.Refused(STR_ERROR_OWNED_BY);
	}
	SECTION("tram track in a town's street") {
		MakeRoadNormal(f.Street(), f.Along(), ROADTYPE_ROAD, ROADTYPE_TRAM, f.town->index, OWNER_TOWN, f.rival);
		f.Refused(STR_ERROR_OWNED_BY);
	}
}

TEST_CASE("A town's street goes down at the rating limit and not one point below", "[underground][flat]")
{
	FlatFixture f(DiagDirection::SW, 2);
	f.HousesAround();
	f.Road(OWNER_TOWN, f.Along());

	f.Rating(RATING_ROAD_NEEDED_NEUTRAL - 1);
	f.Refused(STR_ERROR_LOCAL_AUTHORITY_REFUSES_TO_ALLOW_THIS);

	f.Rating(RATING_ROAD_NEEDED_NEUTRAL);
	f.BuildAsQuoted();
	CHECK(GetRoadOwner(f.Street(), RoadTramType::Road) == OWNER_TOWN);
	CHECK(GetTownIndex(f.Street()) == f.town->index);
}

TEST_CASE("The street in front stays when something is on it or it cannot follow", "[underground][flat]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	FlatFixture f(down, 2);
	f.HousesAround();
	f.Road(OWNER_NONE, f.Along());

	SECTION("a vehicle on it") {
		REQUIRE(RoadVehicle::CanAllocateItem());
		RoadVehicle *v = RoadVehicle::Create();
		v->tile = f.Street();
		v->x_pos = TileX(v->tile) * TILE_SIZE + TILE_SIZE / 2;
		v->y_pos = TileY(v->tile) * TILE_SIZE + TILE_SIZE / 2;
		v->z_pos = 2 * TILE_HEIGHT;
		v->UpdatePosition();
		f.Refused(STR_ERROR_ROAD_VEHICLE_IN_THE_WAY);
	}
	SECTION("road works") {
		StartRoadWorks(f.Street());
		f.Refused(STR_ERROR_ROAD_WORKS_IN_PROGRESS);
	}
	SECTION("the next point is a step higher") {
		const TileIndex before = f.Street() - TileOffsByDiagDir(down);
		RaiseEdge(before, down, 3);
		RaiseEdge(before, ReverseDiagDir(down), 3);
		REQUIRE(GetTileSlope(f.Street()) == InclinedSlope(ReverseDiagDir(down)));
		f.Refused(STR_ERROR_MUST_REMOVE_ROAD_FIRST);
	}
	SECTION("a junction is not a straight road, and the game keeps its slope") {
		f.Road(OWNER_NONE, ROAD_ALL);
		f.Refused(INVALID_STRING_ID);
	}
}

TEST_CASE("Flat ground at height 0 between houses cannot be shaped", "[underground][flat]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	FlatFixture f(down, 0);
	f.HousesAround();
	f.Road(OWNER_TOWN, f.Along());
	f.Rating(RATING_MAXIMUM);
	f.Refused(STR_ERROR_BUILDING_MUST_BE_DEMOLISHED);
}

TEST_CASE("A ramp on flat ground is refused whole", "[underground][flat]")
{
	FlatFixture f(DiagDirection::SW, 2);

	SECTION("underground track along the run, with the land free to rise") {
		REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, f.Beyond(), RAILTYPE_RAIL, Track::Y).Succeeded());
		f.Refused(STR_ERROR_UNDERGROUND_IN_THE_WAY);
	}
	SECTION("underground track along the run, with the street to sink") {
		f.HousesAround();
		f.Road(OWNER_NONE, f.Along());
		REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, f.Beyond(), RAILTYPE_RAIL, Track::Y).Succeeded());
		f.Refused(STR_ERROR_UNDERGROUND_IN_THE_WAY);
	}
	SECTION("money for the ramp but not for the land") {
		Company::Get(_current_company)->money = f.RampPrice(2);
		const auto before = MapArrays();
		CHECK(f.Build().Failed());
		CHECK(MapArrays() == before);
		CHECK(GetUndergroundPieces().empty());
	}
}

TEST_CASE("Trees on the mouth are paid for once", "[underground][flat]")
{
	FlatFixture f(DiagDirection::SW, 2);
	f.HousesAround();
	f.Road(OWNER_NONE, f.Along());
	MakeTree(f.mouth, TREE_TEMPERATE, 0, TreeGrowthStage::Grown, TreeGround::Grass, 3);
	f.BuildAsQuoted();
	f.CheckMouth(1);
}

/* Clearing trees costs rating, and as with the game's own tools what comes after in the same command sees that. */
TEST_CASE("Trees on the mouth count against the town's rating before its street is asked for", "[underground][flat]")
{
	FlatFixture f(DiagDirection::SW, 2);
	AutoRestoreBackup<uint8_t> authority(_settings_game.economy.dist_local_authority, 200);
	f.HousesAround();
	f.Road(OWNER_TOWN, f.Along());
	MakeTree(f.mouth, TREE_TEMPERATE, 3, TreeGrowthStage::Grown, TreeGround::Grass, 3);

	f.Rating(RATING_ROAD_NEEDED_NEUTRAL - RATING_TREE_DOWN_STEP - 1);
	f.Refused(STR_ERROR_LOCAL_AUTHORITY_REFUSES_TO_ALLOW_THIS);

	f.Rating(RATING_ROAD_NEEDED_NEUTRAL - RATING_TREE_DOWN_STEP);
	REQUIRE(f.Build().Succeeded());
	f.CheckMouth(1);
	/* The trees cost their rating; the street costs none. */
	CHECK(f.town->ratings[_current_company] == RATING_ROAD_NEEDED_NEUTRAL);
}

TEST_CASE("The terraforming limit stops a ramp on flat ground", "[underground][flat]")
{
	FlatFixture f(DiagDirection::SW, 2);
	Company::Get(_current_company)->terraform_limit = 1 << 16;
	f.Refused(STR_ERROR_TERRAFORM_LIMIT_REACHED);
}

TEST_CASE("Dynamite on a ramp on flat ground leaves the shaped land", "[underground][flat]")
{
	FlatFixture f(DiagDirection::SW, 2);
	f.HousesAround();
	f.Road(OWNER_NONE, f.Along());
	f.BuildAsQuoted();
	REQUIRE(Command<Commands::LandscapeClear>::Do(Execute, f.mouth).Succeeded());
	CHECK(GetUndergroundPieces().empty());
	CHECK(GetTileSlope(f.mouth) == InclinedSlope(f.down));
	CHECK(GetTileSlope(f.Street()) == InclinedSlope(ReverseDiagDir(f.down)));
}
