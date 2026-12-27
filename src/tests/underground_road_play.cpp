/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_road_play.cpp A game that holds roads underground, which the tools no longer build: it loads and
 * runs, and the buses and trams of the surface turn round in front of its mouths.
 */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../cargotype.h"
#include "../engine_base.h"
#include "../road_cmd.h"
#include "../roadveh.h"
#include "../underground/underground_ramp.h"
#include "underground_train_util.h"
#include "../safeguards.h"

namespace {

constexpr auto Execute = DoCommandFlag::Execute;
constexpr EngineID BUS{116}; ///< MPS Regal Bus, the first bus of the temperate climate.

/** What lies at the end of the street: nothing, or a mouth of a ramp for one kind. */
enum class StreetEnd : uint8_t { Grass, RailMouth, RoadMouth, TramMouth };

/** A depot at tile 0, a straight street to tile 6 and at tile 7 the mouth, or grass. */
struct Street {
	static constexpr uint END = 7;

	TrainGame &game;
	TileIndex start;
	VehicleID vehicle{};

	TileIndex Tile(uint i) const { return this->start + static_cast<int>(i) * TileOffsByDiagDir(DiagDirection::SW); }

	Street(TrainGame &game, RoadType roadtype, StreetEnd end, TileIndex start = TileXY(100, 100)) : game(game), start(start)
	{
		REQUIRE(Command<Commands::BuildRoadDepot>::Do(Execute, this->Tile(0), roadtype, DiagDirection::SW).Succeeded());
		for (uint i = 1; i < END; i++) {
			REQUIRE(Command<Commands::BuildRoad>::Do(Execute, this->Tile(i), ROAD_X, roadtype, {}, TownID::Invalid()).Succeeded());
		}
		if (end != StreetEnd::Grass) {
			RaiseEdge(this->Tile(END), DiagDirection::SW, 1);
			const TransportType transport = end == StreetEnd::RailMouth ? TransportType::Rail : TransportType::Road;
			REQUIRE(Command<Commands::BuildRamp>::Do(Execute, this->Tile(END), DiagDirection::SW, transport,
					end == StreetEnd::RailMouth ? RAILTYPE_RAIL : INVALID_RAILTYPE,
					end == StreetEnd::RailMouth ? INVALID_ROADTYPE : end == StreetEnd::RoadMouth ? ROADTYPE_ROAD : ROADTYPE_TRAM).Succeeded());
		}

		/* No tram is among the standard vehicles, so the bus is made one where the street has tramway. */
		Engine *engine = Engine::Get(BUS);
		engine->VehInfo<RoadVehicleInfo>().roadtype = roadtype;
		engine->company_avail.Set(game.company->index);
		/* Loading the add-ons gives each engine its goods, which the test game does only for trains. */
		engine->info.cargo_type = GetCargoTypeByLabel(CT_PASSENGERS);
		auto [cost, id, capacity, mail, cargo] = Command<Commands::BuildVehicle>::Do(Execute, this->Tile(0), BUS, false, INVALID_CARGO, ClientID{});
		INFO(cost.GetErrorMessage().base());
		REQUIRE(cost.Succeeded());
		this->vehicle = id;
		REQUIRE(Command<Commands::StartStopVehicle>::Do(Execute, this->vehicle, false).Succeeded());
	}
};

/** Tick the game, and note where the vehicle is after each tick. */
std::vector<std::pair<int32_t, int32_t>> Drive(const Street &street, uint ticks)
{
	std::vector<std::pair<int32_t, int32_t>> trace;
	for (uint i = 0; i < ticks; i++) {
		CallVehicleTicks();
		const RoadVehicle *v = RoadVehicle::Get(street.vehicle);
		REQUIRE_FALSE(v->vehstatus.Test(VehState::Crashed));
		trace.emplace_back(v->x_pos, v->y_pos);
	}
	return trace;
}

} // namespace

TEST_CASE("A bus and a tram turn round in front of a mouth as at the end of a road", "[underground][road]")
{
	const RoadType roadtype = GENERATE(ROADTYPE_ROAD, ROADTYPE_TRAM);
	const StreetEnd end = GENERATE(StreetEnd::RailMouth, StreetEnd::RoadMouth, StreetEnd::TramMouth);
	CAPTURE(to_underlying(roadtype), to_underlying(end));
	constexpr uint TICKS = 3000;

	std::vector<std::pair<int32_t, int32_t>> at_grass;
	{
		TrainGame game;
		game.Flatten(0);
		at_grass = Drive(Street{game, roadtype, StreetEnd::Grass}, TICKS);
	}

	TrainGame game;
	game.Flatten(0);
	const Street street{game, roadtype, end};
	const auto trace = Drive(street, TICKS);
	CHECK(trace == at_grass);

	/* It reaches the last tile of the street, never goes on to the mouth, and comes back. */
	const uint last = TileX(street.Tile(Street::END - 1)) * TILE_SIZE;
	CHECK(std::ranges::any_of(trace, [&](const auto &pos) { return static_cast<uint>(pos.first) >= last; }));
	CHECK(std::ranges::all_of(trace, [&](const auto &pos) { return static_cast<uint>(pos.first) < last + TILE_SIZE; }));
	const auto furthest = std::ranges::max_element(trace, {}, &std::pair<int32_t, int32_t>::first);
	CHECK(std::ranges::any_of(furthest, trace.end(), [&](const auto &pos) { return pos.first < static_cast<int32_t>(TileX(street.Tile(2)) * TILE_SIZE); }));
}

/*
 * Hidden: the two halves of fork/tools/underground_road_play.py, which has the real program load and run what the
 * first writes, as a test cannot: the end of a load needs the graphics. With OTTD_ROADPLAY_SAVE naming a file, a game
 * with a bus before a mouth of each kind and with road and tramway underground is saved there. With
 * OTTD_ROADPLAY_STATES naming a directory, the savegames in it, taken after different numbers of ticks, are read back.
 */
TEST_CASE("A game with roads underground for the real program to run", "[.roadplay]")
{
	const char *save = std::getenv("OTTD_ROADPLAY_SAVE");
	const char *states = std::getenv("OTTD_ROADPLAY_STATES");
	constexpr std::array<StreetEnd, 3> ENDS{StreetEnd::RailMouth, StreetEnd::RoadMouth, StreetEnd::TramMouth};

	if (save != nullptr) {
		TrainGame game;
		game.Flatten(0);
		NewTown(TileXY(60, 60), "Borowice");
		for (uint i = 0; i < ENDS.size(); i++) Street{game, ROADTYPE_ROAD, ENDS[i], TileXY(100, 100 + 10 * i)};
		for (uint x = 108; x < 112; x++) {
			REQUIRE(Command<Commands::BuildUndergroundRoad>::Do(Execute, TileXY(x, 110), ROADTYPE_ROAD, ROAD_X).Succeeded());
			REQUIRE(Command<Commands::BuildUndergroundRoad>::Do(Execute, TileXY(x, 120), ROADTYPE_TRAM, ROAD_X).Succeeded());
		}
		UpdateSignalsInBuffer();
		std::ofstream(save, std::ios::binary) << Save();
	}

	if (states != nullptr) {
		/* The buses that were seen on their way back from a mouth, by the row of their street. */
		std::set<uint> turned;
		uint read = 0;
		for (const auto &file : std::filesystem::directory_iterator(states)) {
			if (file.path().extension() != ".sav") continue;
			CAPTURE(file.path().string());
			std::ifstream in(file.path(), std::ios::binary);
			const std::string data{std::istreambuf_iterator<char>(in), {}};

			UndergroundFixture fixture;
			Map::Allocate(256, 256);
			CHECK(Refusal(WithUnknownChunk(data)).find("Unknown chunk type") != std::string::npos);
			CHECK(AreRampsWhole());
			CHECK(GetUndergroundPieces().size() == 3 + 2 * 4);

			uint buses = 0;
			for (const RoadVehicle *v : RoadVehicle::Iterate()) {
				CAPTURE(v->x_pos, v->y_pos);
				buses++;
				CHECK_FALSE(v->vehstatus.Test(VehState::Crashed));
				/* Between its depot and the last tile of its street. */
				CHECK(TileX(v->tile) >= 100);
				CHECK(TileX(v->tile) < 100 + Street::END);
				if (v->direction == Direction::NE) turned.insert(TileY(v->tile));
			}
			CHECK(buses == ENDS.size());
			read++;
		}
		CHECK(read > 1);
		CHECK(turned == std::set<uint>{100, 110, 120});
	}
}
