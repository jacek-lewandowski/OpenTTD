/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_vehicle_save.cpp What a savegame holds of the trains underground, and which games are refused.
 * A test can load only what is refused (underground_save.cpp), so that a saved game runs on as before is shown in the running game.
 */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_net_util.h"
#include "underground_save_util.h"
#include "../effectvehicle_base.h"
#include "../underground/underground_map.h"
#include "../underground/underground_ramp.h"
#include "../safeguards.h"

namespace {

/** A line of which one train is driven to where a case wants it. */
struct SavedLine {
	TrainGame game;
	TrainLine line{DiagDirection::SW, 4};
	Train *train;

	SavedLine()
	{
		this->line.Build(this->game);
		this->train = this->game.BuildTrain(this->line.Tile(0));
		this->game.Start(this->train);
	}

	/** Run until the front has come to a tile of the line. */
	void Drive(uint to)
	{
		StopTrainWhen(this->game, this->train, [&] { return this->train->GetMovingFront()->track != Track::Depot && this->line.IndexOf(this->train->GetMovingFront()->tile) == to; });
		UpdateSignalsInBuffer();
	}

	uint Ramp() const { return this->line.MouthDown() + 2; }
	uint Plane() const { return this->line.MouthDown() + this->line.height + 4; }
};

/** A record of the chunk as its bytes, with its length in front. */
std::string Record(uint32_t vehicle, uint8_t level)
{
	return Bytes({{6, 1}, {vehicle, 4}, {level, 1}});
}

/** The savegame with a record of the chunk of vehicles replaced. */
std::string WithRecord(std::string data, const std::string &old, const std::string &record)
{
	const size_t at = data.find(old, data.find("UGVH"));
	REQUIRE(at != std::string::npos);
	return data.replace(at, old.size(), record);
}

constexpr std::string_view BROKEN = "Invalid underground vehicle";
constexpr std::string_view NEWER = "newer version";

bool Says(const std::string &message, std::string_view what) { return message.find(what) != std::string::npos; }

} // namespace

TEST_CASE("The chunk of vehicles is written only while a train is underground", "[underground][save]")
{
	SavedLine s;
	CHECK(Save().find("UGVH") == std::string::npos);
	s.Drive(s.Plane());
	const std::string data = Save();
	CHECK(data.find("UGVH") != std::string::npos);
	/* One record for each vehicle below, none for those above. */
	for (const Train *u = s.train; u != nullptr; u = u->Next()) {
		CAPTURE(u->index.base());
		CHECK((data.find(Record(u->index.base(), 1), data.find("UGVH")) != std::string::npos) == (u->level != MapLevel::Surface));
	}
	CHECK(PreviewError(data).empty());
}

/* The check of a loaded game must pass whatever the game itself makes, or a game of the family would not load again. */
TEST_CASE("Every state of trains going down, up, turning and crashing is one a load accepts", "[underground][save]")
{
	const bool crash = GENERATE(false, true);
	const uint turn = GENERATE(0, 1);
	CAPTURE(crash, turn);

	SavedLine s;
	Train *other = nullptr;
	const uint far = s.line.Last();
	if (crash) other = s.game.BuildTrain(s.line.Tile(far));
	bool turned = false, forced = false, wrecked_below = false, straddled = false;
	for (uint tick = 0; tick < 6000; tick++) {
		CallVehicleTicks();
		const uint front = s.train->track == Track::Depot ? 0 : s.line.IndexOf(s.train->GetMovingFront()->tile);
		if (turn == 1 && !turned && front == s.Ramp()) {
			REQUIRE(Command<Commands::ReverseTrainDirection>::Do(DoCommandFlag::Execute, s.train->index, false).Succeeded());
			turned = true;
		}
		if (crash && !forced && front == s.Plane()) {
			s.game.ForceStart(other);
			forced = true;
		}
		UpdateSignalsInBuffer();
		INFO("tick " << tick);
		REQUIRE(AreVehiclesOnTheirLevel());
		wrecked_below |= s.train->vehstatus.Test(VehState::Crashed) && s.train->level == MapLevel::Underground;
		straddled |= s.train->GetMovingFront()->level != s.train->GetMovingBack()->level;
	}
	/* The states the case is for did come about. */
	CHECK(turned == (turn == 1));
	CHECK(wrecked_below == crash);
	CHECK(straddled);
}

/* The other half: a train of the surface over rail below, along it and across it, and in a depot over it. */
TEST_CASE("A train that runs over underground rail is one a load accepts", "[underground][save]")
{
	SavedLine s;
	const Track track = GENERATE(Track::X, Track::Y);
	for (uint i = 0; i < s.line.MouthDown(); i++) {
		REQUIRE(Command<Commands::BuildUndergroundRail>::Do(DoCommandFlag::Execute, s.line.Tile(i), RAILTYPE_RAIL, track).Succeeded());
	}
	UpdateSignalsInBuffer();
	bool in_depot = false, over = false;
	const uint ticks = s.game.RunUntil([&] { return s.train->GetMovingFront()->level != MapLevel::Surface; }, [&] {
		REQUIRE(AreVehiclesOnTheirLevel());
		in_depot |= s.train->Last()->track == Track::Depot;
		over |= s.train->Last()->track != Track::Depot;
	});
	CAPTURE(ticks);
	CHECK(in_depot);
	CHECK(over);
	/* A wreck stays over it. */
	s.train->Crash(false);
	UpdateSignalsInBuffer();
	CHECK(AreVehiclesOnTheirLevel());
}

/* A train below is where the pieces carry it; a savegame that says otherwise would stop the game, so it is refused. */
TEST_CASE("A game with a train that is not where its level says is refused as broken", "[underground][save]")
{
	SavedLine s;
	const int damage = GENERATE(range(0, 12));
	CAPTURE(damage);
	s.Drive(s.Plane());
	Train *front = s.train->GetMovingFront()->First();
	REQUIRE(front->level == MapLevel::Underground);
	REQUIRE(AreVehiclesOnTheirLevel());

	switch (damage) {
		case 0: front->level = MapLevel::Surface; break; // the record is lost on the plane, under grass
		case 1: front->z_pos += TILE_HEIGHT; break;
		case 2: front->tile += TileDiffXY(0, 1); break; // the position names another tile, one without a piece
		case 3: front->track = Track::Y; break; // not a track of the piece
		case 4: front->track = Track::Depot; break;
		case 5: front->x_pos += 16 * TILE_SIZE; front->tile = TileVirtXY(front->x_pos, front->y_pos); break;
		case 6: RemoveUndergroundPiece(front->GetLocation()); break;
		case 7: { // the record is lost in a mouth
			const TileIndex mouth = s.line.Tile(s.line.MouthDown());
			front->level = MapLevel::Surface;
			front->tile = mouth;
			front->x_pos = TileX(mouth) * TILE_SIZE;
			front->y_pos = TileY(mouth) * TILE_SIZE;
			break;
		}
		case 8: front->tile += TileOffsByDiagDir(s.line.down); break; // a piece with the same track, the position not on it
		case 9: { // the record is lost in the mouth of a road ramp, where no rail lies below
			const TileIndex mouth = s.line.Tile(s.line.MouthDown()) + 8 * TileOffsByDiagDir(ChangeDiagDir(s.line.down, DiagDirDiff::Right90));
			RaiseEdge(mouth, s.line.down, s.line.height + 1);
			Company::Get(_current_company)->money = 100000000;
			REQUIRE(Command<Commands::BuildRamp>::Do(DoCommandFlag::Execute, mouth, s.line.down, TransportType::Road, INVALID_RAILTYPE, ROADTYPE_ROAD).Succeeded());
			front->level = MapLevel::Surface;
			front->tile = mouth;
			front->x_pos = TileX(mouth) * TILE_SIZE;
			front->y_pos = TileY(mouth) * TILE_SIZE;
			break;
		}
		case 10: // the record is lost under the same track of the surface, which only the height tells apart
			REQUIRE(Command<Commands::BuildRail>::Do(DoCommandFlag::Execute, front->tile, RAILTYPE_RAIL, s.line.GetTrack(), false).Succeeded());
			front->level = MapLevel::Surface;
			break;
		default: { // a train of the surface is said to be below
			Train *waiting = s.game.BuildTrain(s.line.Tile(0));
			waiting->level = MapLevel::Underground;
			break;
		}
	}
	CHECK(Says(Refusal(Save()), BROKEN));
}

TEST_CASE("A game with a signal in a mouth is refused as broken", "[underground][save]")
{
	SavedLine s;
	UndergroundPiece &piece = MakeUndergroundPiece({MapLevel::Underground, s.line.Tile(s.line.MouthDown())});
	piece.rail.signals = Trackdir::X_SW;
	CHECK(Says(Refusal(Save()), "Invalid underground ramp"));
}

/* A later release may let other vehicles down, or add a level. */
TEST_CASE("A game with something below that this release does not drive there is refused as newer", "[underground][save]")
{
	SavedLine s;
	s.Drive(s.Plane());
	SECTION("a level without commands") {
		s.train->GetMovingFront()->level = static_cast<MapLevel>(2);
		const std::string data = Save();
		CHECK(Says(PreviewError(data), NEWER));
		CHECK(Says(Refusal(data), NEWER));
	}
	SECTION("another kind of vehicle") {
		REQUIRE(Vehicle::CanAllocateItem());
		EffectVehicle *effect = EffectVehicle::Create();
		effect->level = MapLevel::Underground;
		CHECK(Says(Refusal(Save()), NEWER));
	}
	SECTION("a field nothing here knows") {
		/* The name of a field is what it is found by, so another name is another field. */
		std::string data = Save();
		data.replace(data.find("vehicle", data.find("UGVH")), 7, "vehicel");
		CHECK(Says(PreviewError(data), NEWER));
		CHECK(Says(Refusal(data), NEWER));
	}
}

TEST_CASE("A damaged record of a vehicle is refused as broken", "[underground][save]")
{
	SavedLine s;
	s.Drive(s.Plane());
	std::vector<uint32_t> below;
	for (const Train *u = s.train; u != nullptr; u = u->Next()) {
		if (u->level != MapLevel::Surface) below.push_back(u->index.base());
	}
	REQUIRE(below.size() >= 2);
	const std::string data = Save(), record = Record(below[0], 1);
	auto both = [](const std::string &damaged) {
		CHECK(Says(PreviewError(damaged), BROKEN));
		CHECK(Says(Refusal(damaged), BROKEN));
	};
	SECTION("the surface, which has no records") { both(WithRecord(data, record, Record(below[0], 0))); }
	SECTION("a level past the last") { both(WithRecord(data, record, Record(below[0], 4))); }
	SECTION("two records of one vehicle") { both(WithRecord(data, Record(below[1], 1), record)); }
	/* The load dialog has no vehicles to ask. */
	SECTION("a vehicle that does not exist") { CHECK(Says(Refusal(WithRecord(data, record, Record(5000, 1))), BROKEN)); }
}
