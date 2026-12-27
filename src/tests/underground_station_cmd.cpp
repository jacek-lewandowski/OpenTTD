/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_station_cmd.cpp The commands that build and remove platforms underground, and what joins them.
 *
 * The cases of platforms joining, catchment and ownership are adapted from the station tests copied from another fork
 * in commit 33f10d6d66, whose message names it and its author (cases 23, 24, 34 and 35 of its tests).
 */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_station_util.h"
#include "underground_line_util.h"
#include "underground_net_util.h"
#include "underground_save_util.h"

#include "../airport.h"
#include "../cargotype.h"
#include "../company_cmd.h"
#include "../economy_func.h"
#include "../industry.h"
#include "../industry_map.h"
#include "../newgrf_house.h"
#include "../landscape_cmd.h"
#include "../newgrf_airport.h"
#include "../rail_cmd.h"
#include "../road_cmd.h"
#include "../station_func.h"
#include "../saveload/saveload_internal.h"
#include "../tile_cmd.h"
#include "../town_cmd.h"
#include "../town_map.h"
#include "../water_map.h"
#include "../underground/underground_console.h"
#include "../underground/underground_ramp.h"

#include "../safeguards.h"

namespace {

constexpr auto Execute = STATION_EXECUTE;

/** A station game with prices that tell the parts of a price apart. A rail type costs BuildRail times its multiplier over eight. */
struct BuildGame : StationGame {
	BuildGame()
	{
		_price[Price::BuildStationRail] = 1000;
		_price[Price::BuildStationRailLength] = 100000;
		_price[Price::BuildRail] = 80;
		_price[Price::BuildTunnel] = 300;
		_price[Price::ClearStationRail] = 7;
		_price[Price::ClearRail] = -20;
		_price[Price::ClearTunnel] = 50;
		_price[Price::ClearGrass] = 0;
		_price[Price::ClearRough] = 0;
		_settings_game.station.station_spread = 16;
		_settings_game.station.distant_join_stations = true;
	}
};

CommandCost Build(DoCommandFlags flags, uint x, uint y, Axis axis = Axis::X, uint8_t tracks = 1, uint8_t length = 3,
		StationID join = StationID::Invalid(), bool adjacent = false, RailType railtype = RAILTYPE_RAIL)
{
	return Command<Commands::BuildUndergroundRailStation>::Do(flags, TileXY(x, y), railtype, axis, tracks, length, join, adjacent);
}

CommandCost Rail(uint x, uint y, Track track = Track::X, RailType railtype = RAILTYPE_RAIL)
{
	return Command<Commands::BuildUndergroundRail>::Do(Execute, TileXY(x, y), railtype, track);
}

/** Do a command as a player does it and check that what is charged is what the question beforehand quoted. */
template <Commands Tcmd, typename... Targs>
Money Charged(Targs... args)
{
	const CommandCost quote = Command<Tcmd>::Do({}, args...);
	INFO(quote.GetErrorMessage().base());
	REQUIRE(quote.Succeeded());
	const Money before = Company::Get(_current_company)->money;
	REQUIRE(Command<Tcmd>::Post(args...));
	CHECK(before - Company::Get(_current_company)->money == quote.GetCost());
	return quote.GetCost();
}

Money ChargedStation(uint x, uint y, Axis axis = Axis::X, uint8_t tracks = 1, uint8_t length = 3,
		StationID join = StationID::Invalid(), bool adjacent = false, RailType railtype = RAILTYPE_RAIL)
{
	return Charged<Commands::BuildUndergroundRailStation>(TileXY(x, y), railtype, axis, tracks, length, join, adjacent);
}

Money ChargedRemoval(uint x1, uint y1, uint x2, uint y2, bool keep_rail = false)
{
	return Charged<Commands::RemoveFromUndergroundRailStation>(TileXY(x1, y1), TileXY(x2, y2), keep_rail);
}

/** Everything a refused command must leave as it was. */
auto State()
{
	std::vector<std::tuple<uint, uint8_t, std::array<uint, 6>>> stations;
	for (const Station *st : Station::Iterate()) {
		stations.emplace_back(st->index.base(), st->facilities.base(), std::array<uint, 6>{st->spread.tile.base(), st->spread.w, st->spread.h,
				st->underground_platforms.tile.base(), st->underground_platforms.w, st->underground_platforms.h});
	}
	std::vector<std::pair<Money, CompanyInfrastructure>> companies;
	for (const Company *c : Company::Iterate()) companies.emplace_back(c->money, c->infrastructure);
	return std::tuple{GetUndergroundPieces(), stations, companies, MapArrays()};
}

/** A command that a player is refused: it says why, costs nothing and changes nothing. */
template <Commands Tcmd, typename... Targs>
StringID Refused(Targs... args)
{
	const auto before = State();
	const CommandCost quote = Command<Tcmd>::Do({}, args...);
	REQUIRE(quote.Failed());
	CHECK_FALSE(Command<Tcmd>::Post(args...));
	CHECK(State() == before);
	return quote.GetErrorMessage();
}

StringID RefusedStation(uint x, uint y, Axis axis = Axis::X, uint8_t tracks = 1, uint8_t length = 3,
		StationID join = StationID::Invalid(), bool adjacent = false, RailType railtype = RAILTYPE_RAIL)
{
	return Refused<Commands::BuildUndergroundRailStation>(TileXY(x, y), railtype, axis, tracks, length, join, adjacent);
}

StringID RefusedRemoval(uint x1, uint y1, uint x2, uint y2)
{
	return Refused<Commands::RemoveFromUndergroundRailStation>(TileXY(x1, y1), TileXY(x2, y2), false);
}

StationID StationAt(uint x, uint y)
{
	return GetRailStationAt(Below(x, y));
}

/** A second company with money, which the game's current company is while this lives. */
struct OtherCompany {
	AutoRestoreBackup<CompanyID> current{_current_company};
	AutoRestoreBackup<CompanyID> local{_local_company};

	OtherCompany()
	{
		REQUIRE(Company::CanAllocateItem());
		Company *other = Company::Create();
		other->money = 100000000;
		other->clear_limit = other->terraform_limit = UINT32_MAX;
		other->avail_railtypes = RailTypes{RAILTYPE_RAIL, RAILTYPE_ELECTRIC};
		_current_company = _local_company = other->index;
	}
};

} // namespace

TEST_CASE("Platforms underground cost what they cost on the surface, and the tunnel", "[underground][station]")
{
	BuildGame game;

	SECTION("one track on bare ground") {
		const Money surface = Command<Commands::BuildRailStation>::Do({}, TileXY(20, 10), RAILTYPE_RAIL, Axis::X, 1, 3, STAT_CLASS_DFLT, 0, StationID::Invalid(), false).GetCost();
		/* Three tiles of 1000 and of track 80; the surface charges the price per length twice for three tiles. */
		CHECK(surface == 203240);
		CHECK(ChargedStation(20, 30) == surface + 3 * 300);
		const Station *st = Station::Get(StationAt(20, 30));
		CHECK(st->facilities == StationFacilities{StationFacility::Train});
		CHECK(Of(st->underground_platforms) == AreaNumbers{20, 30, 3, 1});
		CHECK(Of(st->spread) == AreaNumbers{20, 30, 3, 1});
		CHECK(st->train_station.IsEmpty());
		for (uint x = 20; x < 23; x++) {
			const UndergroundPiece *piece = GetUndergroundPiece(Below(x, 30));
			REQUIRE(piece != nullptr);
			CHECK(piece->kind == UndergroundKind::Platform);
			CHECK(piece->rail.tracks == TrackBits{Track::X});
			CHECK(piece->rail.type == RAILTYPE_RAIL);
			CHECK(piece->rail.owner == _current_company);
		}
		CHECK(GetUndergroundPieces().size() == 3);
	}
	SECTION("three tracks along the other axis") {
		const Money surface = Command<Commands::BuildRailStation>::Do({}, TileXY(20, 10), RAILTYPE_RAIL, Axis::Y, 3, 4, STAT_CLASS_DFLT, 0, StationID::Invalid(), false).GetCost();
		CHECK(ChargedStation(20, 30, Axis::Y, 3, 4) == surface + 12 * 300);
		CHECK(GetUndergroundPieces().size() == 12);
		CHECK(Of(Station::Get(StationAt(22, 33))->underground_platforms) == AreaNumbers{20, 30, 3, 4});
		CHECK(GetUndergroundPiece(Below(22, 33))->rail.tracks == TrackBits{Track::Y});
		CHECK(GetRailPlatformLength(Below(21, 31)) == 4);
	}
	SECTION("on straight track that is there") {
		REQUIRE(Rail(20, 30).Succeeded());
		REQUIRE(Rail(21, 30).Succeeded());
		/* Two tiles of the station and the length, and one tile of track and tunnel for the third. */
		CHECK(ChargedStation(20, 30) == 3 * 1000 + 2 * 100000 + 1 * (80 + 300));
		CHECK(StationAt(20, 30) == StationAt(22, 30));
	}
	SECTION("a track of another type that the new one runs on is upgraded") {
		REQUIRE(Rail(20, 30).Succeeded());
		const Money convert = RailConvertCost(RAILTYPE_RAIL, RAILTYPE_ELECTRIC);
		CHECK(ChargedStation(20, 30, Axis::X, 1, 2, StationID::Invalid(), false, RAILTYPE_ELECTRIC) ==
				2 * 1000 + 100000 * 2 + convert + (120 + 300));
		CHECK(GetUndergroundPiece(Below(20, 30))->rail.type == RAILTYPE_ELECTRIC);
		CHECK(GetUndergroundPiece(Below(21, 30))->rail.type == RAILTYPE_ELECTRIC);
	}
	SECTION("extending over tiles of the station costs only what is new") {
		ChargedStation(20, 30);
		/* The surface charges the length for both new tiles of this drag. */
		BuildSurfaceRail(20, 10, 3, StationID::Invalid());
		const Money surface = Command<Commands::BuildRailStation>::Do({}, TileXY(21, 10), RAILTYPE_RAIL, Axis::X, 1, 4, STAT_CLASS_DFLT, 0, StationID::Invalid(), false).GetCost();
		CHECK(surface == 2 * (1000 + 80) + 2 * 100000);
		CHECK(ChargedStation(21, 30, Axis::X, 1, 4) == surface + 2 * 300);
		CHECK(Of(Station::Get(StationAt(20, 30))->underground_platforms) == AreaNumbers{20, 30, 5, 1});
		CHECK(StationAt(24, 30) == StationAt(20, 30));
		CHECK(ChargedStation(20, 30, Axis::X, 1, 5) == 0);
	}
	SECTION("turning a platform of the station costs as on the surface") {
		ChargedStation(20, 30, Axis::X, 1, 1);
		/* The track is replaced, the tunnel is there. */
		CHECK(ChargedStation(20, 30, Axis::Y, 1, 1) == 1000 + 80 + 100000);
		CHECK(GetUndergroundPiece(Below(20, 30))->rail.tracks == TrackBits{Track::Y});
	}
}

TEST_CASE("A platform underground is refused where something is in the way, and nothing happens", "[underground][station]")
{
	BuildGame game;

	SECTION("a ramp") {
		RaiseEdge(TileXY(21, 30), DiagDirection::SW, 1);
		REQUIRE(Command<Commands::BuildRamp>::Do(Execute, TileXY(21, 30), DiagDirection::SW, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE).Succeeded());
		CHECK(RefusedStation(20, 30) == STR_ERROR_MUST_REMOVE_RAMP_FIRST);
	}
	SECTION("a road") {
		REQUIRE(Command<Commands::BuildUndergroundRoad>::Do(Execute, TileXY(21, 30), ROADTYPE_ROAD, ROAD_X).Succeeded());
		CHECK(RefusedStation(20, 30) == STR_ERROR_MUST_REMOVE_ROAD_FIRST);
	}
	SECTION("track across the platform") {
		REQUIRE(Rail(21, 30, Track::Y).Succeeded());
		CHECK(RefusedStation(20, 30) == STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
	}
	SECTION("a diagonal track") {
		REQUIRE(Rail(21, 30, Track::Upper).Succeeded());
		CHECK(RefusedStation(20, 30) == STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
	}
	SECTION("a junction") {
		REQUIRE(Rail(21, 30, Track::X).Succeeded());
		REQUIRE(Rail(21, 30, Track::Y).Succeeded());
		CHECK(RefusedStation(20, 30) == STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
	}
	SECTION("signals") {
		REQUIRE(Rail(21, 30).Succeeded());
		REQUIRE(Command<Commands::BuildUndergroundSignal>::Do(Execute, TileXY(21, 30), Track::X, SignalType::Block, SignalVariant::Electric,
				false, false, false, SignalType::Block, SignalType::Block, 0, 0).Succeeded());
		CHECK(RefusedStation(20, 30) == STR_ERROR_MUST_REMOVE_SIGNALS_FIRST);
	}
	SECTION("track that the new type does not run on") {
		REQUIRE(Rail(21, 30, Track::X, RAILTYPE_ELECTRIC).Succeeded());
		CHECK(RefusedStation(20, 30) == STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
	}
	SECTION("another company's track") {
		{
			OtherCompany other;
			REQUIRE(Rail(21, 30).Succeeded());
		}
		CHECK(RefusedStation(20, 30) == STR_ERROR_OWNED_BY);
	}
	SECTION("another company's platform") {
		{
			OtherCompany other;
			REQUIRE(Build(Execute, 21, 30).Succeeded());
		}
		CHECK(RefusedStation(20, 30) == STR_ERROR_OWNED_BY);
	}
	SECTION("platforms of two stations of one's own") {
		REQUIRE(Build(Execute, 20, 30, Axis::X, 1, 1).Succeeded());
		REQUIRE(Build(Execute, 22, 30, Axis::X, 1, 1, StationID::Invalid(), true).Succeeded());
		REQUIRE(StationAt(20, 30) != StationAt(22, 30));
		CHECK(RefusedStation(20, 30) == STR_ERROR_ADJOINS_MORE_THAN_ONE_EXISTING);
	}
	SECTION("the void at the edge of the map") {
		CHECK(RefusedStation(0, 30) == INVALID_STRING_ID);
		CHECK(RefusedStation(62, 30) == INVALID_STRING_ID);
	}
	SECTION("a station too spread out") {
		_settings_game.station.station_spread = 6;
		CHECK(RefusedStation(20, 30, Axis::X, 1, 7) == INVALID_STRING_ID);
		REQUIRE(Build(Execute, 20, 30).Succeeded());
		const StationID id = StationAt(20, 30);
		CHECK(RefusedStation(24, 34, Axis::X, 1, 3, id, true) == STR_ERROR_STATION_TOO_SPREAD_OUT);
	}
	SECTION("a town that refuses a new station") {
		Town *town = *Town::Iterate().begin();
		town->ratings[_current_company] = RATING_VERYPOOR;
		CHECK(RefusedStation(45, 50) == STR_ERROR_LOCAL_AUTHORITY_REFUSES_TO_ALLOW_THIS);
	}
	SECTION("a distant join that is not allowed") {
		REQUIRE(Build(Execute, 20, 30).Succeeded());
		_settings_game.station.distant_join_stations = false;
		CHECK(RefusedStation(30, 30, Axis::X, 1, 3, StationAt(20, 30), true) == INVALID_STRING_ID);
	}
	SECTION("a distant join of another company's station") {
		StationID theirs;
		{
			OtherCompany other;
			REQUIRE(Build(Execute, 20, 30).Succeeded());
			theirs = StationAt(20, 30);
		}
		CHECK(RefusedStation(30, 30, Axis::X, 1, 3, theirs, true) == INVALID_STRING_ID);
	}
}

TEST_CASE("A platform underground joins the station on either level by the usual rules", "[underground][station]")
{
	BuildGame game;

	SECTION("one built on in line is one longer platform") {
		ChargedStation(20, 30, Axis::X, 1, 2);
		ChargedStation(22, 30, Axis::X, 1, 2);
		const StationID id = StationAt(20, 30);
		CHECK(StationAt(23, 30) == id);
		CHECK(Station::GetNumItems() == 1);
		CHECK(GetRailPlatformLength(Below(20, 30)) == 4);
		CHECK(Of(Station::Get(id)->underground_platforms) == AreaNumbers{20, 30, 4, 1});
	}
	SECTION("with adjacent it is a station of its own") {
		ChargedStation(20, 30, Axis::X, 1, 2);
		ChargedStation(22, 30, Axis::X, 1, 2, StationID::Invalid(), true);
		CHECK(StationAt(22, 30) != StationAt(20, 30));
		CHECK(GetRailPlatformLength(Below(20, 30)) == 2);
	}
	SECTION("a surface platform next to or above joins, unless built with adjacent") {
		const bool adjacent = GENERATE(false, true);
		const uint y = GENERATE(30U, 31U); // above, and beside
		ChargedStation(20, 30);
		const StationID below = StationAt(20, 30);
		REQUIRE(Command<Commands::BuildRailStation>::Do(Execute, TileXY(20, y), RAILTYPE_RAIL, Axis::X, 1, 3, STAT_CLASS_DFLT, 0, StationID::Invalid(), adjacent).Succeeded());
		const StationID above = GetStationIndex(TileXY(20, y));
		CHECK((above == below) == !adjacent);
		if (!adjacent) {
			CHECK(Of(Station::Get(below)->spread) == AreaNumbers{20, 30, 3, y == 30U ? 1U : 2U});
		}
	}
	SECTION("a platform underground joins a surface station next to or above it") {
		const bool adjacent = GENERATE(false, true);
		const uint y = GENERATE(30U, 31U);
		const Station *above = BuildSurfaceRail(20, y, 3, StationID::Invalid());
		const StationID id = above->index;
		ChargedStation(20, 30, Axis::X, 1, 3, StationID::Invalid(), adjacent);
		CHECK((StationAt(20, 30) == id) == !adjacent);
		if (!adjacent) CHECK(Station::Get(id)->GetPartLevels() == MapLevels{MapLevel::Surface, MapLevel::Underground});
	}
	SECTION("a bus stop on the surface joins an underground station") {
		ChargedStation(20, 30);
		const StationID id = StationAt(20, 30);
		REQUIRE(Command<Commands::BuildRoad>::Do(Execute, TileXY(23, 30), ROAD_X, ROADTYPE_ROAD, DisallowedRoadDirections{}, TownID::Invalid()).Succeeded());
		REQUIRE(BuildBusStop(23, 30, StationID::Invalid(), Execute, false).Succeeded());
		CHECK(GetStationIndex(TileXY(23, 30)) == id);
		CHECK(Station::Get(id)->facilities.Test(StationFacility::BusStop));
	}
	SECTION("a dock and an airport join an underground station") {
		ChargedStation(20, 30);
		const StationID id = StationAt(20, 30);
		/* A coast with water beyond, which a dock takes, and a heliport beside the platforms. */
		const TileIndex coast = TileXY(20, 31);
		RaiseEdge(coast, DiagDirection::NW, 1);
		MakeSea(TileXY(20, 32));
		MakeSea(TileXY(20, 33));
		REQUIRE(Command<Commands::BuildDock>::Do(Execute, coast, StationID::Invalid(), false).Succeeded());
		CHECK(Station::Get(id)->facilities.Test(StationFacility::Dock));
		AirportSpec::ResetAirports();
		REQUIRE(Command<Commands::BuildAirport>::Do(Execute, TileXY(23, 30), AT_HELIPORT, uint8_t{0}, StationID::Invalid(), false).Succeeded());
		CHECK(Station::Get(id)->facilities.Test(StationFacility::Airport));
		CHECK(Station::GetNumItems() == 1);
	}
	SECTION("a part touching two stations cannot tell which to join") {
		ChargedStation(20, 30, Axis::X, 1, 1);
		ChargedStation(22, 30, Axis::X, 1, 1, StationID::Invalid(), true);
		CHECK(RefusedStation(21, 30, Axis::X, 1, 1) == STR_ERROR_ADJOINS_MORE_THAN_ONE_EXISTING);
		/* One above and one beside are two as well. */
		BuildSurfaceRail(30, 30, 1, StationID::Invalid());
		ChargedStation(30, 32, Axis::X, 1, 1, StationID::Invalid(), true);
		CHECK(RefusedStation(30, 31, Axis::X, 1, 1) == STR_ERROR_ADJOINS_MORE_THAN_ONE_EXISTING);
	}
	SECTION("a station picked for a distant join is joined") {
		ChargedStation(20, 30);
		const StationID id = StationAt(20, 30);
		ChargedStation(25, 33, Axis::Y, 1, 2, id, true);
		CHECK(StationAt(25, 34) == id);
		CHECK(Of(Station::Get(id)->underground_platforms) == AreaNumbers{20, 30, 6, 5});
	}
	SECTION("never another company's") {
		{
			OtherCompany other;
			ChargedStation(20, 30);
		}
		REQUIRE(Command<Commands::BuildRailStation>::Do(Execute, TileXY(20, 30), RAILTYPE_RAIL, Axis::X, 1, 1, STAT_CLASS_DFLT, 0, StationID::Invalid(), false).Succeeded());
		const StationID ours = GetStationIndex(TileXY(20, 30));
		CHECK(ours != StationAt(20, 30));
		ChargedStation(20, 31);
		CHECK(StationAt(20, 31) == ours);
	}
	SECTION("a station that was just removed is taken back") {
		ChargedStation(20, 30);
		const StationID id = StationAt(20, 30);
		ChargedRemoval(20, 30, 22, 30);
		CHECK_FALSE(Station::Get(id)->IsInUse());
		ChargedStation(20, 30, Axis::X, 1, 3, StationID::Invalid(), true);
		CHECK(StationAt(20, 30) == id);
		CHECK(Station::Get(id)->IsInUse());
	}
}

TEST_CASE("Extending a reserved platform underground reserves the whole of it", "[underground][station]")
{
	BuildGame game;
	ChargedStation(20, 30, Axis::X, 1, 2);
	SetPlatformReservationAt(Below(20, 30), true);
	SetPlatformReservationAt(Below(21, 30), true);
	ChargedStation(22, 30, Axis::X, 1, 2);
	for (uint x = 20; x < 24; x++) CHECK(HasPlatformReservationAt(Below(x, 30)));
}

TEST_CASE("Removing platforms underground costs what it costs on the surface", "[underground][station]")
{
	BuildGame game;
	const RailType railtype = GENERATE(RAILTYPE_RAIL, RAILTYPE_ELECTRIC);
	ChargedStation(20, 30, Axis::X, 1, 3, StationID::Invalid(), false, railtype);
	const StationID id = StationAt(20, 30);
	const Money rail = (railtype == RAILTYPE_RAIL ? 80 : 120);
	CHECK(rail == RailBuildCost(railtype));

	SECTION("with the track") {
		CHECK(ChargedRemoval(20, 30, 20, 30) == 7);
		CHECK(GetUndergroundPiece(Below(20, 30)) == nullptr);
		CHECK(Of(Station::Get(id)->underground_platforms) == AreaNumbers{21, 30, 2, 1});
		CHECK(Of(Station::Get(id)->spread) == AreaNumbers{21, 30, 2, 1});
		CHECK(ChargedRemoval(21, 30, 22, 30) == 2 * 7);
		CHECK(GetUndergroundPieces().empty());
		CHECK_FALSE(Station::Get(id)->IsInUse());
		CHECK(Station::Get(id)->facilities.None());
	}
	SECTION("keeping the track") {
		CHECK(ChargedRemoval(20, 30, 22, 30, true) == 3 * (7 + 20));
		CHECK_FALSE(Station::Get(id)->IsInUse());
		for (uint x = 20; x < 23; x++) {
			const UndergroundPiece *piece = GetUndergroundPiece(Below(x, 30));
			REQUIRE(piece != nullptr);
			CHECK(piece->kind == UndergroundKind::Plain);
			CHECK(piece->station == StationID::Invalid());
			CHECK(piece->rail.tracks == TrackBits{Track::X});
			CHECK(piece->rail.type == railtype);
		}
		/* The track then goes as any other does. */
		CHECK(Command<Commands::RemoveUndergroundRail>::Do(Execute, TileXY(20, 30), Track::X).GetCost() == RailClearCost(railtype) + 50);
	}
	SECTION("an area with plain track and nothing in it takes only the platforms") {
		REQUIRE(Rail(23, 30, Track::X, railtype).Succeeded());
		CHECK(ChargedRemoval(19, 29, 25, 31) == 3 * 7);
		CHECK(GetUndergroundPieces().size() == 1);
	}
	SECTION("nothing to take") {
		CHECK(RefusedRemoval(30, 30, 33, 30) == STR_ERROR_THERE_IS_NO_STATION);
	}
	SECTION("another company's") {
		OtherCompany other;
		CHECK(RefusedRemoval(20, 30, 22, 30) == STR_ERROR_OWNED_BY);
	}
	SECTION("the part above stays") {
		const Station *above = BuildSurfaceRail(20, 31, 3, id);
		REQUIRE(above->index == id);
		ChargedRemoval(20, 30, 22, 30);
		CHECK(Station::Get(id)->IsInUse());
		CHECK(Station::Get(id)->facilities == StationFacilities{StationFacility::Train});
		CHECK(Of(Station::Get(id)->spread) == AreaNumbers{20, 31, 3, 1});
		CHECK(Station::Get(id)->GetPartLevels() == MapLevels{MapLevel::Surface});
	}
}

TEST_CASE("Dynamite takes the platforms of the level it is used on, the surface ones or those below", "[underground][station]")
{
	BuildGame game;
	ChargedStation(20, 30, Axis::X, 2, 3);
	const StationID id = StationAt(20, 30);
	BuildSurfaceRail(20, 32, 3, id);
	const Station *st = Station::Get(id);

	SECTION("below: every platform underground of the station, at once, and nothing above") {
		const Money cost = Charged<Commands::ClearUndergroundArea>(TileXY(21, 31), TileXY(21, 31), false);
		CHECK(cost == 6 * 7);
		CHECK(GetUndergroundPieces().empty());
		CHECK(st->underground_platforms.IsEmpty());
		CHECK(Of(st->train_station) == AreaNumbers{20, 32, 3, 1});
		CHECK(st->facilities == StationFacilities{StationFacility::Train});
	}
	SECTION("above: the surface platforms only") {
		REQUIRE(Command<Commands::LandscapeClear>::Do(Execute, TileXY(20, 32)).Succeeded());
		CHECK(st->train_station.IsEmpty());
		CHECK(Of(st->underground_platforms) == AreaNumbers{20, 30, 3, 2});
		CHECK(GetUndergroundPieces().size() == 6);
	}
	SECTION("a station and plain track together, counted once") {
		REQUIRE(Rail(23, 30).Succeeded());
		const Money cost = Charged<Commands::ClearUndergroundArea>(TileXY(23, 31), TileXY(20, 30), false);
		CHECK(cost == 6 * 7 + (RailClearCost(RAILTYPE_RAIL) + 50));
		CHECK(GetUndergroundPieces().empty());
	}
	SECTION("another company's platforms are not taken") {
		OtherCompany other;
		CHECK(Refused<Commands::ClearUndergroundArea>(TileXY(21, 31), TileXY(21, 31), false) == STR_ERROR_OWNED_BY);
	}
}

TEST_CASE("No command on the track takes a platform underground apart", "[underground][station]")
{
	BuildGame game;
	ChargedStation(20, 30);
	const TileIndex tile = TileXY(21, 30);

	CHECK(Refused<Commands::BuildUndergroundRail>(tile, RAILTYPE_RAIL, Track::X) == STR_ERROR_MUST_DEMOLISH_RAILROAD);
	CHECK(Refused<Commands::BuildUndergroundRail>(tile, RAILTYPE_RAIL, Track::Y) == STR_ERROR_MUST_DEMOLISH_RAILROAD);
	CHECK(Refused<Commands::RemoveUndergroundRail>(tile, Track::X) == STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	CHECK(Refused<Commands::BuildUndergroundRailLong>(TileXY(22, 30), TileXY(20, 30), RAILTYPE_RAIL, Track::X) == STR_ERROR_MUST_DEMOLISH_RAILROAD);
	CHECK(Refused<Commands::RemoveUndergroundRailLong>(TileXY(22, 30), TileXY(20, 30), Track::X) == STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	CHECK(Refused<Commands::BuildUndergroundSignal>(tile, Track::X, SignalType::Block, SignalVariant::Electric,
			false, false, false, SignalType::Block, SignalType::Block, uint8_t{0}, uint8_t{0}) == STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	CHECK(Refused<Commands::RemoveUndergroundSignal>(tile, Track::X) == STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	CHECK(Refused<Commands::BuildUndergroundSignalLong>(tile, TileXY(22, 30), Track::X, SignalType::Block, SignalVariant::Electric,
			false, false, false, uint8_t{1}) == STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	CHECK(Refused<Commands::BuildUndergroundRoad>(tile, ROADTYPE_ROAD, ROAD_Y) == STR_ERROR_MUST_DEMOLISH_RAILROAD);
	RaiseEdge(tile, DiagDirection::SW, 1);
	CHECK(Refused<Commands::BuildRamp>(tile, DiagDirection::SW, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE) == STR_ERROR_UNDERGROUND_IN_THE_WAY);
}

TEST_CASE("Converting converts a platform underground and releases what is reserved on the whole of it", "[underground][station]")
{
	BuildGame game;
	ChargedStation(20, 30);
	for (uint x = 20; x < 23; x++) SetPlatformReservationAt(Below(x, 30), true);
	const Money cost = Charged<Commands::ConvertUndergroundRail>(TileXY(21, 30), TileXY(21, 30), RAILTYPE_ELECTRIC, false);
	CHECK(cost == RailConvertCost(RAILTYPE_RAIL, RAILTYPE_ELECTRIC));
	CHECK(GetUndergroundPiece(Below(21, 30))->rail.type == RAILTYPE_ELECTRIC);
	CHECK(GetUndergroundPiece(Below(21, 30))->kind == UndergroundKind::Platform);
	for (uint x = 20; x < 23; x++) CHECK_FALSE(HasPlatformReservationAt(Below(x, 30)));
}

TEST_CASE("A train or a reserved path holds a platform underground", "[underground][station]")
{
	TrainGame game;
	NewTown(TileXY(100, 100), "Borowice");
	_settings_game.station.station_spread = 16;
	TrainLine line{.down = DiagDirection::SW, .height = 2};
	line.street = 14;
	line.Build(game);
	const uint plane = line.MouthDown() + line.height + 1;
	const Axis axis = DiagDirToAxis(line.down);
	auto platform = [&](uint i, uint length) {
		return Command<Commands::BuildUndergroundRailStation>::Do(Execute, line.Tile(i), RAILTYPE_RAIL, axis, 1, length, StationID::Invalid(), false);
	};

	SECTION("a train on track that would become a platform") {
		Train *train = game.BuildTrain(line.Tile(0));
		game.Start(train);
		StopTrainWhen(game, train, [&] { return line.IndexOf(train->GetMovingFront()->tile) == plane + 2; });
		CHECK(Refused<Commands::BuildUndergroundRailStation>(line.Tile(plane), RAILTYPE_RAIL, axis, uint8_t{1}, uint8_t{3}, StationID::Invalid(), false) == STR_ERROR_TRAIN_IN_THE_WAY);
	}
	SECTION("a train on a platform") {
		REQUIRE(platform(plane, 4).Succeeded());
		UpdateSignalsInBuffer();
		Train *train = game.BuildTrain(line.Tile(0));
		game.Start(train);
		StopTrainWhen(game, train, [&] { return line.IndexOf(train->GetMovingFront()->tile) == plane + 2; });
		const TileIndex occupied = line.Tile(plane + 2);
		CHECK(Refused<Commands::RemoveFromUndergroundRailStation>(occupied, occupied, false) == STR_ERROR_TRAIN_IN_THE_WAY);
		CHECK(Refused<Commands::ClearUndergroundArea>(occupied, occupied, false) == STR_ERROR_TRAIN_IN_THE_WAY);
		CHECK(Refused<Commands::ConvertUndergroundRail>(occupied, occupied, RAILTYPE_ELECTRIC, false) == STR_ERROR_TRAIN_IN_THE_WAY);
		/* The tile ahead, which no part of the train is on, goes. */
		CHECK(Command<Commands::RemoveFromUndergroundRailStation>::Do({}, line.Tile(plane + 3), line.Tile(plane + 3), false).Succeeded());
	}
	SECTION("a path through a platform") {
		/* The signal before the ramp on the surface lets the train reserve on, and the one below ends its path. */
		const uint stop = plane + 4;
		const Trackdir along = DiagDirToDiagTrackdir(line.down);
		LayNetSignal(MapLevel::Surface, line.Tile(3), along, SignalType::PathOneWay);
		LayNetSignal(MapLevel::Underground, line.Tile(stop), along, SignalType::PathOneWay);
		REQUIRE(platform(plane, 3).Succeeded());
		UpdateSignalsInBuffer();
		Train *train = game.BuildTrain(line.Tile(0));
		game.Start(train);
		StopTrainWhen(game, train, [&] { return line.IndexOf(train->GetMovingFront()->tile) == 5; });
		const TileIndex held = line.Tile(plane + 1);
		REQUIRE(GetReservedTrackbits({MapLevel::Underground, held}).Any());
		CHECK(Refused<Commands::RemoveFromUndergroundRailStation>(held, held, false) == STR_ERROR_TRAIN_IN_THE_WAY);
		CHECK(Refused<Commands::ClearUndergroundArea>(held, held, false) == STR_ERROR_TRAIN_IN_THE_WAY);
		CHECK(Refused<Commands::ConvertUndergroundRail>(held, held, RAILTYPE_ELECTRIC, false) == STR_ERROR_TRAIN_IN_THE_WAY);
		CHECK(Refused<Commands::BuildUndergroundRailStation>(line.Tile(plane + 1), RAILTYPE_RAIL, OtherAxis(axis), uint8_t{1}, uint8_t{1}, StationID::Invalid(), false) == STR_ERROR_TRAIN_IN_THE_WAY);
	}
}

TEST_CASE("A tile of a platform underground is one station tile and four pieces of rail", "[underground][station][company]")
{
	BuildGame game;
	const Company *c = Company::Get(_current_company);
	auto counts = [&] { return std::pair{c->infrastructure.station, c->infrastructure.rail[RAILTYPE_RAIL]}; };
	auto check = [&](uint station, uint rail) {
		CHECK(counts() == std::pair{station, rail});
		AfterLoadCompanyStats(); // as after loading
		CHECK(counts() == std::pair{station, rail});
	};
	check(0, 0);
	ChargedStation(20, 30, Axis::X, 2, 3);
	check(6, 6 * 4);
	BuildSurfaceRail(20, 32, 3, StationAt(20, 30));
	check(9, 6 * 4 + 3);
	/* A tile whose track stays loses its station tile only. */
	ChargedRemoval(20, 30, 20, 30, true);
	check(8, 6 * 4 + 3);
	ChargedRemoval(21, 30, 21, 30);
	check(7, 5 * 4 + 3);
	REQUIRE(Command<Commands::ClearUndergroundArea>::Do(Execute, TileXY(22, 31), TileXY(22, 31), false).Succeeded());
	check(3, 4 + 3); // the kept track of the first tile, and the surface platform
}

TEST_CASE("Buying and going bankrupt leave the stations and counts right", "[underground][station]")
{
	TrainGame game;
	NewTown(TileXY(100, 100), "Borowice");
	const CompanyID owner = _current_company;
	_settings_game.station.station_spread = 16;
	TrainLine line{.down = DiagDirection::SW, .height = 2};
	line.Build(game);
	const uint plane = line.MouthDown() + line.height + 1;
	REQUIRE(Command<Commands::BuildUndergroundRailStation>::Do(Execute, line.Tile(plane + 2), RAILTYPE_RAIL, DiagDirToAxis(line.down), 1, 4, StationID::Invalid(), false).Succeeded());
	const StationID id = GetRailStationAt({MapLevel::Underground, line.Tile(plane + 2)});
	/* And a part above, which the purchase moves and the bankruptcy removes with it. */
	const TileIndex above = TileAdd(line.Tile(plane + 2), TileOffsByAxis(OtherAxis(DiagDirToAxis(line.down))));
	REQUIRE(Command<Commands::BuildRailStation>::Do(Execute, above, RAILTYPE_RAIL, DiagDirToAxis(line.down), 1, 4, STAT_CLASS_DFLT, 0, id, false).Succeeded());
	UpdateSignalsInBuffer();
	CHECK(Company::Get(owner)->infrastructure.station == 8);

	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	StopTrainWhen(game, train, [&] { return line.IndexOf(train->GetMovingFront()->tile) == plane + 4; });
	REQUIRE(Company::CanAllocateItem());
	Company *buyer = Company::Create();
	buyer->money = 100000000;
	buyer->name = "Buyer";
	Company::Get(owner)->name = "Seller";

	SECTION("bought, with the train on a platform") {
		ChangeOwnershipOfCompanyItems(owner, buyer->index);
		CHECK(Station::Get(id)->owner == buyer->index);
		CHECK(GetUndergroundPiece({MapLevel::Underground, line.Tile(plane + 2)})->rail.owner == buyer->index);
		CHECK(buyer->infrastructure.station == 8);
		CHECK(Company::Get(owner)->infrastructure.station == 0);
		CHECK(AreUndergroundStationsSound());
	}
	SECTION("bankrupt, with the train on a platform") {
		ChangeOwnershipOfCompanyItems(owner, INVALID_OWNER);
		CHECK(Station::Get(id)->facilities.None());
		CHECK(Station::Get(id)->underground_platforms.IsEmpty());
		CHECK(Station::Get(id)->train_station.IsEmpty());
		CHECK(std::ranges::none_of(GetUndergroundPieces(), [](const auto &entry) { return entry.second.kind == UndergroundKind::Platform; }));
		CHECK(Company::Get(owner)->infrastructure.station == 0);
		CHECK(AreUndergroundStationsSound());
	}
}

TEST_CASE("A house built above a platform underground sends passengers to its station", "[underground][station]")
{
	BuildGame game;
	_settings_game.economy.place_houses = PlaceHouses::Allowed;
	_settings_game.order.selectgoods = false;
	const bool modified = GENERATE(false, true);
	_settings_game.station.modified_catchment = modified;
	ChargedStation(20, 30, Axis::X, 1, 1);
	Station *st = Station::Get(StationAt(20, 30));
	const CargoType passengers = GetCargoTypeByLabel(CT_PASSENGERS);
	const uint radius = 4; // of a platform, with or without the sizes of each kind of station
	Town *town = *Town::Iterate().begin();

	/* What loading the add-ons does for houses and the goods they produce. */
	InitializeBuildingCounts();
	AutoRestoreBackup produced{CargoSpec::town_production_cargoes[TownProductionEffect::Passengers]};
	CargoSpec::town_production_cargoes[TownProductionEffect::Passengers] = {CargoSpec::Get(passengers)};

	/* One step beyond the catchment, the house is not covered. */
	const TileIndex outside = TileXY(20, 30 + radius + 1);
	REQUIRE(Command<Commands::PlaceHouse>::Do(Execute, outside, HouseID{0}, false, false).Succeeded());
	CHECK_FALSE(town->stations_near.contains(st));

	const TileIndex inside = TileXY(20, 30 + radius);
	REQUIRE(Command<Commands::PlaceHouse>::Do(Execute, inside, HouseID{0}, false, false).Succeeded());
	CHECK(town->stations_near.contains(st));
	for (uint i = 0; i < 2000 && st->goods[passengers].TotalCount() == 0; i++) {
		_tile_type_procs[TileType::House]->tile_loop_proc(inside);
	}
	CHECK(st->goods[passengers].TotalCount() > 0);

	/* After the platform is gone nothing covers the house. */
	ChargedRemoval(20, 30, 20, 30);
	CHECK_FALSE(town->stations_near.contains(st));
	CHECK_FALSE(st->TileIsInCatchment(inside));
}

TEST_CASE("An industry above a platform underground delivers to its station", "[underground][station]")
{
	BuildGame game;
	ChargedStation(20, 30, Axis::X, 1, 1);
	Station *st = Station::Get(StationAt(20, 30));

	/* An industry with one tile, as if built after the station was. */
	REQUIRE(Industry::CanAllocateItem());
	const TileIndex tile = TileXY(21, 33);
	Industry *industry = Industry::Create(tile);
	industry->location = TileArea(tile, 1, 1);
	industry->town = *Town::Iterate().begin();
	MakeIndustry(tile, industry->index, IndustryGfx{0}, 0, WaterClass::Invalid);
	std::vector<StationID> found;
	ForAllStationsAroundTiles(industry->location, [&](Station *near, TileIndex) {
		found.push_back(near->index);
		return true;
	});
	CHECK(found == std::vector<StationID>{st->index});

	st->RecomputeCatchment();
	CHECK(industry->stations_near.contains(st));
	ChargedRemoval(20, 30, 20, 30);
	CHECK_FALSE(industry->stations_near.contains(st));
	found.clear();
	ForAllStationsAroundTiles(industry->location, [&](Station *near, TileIndex) {
		found.push_back(near->index);
		return true;
	});
	CHECK(found.empty());
}

TEST_CASE("The console builds and removes platforms underground", "[underground][station][console]")
{
	BuildGame game;
	AutoRestoreBackup<GameMode> mode{_game_mode, GameMode::Normal};
	auto run = [](std::vector<std::string_view> argv) { REQUIRE(ConUnderground(argv)); };
	auto money = [&] { return Company::Get(_local_company)->money; };

	const Money before = money();
	run({"underground", "station", "20", "30", "x", "3"});
	CHECK(before - money() == 3 * (1000 + 80 + 300) + 2 * 100000);
	CHECK(GetRailPlatformLength(Below(20, 30)) == 3);
	const StationID id = StationAt(20, 30);
	run({"underground", "station", "20", "31", "x", "3", "2"});
	CHECK(StationAt(22, 32) == id);
	run({"underground", "station", "20", "33", "x", "1", "adjacent"});
	CHECK(StationAt(20, 33) != id);
	run({"underground", "station", "30", "30", "y", "4", "2", "adjacent", "ELRL", "free"});
	CHECK(GetUndergroundPiece(Below(31, 33))->rail.type == RAILTYPE_ELECTRIC);
	CHECK(GetUndergroundPiece(Below(31, 33))->rail.tracks == TrackBits{Track::Y});

	const Money kept = money();
	run({"underground", "unstation", "20", "30", "22", "32", "keeprail"});
	CHECK(money() == kept - 9 * (7 + 20));
	CHECK(StationAt(20, 30) == StationID::Invalid());
	CHECK(GetUndergroundPiece(Below(20, 30))->rail.tracks == TrackBits{Track::X});
	const Money paid = money();
	run({"underground", "unstation", "30", "30", "31", "33", "free"});
	CHECK(money() == paid);
	CHECK(StationAt(30, 30) == StationID::Invalid());
}

TEST_CASE("The console takes the rail type by its label", "[underground][console]")
{
	BuildGame game;
	AutoRestoreBackup<GameMode> mode{_game_mode, GameMode::Normal};
	auto run = [](std::vector<std::string_view> argv) { REQUIRE(ConUnderground(argv)); };

	/* A type as an add-on brings one, with a label of its own. */
	const RailType added = AllocateRailType(RailTypeLabel{"PLRL"});
	REQUIRE(added != INVALID_RAILTYPE);
	*const_cast<RailTypeInfo *>(GetRailTypeInfo(added)) = *GetRailTypeInfo(RAILTYPE_RAIL);
	const_cast<RailTypeInfo *>(GetRailTypeInfo(added))->label = RailTypeLabel{"PLRL"};
	Company::Get(_local_company)->avail_railtypes.Set(added);

	auto type_at = [](uint x, uint y) { return GetUndergroundPiece(Below(x, y))->rail.type; };
	run({"underground", "rail", "5", "5", "6", "5"});
	CHECK(type_at(5, 5) == RAILTYPE_RAIL);
	run({"underground", "rail", "5", "7", "6", "7", "ELRL"});
	CHECK(type_at(6, 7) == RAILTYPE_ELECTRIC);
	run({"underground", "rail", "5", "9", "5", "9", "y", "PLRL", "free"});
	CHECK(type_at(5, 9) == added);
	CHECK(GetUndergroundPiece(Below(5, 9))->rail.tracks == TrackBits{Track::Y});
	run({"underground", "station", "5", "11", "x", "2", "PLRL"});
	CHECK(type_at(6, 11) == added);
	RaiseEdge(TileXY(20, 5), DiagDirection::SW, 1);
	run({"underground", "ramp", "20", "5", "sw", "rail", "ELRL"});
	CHECK(type_at(20, 5) == RAILTYPE_ELECTRIC);

	/* An unknown label and a type the company may not build change nothing. */
	for (std::string_view label : {"ZZZZ", "MONO", "rail", "PLRLX"}) {
		CAPTURE(label);
		const auto before = State();
		run({"underground", "rail", "5", "15", "6", "15", label});
		run({"underground", "station", "5", "17", "x", "2", label});
		run({"underground", "ramp", "25", "5", "sw", "rail", label});
		CHECK(State() == before);
	}
}
