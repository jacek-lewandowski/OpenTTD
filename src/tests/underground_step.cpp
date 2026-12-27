/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_step.cpp Steps along track between the surface and the underground, and what is read as track there. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../bridge_map.h"
#include "../landscape.h"
#include "../pathfinder/follow_track.hpp"
#include "../station_map.h"
#include "../rail_map.h"
#include "../signal_func.h"
#include "../tunnel_map.h"
#include "../underground/rail_location.h"
#include "../underground/ramp_mouth_map.h"
#include "../table/strings.h"
#include "underground_line_util.h"
#include "../safeguards.h"

namespace {

constexpr std::array<DiagDirection, 4> DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

TileIndex Beside(TileIndex tile, DiagDirection dir) { return tile + TileOffsByDiagDir(dir); }

/** The locations a follower visits from a location, until it cannot go on. */
std::vector<MapLocation> Walk(CFollowTrackRailLevels &ft, MapLocation from, Trackdir trackdir)
{
	std::vector<MapLocation> visited{from};
	while (visited.size() < 100 && ft.Follow(visited.back(), trackdir)) {
		REQUIRE(ft.new_td_bits.Count() == 1);
		trackdir = FindFirstTrackdir(ft.new_td_bits);
		visited.push_back({ft.new_level, ft.new_tile});
	}
	return visited;
}

/** Rail of the current company on one surface tile, along an axis. */
void SurfaceRail(TileIndex tile, Track track, Owner owner = _current_company, RailType type = RAILTYPE_RAIL)
{
	MakeRailNormal(Tile(tile), owner, TrackBits{track}, type);
}

/** The street, the ramp and the plane of a line, from the far end of the street down. */
std::vector<MapLocation> Locations(const TestLine &line)
{
	std::vector<MapLocation> locations;
	for (uint i = line.street; i > 0; i--) locations.push_back(line.Front(i));
	for (uint i = 0; i <= line.Last(); i++) locations.push_back(line.Under(i));
	return locations;
}

const RailTypes RAIL_ONLY{RAILTYPE_RAIL};

} // namespace

TEST_CASE("A step crosses between the levels through the outer edge of a mouth only", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const uint height = GENERATE(0U, 2U, 12U);
	const TestLine line = LayLine(down, height, 2, 3);
	const DiagDirection up = ReverseDiagDir(down);

	CHECK(RailStep(line.Front(2), down) == line.Front(1));
	CHECK(RailStep(line.Front(1), down) == line.Under(0));
	CHECK(RailStep(line.Under(0), up) == line.Front(1));
	for (uint i = 0; i < line.Last(); i++) {
		CHECK(RailStep(line.Under(i), down) == line.Under(i + 1));
		CHECK(RailStep(line.Under(i + 1), up) == line.Under(i));
	}

	/* A mouth keeps no track on the surface: a step that lands there goes nowhere. */
	const TileIndex mouth = line.ramp.mouth;
	CHECK(GetRailTrackStatus(OnSurface(mouth)).trackdirs.None());
	for (DiagDirDiff turn : {DiagDirDiff::Right90, DiagDirDiff::Reverse, DiagDirDiff::Left90}) {
		/* From the sides of the mouth and from the hill behind it. */
		const DiagDirection from = ChangeDiagDir(up, turn);
		CHECK(RailStep(OnSurface(Beside(mouth, from)), ReverseDiagDir(from)) == OnSurface(mouth));
	}
	/* Underground track under the street in front lies below the outer edge and does not meet it. */
	CHECK(RailStep({MapLevel::Underground, line.Front(1).tile}, down) == OnSurface(mouth));
	/* Sideways from the ramp one stays below. */
	const DiagDirection side = ChangeDiagDir(down, DiagDirDiff::Right90);
	for (uint i = 0; i <= height; i++) {
		CHECK(RailStep(line.Under(i), side) == MapLocation{MapLevel::Underground, Beside(line.ramp.Tile(i), side)});
	}
}

TEST_CASE("Two ramps in a row lead from one into the other", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const uint height = GENERATE(0U, 2U);
	const DiagDirection up = ReverseDiagDir(down);
	const TileIndexDiff on = TileOffsByDiagDir(down);
	const TestRamp first{TileXY(32, 32), down, height};
	for (TileIndex tile : Map::Iterate()) SetTileHeight(tile, height);
	RaiseEdge(first.mouth, down, height + 1);
	std::vector<MapLocation> expected;

	SECTION("face to face, up one and down the other") {
		const TestRamp second{first.mouth - on, up, height};
		RaiseEdge(second.mouth, up, height + 1);
		REQUIRE(BuildTestRamp(first).Succeeded());
		REQUIRE(BuildTestRamp(second).Succeeded());
		for (uint i = height + 1; i > 0; i--) expected.push_back({MapLevel::Underground, second.Tile(i - 1)});
		for (uint i = 0; i <= height; i++) expected.push_back({MapLevel::Underground, first.Tile(i)});
	}

	SECTION("back to back, down one and up the other") {
		const TestRamp second{first.mouth + static_cast<int>(2 * height + 1) * on, up, height};
		RaiseEdge(second.mouth, up, height + 1);
		REQUIRE(BuildTestRamp(first).Succeeded());
		REQUIRE(BuildTestRamp(second).Succeeded());
		SurfaceRail(first.mouth - on, DiagDirToDiagTrack(down));
		SurfaceRail(second.mouth + on, DiagDirToDiagTrack(down));
		expected.push_back(OnSurface(first.mouth - on));
		for (uint i = 0; i < 2 * height + 2; i++) expected.push_back({MapLevel::Underground, first.Tile(i)});
		expected.push_back(OnSurface(second.mouth + on));
	}

	CFollowTrackRailLevels ft(_current_company, RAIL_ONLY);
	CHECK(Walk(ft, expected.front(), DiagDirToDiagTrackdir(down)) == expected);
	std::reverse(expected.begin(), expected.end());
	CHECK(Walk(ft, expected.front(), DiagDirToDiagTrackdir(up)) == expected);
}

TEST_CASE("A mouth right behind another ramp does not join it", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* The lower end of the first ramp, on the plane, lies against the outer edge of the second, one step above 0. */
	const TestRamp first{TileXY(32, 32), down, 0};
	const TestRamp second{first.Tile(1), down, 1};
	for (TileIndex tile : Map::Iterate()) SetTileHeight(tile, 0);
	RaiseEdge(first.mouth, down, 1);
	RaiseEdge(second.mouth, down, 2);
	REQUIRE(BuildTestRamp(first).Succeeded());
	REQUIRE(BuildTestRamp(second).Succeeded());

	const Trackdir along = DiagDirToDiagTrackdir(down);
	CFollowTrackRailLevels ft(_current_company, RAIL_ONLY);
	CHECK_FALSE(ft.Follow({MapLevel::Underground, first.mouth}, along));
	CHECK_FALSE(ft.Follow({MapLevel::Underground, second.mouth}, ReverseTrackdir(along)));
	CHECK(ft.Follow({MapLevel::Underground, second.mouth}, along));
}

TEST_CASE("At the edge of the map a line ends", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* The mouth on the outermost tile that takes one, its way out towards the edge. */
	const bool x_axis = DiagDirToAxis(down) == Axis::X;
	const uint outer = down == DiagDirection::SW || down == DiagDirection::SE ? 1 : Map::MaxX() - 1;
	const TestRamp ramp{x_axis ? TileXY(outer, 32) : TileXY(32, outer), down, 0};
	ShapeHill(ramp);
	REQUIRE(BuildTestRamp(ramp).Succeeded());

	const DiagDirection up = ReverseDiagDir(down);
	CFollowTrackRailLevels ft(_current_company, RAIL_ONLY);
	CHECK(RailStep({MapLevel::Underground, ramp.mouth}, up) == OnSurface(Beside(ramp.mouth, up)));
	CHECK_FALSE(ft.Follow({MapLevel::Underground, ramp.mouth}, DiagDirToDiagTrackdir(up)));

	/* Track on the plane that runs out below the edge. */
	const MapLocation last{MapLevel::Underground, x_axis ? TileXY(outer, 20) : TileXY(20, outer)};
	MakeUndergroundPiece(last).rail = {{DiagDirToDiagTrack(up)}, RAILTYPE_RAIL, _current_company};
	CHECK_FALSE(ft.Follow(last, DiagDirToDiagTrackdir(up)));
}

TEST_CASE("Track does not lead into a ramp for road", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const TestRamp ramp = MakeTestRamp(down, 2);
	ShapeHill(ramp);
	REQUIRE(Command<Commands::BuildRamp>::Do(DoCommandFlag::Execute, ramp.mouth, down, TransportType::Road, INVALID_RAILTYPE, ROADTYPE_ROAD).Succeeded());
	const TileIndex street = Beside(ramp.mouth, ReverseDiagDir(down));
	SurfaceRail(street, DiagDirToDiagTrack(down));

	CFollowTrackRailLevels ft(_current_company, RAIL_ONLY);
	CHECK_FALSE(ft.Follow(OnSurface(street), DiagDirToDiagTrackdir(down)));
	CFollowTrackRail surface(_current_company, RAIL_ONLY);
	CHECK_FALSE(surface.Follow(street, DiagDirToDiagTrackdir(down)));
	CHECK_FALSE(surface.at_mouth);
}

TEST_CASE("The follower below does not see what stands above", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection dir = GENERATE(from_range(DIRECTIONS));
	const Axis axis = DiagDirToAxis(dir);
	const Trackdir trackdir = DiagDirToDiagTrackdir(dir);
	/* Another type above, slower than the one below. */
	RailTypeInfo &above = const_cast<RailTypeInfo &>(*GetRailTypeInfo(RAILTYPE_ELECTRIC));
	RailTypeInfo &below = const_cast<RailTypeInfo &>(*GetRailTypeInfo(RAILTYPE_RAIL));
	above.max_speed = 50;
	above.flags.Set(RailTypeFlag::Disallow90Deg);
	below.max_speed = 100;

	std::vector<MapLocation> line;
	for (int i = 0; i < 10; i++) {
		line.push_back({MapLevel::Underground, TileXY(32, 32) + i * TileOffsByDiagDir(dir)});
		MakeUndergroundPiece(line.back()).rail = {{DiagDirToDiagTrack(dir)}, RAILTYPE_RAIL, _current_company};
	}
	auto over = [&](uint i) { return Tile(line[i].tile); };
	/* Tunnels and bridges that a follower on the surface would run through, both ways, and depots that it would turn in. */
	MakeRailTunnel(over(1), _current_company, dir, RAILTYPE_ELECTRIC);
	MakeRailTunnel(over(2), _current_company, ReverseDiagDir(dir), RAILTYPE_ELECTRIC);
	MakeRailBridgeRamp(over(3), _current_company, 0, dir, RAILTYPE_ELECTRIC);
	MakeRailBridgeRamp(over(4), _current_company, 0, ReverseDiagDir(dir), RAILTYPE_ELECTRIC);
	MakeRailDepot(over(5), _current_company, DepotID::Begin(), dir, RAILTYPE_ELECTRIC);
	MakeRailDepot(over(6), _current_company, DepotID::Begin(), ReverseDiagDir(dir), RAILTYPE_ELECTRIC);
	REQUIRE(Station::CanAllocateItem());
	const Station *st = Station::Create(line[7].tile);
	for (uint i : {7U, 8U}) {
		MakeRailStation(over(i), _current_company, st->index, axis, 0, RAILTYPE_ELECTRIC);
		SetRailStationReservation(over(i), true);
	}

	CFollowTrackFreeRailLevels ft(_current_company, RAIL_ONLY);
	for (uint i = 0; i + 1 < line.size(); i++) {
		INFO("tile " << i);
		for (bool back : {false, true}) {
			const MapLocation from = line[back ? i + 1 : i];
			const MapLocation to = line[back ? i : i + 1];
			REQUIRE(ft.Follow(from, back ? ReverseTrackdir(trackdir) : trackdir));
			CHECK(MapLocation{ft.new_level, ft.new_tile} == to);
			CHECK(ft.tiles_skipped == 0);
			CHECK_FALSE((ft.is_station || ft.is_tunnel || ft.is_bridge));
			CHECK(ft.GetSpeedLimit() == 100);
			CHECK(ft.MaskReservedTracks());
		}
	}

	/* A turn of 90 degrees that the type above forbids and the type below allows, and then the reverse. */
	AutoRestoreBackup<bool> setting{_settings_game.pf.forbid_90_deg, false};
	const Trackdir turning = Trackdir::Left_N;
	const DiagDirection exit = TrackdirToExitdir(turning);
	const Track crossing = FindFirstTrack(TrackCrossesTracks(TrackdirToTrack(turning)) & TrackdirBitsToTrackBits(DiagdirReachesTrackdirs(exit)));
	const MapLocation next{MapLevel::Underground, Beside(line[1].tile, exit)};
	MakeUndergroundPiece(line[1]).rail.tracks = TrackBits{TrackdirToTrack(turning)};
	MakeUndergroundPiece(next).rail = {{crossing}, RAILTYPE_RAIL, _current_company};
	SurfaceRail(next.tile, crossing, _current_company, RAILTYPE_ELECTRIC);
	CHECK(ft.Follow(line[1], turning));
	below.flags.Set(RailTypeFlag::Disallow90Deg);
	above.flags.Reset(RailTypeFlag::Disallow90Deg);
	CHECK_FALSE(ft.Follow(line[1], turning));
	CHECK(ft.err == CFollowTrackFreeRailLevels::ErrorCode::SharpTurn);
}

TEST_CASE("Track at a location of either level", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const uint height = GENERATE(0U, 2U, 12U);
	const TestLine line = LayLine(down, height, 1, 2, RAILTYPE_ELECTRIC);

	const std::array locations{line.Front(1), line.Under(0), line.Under(line.Last())};
	for (MapLocation location : locations) {
		CHECK(GetRailTrackStatus(location).trackdirs == TrackBitsToTrackdirBits(line.GetTrack()));
		CHECK(GetRailTrackStatus(location).signals.None());
		CHECK(GetRailTypeAt(location) == RAILTYPE_ELECTRIC);
		CHECK(GetRailOwnerAt(location) == _current_company);
		CHECK_FALSE(HasSignalOnTrackdirAt(location, line.Down()));
	}
	/* Where nothing runs. */
	const MapLocation empty{MapLevel::Underground, line.Front(1).tile};
	CHECK(GetRailTrackStatus(empty).trackdirs.None());
	CHECK(GetRailTypeAt(empty) == INVALID_RAILTYPE);
	CHECK(GetRailOwnerAt(empty) == INVALID_OWNER);
	CHECK(GetRailTypeAt(OnSurface(line.Under(1).tile)) == INVALID_RAILTYPE);
}

TEST_CASE("The height of track falls evenly from the street to the plane", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const uint height = GENERATE(0U, 2U, 12U);
	const TestLine line = LayLine(down, height, 1, 2);

	/* Every pixel along the middle of the line, from the street to the end of the plane. */
	std::vector<int> heights;
	const uint tiles = line.Last() + 2;
	for (uint i = 0; i < tiles; i++) {
		const MapLocation location = i == 0 ? line.Front(1) : line.Under(i - 1);
		const bool towards_zero = down == DiagDirection::NE || down == DiagDirection::NW;
		for (uint p = 0; p < TILE_SIZE; p++) {
			const uint along = towards_zero ? TILE_SIZE - 1 - p : p;
			const bool x_axis = DiagDirToAxis(down) == Axis::X;
			const int x = TileX(location.tile) * TILE_SIZE + (x_axis ? along : TILE_SIZE / 2);
			const int y = TileY(location.tile) * TILE_SIZE + (x_axis ? TILE_SIZE / 2 : along);
			heights.push_back(GetRailZ(location, x, y));
		}
	}
	CHECK(heights.front() == static_cast<int>(height * TILE_HEIGHT));
	CHECK(heights.back() == -static_cast<int>(TILE_HEIGHT));
	for (size_t i = 1; i < heights.size(); i++) {
		const int step = heights[i - 1] - heights[i];
		CHECK((step == 0 || step == 1));
	}
}

TEST_CASE("Signals underground answer as those on the surface do", "[underground][step]")
{
	UndergroundFixture f;
	const TestLine line = LayLine(DiagDirection::SW, 2, 1, 2);
	const MapLocation location = line.Under(line.Last());
	const SignalType type = GENERATE(SignalType::Block, SignalType::Path, SignalType::PathOneWay);
	const SignalState state = GENERATE(SignalState::Red, SignalState::Green);
	const bool both = GENERATE(false, true);
	const MapLocation surface = line.Front(1);

	LaySignal(location, line.Down(), type, state);
	if (both) LaySignal(location, line.Up(), type, state);

	/* The same signals on the surface, set as the map arrays hold them. */
	MakeRailNormal(Tile(surface.tile), _current_company, line.GetTrack(), RAILTYPE_RAIL);
	SetHasSignals(Tile(surface.tile), true);
	SetSignalType(Tile(surface.tile), line.GetTrack(), type);
	SetPresentSignals(Tile(surface.tile), SignalAlongTrackdir(line.Down()) | (both ? SignalAlongTrackdir(line.Up()) : 0));
	SetSignalStates(Tile(surface.tile), state == SignalState::Green ? GetPresentSignals(Tile(surface.tile)) : 0);

	for (Trackdir trackdir : {line.Down(), line.Up()}) {
		CHECK(HasSignalOnTrackdirAt(location, trackdir) == HasSignalOnTrackdirAt(surface, trackdir));
		CHECK(HasSignalOnTrackdirAt(location, trackdir) == (both || trackdir == line.Down()));
	}
	CHECK(GetSignalTypeAt(location, line.GetTrack()) == type);
	CHECK(GetSignalTypeAt(surface, line.GetTrack()) == type);
	CHECK(GetSignalStateAt(location, line.Down()) == state);
	CHECK(GetSignalStateAt(surface, line.Down()) == state);
	/* The surface also names red trackdirs of tracks that are not there, which share a signal's bit. */
	const TrackStatus above = GetRailTrackStatus(surface);
	CHECK(GetRailTrackStatus(location).signals == (above.signals & above.trackdirs));

	for (MapLocation at : {location, surface}) {
		SetSignalStateAt(at, line.Down(), SignalState::Green);
		CHECK(GetSignalStateAt(at, line.Down()) == SignalState::Green);
		SetSignalStateAt(at, line.Down(), SignalState::Red);
		CHECK(GetSignalStateAt(at, line.Down()) == SignalState::Red);
	}
}

TEST_CASE("The follower goes down a line and comes up again", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const uint height = GENERATE(0U, 2U, 12U);
	const TestLine line = LayLine(down, height, 2, 3);
	std::vector<MapLocation> expected = Locations(line);

	CFollowTrackRailLevels ft(_current_company, RAIL_ONLY);
	CHECK(Walk(ft, expected.front(), line.Down()) == expected);
	CHECK(ft.err == CFollowTrackRailLevels::ErrorCode::NoWay);

	std::reverse(expected.begin(), expected.end());
	CHECK(Walk(ft, expected.front(), line.Up()) == expected);
}

TEST_CASE("The follower does not enter a mouth or a ramp from the side or the back", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const TestLine line = LayLine(down, 2, 1, 2);
	const TileIndex mouth = line.ramp.mouth;
	CFollowTrackRailLevels ft(_current_company, RAIL_ONLY);
	CFollowTrackRail surface(_current_company, RAIL_ONLY);

	/* Surface track beside the mouth and behind it, pointing at it. */
	for (DiagDirDiff turn : {DiagDirDiff::Right90, DiagDirDiff::Reverse, DiagDirDiff::Left90}) {
		const DiagDirection from = ChangeDiagDir(ReverseDiagDir(down), turn);
		const TileIndex tile = Beside(mouth, from);
		const Trackdir towards = DiagDirToDiagTrackdir(ReverseDiagDir(from));
		SurfaceRail(tile, DiagDirToDiagTrack(from));
		CHECK_FALSE(ft.Follow(OnSurface(tile), towards));
		CHECK_FALSE(surface.Follow(tile, towards));
		CHECK_FALSE(surface.at_mouth);
	}

	/* Underground track that runs into the side of the ramp. */
	const DiagDirection side = ChangeDiagDir(down, DiagDirDiff::Right90);
	for (uint i = 0; i <= 2; i++) {
		const MapLocation beside{MapLevel::Underground, Beside(line.ramp.Tile(i), side)};
		MakeUndergroundPiece(beside).rail = {{DiagDirToDiagTrack(side)}, RAILTYPE_RAIL, _current_company};
		CHECK_FALSE(ft.Follow(beside, DiagDirToDiagTrackdir(ReverseDiagDir(side))));
	}

	/* Underground track under the street, below the outer edge of the mouth. */
	const MapLocation under_street{MapLevel::Underground, line.Front(1).tile};
	MakeUndergroundPiece(under_street).rail = {{line.GetTrack()}, RAILTYPE_RAIL, _current_company};
	CHECK_FALSE(ft.Follow(under_street, line.Down()));
}

TEST_CASE("The surface follower stops at a mouth and says so when the track could go down", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const TestLine line = LayLine(down, 2, 2, 1);

	CFollowTrackRail ft(_current_company, RAIL_ONLY);
	REQUIRE(ft.Follow(line.Front(2).tile, line.Down()));
	CHECK_FALSE(ft.at_mouth);
	CHECK_FALSE(ft.Follow(line.Front(1).tile, line.Down()));
	CHECK(ft.err == CFollowTrackRail::ErrorCode::NoWay);
	CHECK(ft.at_mouth);
	/* Another Follow forgets it. */
	REQUIRE(ft.Follow(line.Front(1).tile, line.Up()));
	CHECK_FALSE(ft.at_mouth);

	/* A ramp of another company is no way down. */
	const CompanyID rival = f.MakeCompany()->index;
	CFollowTrackRail other_owner(rival, RAIL_ONLY);
	SurfaceRail(line.Front(1).tile, line.GetTrack(), rival);
	CHECK_FALSE(other_owner.Follow(line.Front(1).tile, line.Down()));
	CHECK_FALSE(other_owner.at_mouth);
	SurfaceRail(line.Front(1).tile, line.GetTrack());

	/* The route search keeps the note for every train, so a train of a type the ramp does not take gets it too. */
	CFollowTrackRail other_type(_current_company, RailTypes{RAILTYPE_ELECTRIC});
	CHECK_FALSE(other_type.Follow(line.Front(1).tile, line.Down()));
	CHECK(other_type.at_mouth);
	CHECK_FALSE(other_type.CanUseRailTypeAt(line.Under(0)));
	CHECK(ft.CanUseRailTypeAt(line.Under(0)));
}

TEST_CASE("Owner, rail type and reservations are asked below too", "[underground][step]")
{
	UndergroundFixture f;
	const TestLine line = LayLine(DiagDirection::SW, 2, 1, 3);

	CFollowTrackRailLevels other_owner(f.MakeCompany()->index, RAIL_ONLY);
	CHECK_FALSE(other_owner.Follow(line.Under(3), line.Down()));
	CHECK(other_owner.err == CFollowTrackRailLevels::ErrorCode::NoWay);

	CFollowTrackRailLevels other_type(_current_company, RailTypes{RAILTYPE_ELECTRIC});
	CHECK_FALSE(other_type.Follow(line.Under(3), line.Down()));
	CHECK(other_type.err == CFollowTrackRailLevels::ErrorCode::RailRoadType);

	LayReservation(line.Under(4), TrackBits{line.GetTrack()});
	CFollowTrackFreeRailLevels free(_current_company, RAIL_ONLY);
	CHECK(free.Follow(line.Under(2), line.Down()));
	REQUIRE(free.MaskReservedTracks());
	REQUIRE(free.Follow(line.Under(3), line.Down()));
	CHECK_FALSE(free.MaskReservedTracks());
	CHECK(free.err == CFollowTrackFreeRailLevels::ErrorCode::Reserved);
}

TEST_CASE("Below the ground the follower turns and refuses turns as it does on the surface", "[underground][step]")
{
	UndergroundFixture f;
	const bool forbid = GENERATE(false, true);
	AutoRestoreBackup<bool> setting{_settings_game.pf.forbid_90_deg, forbid};
	const TileIndex from = TileXY(20, 20);
	/* Below other tiles, with nothing above them, so that a look at the surface shows. */
	const TileIndex under = TileXY(40, 40);
	const int apart = static_cast<int>(under.base()) - static_cast<int>(from.base());
	CFollowTrackRailLevels ft(_current_company, RAIL_ONLY);
	CFollowTrackRailLevelsNo90 no90(_current_company, RAIL_ONLY);
	CFollowTrackRail surface(_current_company, RAIL_ONLY);
	CFollowTrackRailNo90 surface_no90(_current_company, RAIL_ONLY);

	auto compare = [&](auto &below, auto &above, Trackdir trackdir) {
		const bool went = above.Follow(from, trackdir);
		CHECK(below.Follow(MapLocation{MapLevel::Underground, under}, trackdir) == went);
		if (!went) return;
		CHECK(below.new_tile == above.new_tile + apart);
		CHECK(below.new_td_bits == above.new_td_bits);
	};

	for (Track first : {Track::X, Track::Y, Track::Upper, Track::Lower, Track::Left, Track::Right}) {
		SurfaceRail(from, first);
		MakeUndergroundPiece({MapLevel::Underground, under}).rail = {{first}, RAILTYPE_RAIL, _current_company};
		for (Trackdir trackdir : TrackToTrackdirBits(first)) {
			const TileIndex to = from + TileOffsByDiagDir(TrackdirToExitdir(trackdir));
			for (uint8_t bits = 1; bits <= TRACK_BIT_ALL.base(); bits++) {
				MakeRailNormal(Tile(to), _current_company, TrackBits{bits}, RAILTYPE_RAIL);
				MakeUndergroundPiece({MapLevel::Underground, to + apart}).rail = {TrackBits{bits}, RAILTYPE_RAIL, _current_company};
				compare(ft, surface, trackdir);
				compare(no90, surface_no90, trackdir);
			}
		}
	}
}

TEST_CASE("Out of a mouth the follower meets a depot and a platform as surface track does", "[underground][step]")
{
	UndergroundFixture f;
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const TestLine line = LayLine(down, 2, 0, 1);
	const TileIndex street = line.Front(1).tile;
	CFollowTrackRailLevels ft(_current_company, RAIL_ONLY);

	SECTION("a depot that faces the mouth") {
		REQUIRE(Command<Commands::BuildRailDepot>::Do(DoCommandFlag::Execute, street, RAILTYPE_RAIL, down).Succeeded());
		REQUIRE(ft.Follow(OnSurface(street), line.Down()));
		CHECK(MapLocation{ft.new_level, ft.new_tile} == line.Under(0));
		REQUIRE(ft.Follow(line.Under(0), line.Up()));
		CHECK(MapLocation{ft.new_level, ft.new_tile} == OnSurface(street));
		/* In the depot the train turns round. */
		REQUIRE(ft.Follow(OnSurface(street), line.Up()));
		CHECK(ft.new_tile == street);
		CHECK(ft.new_level == MapLevel::Surface);
	}

	SECTION("a platform in front of the mouth") {
		REQUIRE(Station::CanAllocateItem());
		const TileIndex far = line.Front(2).tile;
		const Station *st = Station::Create(far);
		for (TileIndex tile : {street, far}) MakeRailStation(Tile(tile), _current_company, st->index, DiagDirToAxis(down), 0, RAILTYPE_RAIL);
		REQUIRE(ft.Follow(line.Under(0), line.Up()));
		CHECK(ft.is_station);
		CHECK(ft.tiles_skipped == 1);
		CHECK(MapLocation{ft.new_level, ft.new_tile} == OnSurface(far));
		REQUIRE(ft.Follow(OnSurface(street), line.Down()));
		CHECK(MapLocation{ft.new_level, ft.new_tile} == line.Under(0));
	}
}
