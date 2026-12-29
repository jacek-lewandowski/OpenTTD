/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_scenes.cpp Savegames of scenes described as data, for pictures of the running game.
 *
 * Hidden: it builds nothing unless the environment variable OTTD_SCENES names a directory, whose every
 * description <name>.json it saves as <name>.sav. fork/tools/underground_scenes.py writes the descriptions.
 */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../3rdparty/nlohmann/json.hpp"
#include "underground_station_util.h"
#include "underground_save_util.h"
#include "../house.h"
#include "../object_cmd.h"
#include "../order_base.h"
#include "../order_cmd.h"
#include "../rail_cmd.h"
#include "../signal_func.h"
#include "../tunnelbridge_cmd.h"
#include "../rail_map.h"
#include "../road_map.h"
#include "../station_base.h"
#include "../station_cmd.h"
#include "../station_map.h"
#include "../tile_map.h"
#include "../town.h"
#include "../town_kdtree.h"
#include "../town_map.h"
#include "../tree_map.h"
#include "../water_map.h"
#include "../waypoint_base.h"
#include "../waypoint_cmd.h"
#include "../table/strings.h"
#include "../safeguards.h"

namespace {

using Json = nlohmann::json;

constexpr uint SIZE = TrainGame::SIZE;
constexpr DoCommandFlags BUILD{DoCommandFlag::Execute, DoCommandFlag::Auto};

TileIndex At(const Json &entry) { return TileXY(entry[0].get<uint>(), entry[1].get<uint>()); }

/** The corner heights; outside what the scene describes the land goes on as at its edge. */
void ShapeLand(const Json &scene)
{
	std::vector<uint8_t> height(SIZE * SIZE, 0);
	uint low_x = SIZE, high_x = 0, low_y = SIZE, high_y = 0;
	for (const Json &corner : scene["corners"]) {
		const uint x = corner[0], y = corner[1];
		height[y * SIZE + x] = corner[2];
		low_x = std::min(low_x, x); high_x = std::max(high_x, x);
		low_y = std::min(low_y, y); high_y = std::max(high_y, y);
	}
	if (low_x > high_x) return;
	for (TileIndex tile : Map::Iterate()) {
		SetTileHeight(tile, height[Clamp(TileY(tile), low_y, high_y) * SIZE + Clamp(TileX(tile), low_x, high_x)]);
	}
}

DiagDirection DirectionOf(const Json &name)
{
	static const std::map<std::string, DiagDirection> directions{{"ne", DiagDirection::NE}, {"se", DiagDirection::SE}, {"sw", DiagDirection::SW}, {"nw", DiagDirection::NW}};
	return directions.at(name);
}

void Succeed(CommandCost result, const Json &e)
{
	CAPTURE(e.dump(), result.GetErrorMessage().base());
	REQUIRE(result.Succeeded());
}

const Json &List(const Json &scene, const char *key)
{
	static const Json none = Json::array();
	return scene.contains(key) ? scene.at(key) : none;
}

/** Rectangles of neighbouring platform tiles, each a station. */
std::vector<std::pair<TileArea, Axis>> PlatformAreas(const Json &platforms)
{
	std::map<std::pair<uint, uint>, Axis> left;
	for (const Json &p : platforms) left[{p[1], p[0]}] = p[2] == "X" ? Axis::X : Axis::Y;
	std::vector<std::pair<TileArea, Axis>> areas;
	while (!left.empty()) {
		const auto [first, axis] = *left.begin();
		const auto [y, x] = first;
		uint w = 1, h = 1;
		while (left.contains({y, x + w})) w++;
		while (left.contains({y + h, x})) h++;
		for (uint dy = 0; dy < h; dy++) {
			for (uint dx = 0; dx < w; dx++) left.erase({y + dy, x + dx});
		}
		areas.emplace_back(TileArea(TileXY(x, y), w, h), axis);
	}
	return areas;
}

/** Path signals on the underground track; a second one on the same spot turns it round. */
void BuildSignals(const Json &scene)
{
	for (const Json &e : List(scene, "signals")) {
		const Track track = FindFirstTrack(static_cast<TrackBits>(e[2].get<uint8_t>()));
		for (int i = e[3].get<int>(); i < 2; i++) {
			Succeed(Command<Commands::BuildUndergroundSignal>::Do(BUILD, At(e), track, SignalType::Path, SignalVariant::Electric,
					false, false, false, SignalType::Block, SignalType::Block, 0, 0), e);
		}
	}
}

/** Platforms underground, each a station of its own or a part of the one the scene names. */
void BuildPlatformsBelow(const Json &scene, const std::set<TileIndex> &wired)
{
	const auto areas = PlatformAreas(List(scene, "uplatforms"));
	for (const Json &e : List(scene, "below")) {
		/* The area of the name's station: the one over the tile, or the nearest. */
		const auto area = std::ranges::min_element(areas, {}, [&](const auto &a) {
			return a.first.Contains(At(e)) ? 0U : DistanceManhattan(a.first.tile, At(e));
		});
		REQUIRE(area != areas.end());
		const auto &[tiles, axis] = *area;
		const StationID join = e[3].is_null() ? StationID::Invalid() : GetStationIndex(At(e[3]));
		Succeed(Command<Commands::BuildUndergroundRailStation>::Do(BUILD, tiles.tile, wired.contains(tiles.tile) ? RAILTYPE_ELECTRIC : RAILTYPE_RAIL,
				axis, axis == Axis::X ? tiles.h : tiles.w, axis == Axis::X ? tiles.w : tiles.h, join, join == StationID::Invalid()), e);
		Station::Get(GetRailStationAt({MapLevel::Underground, tiles.tile}))->name = e[2];
	}
}

/** Stations of many companies, for the signs on their colours. */
void BuildCompanyStations(const Json &scene, Company *first, Company *second)
{
	std::vector<Company *> companies{first, second};
	for (const Json &e : List(scene, "companies")) {
		const uint i = e[3];
		while (companies.size() <= i) {
			REQUIRE(Company::CanAllocateItem());
			Company *c = Company::Create();
			c->money = 100000000;
			c->avail_railtypes = first->avail_railtypes;
			c->clear_limit = c->terraform_limit = c->tree_limit = UINT32_MAX;
			companies.push_back(c);
		}
		Company *c = companies[i];
		c->colour = static_cast<Colours>(i);
		/* The names are painted from this table, which the game fills when it loads. */
		_company_colours[c->index] = c->colour;
		c->name = e[4];
		AutoRestoreBackup current(_current_company, c->index);
		const bool below = e[2] == "below";
		if (below) {
			Succeed(Command<Commands::BuildUndergroundRailStation>::Do(BUILD, At(e), RAILTYPE_RAIL, Axis::X, 1, 2, StationID::Invalid(), false), e);
		} else {
			Succeed(Command<Commands::BuildRailStation>::Do(BUILD, At(e), RAILTYPE_RAIL, Axis::X, 1, 2, STAT_CLASS_DFLT, 0, NEW_STATION, true), e);
		}
		Station::Get(below ? GetRailStationAt({MapLevel::Underground, At(e)}) : GetStationIndex(At(e)))->name = e[4];
		UpdateSignalsInBuffer();
	}
}

StationID StationNamed(const std::string &name)
{
	for (const Station *st : Station::Iterate()) {
		if (st->name == name) return st->index;
	}
	FAIL("no station named " << name);
	return StationID::Invalid();
}

/**
 * The trains, each driven by the game from its depot. One sent to a single station is left standing there, loading
 * for good; one sent between two is saved on its way, once it is underground.
 */
void RunTrains(TrainGame &game, const Json &scene)
{
	for (const Json &e : List(scene, "trains")) {
		const Json &depot = scene["depots"][e[0].get<size_t>()];
		Train *train = game.BuildTrain(At(depot), e[3] == "electric" ? ELECTRIC_ENGINE : STEAM_ENGINE, e[2]);
		const bool stays = e.size() < 5;
		for (size_t i = 1; i < e.size(); i += 3) {
			Order order;
			order.MakeGoToStation(StationNamed(e[i]));
			order.SetStopLocation(OrderStopLocation::Middle);
			if (stays) order.SetLoadType(OrderLoadType::FullLoad);
			Succeed(Command<Commands::InsertOrder>::Do(DoCommandFlag::Execute, train->index, train->GetNumOrders(), order), e);
		}
		game.Start(train);
		game.RunUntil([&] { return stays ? train->current_order.IsType(OT_LOADING) : train->level == MapLevel::Underground; });
	}
}

void Build(TrainGame &game, const Json &scene)
{
	Company *company = game.company;
	company->name = "Borowickie Koleje";
	/* Without a president's name a client that joins the saved game as a new company stops the server. */
	company->president_name = "Jan Borowicki";
	/* Two clients of the sync check play in this company; the server makes anyone else a spectator. */
	company->allow_any = true;
	const CompanyID player = company->index;
	std::vector<Town *> towns;
	for (const Json &town : scene["towns"]) towns.push_back(NewTown(At(town), town[2]));
	if (towns.empty()) towns.push_back(NewTown(TileXY(SIZE - 6, SIZE - 6), "Borowice"));
	Town *town = towns.front();

	/* A second company, for what a player may not touch. */
	REQUIRE(Company::CanAllocateItem());
	Company *second = Company::Create();
	second->money = 100000000;
	second->name = "Obca Kolej";
	second->president_name = "Anna Obca";
	second->colour = Colours::Red;
	second->clear_limit = second->terraform_limit = second->tree_limit = UINT32_MAX;
	second->avail_railtypes = company->avail_railtypes;
	second->avail_roadtypes = company->avail_roadtypes;
	const CompanyID other = second->index;
	/* Where a scene names an owner: the player's company, else the second one. */
	auto owner = [&](const Json &e, size_t at) { return e.size() > at && e[at] == "other" ? other : player; };

	ShapeLand(scene);
	/* A river, which unlike the sea does not spread over flat land. */
	for (const Json &e : scene["water"]) MakeRiver(At(e), 0);

	for (const Json &e : scene["ramps"]) {
		const bool rail = e[3] == "rail";
		const RailType railtype = e[4] ? RAILTYPE_ELECTRIC : RAILTYPE_RAIL;
		const RoadType roadtype = e[3] == "tram" ? ROADTYPE_TRAM : ROADTYPE_ROAD;
		AutoRestoreBackup current(_current_company, owner(e, 5));
		Succeed(Command<Commands::BuildRamp>::Do(BUILD, At(e), DirectionOf(e[2]), rail ? TransportType::Rail : TransportType::Road,
				rail ? railtype : INVALID_RAILTYPE, rail ? INVALID_ROADTYPE : roadtype), e);
		/* The buffer of signals to update holds one company's at a time. */
		UpdateSignalsInBuffer();
	}

	for (const Json &e : scene["rail"]) MakeRailNormal(At(e), player, static_cast<TrackBits>(e[2].get<uint8_t>()), RAILTYPE_RAIL);
	for (const Json &e : scene["rail"]) SetTileOwner(At(e), owner(e, 3));
	for (const Json &e : scene["road"]) {
		MakeRoadNormal(At(e), static_cast<RoadBits>(e[2].get<uint8_t>()), ROADTYPE_ROAD, INVALID_ROADTYPE, town->index, OWNER_TOWN, player);
		if (e.size() > 3) SetRoadOwner(At(e), RoadTramType::Road, owner(e, 3));
		/* The prototype's streets have pavements. */
		SetRoadside(At(e), Roadside::Paved);
	}
	for (const auto &[area, axis] : PlatformAreas(scene["platforms"])) {
		Succeed(Command<Commands::BuildRailStation>::Do(BUILD, area.tile, RAILTYPE_RAIL, axis, axis == Axis::X ? area.h : area.w,
				axis == Axis::X ? area.w : area.h, STAT_CLASS_DFLT, 0, NEW_STATION, true), scene["platforms"]);
	}
	for (const Json &e : scene["stops"]) {
		const DiagDirection dir = AxisToDiagDir(e[2] == "X" ? Axis::X : Axis::Y);
		Succeed(Command<Commands::BuildRoadStop>::Do(BUILD, At(e), 1, 1, RoadStopType::Bus, true, dir, ROADTYPE_ROAD, ROADSTOP_CLASS_DFLT, 0, NEW_STATION, true), e);
	}
	for (const Json &e : scene["stations"]) {
		const TileIndex tile = At(e);
		REQUIRE(IsTileType(tile, TileType::Station));
		Station::Get(GetStationIndex(tile))->name = e[2];
	}
	for (const Json &e : List(scene, "removed")) {
		Succeed(Command<Commands::BuildRailStation>::Do(BUILD, At(e), RAILTYPE_RAIL, Axis::X, 1, 1, STAT_CLASS_DFLT, 0, NEW_STATION, true), e);
		Station::Get(GetStationIndex(At(e)))->name = e[2];
		Succeed(Command<Commands::RemoveFromRailStation>::Do(BUILD, At(e), At(e), false), e);
	}
	for (const Json &e : List(scene, "waypoints")) {
		Succeed(Command<Commands::BuildRailWaypoint>::Do(BUILD, At(e), Axis::X, 1, 1, STAT_CLASS_WAYP, 0, StationID::Invalid(), false), e);
		BaseStation::GetByTile(At(e))->name = e[2];
	}
	for (const Json &e : List(scene, "depots")) {
		Succeed(Command<Commands::BuildRailDepot>::Do(BUILD, At(e), e[3] ? RAILTYPE_ELECTRIC : RAILTYPE_RAIL, DirectionOf(e[2])), e);
	}
	for (const Json &e : scene["houses"]) {
		const HouseID house = static_cast<HouseID>(e[2].get<uint>());
		CAPTURE(e.dump());
		REQUIRE(HouseSpec::Get(house)->building_flags.Test(BuildingFlag::Size1x1));
		MakeHouseTile(At(e), town->index, 0, TOWN_HOUSE_COMPLETED, house, 0, false);
	}
	for (const Json &e : scene["trees"]) {
		const uint hash = TileX(At(e)) * 7 + TileY(At(e)) * 13;
		MakeTree(At(e), static_cast<TreeType>(TREE_TEMPERATE + hash % 6), hash % 3, TreeGrowthStage::Growing3, TreeGround::Grass, 3);
	}

	std::set<TileIndex> wired;
	for (const Json &e : scene["wired"]) wired.insert(At(e));
	for (const Json &e : scene["urail"]) {
		UndergroundPiece &piece = MakeUndergroundPiece({MapLevel::Underground, At(e)});
		piece.rail.tracks = static_cast<TrackBits>(e[2].get<uint8_t>());
		piece.rail.type = wired.contains(At(e)) ? RAILTYPE_ELECTRIC : RAILTYPE_RAIL;
		piece.rail.owner = owner(e, 3);
	}
	for (RoadTramType rtt : {RoadTramType::Road, RoadTramType::Tram}) {
		for (const Json &e : scene[rtt == RoadTramType::Road ? "uroad" : "utram"]) {
			UndergroundPiece &piece = MakeUndergroundPiece({MapLevel::Underground, At(e)});
			UndergroundRoad &road = piece.road[to_underlying(rtt)];
			road.bits = static_cast<RoadBits>(e[2].get<uint8_t>());
			road.type = rtt == RoadTramType::Road ? ROADTYPE_ROAD : ROADTYPE_TRAM;
			road.owner = owner(e, 3);
		}
	}

	BuildPlatformsBelow(scene, wired);
	BuildSignals(scene);
	BuildCompanyStations(scene, company, second);
	RunTrains(game, scene);
	for (const Json &e : List(scene, "late")) {
		ChangeUndergroundPiece({MapLevel::Underground, At(e)}, [&](UndergroundPiece &piece) {
			piece.rail.tracks = piece.rail.tracks | static_cast<TrackBits>(e[2].get<uint8_t>());
		});
	}

	/* What only the scene of the refusals holds. */
	for (const Json &e : List(scene, "tunnels")) {
		Succeed(Command<Commands::BuildTunnel>::Do(BUILD, At(e), TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE), e);
		/* A posted command empties the signal buffer itself. */
		UpdateSignalsInBuffer();
	}
	for (const Json &e : List(scene, "objects")) {
		/* As the map generator builds them: a lighthouse is not for companies to build. */
		AutoRestoreBackup current(_current_company, OWNER_NONE);
		AutoRestoreBackup generating(_generating_world, true);
		Succeed(Command<Commands::BuildObject>::Do(BUILD, At(e), static_cast<ObjectType>(e[2].get<uint>()), 0), e);
	}
	for (const Json &e : List(scene, "roadworks")) StartRoadWorks(At(e));
	if (scene.contains("rating")) {
		for (Town *t : Town::Iterate()) {
			t->ratings[player] = scene["rating"].get<int>();
			t->have_ratings.Set(player);
		}
	}
	/* So that a paused game still answers every tool. */
	_settings_game.construction.command_pause_level = CommandPauseLevel::AllActions;
}

} // namespace

TEST_CASE("Scenes described as data are saved for pictures", "[.scenes]")
{
	const char *directory = std::getenv("OTTD_SCENES");
	if (directory == nullptr) return;
	for (const auto &file : std::filesystem::directory_iterator(directory)) {
		if (file.path().extension() != ".json") continue;
		CAPTURE(file.path().string());
		AutoRestoreBackup mode(_game_mode, GameMode::Normal);
		TrainGame game;
		Build(game, Json::parse(std::ifstream(file.path())));
		std::filesystem::path save = file.path();
		/* A scene loads paused: a river would otherwise flood the flat land, and trains would run on. */
		AutoRestoreBackup<PauseModes> paused(_pause_mode, PauseModes{PauseMode::Normal});
		std::ofstream(save.replace_extension(".sav"), std::ios::binary) << Save();
	}
}
