/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_save.cpp What a savegame holds of the underground, and what is made of it after loading.
 * A test can load only a savegame the chunk handler refuses; an accepted one needs the user interface, so the running game shows that.
 */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_ramp_util.h"
#include "underground_save_util.h"

#include "../clear_func.h"
#include "../fios.h"
#include "../newgrf_commons.h"
#include "../newgrf_railtype.h"
#include "../newgrf_roadtype.h"
#include "../saveload/saveload_func.h"
#include "../saveload/saveload_internal.h"
#include "../strings_func.h"
#include "../underground/underground_ramp.h"
#include "../underground/underground_cmd.h"

#include "../safeguards.h"

extern std::vector<LabelObject<RailTypeLabel>> _railtype_list;
extern std::vector<LabelObject<RoadTypeLabel>> _roadtype_list;

namespace {

/** A table header entry: the type of the field in the file and its name. */
std::string Field(uint8_t type, std::string_view name)
{
	return Bytes({{type, 1}, {static_cast<uint32_t>(name.size()), 1}}) + std::string{name};
}

/** A length-prefixed element of a table chunk, shorter than 128 bytes or than 16 KiB. */
std::string Element(const std::string &content)
{
	const uint32_t size = static_cast<uint32_t>(content.size()) + 1;
	return (size < 128 ? Bytes({{size, 1}}) : Bytes({{0x8000 | size, 2}})) + content;
}

/** The content of the element that starts at \c at, which moves past it. */
std::string TakeElement(const std::string &data, size_t &at)
{
	size_t size = static_cast<uint8_t>(data[at++]);
	if (size >= 0x80) size = (size & 0x7F) << 8 | static_cast<uint8_t>(data[at++]);
	const size_t start = at;
	at += size - 1;
	return data.substr(start, size - 1);
}

constexpr uint8_t U8 = 2;
constexpr uint8_t U16 = 4;
constexpr uint8_t U32 = 6;

MapLocation Below(uint x, uint y)
{
	return {MapLevel::Underground, TileXY(x, y)};
}

} // namespace

TEST_CASE("A savegame with nothing underground has no underground chunk", "[underground][save]")
{
	UndergroundFixture fixture;
	CHECK(Save().find("UGPC") == std::string::npos);

	MakeUndergroundPiece(Below(3, 1));
	CHECK(Save().find("UGPC") != std::string::npos);
	RemoveUndergroundPiece(Below(3, 1));
	CHECK(Save().find("UGPC") == std::string::npos);
}

/* The bytes are those the first release with the chunk writes; later releases must still read them. */
TEST_CASE("The underground chunk holds every field of a piece under its name", "[underground][save]")
{
	UndergroundFixture fixture;

	/* A different value in every field, so that no two can be taken for each other; no command builds this. */
	UndergroundPiece &full = MakeUndergroundPiece(Below(3, 1));
	full.kind = UndergroundKind::Depot;
	full.rail = {TrackBits{uint8_t{0x21}}, RailType(2), Owner(3), TrackBits{uint8_t{0x11}},
			TrackdirBits{uint16_t{0x0102}}, TrackdirBits{uint16_t{0x0304}}, 0x05060708, TrackBits{uint8_t{0x09}}};
	full.road[to_underlying(RoadTramType::Road)] = {RoadBits{uint8_t{0x0A}}, RoadType(11), Owner(12)};
	full.road[to_underlying(RoadTramType::Tram)] = {RoadBits{uint8_t{0x06}}, RoadType(13), Owner(14)};
	full.station = StationID(0x1213);
	full.stop_type = RoadStopType::Truck;
	full.ramp_down = DiagDirection::SW;
	full.ramp_top = 53;
	MakeUndergroundPiece(Below(5, 2));

	const std::string header =
			Field(U8, "level") + Field(U32, "tile") + Field(U8, "kind") +
			Field(U8, "rail_tracks") + Field(U8, "rail_type") + Field(U8, "rail_owner") + Field(U8, "rail_reservation") +
			Field(U16, "signals") + Field(U16, "green") + Field(U32, "signal_types") + Field(U8, "semaphores") +
			Field(U8, "road_bits") + Field(U8, "road_type") + Field(U8, "road_owner") +
			Field(U8, "tram_bits") + Field(U8, "tram_type") + Field(U8, "tram_owner") +
			Field(U16, "station") + Field(U8, "stop_type") + Field(U8, "ramp_down") + Field(U8, "ramp_top") +
			Bytes({{0, 1}});
	const std::string first = Bytes({{1, 1}, {TileXY(3, 1).base(), 4}, {4, 1},
			{0x21, 1}, {2, 1}, {3, 1}, {0x11, 1}, {0x0102, 2}, {0x0304, 2}, {0x05060708, 4}, {0x09, 1},
			{0x0A, 1}, {11, 1}, {12, 1}, {0x06, 1}, {13, 1}, {14, 1}, {0x1213, 2}, {1, 1}, {2, 1}, {53, 1}});
	const std::string second = Bytes({{1, 1}, {TileXY(5, 2).base(), 4}, {0, 1},
			{0, 1}, {0xFF, 1}, {0xFF, 1}, {0, 1}, {0, 2}, {0, 2}, {0, 4}, {0, 1},
			{0, 1}, {63, 1}, {0xFF, 1}, {0, 1}, {63, 1}, {0xFF, 1}, {0xFFFF, 2}, {0, 1}, {0xFF, 1}, {0, 1}});

	const std::string expected = "UGPC" + Bytes({{3, 1}}) + Element(header) + Element(first) + Element(second) + Bytes({{0, 1}}) +
			Bytes({{0, 4}}); // the end of the savegame: the chunk comes last, after the map it lies under

	const std::string data = Save();
	const size_t at = data.find("UGPC");
	REQUIRE(at != std::string::npos);
	CHECK(data.substr(at) == expected);
}

TEST_CASE("A game holding what this build has no commands for is refused after loading", "[underground][load]")
{
	UndergroundFixture fixture;
	CHECK(IsUndergroundSupported());

	UndergroundPiece &piece = MakeUndergroundPiece(Below(3, 1));
	piece.rail = {Track::X, RAILTYPE_RAIL, _current_company};
	CHECK(IsUndergroundSupported());
	piece.kind = UndergroundKind::Ramp;
	piece.ramp_down = DiagDirection::SW;
	CHECK(IsUndergroundSupported());
	const UndergroundPiece supported = piece;
	piece.rail.signals = Trackdir::X_NE;
	piece.rail.green = Trackdir::X_NE;
	CHECK(IsUndergroundSupported()); // signals have their commands
	piece = supported;

	SECTION("a depot") { piece.kind = UndergroundKind::Depot; }
	SECTION("a platform") { piece.kind = UndergroundKind::Platform; }
	SECTION("a stop") { piece.kind = UndergroundKind::Stop; }
	SECTION("a kind it does not know") { piece.kind = static_cast<UndergroundKind>(200); }
	SECTION("rail with road") { piece.road[to_underlying(RoadTramType::Road)] = {ROAD_Y, ROADTYPE_ROAD, _current_company}; }
	SECTION("rail with tram") { piece.road[to_underlying(RoadTramType::Tram)] = {ROAD_Y, ROADTYPE_TRAM, _current_company}; }
	SECTION("a station") { piece.station = StationID(0); }
	SECTION("a ramp without rail") { piece.rail = {}; }
	SECTION("another level") { MakeUndergroundPiece({static_cast<MapLevel>(2), TileXY(3, 1)}).rail = supported.rail; }
	CHECK_FALSE(IsUndergroundSupported());
}

TEST_CASE("Road and tram together are not refused", "[underground][load]")
{
	UndergroundFixture fixture;
	UndergroundPiece &piece = MakeUndergroundPiece(Below(3, 1));
	piece.road = {{{ROAD_Y, ROADTYPE_ROAD, _current_company}, {ROAD_Y, ROADTYPE_TRAM, _current_company}}};
	CHECK(IsUndergroundSupported());
}

TEST_CASE("Underground pieces keep their rail, road and tram types when the types get other numbers", "[underground][labels]")
{
	UndergroundFixture fixture;
	UndergroundPiece &rail = MakeUndergroundPiece(Below(3, 1));
	UndergroundPiece &road = MakeUndergroundPiece(Below(3, 2));

	/* The lists as a savegame brings them, made when rail and electric rail, road and tram had each other's numbers. */
	SetCurrentRailTypeLabelList();
	SetCurrentRoadTypeLabelList();
	std::swap(_railtype_list[RAILTYPE_RAIL], _railtype_list[RAILTYPE_ELECTRIC]);
	std::swap(_roadtype_list[ROADTYPE_ROAD], _roadtype_list[ROADTYPE_TRAM]);

	rail.rail = {Track::X, RAILTYPE_ELECTRIC, _current_company}; // plain rail then
	road.road[to_underlying(RoadTramType::Road)] = {ROAD_X, ROADTYPE_TRAM, _current_company}; // the road then
	road.road[to_underlying(RoadTramType::Tram)] = {ROAD_X, ROADTYPE_ROAD, _current_company}; // the tramway then

	AfterLoadLabelMaps();

	CHECK(rail.rail.type == RAILTYPE_RAIL);
	CHECK(rail.road[to_underlying(RoadTramType::Road)].type == INVALID_ROADTYPE);
	CHECK(road.rail.type == INVALID_RAILTYPE);
	CHECK(road.road[to_underlying(RoadTramType::Road)].type == ROADTYPE_ROAD);
	CHECK(road.road[to_underlying(RoadTramType::Tram)].type == ROADTYPE_TRAM);
}

TEST_CASE("A record with a part that no game can have made is not sound", "[underground][load]")
{
	UndergroundFixture fixture;
	UndergroundPiece piece;
	piece.rail = {TRACK_BIT_ALL, RailType(RAILTYPE_END - 1), Owner(MAX_COMPANIES - 1)};
	CHECK(IsUndergroundRecordSound(Below(3, 1), piece));
	CHECK_FALSE(IsUndergroundRecordSound({MapLevel::Surface, TileXY(3, 1)}, piece));
	CHECK_FALSE(IsUndergroundRecordSound({static_cast<MapLevel>(4), TileXY(3, 1)}, piece));
	CHECK_FALSE(IsUndergroundRecordSound({MapLevel::Underground, TileIndex{Map::Size()}}, piece));

	SECTION("rail type past the last") { piece.rail.type = RAILTYPE_END; }
	SECTION("no rail type") { piece.rail.type = INVALID_RAILTYPE; }
	SECTION("rail owned by nothing that exists") { piece.rail.owner = Owner(200); }
	SECTION("rail owned by a town") { piece.rail.owner = OWNER_TOWN; }
	SECTION("rail without an owner") { piece.rail.owner = OWNER_NONE; }
	SECTION("a track that does not exist") { piece.rail.tracks = TrackBits{uint8_t{0x40}}; }
	SECTION("a reservation of a track it does not have") { piece.rail = {Track::X, RAILTYPE_RAIL, _current_company}; piece.rail.reservation = Track::Y; }
	SECTION("reservations of two tracks that cross") { piece.rail.reservation = TRACK_BIT_CROSS; }
	CHECK_FALSE(IsUndergroundRecordSound(Below(3, 1), piece));
}

TEST_CASE("A road or tram part is sound with any owner a road can have", "[underground][load]")
{
	UndergroundFixture fixture;
	const size_t kind = GENERATE(to_underlying(RoadTramType::Road), to_underlying(RoadTramType::Tram));
	UndergroundPiece piece;
	UndergroundRoad &road = piece.road[kind];

	for (Owner owner : {Owner(0), Owner(MAX_COMPANIES - 1), OWNER_TOWN, OWNER_NONE}) {
		road = {ROAD_ALL, RoadType(ROADTYPE_END - 1), owner};
		CHECK(IsUndergroundRecordSound(Below(3, 1), piece));
	}

	SECTION("road type past the last") { road.type = ROADTYPE_END; }
	SECTION("water as owner") { road.owner = OWNER_WATER; }
	SECTION("owned by nothing that exists") { road.owner = Owner(200); }
	SECTION("a road bit that does not exist") { road.bits = RoadBits{uint8_t{0x10}}; }
	CHECK_FALSE(IsUndergroundRecordSound(Below(3, 1), piece));
}

TEST_CASE("A ramp with a direction that is none is not sound", "[underground][load]")
{
	UndergroundFixture fixture;
	UndergroundPiece piece;
	piece.kind = UndergroundKind::Ramp;
	piece.rail = {Track::X, RAILTYPE_RAIL, _current_company};
	piece.ramp_down = DiagDirection::SW;
	CHECK(IsUndergroundRecordSound(Below(3, 1), piece));

	piece.ramp_down = GENERATE(DiagDirection::Invalid, static_cast<DiagDirection>(4), static_cast<DiagDirection>(200));
	CHECK_FALSE(IsUndergroundRecordSound(Below(3, 1), piece));
}

TEST_CASE("What a later release writes into a sound record is not called broken", "[underground][load]")
{
	UndergroundFixture fixture;
	UndergroundPiece piece;
	/* The absent parts keep what they have in a new record, or anything at all. */
	piece.kind = static_cast<UndergroundKind>(200);
	piece.station = StationID(0);
	piece.rail.signals = Trackdir::X_NE;
	CHECK(IsUndergroundRecordSound(Below(3, 1), piece));
}

TEST_CASE("Loading refuses a damaged record as a broken savegame", "[underground][load]")
{
	UndergroundFixture fixture;
	UndergroundPiece &piece = MakeUndergroundPiece(Below(3, 1));
	piece.rail = {Track::X, RailType(200), _current_company};
	CHECK(Refusal(Save()).find("Invalid underground record") != std::string::npos);
}

/* The load dialog asks about each record what loading asks, so that no running game is lost to a refusal. */
TEST_CASE("The load dialog refuses what loading would refuse of a record", "[underground][load]")
{
	UndergroundFixture fixture;
	MakeUndergroundPiece(Below(2, 1)).rail = {Track::X, RAILTYPE_RAIL, _current_company};
	CHECK(PreviewError(Save()).empty());

	MapLocation at = Below(3, 1);
	UndergroundPiece piece;
	piece.rail = {Track::X, RAILTYPE_RAIL, _current_company};
	const char *message = "newer version";
	SECTION("a rail type that does not exist") { piece.rail.type = RailType(200); message = "Invalid underground record"; }
	SECTION("an owner that is none") { piece.rail.owner = Owner(200); message = "Invalid underground record"; }
	SECTION("a ramp that descends no way") { piece.kind = UndergroundKind::Ramp; message = "Invalid underground record"; }
	SECTION("a kind without commands") { piece.kind = UndergroundKind::Platform; }
	SECTION("a level without commands") { at.level = static_cast<MapLevel>(2); }
	SECTION("rail with road") { piece.road[to_underlying(RoadTramType::Road)] = {ROAD_X, ROADTYPE_ROAD, _current_company}; }
	SECTION("road of a town") {
		piece.rail = {};
		piece.road[to_underlying(RoadTramType::Road)] = {ROAD_X, ROADTYPE_ROAD, OWNER_TOWN};
	}
	SECTION("a signal on a track that is not there") { message = "Invalid underground record"; piece.rail.signals = Trackdir::Y_SE; }
	SECTION("signals on tracks that cross") {
		message = "Invalid underground record";
		piece.rail.tracks = {Track::X, Track::Y};
		piece.rail.signals = Trackdir::X_NE;
	}
	SECTION("green where no signal faces") {
		message = "Invalid underground record";
		piece.rail.signals = Trackdir::X_NE;
		piece.rail.green = Trackdir::X_SW;
	}
	SECTION("a signal type that is none") {
		message = "Invalid underground record";
		piece.rail.signals = Trackdir::X_NE;
		piece.rail.signal_types = 7;
	}
	SECTION("a signal type without a signal") { message = "Invalid underground record"; piece.rail.signal_types = 1; }
	SECTION("a semaphore without a signal") { message = "Invalid underground record"; piece.rail.semaphores = Track::X; }
	SECTION("a station") { piece.station = StationID{3}; }
	SECTION("a ramp that carries nothing") {
		piece = {};
		piece.kind = UndergroundKind::Ramp;
		piece.ramp_down = DiagDirection::SW;
	}

	MakeUndergroundPiece(at) = piece;
	const std::string data = Save();
	CHECK(PreviewError(data).find(message) != std::string::npos);
	CHECK(Refusal(data).find(message) != std::string::npos);
}

/* A damaged record says more than one from a newer release, whichever comes first in the file. */
TEST_CASE("The load dialog calls a game broken where loading does", "[underground][load]")
{
	UndergroundFixture fixture;
	MakeUndergroundPiece(Below(2, 1)).station = StationID{3};
	MakeUndergroundPiece(Below(3, 1)).rail = {Track::X, RailType(200), _current_company};
	const std::string data = Save();
	CHECK(PreviewError(data).find("Invalid underground record") != std::string::npos);
	CHECK(Refusal(data).find("Invalid underground record") != std::string::npos);
}

/* A later release writes a new field only when a piece uses it, so this build would lose what the player built. */
TEST_CASE("Loading refuses a chunk with a field this build does not know", "[underground][load]")
{
	UndergroundFixture fixture;
	MakeUndergroundPiece(Below(3, 1)).rail = {Track::X, RAILTYPE_RAIL, _current_company};
	std::string data = Save();

	/* One more byte field, last in the header and in the only record. */
	size_t at = data.find("UGPC") + 5;
	const std::string before = data.substr(0, at);
	std::string header = TakeElement(data, at);
	const std::string record = TakeElement(data, at);
	header.insert(header.size() - 1, Field(U8, "later")); // before the byte that ends the header
	CHECK(PreviewError(data).empty());
	data = before + Element(header) + Element(record + Bytes({{1, 1}})) + data.substr(at);

	/* Before the load too, as a refused load ends the game that is running. */
	CHECK(PreviewError(data).find("newer version") != std::string::npos);
	CHECK(Refusal(data).find("newer version") != std::string::npos);
}

/* Each damage leaves every record sound and supported, so only the check of the map against the pieces sees it. */
TEST_CASE("Loading refuses a ramp that is not whole as a broken savegame", "[underground][load]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 3);
	ShapeHill(ramp);
	REQUIRE(BuildTestRamp(ramp).Succeeded());
	auto piece = [&](uint i) -> UndergroundPiece & { return MakeUndergroundPiece({MapLevel::Underground, ramp.Tile(i)}); };
	auto remove = [&](uint i) { RemoveUndergroundPiece({MapLevel::Underground, ramp.Tile(i)}); };

	SECTION("a mouth with no piece below it") { remove(0); }
	SECTION("a mouth with nothing underground") {
		for (uint i = 0; i <= 3; i++) remove(i);
		REQUIRE(Save().find("UGPC") == std::string::npos);
	}
	SECTION("pieces with no mouth") { DoClearSquare(ramp.mouth); }
	SECTION("a mouth facing another way") { MakeRampMouth(ramp.mouth, DiagDirection::NE); }
	SECTION("a gap in the run") { remove(2); }
	SECTION("a plain piece in the run") { piece(2).kind = UndergroundKind::Plain; }
	SECTION("a run past the edge of the map") { piece(0).ramp_top = 255; }
	SECTION("a height that does not fall by one") { piece(2).ramp_top = 2; }
	SECTION("a piece descending another way") { piece(2).ramp_down = DiagDirection::NE; }
	SECTION("track across the run") { piece(2).rail.tracks = Track::Y; }
	SECTION("two rail types") { piece(2).rail.type = RAILTYPE_ELECTRIC; }
	SECTION("two owners") { piece(2).rail.owner = fixture.MakeCompany()->index; }
	SECTION("a second mouth along the run") { MakeRampMouth(ramp.Tile(1), ramp.down); }
	SECTION("a mouth on the border of the map") {
		const TileIndex border = TileXY(Map::MaxX(), 20);
		/* Written raw, as the map functions refuse to put anything but void there. */
		SB(Tile(border).type(), 4, 4, to_underlying(TileType::RampMouth));
		Tile(border).m5() = to_underlying(DiagDirection::NE);
		UndergroundPiece lowest = piece(3);
		lowest.ramp_down = DiagDirection::NE;
		MakeUndergroundPiece({MapLevel::Underground, border}) = lowest;
	}

	CHECK(Refusal(Save()).find("Invalid underground ramp") != std::string::npos);
}

/*
 * A test cannot finish a load, so an unknown chunk at the end stops it with the map and the pieces read; the check is
 * then asked about what a save and a load left.
 */
TEST_CASE("Saved ramps are whole after loading", "[underground][load]")
{
	UndergroundFixture fixture;
	CHECK(AreRampsWhole());

	const uint height = GENERATE(0, 2, 12, 53);
	const DiagDirection down = GENERATE(DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW);
	CAPTURE(height, to_underlying(down));
	/* In the middle, or with the last piece on the last tile a ramp can use before the edge of the map. */
	const bool at_edge = GENERATE(false, true);
	TestRamp ramp = MakeTestRamp(down, height);
	if (at_edge) {
		switch (down) {
			case DiagDirection::NE: ramp.mouth = TileXY(height + 1, 32); break;
			case DiagDirection::SW: ramp.mouth = TileXY(Map::MaxX() - 1 - height, 32); break;
			case DiagDirection::NW: ramp.mouth = TileXY(32, height + 1); break;
			default: ramp.mouth = TileXY(32, Map::MaxY() - 1 - height); break;
		}
	}
	ShapeHill(ramp);
	REQUIRE(BuildTestRamp(ramp).Succeeded());
	SetRampMouthSnowOrDesert(ramp.mouth, true);
	/* The land beside and above the run may come down afterwards. */
	if (height > 0) SetTileHeight(ramp.Tile(height) + TileDiffXY(1, 1), 1);
	CHECK(AreRampsWhole());

	const auto pieces = GetUndergroundPieces();
	std::string data = Save();
	data = WithUnknownChunk(data);
	ResetUnderground();
	Map::Allocate(64, 64);
	CHECK(Refusal(data).find("Unknown chunk type") != std::string::npos);

	REQUIRE(GetUndergroundPieces() == pieces);
	REQUIRE(IsRampMouthTile(ramp.mouth));
	CHECK(IsUndergroundSupported());
	CHECK(AreRampsWhole());
}

TEST_CASE("Ramps next to each other are each whole", "[underground][load]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 2);
	/* The next one right behind the lower end, and one beside the first that descends the other way. */
	const TestRamp behind{ramp.Tile(3), DiagDirection::SW, 2};
	const TestRamp beside{ramp.Tile(2) + TileDiffXY(0, 1), DiagDirection::NE, 2};
	ShapeHill(ramp);
	for (const TestRamp &other : {behind, beside}) RaiseEdge(other.mouth, other.down, 3);
	for (const TestRamp &built : {ramp, behind, beside}) REQUIRE(BuildTestRamp(built).Succeeded());
	CHECK(AreRampsWhole());
}

namespace {

CommandCost BuildRoadRamp(const TestRamp &ramp, RoadType rt)
{
	return Command<Commands::BuildRamp>::Do(DoCommandFlag::Execute, ramp.mouth, ramp.down, TransportType::Road, INVALID_RAILTYPE, rt);
}

CommandCost AddToRamp(const TestRamp &ramp, RoadType rt)
{
	return Command<Commands::BuildUndergroundRoad>::Do(DoCommandFlag::Execute, ramp.mouth, rt, AxisToRoadBits(DiagDirToAxis(ramp.down)));
}

} // namespace

/* What the road commands of this build make is accepted, and no more. */
TEST_CASE("Road and tram ramps are supported as the commands make them", "[underground][load]")
{
	UndergroundFixture fixture;
	UndergroundPiece &piece = MakeUndergroundPiece(Below(3, 1));
	piece.kind = UndergroundKind::Ramp;
	piece.ramp_down = DiagDirection::SW;
	CHECK_FALSE(IsUndergroundSupported()); // a ramp that carries nothing
	piece.road[to_underlying(RoadTramType::Tram)] = {ROAD_X, ROADTYPE_TRAM, _current_company};
	CHECK(IsUndergroundSupported());
	piece.road[to_underlying(RoadTramType::Road)] = {ROAD_X, ROADTYPE_ROAD, OWNER_NONE};
	CHECK(IsUndergroundSupported());

	SECTION("road of a town") { piece.road[to_underlying(RoadTramType::Road)].owner = OWNER_TOWN; }
	SECTION("tramway of a town") { piece.road[to_underlying(RoadTramType::Tram)].owner = OWNER_TOWN; }
	SECTION("rail with road on a ramp") { piece.rail = {Track::X, RAILTYPE_RAIL, _current_company}; }
	CHECK_FALSE(IsUndergroundSupported());
}

TEST_CASE("Loading refuses a road or tram ramp that is not whole", "[underground][load]")
{
	UndergroundFixture fixture;
	const TestRamp ramp = MakeTestRamp(DiagDirection::SW, 3);
	ShapeHill(ramp);
	REQUIRE(BuildRoadRamp(ramp, ROADTYPE_ROAD).Succeeded());
	REQUIRE(AddToRamp(ramp, ROADTYPE_TRAM).Succeeded());
	REQUIRE(AreRampsWhole());
	auto part = [&](uint i, RoadTramType rtt) -> UndergroundRoad & { return MakeUndergroundPiece({MapLevel::Underground, ramp.Tile(i)}).road[to_underlying(rtt)]; };

	SECTION("road across the run") { part(2, RoadTramType::Road).bits = ROAD_Y; }
	SECTION("half a piece on the first tile") { part(0, RoadTramType::Tram).bits = RoadBits{RoadBit::NE}; }
	SECTION("a tile without the tramway") { part(2, RoadTramType::Tram) = {}; }
	SECTION("a tile without the road") { part(3, RoadTramType::Road) = {}; }
	SECTION("two owners of the road") { part(2, RoadTramType::Road).owner = fixture.MakeCompany()->index; }
	SECTION("two owners of the tramway") { part(2, RoadTramType::Tram).owner = OWNER_NONE; }
	SECTION("a tile that carries rail instead") {
		UndergroundPiece &piece = MakeUndergroundPiece({MapLevel::Underground, ramp.Tile(2)});
		piece.road = {};
		piece.rail = {Track::X, RAILTYPE_RAIL, _current_company};
	}
	SECTION("a gap in the run") { RemoveUndergroundPiece({MapLevel::Underground, ramp.Tile(2)}); }

	CHECK(Refusal(Save()).find("Invalid underground ramp") != std::string::npos);
}

/* Which type numbers are trams is in the list the savegame keeps for its types. */
TEST_CASE("Loading refuses a road type where a tram type goes and the reverse", "[underground][load]")
{
	UndergroundFixture fixture;
	UndergroundPiece &piece = MakeUndergroundPiece(Below(3, 1));
	SECTION("a tram type as road") { piece.road[to_underlying(RoadTramType::Road)] = {ROAD_X, ROADTYPE_TRAM, _current_company}; }
	SECTION("a road type as tramway") { piece.road[to_underlying(RoadTramType::Tram)] = {ROAD_X, ROADTYPE_ROAD, _current_company}; }
	SECTION("a type nothing defines as tramway") { piece.road[to_underlying(RoadTramType::Tram)] = {ROAD_X, RoadType(40), _current_company}; }
	CHECK(Refusal(Save()).find("Invalid underground road type") != std::string::npos);
}

TEST_CASE("Saved road and tram and rail ramps and pieces come back whole", "[underground][load]")
{
	UndergroundFixture fixture;
	const uint height = GENERATE(0, 2, 12);
	const DiagDirection down = GENERATE(DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW);
	CAPTURE(height, to_underlying(down));
	const TestRamp road = MakeTestRamp(down, height);
	ShapeHill(road);
	/* Two more beside it: tram only, and road with tram; a rail ramp on the other side. */
	const TileIndexDiff beside = TileOffsByDiagDir(ChangeDiagDir(down, DiagDirDiff::Right90));
	const TestRamp tram{road.mouth + 3 * beside, down, height};
	const TestRamp both{road.mouth + 6 * beside, down, height};
	const TestRamp rail{road.mouth - 3 * beside, down, height};
	for (const TestRamp &other : {tram, both, rail}) RaiseEdge(other.mouth, other.down, height + 1);
	Company::Get(_current_company)->money = 100000000;
	REQUIRE(BuildRoadRamp(road, ROADTYPE_ROAD).Succeeded());
	REQUIRE(BuildRoadRamp(tram, ROADTYPE_TRAM).Succeeded());
	REQUIRE(BuildRoadRamp(both, ROADTYPE_ROAD).Succeeded());
	REQUIRE(AddToRamp(both, ROADTYPE_TRAM).Succeeded());
	REQUIRE(BuildTestRamp(rail).Succeeded());
	/* A junction of road and tram on the plane, and a piece without an owner. */
	REQUIRE(Command<Commands::BuildUndergroundRoad>::Do(DoCommandFlag::Execute, TileXY(10, 10), ROADTYPE_ROAD, ROAD_ALL).Succeeded());
	REQUIRE(Command<Commands::BuildUndergroundRoad>::Do(DoCommandFlag::Execute, TileXY(10, 10), ROADTYPE_TRAM, ROAD_Y).Succeeded());
	MakeUndergroundPiece({MapLevel::Underground, TileXY(10, 11)}).road[to_underlying(RoadTramType::Road)] = {ROAD_Y, ROADTYPE_ROAD, OWNER_NONE};

	const auto pieces = GetUndergroundPieces();
	std::string data = Save();
	data = WithUnknownChunk(data);
	ResetUnderground();
	Map::Allocate(64, 64);
	CHECK(Refusal(data).find("Unknown chunk type") != std::string::npos);

	REQUIRE(GetUndergroundPieces() == pieces);
	CHECK(IsUndergroundSupported());
	CHECK(AreRampsWhole());
	CHECK(AreUndergroundRoadTypesInPlace());
}
