/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_station.cpp Stations with platforms underground, as the model counts them. No command builds a
 * platform below yet, so the pieces are written here as a building command will write them.
 */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_station_util.h"
#include "underground_save_util.h"
#include "underground_net_util.h"
#include "../order_cmd.h"

#include "../newgrf_station.h"
#include "../object_cmd.h"
#include "../object_type.h"
#include "../openttd.h"
#include "../rail_map.h"
#include "../road_map.h"
#include "../saveload/saveload_func.h"
#include "../station_base.h"
#include "../station_cmd.h"
#include "../station_kdtree.h"
#include "../station_map.h"
#include "../table/strings.h"
#include "../town.h"
#include "../underground/underground_company.h"
#include "../underground/underground_station.h"
#include "../waypoint_base.h"

#include "../safeguards.h"

namespace {

std::set<StationID> StationsAround(uint x, uint y)
{
	std::set<StationID> found;
	ForAllStationsAroundTiles(TileArea(TileXY(x, y), 1, 1), [&](Station *st, TileIndex) {
		found.insert(st->index);
		return true;
	});
	return found;
}

} // namespace

TEST_CASE("Platforms underground alone make a rail station", "[underground][station]")
{
	StationGame game;
	Station *st = NewStation(TileXY(20, 30));
	AddPlatforms(st, 20, 30, 3);

	CHECK(st->facilities == StationFacilities{StationFacility::Train});
	CHECK(st->train_station.IsEmpty());
	CHECK(Of(st->underground_platforms) == AreaNumbers{20, 30, 3, 1});
	CHECK(Of(st->spread) == AreaNumbers{20, 30, 3, 1});
	CHECK(st->HasRailPart());
	CHECK(st->GetPartLevels() == MapLevels{MapLevel::Underground});
	CHECK(st->xy == TileXY(20, 30));
	CHECK(st->GetCatchmentRadius() == 4);

	/* The place above and four tiles around it, as above a surface station. */
	for (auto [x, y] : {std::pair{16U, 26U}, std::pair{26U, 34U}, std::pair{16U, 34U}, std::pair{26U, 26U}}) {
		CHECK(st->TileIsInCatchment(TileXY(x, y)));
		CHECK(StationsAround(x, y) == std::set<StationID>{st->index});
	}
	for (auto [x, y] : {std::pair{15U, 30U}, std::pair{27U, 30U}, std::pair{20U, 25U}, std::pair{20U, 35U}}) {
		CHECK_FALSE(st->TileIsInCatchment(TileXY(x, y)));
		CHECK(StationsAround(x, y).empty());
	}

	/* The last platform taken away leaves the sign of a station that is gone. */
	RemovePlatforms(st, 20, 30, 3);
	CHECK(st->facilities.None());
	CHECK_FALSE(st->IsInUse());
	CHECK_FALSE(st->HasRailPart());
	CHECK(st->underground_platforms.IsEmpty());
	CHECK(st->spread.IsEmpty());
	CHECK(st->GetPartLevels() == MapLevels{});
	CHECK(StationsAround(20, 30).empty());
}

TEST_CASE("A platform is as long as its own station, track and level make it", "[underground][station]")
{
	StationGame game;
	Station *st = NewStation(TileXY(20, 30));
	Station *other = NewStation(TileXY(24, 30));
	for (uint x = 20; x < 23; x++) WritePlatform(Below(x, 30), st->index, Track::X);
	/* An electrified track carries what plain track does, a monorail does not. */
	WritePlatform(Below(23, 30), st->index, Track::X, RAILTYPE_ELECTRIC);
	WritePlatform(Below(24, 30), other->index, Track::X);
	WritePlatform(Below(19, 30), st->index, Track::X, RAILTYPE_MONO);
	WritePlatform(Below(26, 30), st->index, Track::Y);
	WritePlatform(Below(26, 31), st->index, Track::Y);
	ChangeUndergroundPiece(Below(20, 32), [](UndergroundPiece &piece) { piece.rail = {Track::X, RAILTYPE_RAIL, _current_company}; });

	CHECK(GetRailStationAt(Below(20, 30)) == st->index);
	CHECK(GetRailStationAt(Below(24, 30)) == other->index);
	CHECK(GetRailStationAt(Below(20, 32)) == StationID::Invalid()); // plain track
	CHECK(GetRailStationAt(Below(20, 33)) == StationID::Invalid()); // nothing
	CHECK(GetRailStationAt(OnSurface(TileXY(20, 30))) == StationID::Invalid());

	CHECK(IsCompatiblePlatformAt(Below(23, 30), Below(20, 30)));
	CHECK_FALSE(IsCompatiblePlatformAt(Below(19, 30), Below(20, 30)));
	CHECK_FALSE(IsCompatiblePlatformAt(Below(24, 30), Below(20, 30)));
	CHECK_FALSE(IsCompatiblePlatformAt(OnSurface(TileXY(21, 30)), Below(20, 30)));

	CHECK(GetRailPlatformLength(Below(20, 30)) == 4);
	CHECK(GetRailPlatformLength(Below(22, 30)) == 4);
	CHECK(GetRailPlatformLength(Below(20, 30), DiagDirection::SW) == 4);
	CHECK(GetRailPlatformLength(Below(20, 30), DiagDirection::NE) == 1);
	CHECK(GetRailPlatformLength(Below(22, 30), DiagDirection::SW) == 2);
	CHECK(GetRailPlatformLength(Below(22, 30), DiagDirection::NE) == 3);
	CHECK(GetRailPlatformLength(Below(24, 30)) == 1);
	CHECK(GetRailPlatformLength(Below(26, 30)) == 2);
	CHECK(GetRailPlatformLength(Below(26, 30), DiagDirection::SE) == 2);
	CHECK(GetRailPlatformLength(Below(26, 31), DiagDirection::SE) == 1);

	/* The same questions of a platform on the surface. */
	Station *above = BuildSurfaceRail(20, 40, 3, StationID::Invalid());
	CHECK(GetRailStationAt(OnSurface(TileXY(21, 40))) == above->index);
	CHECK(IsCompatiblePlatformAt(OnSurface(TileXY(22, 40)), OnSurface(TileXY(20, 40))));
	CHECK_FALSE(IsCompatiblePlatformAt(Below(22, 40), OnSurface(TileXY(20, 40))));
	CHECK(GetRailPlatformLength(OnSurface(TileXY(21, 40))) == 3);
	CHECK(GetRailPlatformLength(OnSurface(TileXY(21, 40)), DiagDirection::SW) == 2);

	for (const MapLocation &at : {Below(20, 30), OnSurface(TileXY(20, 40))}) {
		CHECK_FALSE(HasPlatformReservationAt(at));
		SetPlatformReservationAt(at, true);
		CHECK(HasPlatformReservationAt(at));
		SetPlatformReservationAt(at, false);
		CHECK_FALSE(HasPlatformReservationAt(at));
	}
	SetPlatformReservationAt(Below(26, 30), true);
	CHECK(GetUndergroundPiece(Below(26, 30))->rail.reservation == TrackBits{Track::Y});
}

TEST_CASE("A station is kept while any part of it is left on either level", "[underground][station]")
{
	StationGame game;
	AutoRestoreBackup<uint8_t> spread{_settings_game.station.station_spread, 8};

	Station *st = BuildSurfaceRail(20, 31, 2, StationID::Invalid());
	const StationID id = st->index;
	AddPlatforms(st, 20, 30, 3);
	CHECK(Of(st->train_station) == AreaNumbers{20, 31, 2, 1});
	CHECK(Of(st->underground_platforms) == AreaNumbers{20, 30, 3, 1});
	CHECK(Of(st->spread) == AreaNumbers{20, 30, 3, 2});
	CHECK(st->GetPartLevels() == MapLevels{MapLevel::Surface, MapLevel::Underground});

	/* The platforms below count against the spread of what joins above. */
	CHECK(BuildBusStop(28, 30, id, {}).GetErrorMessage() == STR_ERROR_STATION_TOO_SPREAD_OUT);
	CHECK(BuildBusStop(27, 30, id, {}).Succeeded());

	SECTION("the part below is taken away first") {
		RemovePlatforms(st, 20, 30, 3);
		CHECK(st->facilities == StationFacilities{StationFacility::Train});
		CHECK(st->underground_platforms.IsEmpty());
		CHECK(Of(st->spread) == AreaNumbers{20, 31, 2, 1});
		CHECK(st->GetPartLevels() == MapLevels{MapLevel::Surface});
		CHECK_FALSE(st->TileIsInCatchment(TileXY(26, 26)));
	}
	SECTION("the part above is taken away first") {
		REQUIRE(Command<Commands::RemoveFromRailStation>::Do(STATION_EXECUTE, TileXY(20, 31), TileXY(21, 31), false).Succeeded());
		CHECK(st->facilities == StationFacilities{StationFacility::Train});
		CHECK(st->train_station.IsEmpty());
		CHECK(Of(st->spread) == AreaNumbers{20, 30, 3, 1});
		CHECK(st->xy == TileXY(20, 30)); // the sign stays inside the station
		CHECK(st->GetPartLevels() == MapLevels{MapLevel::Underground});
		CHECK(st->TileIsInCatchment(TileXY(26, 26)));

		RemovePlatforms(st, 20, 30, 3);
		CHECK(st->facilities.None());
		CHECK(st->spread.IsEmpty());
	}
	SECTION("a bus stop keeps a station that loses its platforms") {
		REQUIRE(BuildBusStop(24, 30, id).Succeeded());
		REQUIRE(Command<Commands::RemoveFromRailStation>::Do(STATION_EXECUTE, TileXY(20, 31), TileXY(21, 31), false).Succeeded());
		CHECK(Of(st->spread) == AreaNumbers{20, 30, 5, 1});
		RemovePlatforms(st, 20, 30, 3);
		CHECK(st->facilities == StationFacilities{StationFacility::BusStop});
		CHECK(Of(st->spread) == AreaNumbers{24, 30, 1, 1});
		CHECK(st->GetPartLevels() == MapLevels{MapLevel::Surface});
	}
}

TEST_CASE("Platforms underground follow their company when it is bought or goes bankrupt", "[underground][station]")
{
	StationGame game;
	const CompanyID owner = _current_company;
	Station *st = NewStation(TileXY(20, 30));
	AddPlatforms(st, 20, 30, 3);

	SECTION("bought") {
		REQUIRE(Company::CanAllocateItem());
		const CompanyID buyer = Company::Create()->index;
		ChangeUndergroundOwner(owner, buyer);
		st->owner = buyer; // as the purchase does next
		CHECK(GetUndergroundPiece(Below(20, 30))->rail.owner == buyer);
		CHECK(Of(st->underground_platforms) == AreaNumbers{20, 30, 3, 1});
		CHECK(AreUndergroundStationsSound());
	}
	SECTION("bankrupt") {
		ChangeUndergroundOwner(owner, INVALID_OWNER);
		CHECK(GetUndergroundPieces().empty());
		CHECK(st->facilities.None());
		CHECK(st->underground_platforms.IsEmpty());
		CHECK(st->spread.IsEmpty());
	}
}

/* A test cannot finish a load, which needs the graphics; the chunks are loaded and the areas are built as after them. */
TEST_CASE("The areas of platforms underground come back after loading", "[underground][station]")
{
	std::string data;
	StationID id;
	{
		StationGame game;
		Station *st = NewStation(TileXY(20, 30));
		AddPlatforms(st, 20, 30, 3);
		SetPlatformReservationAt(Below(21, 30), true);
		id = st->index;
		data = Save();
	}

	UndergroundFixture fixture;
	CHECK(Refusal(WithUnknownChunk(data)).find("Unknown chunk type") != std::string::npos);
	Station *st = Station::Get(id);
	REQUIRE(st->underground_platforms.IsEmpty()); // nothing of it is saved
	CHECK(AreUndergroundStationsSound());
	RebuildUndergroundStationAreas();
	CHECK(Of(st->underground_platforms) == AreaNumbers{20, 30, 3, 1});
	CHECK(Of(st->spread) == AreaNumbers{20, 30, 3, 1});
	CHECK(st->facilities == StationFacilities{StationFacility::Train});
	CHECK(GetRailPlatformLength(Below(20, 30)) == 3);
	CHECK(HasPlatformReservationAt(Below(21, 30)));
	CHECK_FALSE(HasPlatformReservationAt(Below(20, 30)));
	Station::RecomputeCatchmentForAll();
	CHECK(st->TileIsInCatchment(TileXY(26, 34)));
	CHECK_FALSE(st->TileIsInCatchment(TileXY(27, 34)));
}

TEST_CASE("A platform record that no command writes is refused", "[underground][load]")
{
	StationGame game;
	Station *st = NewStation(TileXY(20, 30));
	AddPlatforms(st, 20, 30, 1);
	CHECK(IsUndergroundSupported());
	CHECK(AreUndergroundStationsSound());
	CHECK(PreviewError(Save()).empty());

	UndergroundPiece &piece = MakeUndergroundPiece(Below(20, 30));
	const UndergroundPiece sound = piece;

	SECTION("a combination without commands") {
		SECTION("no station") { piece.station = StationID::Invalid(); }
		SECTION("two tracks") { piece.rail.tracks = {Track::X, Track::Y}; }
		SECTION("a track across the tile") { piece.rail.tracks = Track::Upper; }
		SECTION("no track") { piece.rail = {}; }
		SECTION("a signal") {
			piece.rail.signals = Trackdir::X_NE;
			piece.rail.green = Trackdir::X_NE;
		}
		SECTION("a road") { piece.road[to_underlying(RoadTramType::Road)] = {ROAD_X, ROADTYPE_ROAD, _current_company}; }
		SECTION("a stop") { piece.kind = UndergroundKind::Stop; }
		CHECK_FALSE(IsUndergroundSupported());
		CHECK(PreviewError(Save()).find("newer version") != std::string::npos);
		piece = sound;
	}

	/* What only the stations of the game can tell, so the load dialog cannot. */
	SECTION("a station that does not fit") {
		SECTION("that does not exist") { piece.station = StationID{100}; }
		SECTION("that is a waypoint") {
			REQUIRE(Waypoint::CanAllocateItem());
			Waypoint *wp = Waypoint::Create(TileXY(30, 30));
			wp->owner = _current_company;
			wp->facilities.Set(StationFacility::Train);
			piece.station = wp->index;
		}
		SECTION("of another company") { st->owner = Owner(st->owner.base() + 1); }
		SECTION("without a rail station") { st->facilities.Reset(StationFacility::Train); }
		CHECK(IsUndergroundSupported());
		CHECK_FALSE(AreUndergroundStationsSound());
		piece = sound;
	}
}

/*
 * Hidden: the halves of docs/fork/evidence/2026-12-26-underground-stations-T2-load.py, which has the real program load
 * what the first writes, as a test cannot. With OTTD_STATIONS_SAVE naming a directory, a game with an underground-only
 * station, a headquarters above it, and one with parts on both levels, a platform of it reserved, is saved there as
 * good.sav, and the same game with a platform of another company as owner.sav, which loading refuses. With
 * OTTD_STATIONS_STATE naming the save the program wrote after running good.sav, that one is read back: the
 * underground-only station has passengers among what it always accepts, from the headquarters, only where the program
 * built its area after loading.
 */
TEST_CASE("Games with platforms underground for the real program to load", "[.stations]")
{
	const char *directory = std::getenv("OTTD_STATIONS_SAVE");
	const char *state = std::getenv("OTTD_STATIONS_STATE");
	const char *loaded = std::getenv("OTTD_STATIONS_LOADED");

	if (directory != nullptr) {
		const std::filesystem::path out{directory};
		StationGame game;
		/* A headquarters is built only in a game. */
		AutoRestoreBackup mode{_game_mode, GameMode::Normal};
		/* The first station of the game, by which it is read back. */
		Station *alone = NewStation(TileXY(20, 30));
		const CommandCost hq = Command<Commands::BuildObject>::Do(STATION_EXECUTE, TileXY(20, 31), OBJECT_HQ, 0);
		INFO(hq.GetErrorMessage().base());
		REQUIRE(hq.Succeeded());
		AddPlatforms(alone, 20, 30, 3);
		/* Saved without what the headquarters makes it accept, so that only the program can have found that. */
		REQUIRE(alone->always_accepted.Test(GetCargoTypeByLabel(CT_PASSENGERS)));
		alone->always_accepted = {};
		Station *both = BuildSurfaceRail(20, 41, 2, StationID::Invalid());
		AddPlatforms(both, 20, 40, 3);
		for (uint x = 20; x < 23; x++) SetPlatformReservationAt(Below(x, 40), true);
		/* A train that loads at a platform of its own: from a depot, down a ramp, along the plane. */
		auto at = [](uint x) { return TileXY(x, 55); };
		LayDepot(at(30), DiagDirection::SW);
		LayPath(MapLevel::Surface, {at(30), at(33)});
		LayMouth(at(33), DiagDirection::SW);
		LayPath(MapLevel::Underground, {at(33), at(36)});
		const StationID below_station = Platforms(at(36), at(39));
		Train *train = game.BuildTrain(at(30));
		Order order;
		order.MakeGoToStation(below_station);
		REQUIRE(Command<Commands::InsertOrder>::Do(STATION_EXECUTE, train->index, 0, order).Succeeded());
		game.Start(train);
		game.RunUntil([&] { return train->current_order.IsType(OT_LOADING); });
		UpdateSignalsInBuffer();
		std::ofstream(out / "good.sav", std::ios::binary) << Save();

		alone->owner = Owner(alone->owner.base() + 1);
		std::ofstream(out / "owner.sav", std::ios::binary) << Save();
	}

	if (state != nullptr) {
		std::ifstream in(state, std::ios::binary);
		const std::string data{std::istreambuf_iterator<char>(in), {}};
		UndergroundFixture fixture;
		CHECK(Refusal(WithUnknownChunk(data)).find("Unknown chunk type") != std::string::npos);
		SetupCargoForClimate(LandscapeType::Temperate);
		const Station *alone = Station::Get(StationID{0});
		CHECK(alone->train_station.IsEmpty());
		CHECK(alone->always_accepted.Test(GetCargoTypeByLabel(CT_PASSENGERS)));
		CHECK(GetUndergroundPieces().size() == 13);
		CHECK(HasPlatformReservationAt(Below(21, 40)));
	}

	/* The game as the program saved it right after loading, before any tick: the train still loads below. */
	if (loaded != nullptr) {
		std::ifstream in(loaded, std::ios::binary);
		const std::string data{std::istreambuf_iterator<char>(in), {}};
		UndergroundFixture fixture;
		CHECK(Refusal(WithUnknownChunk(data)).find("Unknown chunk type") != std::string::npos);
		const Train *train = nullptr;
		for (const Train *t : Train::Iterate()) {
			if (t->IsFrontEngine()) train = t;
		}
		REQUIRE(train != nullptr);
		CHECK(train->current_order.IsType(OT_LOADING));
		CHECK(train->GetMovingFront()->level == MapLevel::Underground);
		CHECK(GetRailStationAt(train->GetMovingFront()->GetLocation()) == train->last_station_visited);
		CHECK(HasPlatformReservationAt(train->GetMovingFront()->GetLocation()));
	}
}
