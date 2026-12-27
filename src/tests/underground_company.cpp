/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_company.cpp What a company owns underground: the counts it pays for, buy-out and bankruptcy. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_ramp_util.h"
#include "underground_save_util.h"

#include "../company_cmd.h"
#include "../economy_cmd.h"
#include "../landscape_cmd.h"
#include "../rail_cmd.h"
#include "../road.h"
#include "../road_cmd.h"
#include "../road_internal.h"
#include "../saveload/saveload_internal.h"
#include "../strings_func.h"
#include "../timer/timer_game_economy.h"
#include "../timer/timer_manager.h"
#include "../tunnelbridge_cmd.h"
#include "../signal_func.h"
#include "../economy_func.h"
#include "../openttd.h"
#include "../track_func.h"
#include "../underground/underground_ramp.h"

#include <random>

#include "../safeguards.h"

extern RoadTypeInfo _roadtypes[ROADTYPE_END];
extern RoadTypes _roadtypes_road;

namespace {

constexpr auto Execute = DoCommandFlag::Execute;

/** A second road type, so that road has something to be converted to. */
RoadType AddRoadType()
{
	const RoadType rt{2};
	_roadtypes[rt] = _roadtypes[ROADTYPE_ROAD];
	_roadtypes[rt].powered_roadtypes = RoadTypes{ROADTYPE_ROAD, rt};
	_roadtypes[ROADTYPE_ROAD].powered_roadtypes.Set(rt);
	_roadtypes_road.Set(rt);
	return rt;
}

/** Two companies on flat ground two steps high, where the ramp tool shapes its own slopes. */
struct CompanyFixture : UndergroundFixture {
	AutoRestoreBackup<uint8_t> limit{_settings_game.construction.map_height_limit, 60};
	AutoRestoreBackup<bool> autoslope{_settings_game.construction.autoslope, true};
	AutoRestoreBackup<bool> slopes{_settings_game.construction.build_on_slopes, true};

	RoadType other_road;
	CompanyID first;
	CompanyID second;

	CompanyFixture()
	{
		this->other_road = AddRoadType();
		this->first = _current_company;
		this->second = this->MakeCompany()->index;
		for (CompanyID id : {this->first, this->second}) {
			Company::Get(id)->money = INT64_MAX / 4;
			/* News about a company spells its name. */
			Company::Get(id)->name = fmt::format("Company {}", id.base());
			Company::Get(id)->president_name = "President";
			Company::Get(id)->avail_roadtypes.Set(this->other_road);
		}
		for (TileIndex tile : Map::Iterate()) SetTileHeight(tile, 2);
	}
};

/** What the company should be charged for, counted here from the pieces alone. */
CompanyInfrastructure Expected(CompanyID company)
{
	CompanyInfrastructure expected{};
	for (const auto &[loc, piece] : GetUndergroundPieces()) {
		if (piece.rail.tracks.Any() && piece.rail.owner == company) {
			const uint bits = piece.rail.tracks.Count();
			expected.rail[piece.rail.type] += 4 * (TracksOverlap(piece.rail.tracks) ? bits * bits : bits);
		}
		for (const UndergroundRoad &road : piece.road) {
			if (road.bits.Any() && road.owner == company) expected.road[road.type] += 4 * road.bits.Count();
		}
	}
	return expected;
}

/** The counts kept while building must be those of the pieces, and those a loaded game would count again. */
void CheckCounts()
{
	for (const Company *c : Company::Iterate()) {
		CAPTURE(c->index.base());
		REQUIRE(c->infrastructure == Expected(c->index));
	}
	AfterLoadCompanyStats();
	for (const Company *c : Company::Iterate()) {
		CAPTURE(c->index.base());
		REQUIRE(c->infrastructure == Expected(c->index));
	}
}

const CompanyInfrastructure &Counts(CompanyID company)
{
	return Company::Get(company)->infrastructure;
}

CommandCost Rail(TileIndex tile, Track track, RailType rt = RAILTYPE_RAIL)
{
	return Command<Commands::BuildUndergroundRail>::Do(Execute, tile, rt, track);
}

CommandCost Road(TileIndex tile, RoadType rt, RoadBits bits)
{
	return Command<Commands::BuildUndergroundRoad>::Do(Execute, tile, rt, bits);
}

CommandCost Ramp(const TestRamp &ramp, TransportType transport, RailType rail, RoadType road)
{
	return Command<Commands::BuildRamp>::Do(Execute, ramp.mouth, ramp.down, transport, rail, road);
}

CommandCost Dynamite(TileIndex from, TileIndex to)
{
	return Command<Commands::ClearUndergroundArea>::Do(Execute, to, from, false);
}

/** Whether any piece or mouth still names a company. */
bool IsNamedUnderground(CompanyID company)
{
	return std::ranges::any_of(GetUndergroundPieces(), [&](const auto &entry) {
		const UndergroundPiece &piece = entry.second;
		return piece.rail.owner == company || std::ranges::any_of(piece.road, [&](const UndergroundRoad &road) { return road.owner == company; });
	});
}

/** Save, load as far as a test can, and ask what a load asks of the underground before it counts. */
void CheckLoads()
{
	const auto pieces = GetUndergroundPieces();
	const std::string data = WithUnknownChunk(Save());
	ResetUnderground();
	Map::Allocate(64, 64);
	REQUIRE(Refusal(data).find("Unknown chunk type") != std::string::npos);
	REQUIRE(GetUndergroundPieces() == pieces);
	CHECK(IsUndergroundSupported());
	CHECK(AreRampsWhole());
	AfterLoadCompanyStats();
	CheckCounts();
}

/** What a company that goes has underground, and what another has beside it. */
struct Holdings {
	TestRamp rail{TileXY(10, 10), DiagDirection::SW, 2};
	TestRamp road{TileXY(10, 20), DiagDirection::SW, 2};  ///< Road of the one that goes, tramway of the other.
	TestRamp tram{TileXY(10, 30), DiagDirection::SW, 2};  ///< Tramway of the one that goes.
	TestRamp stays{TileXY(10, 40), DiagDirection::SW, 2}; ///< Rail ramp of the other.

	TileIndex plane_rail = TileXY(30, 10);
	TileIndex plane_road = TileXY(30, 20);
	TileIndex mixed = TileXY(30, 30); ///< Road of the one that goes and tramway of the other.
	TileIndex other_rail = TileXY(30, 40);

	Holdings(CompanyID goes, CompanyID other)
	{
		FlushSignalUpdates();
		_current_company = goes;
		REQUIRE(Ramp(this->rail, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE).Succeeded());
		REQUIRE(Ramp(this->road, TransportType::Road, INVALID_RAILTYPE, ROADTYPE_ROAD).Succeeded());
		REQUIRE(Ramp(this->tram, TransportType::Road, INVALID_RAILTYPE, ROADTYPE_TRAM).Succeeded());
		REQUIRE(Rail(this->plane_rail, Track::X).Succeeded());
		REQUIRE(Rail(this->plane_rail, Track::Y).Succeeded());
		REQUIRE(Road(this->plane_road, ROADTYPE_ROAD, ROAD_ALL).Succeeded());
		REQUIRE(Road(this->mixed, ROADTYPE_ROAD, ROAD_X).Succeeded());
		FlushSignalUpdates();
		_current_company = other;
		REQUIRE(Road(this->road.mouth, ROADTYPE_TRAM, AxisToRoadBits(DiagDirToAxis(this->road.down))).Succeeded());
		REQUIRE(Ramp(this->stays, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE).Succeeded());
		REQUIRE(Road(this->mixed, ROADTYPE_TRAM, ROAD_Y).Succeeded());
		REQUIRE(Rail(this->other_rail, Track::X).Succeeded());
		CheckCounts();
	}
};

/** What must hold when a company has gone without a buyer. */
void CheckRemoved(const Holdings &h, CompanyID gone, CompanyID other)
{
	CHECK_FALSE(IsNamedUnderground(gone));
	/* Its rail ramp went as a whole, the mouth with it; its plane track too. */
	CHECK_FALSE(IsRampMouthTile(h.rail.mouth));
	CHECK(IsTileType(h.rail.mouth, TileType::Clear));
	for (uint i = 0; i <= 2; i++) CHECK(PieceAt(h.rail.Tile(i)) == nullptr);
	CHECK(PieceAt(h.plane_rail) == nullptr);
	/* Roads stay for everyone, the ramps with them. */
	for (const TestRamp *ramp : {&h.road, &h.tram}) {
		CHECK(IsRampMouthTile(ramp->mouth));
		for (uint i = 0; i <= 2; i++) REQUIRE(PieceAt(ramp->Tile(i)) != nullptr);
	}
	CHECK(PieceAt(h.road.mouth)->road[to_underlying(RoadTramType::Road)].owner == OWNER_NONE);
	CHECK(PieceAt(h.road.mouth)->road[to_underlying(RoadTramType::Tram)].owner == other);
	CHECK(PieceAt(h.tram.mouth)->road[to_underlying(RoadTramType::Tram)].owner == OWNER_NONE);
	CHECK(PieceAt(h.plane_road)->road[to_underlying(RoadTramType::Road)].owner == OWNER_NONE);
	CHECK(PieceAt(h.mixed)->road[to_underlying(RoadTramType::Road)].owner == OWNER_NONE);
	CHECK(PieceAt(h.mixed)->road[to_underlying(RoadTramType::Tram)].owner == other);
	CHECK(IsRampMouthTile(h.stays.mouth));
	CHECK(PieceAt(h.other_rail)->rail.owner == other);
	CHECK(IsUndergroundSupported());
	CHECK(AreRampsWhole());
	CheckCounts();
}

/**
 * Upkeep as the spec states it in numbers (phase 1, acceptance item 14): while building, and again when the game counts
 * afresh, as it does after loading.
 */
void CheckUpkeep(CompanyID company, uint rail, uint road, uint tram)
{
	CompanyInfrastructure stated{};
	stated.rail[RAILTYPE_RAIL] = rail;
	stated.road[ROADTYPE_ROAD] = road;
	stated.road[ROADTYPE_TRAM] = tram;
	CHECK(Counts(company) == stated);
	AfterLoadCompanyStats();
	CHECK(Counts(company) == stated);
}

/** A hill that a tunnel of five tiles, its ends included, goes through from the mouth south-westwards. */
void ShapeTunnelHill(TileIndex mouth)
{
	const TestRamp way{mouth, DiagDirection::SW, 2};
	RaiseEdge(way.Tile(0), DiagDirection::SW, 3);
	for (uint i = 1; i < 4; i++) {
		RaiseEdge(way.Tile(i), DiagDirection::NE, 3);
		RaiseEdge(way.Tile(i), DiagDirection::SW, 3);
	}
	RaiseEdge(way.Tile(4), DiagDirection::NE, 3);
}

CommandCost Tunnel(TileIndex mouth, TransportType transport, RailType rail, RoadType road)
{
	const CommandCost ret = Command<Commands::BuildTunnel>::Do(DoCommandFlags{Execute, DoCommandFlag::Auto}, mouth, transport, rail, road);
	/* A posted command empties the signal buffer itself; left full it would be read on the next test's map. */
	UpdateSignalsInBuffer();
	return ret;
}

/** Let the month end and return what a company was charged for its property. */
Money MonthlyUpkeep(CompanyID company)
{
	AutoRestoreBackup mode(_game_mode, GameMode::Normal);
	const Money before = Company::Get(company)->yearly_expenses[0][ExpensesType::Property];
	const TimerGameEconomy::Date today = TimerGameEconomy::date;
	const TimerGameEconomy::DateFract fract = TimerGameEconomy::date_fract;
	/* One tick before February. */
	TimerGameEconomy::SetDate(TimerGameEconomy::ConvertYMDToDate(TimerGameEconomy::Year{2000}, 0, 31), Ticks::DAY_TICKS - 1);
	TimerManager<TimerGameEconomy>::Elapsed({});
	TimerGameEconomy::SetDate(today, fract);
	return Company::Get(company)->yearly_expenses[0][ExpensesType::Property] - before;
}

} // namespace

TEST_CASE("Five tiles underground cost the upkeep of a tunnel of five tiles", "[underground][company]")
{
	LoadEnglish();
	CompanyFixture fixture;
	AutoRestoreBackup<uint16_t> length(_settings_game.construction.max_tunnel_length, 64);
	AutoRestoreBackup<bool> maintenance(_settings_game.economy.infrastructure_maintenance, true);
	AutoRestoreBackup<Money> rail_price(_price[Price::InfrastructureRail], Money{10000});
	AutoRestoreBackup<Money> road_price(_price[Price::InfrastructureRoad], Money{10000});
	const CompanyID tunneller = fixture.first;
	const CompanyID digger = fixture.second;
	const TransportType transport = GENERATE(TransportType::Rail, TransportType::Road);
	const bool tram = transport == TransportType::Road && GENERATE(false, true);
	const bool rail = transport == TransportType::Rail;
	const RailType rt = rail ? RAILTYPE_RAIL : INVALID_RAILTYPE;
	const RoadType road = rail ? INVALID_ROADTYPE : (tram ? ROADTYPE_TRAM : ROADTYPE_ROAD);
	CAPTURE(rail, tram);
	const uint pieces_rail = rail ? 20 : 0;
	const uint pieces_road = !rail && !tram ? 40 : 0;
	const uint pieces_tram = tram ? 40 : 0;

	/* The tunnel on the surface, the measure. */
	FlushSignalUpdates();
	_current_company = tunneller;
	const TileIndex mouth = TileXY(10, 10);
	ShapeTunnelHill(mouth);
	REQUIRE(Tunnel(mouth, transport, rt, road).Succeeded());
	REQUIRE(IsTileType(mouth + TileDiffXY(4, 0), TileType::TunnelBridge));
	CheckUpkeep(tunneller, pieces_rail, pieces_road, pieces_tram);

	FlushSignalUpdates();
	_current_company = digger;
	const TileIndex from = TileXY(30, 30);
	const TileIndex to = TileXY(34, 30);
	SECTION("five tiles of straight track, road or tram") {
		if (rail) {
			REQUIRE(Command<Commands::BuildUndergroundRailLong>::Do(Execute, to, from, RAILTYPE_RAIL, Track::X).Succeeded());
		} else {
			/* Tile by tile, as a drag over empty ground leaves half a road at each end, as on the surface. */
			for (uint i = 0; i < 5; i++) REQUIRE(Road(from + TileDiffXY(i, 0), road, ROAD_X).Succeeded());
		}
		CheckUpkeep(digger, pieces_rail, pieces_road, pieces_tram);
		const Money charged = MonthlyUpkeep(digger);
		CHECK(charged > 0);
		CHECK(charged == MonthlyUpkeep(tunneller));
		REQUIRE(Dynamite(from, to).Succeeded());
		CheckUpkeep(digger, 0, 0, 0);
	}
	SECTION("a ramp of five tiles") {
		/* Its length is the height of the ground at the mouth and one. */
		const TestRamp ramp{TileXY(10, 40), DiagDirection::SW, 4};
		for (uint x = 0; x <= Map::MaxX(); x++) {
			for (uint y = 36; y <= 46; y++) SetTileHeight(TileXY(x, y), ramp.height);
		}
		RaiseEdge(ramp.mouth, ramp.down, ramp.height + 1);
		REQUIRE(Ramp(ramp, transport, rt, road).Succeeded());
		REQUIRE(PieceAt(ramp.Tile(4)) != nullptr);
		REQUIRE(PieceAt(ramp.Tile(5)) == nullptr);
		CheckUpkeep(digger, pieces_rail, pieces_road, pieces_tram);
		REQUIRE(Dynamite(ramp.mouth, ramp.mouth).Succeeded());
		CheckUpkeep(digger, 0, 0, 0);
	}
}

TEST_CASE("One tile underground counts its pieces four times", "[underground][company]")
{
	CompanyFixture fixture;
	const CompanyID me = fixture.first;
	const TileIndex tile = TileXY(30, 30);

	const std::pair<std::vector<Track>, uint> tracks[] = {
		{{Track::Upper}, 4},
		{{Track::Upper, Track::Lower}, 8},
		{{Track::X, Track::Y}, 16},
		{{Track::X, Track::Y, Track::Upper}, 36},
		{{Track::X, Track::Y, Track::Upper, Track::Lower, Track::Left, Track::Right}, 144},
	};
	for (const auto &[built, count] : tracks) {
		CAPTURE(count);
		for (Track track : built) REQUIRE(Rail(tile, track).Succeeded());
		CheckUpkeep(me, count, 0, 0);
		REQUIRE(Dynamite(tile, tile).Succeeded());
		CheckUpkeep(me, 0, 0, 0);
	}

	const std::pair<RoadBits, uint> roads[] = {
		{RoadBits{RoadBit::NE}, 4},           ///< Half a road.
		{RoadBits{RoadBit::NE, RoadBit::SE}, 8}, ///< A bend.
		{RoadBits{RoadBit::NE, RoadBit::SE, RoadBit::SW}, 12},
		{ROAD_ALL, 16},
	};
	for (const auto &[bits, count] : roads) {
		for (RoadType rt : {ROADTYPE_ROAD, ROADTYPE_TRAM}) {
			CAPTURE(count, rt);
			REQUIRE(Road(tile, rt, bits).Succeeded());
			CheckUpkeep(me, 0, rt == ROADTYPE_ROAD ? count : 0, rt == ROADTYPE_TRAM ? count : 0);
			REQUIRE(Dynamite(tile, tile).Succeeded());
			CheckUpkeep(me, 0, 0, 0);
		}
	}

	REQUIRE(Road(tile, ROADTYPE_ROAD, ROAD_X).Succeeded());
	REQUIRE(Road(tile, ROADTYPE_TRAM, ROAD_X).Succeeded());
	CheckUpkeep(me, 0, 8, 8);
	REQUIRE(Dynamite(tile, tile).Succeeded());
	CheckUpkeep(me, 0, 0, 0);
}

TEST_CASE("Road and tram underground count for their own owners, and for no one without", "[underground][company]")
{
	LoadEnglish();
	CompanyFixture fixture;
	AutoRestoreBackup local(_local_company, COMPANY_SPECTATOR);
	const TileIndex tile = TileXY(30, 30);
	REQUIRE(Road(tile, ROADTYPE_ROAD, ROAD_X).Succeeded());
	FlushSignalUpdates();
	_current_company = fixture.second;
	REQUIRE(Road(tile, ROADTYPE_TRAM, ROAD_X).Succeeded());
	CheckUpkeep(fixture.first, 0, 8, 0);
	CheckUpkeep(fixture.second, 0, 0, 8);

	/* A company that goes leaves its road without an owner. */
	ChangeOwnershipOfCompanyItems(fixture.first, INVALID_OWNER);
	REQUIRE(PieceAt(tile)->road[to_underlying(RoadTramType::Road)].owner == OWNER_NONE);
	CheckUpkeep(fixture.first, 0, 0, 0);
	CheckUpkeep(fixture.second, 0, 0, 8);
	CheckLoads();
}

TEST_CASE("Each underground command counts what it changes", "[underground][company]")
{
	CompanyFixture fixture;
	const CompanyID me = fixture.first;
	const TileIndex tile = TileXY(30, 30);

	/* One track counts as in a tunnel, four; crossing tracks four times their square. */
	REQUIRE(Rail(tile, Track::X).Succeeded());
	CHECK(Counts(me).rail[RAILTYPE_RAIL] == 4);
	CheckCounts();
	REQUIRE(Rail(tile, Track::Y).Succeeded());
	CHECK(Counts(me).rail[RAILTYPE_RAIL] == 16);
	CheckCounts();
	REQUIRE(Command<Commands::RemoveUndergroundRail>::Do(Execute, tile, Track::X).Succeeded());
	CHECK(Counts(me).rail[RAILTYPE_RAIL] == 4);
	REQUIRE(Command<Commands::BuildUndergroundRailLong>::Do(Execute, TileXY(34, 34), TileXY(30, 34), RAILTYPE_RAIL, Track::X).Succeeded());
	CHECK(Counts(me).rail[RAILTYPE_RAIL] == 24);
	CheckCounts();
	REQUIRE(Command<Commands::ConvertUndergroundRail>::Do(Execute, TileXY(30, 34), TileXY(30, 34), RAILTYPE_ELECTRIC, false).Succeeded());
	CHECK(Counts(me).rail[RAILTYPE_ELECTRIC] == 4);
	CHECK(Counts(me).rail[RAILTYPE_RAIL] == 20);
	/* Building the better type over track converts it. */
	REQUIRE(Rail(tile, Track::X, RAILTYPE_ELECTRIC).Succeeded());
	CHECK(Counts(me).rail[RAILTYPE_ELECTRIC] == 20);
	CheckCounts();
	REQUIRE(Command<Commands::RemoveUndergroundRailLong>::Do(Execute, TileXY(34, 34), TileXY(30, 34), Track::X).Succeeded());
	REQUIRE(Dynamite(tile, tile).Succeeded());
	CHECK(Counts(me) == CompanyInfrastructure{});
	CheckCounts();

	/* Road counts four for each of its bits. */
	REQUIRE(Road(tile, ROADTYPE_ROAD, ROAD_ALL).Succeeded());
	REQUIRE(Road(tile, ROADTYPE_TRAM, ROAD_X).Succeeded());
	CHECK(Counts(me).road[ROADTYPE_ROAD] == 16);
	CHECK(Counts(me).road[ROADTYPE_TRAM] == 8);
	CheckCounts();
	REQUIRE(Command<Commands::ConvertUndergroundRoad>::Do(Execute, tile, tile, fixture.other_road, false).Succeeded());
	CHECK(Counts(me).road[fixture.other_road] == 16);
	CHECK(Counts(me).road[ROADTYPE_ROAD] == 0);
	CheckCounts();
	REQUIRE(Command<Commands::RemoveUndergroundRoad>::Do(Execute, tile, RoadTramType::Road, ROAD_Y).Succeeded());
	CHECK(Counts(me).road[fixture.other_road] == 8);
	REQUIRE(Command<Commands::BuildUndergroundRoadLong>::Do(Execute, TileXY(34, 34), TileXY(30, 34), ROADTYPE_ROAD, Axis::X, false, true).Succeeded());
	CheckCounts();
	REQUIRE(Command<Commands::RemoveUndergroundRoadLong>::Do(Execute, TileXY(34, 34), TileXY(30, 34), ROADTYPE_ROAD, Axis::X, false, true).Succeeded());
	REQUIRE(Dynamite(tile, tile).Succeeded());
	CHECK(Counts(me) == CompanyInfrastructure{});
	CheckCounts();

	/* A ramp of three tiles: four for track and eight for road a tile. */
	const TestRamp ramp{TileXY(10, 10), DiagDirection::SW, 2};
	REQUIRE(Ramp(ramp, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE).Succeeded());
	CHECK(Counts(me).rail[RAILTYPE_RAIL] == 12);
	CheckCounts();
	REQUIRE(Command<Commands::ConvertUndergroundRail>::Do(Execute, ramp.mouth, ramp.mouth, RAILTYPE_ELECTRIC, false).Succeeded());
	CHECK(Counts(me).rail[RAILTYPE_ELECTRIC] == 12);
	CheckCounts();
	REQUIRE(Command<Commands::LandscapeClear>::Do(Execute, ramp.mouth).Succeeded());
	CHECK(Counts(me) == CompanyInfrastructure{});
	CheckCounts();

	const TestRamp road{TileXY(10, 20), DiagDirection::SW, 2};
	REQUIRE(Ramp(road, TransportType::Road, INVALID_RAILTYPE, ROADTYPE_ROAD).Succeeded());
	CHECK(Counts(me).road[ROADTYPE_ROAD] == 24);
	/* The second kind, added by another company, is that company's. */
	FlushSignalUpdates();
	_current_company = fixture.second;
	REQUIRE(Road(road.Tile(1), ROADTYPE_TRAM, ROAD_X).Succeeded());
	CHECK(Counts(fixture.second).road[ROADTYPE_TRAM] == 24);
	CHECK(Counts(me).road[ROADTYPE_TRAM] == 0);
	CheckCounts();
	FlushSignalUpdates();
	_current_company = me;
	REQUIRE(Command<Commands::ConvertUndergroundRoad>::Do(Execute, road.mouth, road.mouth, fixture.other_road, false).Succeeded());
	CHECK(Counts(me).road[fixture.other_road] == 24);
	CheckCounts();
	FlushSignalUpdates();
	_current_company = fixture.second;
	REQUIRE(Command<Commands::RemoveUndergroundRoad>::Do(Execute, road.mouth, RoadTramType::Tram, ROAD_X).Succeeded());
	CHECK(Counts(fixture.second) == CompanyInfrastructure{});
	CheckCounts();
	FlushSignalUpdates();
	_current_company = me;
	REQUIRE(Dynamite(road.Tile(2), road.Tile(2)).Succeeded());
	CHECK(Counts(me) == CompanyInfrastructure{});
	CheckCounts();
}

TEST_CASE("The counts stay those of the pieces through a long series of commands", "[underground][company]")
{
	CompanyFixture fixture;
	std::mt19937 random(GENERATE(1u, 2u, 3u));
	auto pick = [&](uint n) { return static_cast<uint>(random() % n); };
	auto tile = [&]() { return TileXY(16 + pick(12), 16 + pick(12)); };
	auto near = [&](TileIndex t) { return TileXY(TileX(t) + pick(4), TileY(t) + pick(4)); };
	auto rail_type = [&]() { return pick(2) == 0 ? RAILTYPE_RAIL : RAILTYPE_ELECTRIC; };
	auto road_type = [&]() { return std::array{ROADTYPE_ROAD, fixture.other_road, ROADTYPE_TRAM}[pick(3)]; };
	auto track = [&]() { return static_cast<Track>(pick(6)); };
	auto ramp_tile = [&]() {
		std::vector<TileIndex> ramps;
		for (const auto &[loc, piece] : GetUndergroundPieces()) {
			if (piece.kind == UndergroundKind::Ramp) ramps.push_back(loc.tile);
		}
		return ramps.empty() ? tile() : ramps[pick(static_cast<uint>(ramps.size()))];
	};

	constexpr uint OPERATIONS = 14;
	std::array<uint, OPERATIONS> done{};
	for (uint step = 0; step < 6000; step++) {
		FlushSignalUpdates();
		_current_company = pick(4) == 0 ? fixture.second : fixture.first;
		const uint operation = pick(OPERATIONS);
		const TileIndex t = tile();
		const Axis axis = pick(2) == 0 ? Axis::X : Axis::Y;
		const TileIndex end = axis == Axis::X ? TileXY(TileX(t) + pick(5), TileY(t)) : TileXY(TileX(t), TileY(t) + pick(5));
		CommandCost ret = CMD_ERROR;
		switch (operation) {
			case 0: ret = Rail(t, track(), rail_type()); break;
			case 1: ret = Command<Commands::RemoveUndergroundRail>::Do(Execute, t, track()); break;
			case 2: ret = Command<Commands::BuildUndergroundRailLong>::Do(Execute, end, t, rail_type(), axis == Axis::X ? Track::X : Track::Y); break;
			case 3: ret = Command<Commands::RemoveUndergroundRailLong>::Do(Execute, end, t, axis == Axis::X ? Track::X : Track::Y); break;
			case 4: ret = Command<Commands::ConvertUndergroundRail>::Do(Execute, near(t), t, rail_type(), false); break;
			case 5: ret = Road(t, road_type(), static_cast<RoadBits>(1 + pick(15))); break;
			case 6: ret = Command<Commands::RemoveUndergroundRoad>::Do(Execute, t, pick(2) == 0 ? RoadTramType::Road : RoadTramType::Tram, static_cast<RoadBits>(1 + pick(15))); break;
			case 7: ret = Command<Commands::BuildUndergroundRoadLong>::Do(Execute, end, t, road_type(), axis, pick(2) == 0, pick(2) == 0); break;
			case 8: ret = Command<Commands::RemoveUndergroundRoadLong>::Do(Execute, end, t, road_type(), axis, pick(2) == 0, pick(2) == 0); break;
			case 9: ret = Command<Commands::ConvertUndergroundRoad>::Do(Execute, near(t), t, road_type(), false); break;
			case 10: {
				const bool rail = pick(2) == 0;
				ret = Ramp({t, static_cast<DiagDirection>(pick(4)), 0}, rail ? TransportType::Rail : TransportType::Road, rail ? rail_type() : INVALID_RAILTYPE, rail ? INVALID_ROADTYPE : road_type());
				break;
			}
			case 11: {
				const TileIndex on = ramp_tile();
				const UndergroundPiece *piece = PieceAt(on);
				if (piece == nullptr || piece->kind != UndergroundKind::Ramp) continue;
				ret = Road(on, pick(2) == 0 ? ROADTYPE_ROAD : ROADTYPE_TRAM, AxisToRoadBits(DiagDirToAxis(piece->ramp_down)));
				break;
			}
			case 12: {
				const TileIndex on = ramp_tile();
				ret = pick(2) == 0 ? Command<Commands::RemoveUndergroundRoad>::Do(Execute, on, pick(2) == 0 ? RoadTramType::Road : RoadTramType::Tram, ROAD_ALL) :
						pick(2) == 0 ? Command<Commands::ConvertUndergroundRail>::Do(Execute, on, on, rail_type(), false) :
						Command<Commands::ConvertUndergroundRoad>::Do(Execute, on, on, road_type(), false);
				break;
			}
			default: {
				const TileIndex from = pick(3) == 0 ? ramp_tile() : t;
				ret = Dynamite(from, from);
				break;
			}
		}
		if (ret.Succeeded()) done[operation]++;
		CAPTURE(step, operation);
		CheckCounts();
	}
	for (uint i = 0; i < OPERATIONS; i++) {
		CAPTURE(i);
		CHECK(done[i] > 0);
	}
	CHECK(IsUndergroundSupported());
	CheckLoads();
}

TEST_CASE("A company that is removed leaves its roads to everyone and takes its rail away", "[underground][company]")
{
	LoadEnglish();
	CompanyFixture fixture;
	AutoRestoreBackup local(_local_company, COMPANY_SPECTATOR);
	const CompanyID gone = fixture.first;
	const Holdings h(gone, fixture.second);
	const CompanyRemoveReason reason = GENERATE(CompanyRemoveReason::Bankrupt, CompanyRemoveReason::Manual, CompanyRemoveReason::Autoclean);

	FlushSignalUpdates();
	_current_company = OWNER_DEITY;
	REQUIRE(Command<Commands::CompanyControl>::Do(Execute, CompanyCtrlAction::Delete, gone, reason, ClientID::Invalid).Succeeded());
	REQUIRE_FALSE(Company::IsValidID(gone));
	CheckRemoved(h, gone, fixture.second);

	/* The next company in the same slot starts with nothing underground. */
	const Company *next = fixture.MakeCompany();
	REQUIRE(next->index == gone);
	CHECK_FALSE(IsNamedUnderground(gone));
	CHECK(next->infrastructure == CompanyInfrastructure{});
	CheckLoads();
}

/* The scenario editor's reset of the landscape removes companies without the command. */
TEST_CASE("Removing a company through its items alone removes its underground the same way", "[underground][company]")
{
	CompanyFixture fixture;
	AutoRestoreBackup local(_local_company, COMPANY_SPECTATOR);
	const Holdings h(fixture.first, fixture.second);

	ChangeOwnershipOfCompanyItems(fixture.first, INVALID_OWNER);
	CheckRemoved(h, fixture.first, fixture.second);
}

TEST_CASE("Buying a company hands over everything it has underground", "[underground][company]")
{
	LoadEnglish();
	CompanyFixture fixture;
	AutoRestoreBackup local(_local_company, COMPANY_SPECTATOR);
	const CompanyID gone = fixture.first;
	const CompanyID buyer = fixture.second;
	const Holdings h(gone, buyer);
	const auto pieces = GetUndergroundPieces();
	CompanyInfrastructure sum = Counts(gone);
	for (RailType rt : EnumRange(RAILTYPE_END)) sum.rail[rt] += Counts(buyer).rail[rt];
	for (RoadType rt : EnumRange(ROADTYPE_END)) sum.road[rt] += Counts(buyer).road[rt];

	Company::Get(gone)->bankrupt_asked.Set(buyer);
	Company::Get(gone)->bankrupt_value = 1000;
	FlushSignalUpdates();
	_current_company = buyer;
	REQUIRE(Command<Commands::BuyCompany>::Do(Execute, gone, false).Succeeded());
	REQUIRE_FALSE(Company::IsValidID(gone));

	CHECK_FALSE(IsNamedUnderground(gone));
	CHECK(GetUndergroundPieces().size() == pieces.size());
	for (const auto &[loc, before] : pieces) {
		UndergroundPiece expected = before;
		if (expected.rail.owner == gone) expected.rail.owner = buyer;
		for (UndergroundRoad &road : expected.road) {
			if (road.owner == gone) road.owner = buyer;
		}
		REQUIRE(PieceAt(loc.tile) != nullptr);
		CHECK(*PieceAt(loc.tile) == expected);
	}
	CHECK(IsRampMouthTile(h.rail.mouth));
	CHECK(Counts(buyer) == sum);
	CHECK(AreRampsWhole());
	CheckCounts();

	const Company *next = fixture.MakeCompany();
	REQUIRE(next->index == gone);
	CHECK_FALSE(IsNamedUnderground(gone));
	CHECK(next->infrastructure == CompanyInfrastructure{});
	CheckLoads();
}
