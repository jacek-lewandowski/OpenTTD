/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file large_maps.cpp Tests of the largest map size, and of what maps up to 4096 keep from before it was raised. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include "../core/backup_type.hpp"
#include "../core/pool_func.hpp"
#include "../industry.h"
#include "../industry_map.h"
#include "../landscape.h"
#include "../map_func.h"
#include "../newgrf.h"
#include "../newgrf_config.h"
#include "../newgrf_debug.h"
#include "../newgrf_object.h"
#include "../palette_func.h"
#include "../object_base.h"
#include "../object_cmd.h"
#include "../pathfinder/yapf/yapf.h"
#include "../pathfinder/yapf/yapf_ship_regions.h"
#include "../road.h"
#include "../road_func.h"
#include "../road_map.h"
#include "../roadveh.h"
#include "../smallmap_gui.h"
#include "../track_func.h"
#include "../tree_cmd.h"
#include "../underground/underground_map.h"

#include "../safeguards.h"

TEST_CASE("Map sides up to 8192 are allocated, larger ones are not", "[large_maps]")
{
	CHECK_FALSE(Map::IsValidSize(16384, 64));
	CHECK_FALSE(Map::IsValidSize(64, 16384));

	const auto [x, y] = GENERATE(std::pair<uint, uint>{8192, 64}, std::pair<uint, uint>{64, 8192});
	REQUIRE(Map::IsValidSize(x, y));
	Map::Allocate(x, y);
	CHECK(Map::SizeX() == x);
	CHECK(Map::SizeY() == y);
}

TEST_CASE("The ship search visits no more nodes than before on maps up to 4096", "[large_maps]")
{
	CHECK(GetShipRegionNodeLimit(64 * 64) == 64);
	CHECK(GetShipRegionNodeLimit(256 * 256) == 1024);
	CHECK(GetShipRegionNodeLimit(2048 * 2048) == 65536);
	CHECK(GetShipRegionNodeLimit(4096 * 2048) == 65536);
	CHECK(GetShipRegionNodeLimit(4096 * 4096) == 65536);
	CHECK(GetShipRegionNodeLimit(8192 * 4096) == 131072);
	CHECK(GetShipRegionNodeLimit(8192 * 8192) == 262144);
}

TEST_CASE("The tree counter plants as before up to 4096 and by the map's size above it", "[large_maps]")
{
	for (uint counter = 0; counter <= UINT8_MAX; counter++) {
		/* 256 is the step of a 4096x4096 map, the largest the counter alone could serve. */
		for (uint step = 1; step <= 256; step++) {
			uint8_t before = counter;
			before -= step;
			const uint trees_before = counter <= before ? 1 : 0;

			uint8_t now = counter;
			CHECK(DecrementTreeCounter(now, step) == trees_before);
			CHECK(now == before);
		}

		/* The steps of maps of 2^25 and 2^26 tiles. */
		uint8_t now = counter;
		CHECK(DecrementTreeCounter(now, 512) == 2);
		CHECK(DecrementTreeCounter(now, 1024) == 4);
		CHECK(now == counter);
	}
}

TEST_CASE("The last tile of the largest map can be inspected", "[large_maps]")
{
	const uint last_tile = (1U << (2 * MAX_MAP_SIZE_BITS)) - 1;

	/* What removing a house does; during the generation of an 8192x8192 map too. */
	DeleteNewGRFInspectWindow(GrfSpecFeature::Houses, last_tile);
	/* A tile without a feature stays without one. */
	CHECK_FALSE(IsNewGRFInspectable(GrfSpecFeature::Invalid, last_tile));
}

TEST_CASE("Objects of a map with a side of 8192 are counted without overflow", "[large_maps]")
{
	AutoRestoreBackup<bool> freeform(_settings_game.construction.freeform_edges, true);

	/* 130560 does not fit in 16 bits. */
	Map::Allocate(8192, 4096);
	CHECK(ScaleObjectAmount(255, false, 0) == 130560);

	/* 255 * 16000 water tiles scaled by the border of the map does not fit in 32 bits. */
	Map::Allocate(8192, 64);
	CHECK(ScaleObjectAmount(255, true, 16000) == 3986);
}

TEST_CASE("Objects up to 4096x4096 are counted as before", "[large_maps]")
{
	AutoRestoreBackup<bool> freeform(_settings_game.construction.freeform_edges, true);
	Map::Allocate(4096, 4096);

	CHECK(ScaleObjectAmount(255, false, 0) == 65280);
	/* What the unmodified game's 32-bit arithmetic gives, overflow included. */
	CHECK(ScaleObjectAmount(255, true, 16000) == 400);
}

TEST_CASE("Objects of one type are counted past 16 bits", "[large_maps]")
{
	const ObjectType type = 1;
	const GRFConfig config;
	GRFFile grffile(config);
	ObjectSpec spec;
	spec.grf_prop.grffile = &grffile;

	auto count = [type](uint n) {
		Object::ResetTypeCounts();
		for (uint i = 0; i < n; i++) Object::IncTypeCount(type);
	};
	/* The count in the upper 16 bits of variable 0x64, as an add-on reads it. */
	auto variable = [&]() -> uint {
		ObjectResolverObject resolver(&spec, nullptr, TileXY(1, 1));
		bool available = true;
		const uint32_t value = resolver.GetScope()->GetVariable(0x64, type, available);
		REQUIRE(available);
		return value >> 16;
	};

	/* What generation asks for on an 8192x4096 map; no 16 bits hold it. */
	Map::Allocate(8192, 4096);
	count(130560);
	CHECK(Object::GetTypeCount(type) == 130560);
	CHECK(variable() == UINT16_MAX);
	count(65536);
	CHECK(variable() == UINT16_MAX);
	Object::DecTypeCount(type);
	Object::DecTypeCount(type);
	CHECK(variable() == 65534);

	/* As many tiles as 4096x4096, but not a size of the unmodified game. */
	Map::Allocate(8192, 2048);
	count(65537);
	CHECK(variable() == UINT16_MAX);

	/* Up to 4096x4096 an add-on keeps getting the low 16 bits, as before. */
	Map::Allocate(4096, 4096);
	count(65537);
	CHECK(Object::GetTypeCount(type) == 65537);
	CHECK(variable() == 1);

	Object::ResetTypeCounts();
}

/** A road without a junction, running to and fro over a 256x128 map. */
struct WindingRoad {
	static constexpr uint ROWS = 40;
	static constexpr uint ROW_LENGTH = 250;

	std::vector<TileIndex> tiles;

	WindingRoad()
	{
		ResetRoadTypes();
		Map::Allocate(256, 128);
		InitializeLandscape();

		for (uint row = 0; row < ROWS; row++) {
			const uint y = 1 + 2 * row;
			for (uint i = 0; i < ROW_LENGTH; i++) {
				this->tiles.push_back(TileXY(row % 2 == 0 ? 1 + i : ROW_LENGTH - i, y));
			}
			if (row + 1 < ROWS) this->tiles.push_back(TileXY(TileX(this->tiles.back()), y + 1));
		}

		for (size_t i = 0; i < this->tiles.size(); i++) {
			RoadBits bits = ROAD_X;
			if (i > 0 && i + 1 < this->tiles.size()) {
				bits = DiagDirToRoadBits(DiagdirBetweenTiles(this->tiles[i], this->tiles[i - 1]));
				bits.Set(DiagDirToRoadBits(DiagdirBetweenTiles(this->tiles[i], this->tiles[i + 1])));
			}
			MakeRoadNormal(this->tiles[i], bits, ROADTYPE_ROAD, INVALID_ROADTYPE, TownID::Begin(), OWNER_NONE, OWNER_NONE);
		}
	}

	~WindingRoad()
	{
		ResetUnderground();
		PoolBase::Clean(PoolType::Normal);
	}
};

TEST_CASE("A road segment still ends after 4096 tiles", "[large_maps]")
{
	WindingRoad road;
	/* Long enough for three segments of 4096 tiles, short enough for two of 8192. */
	REQUIRE(road.tiles.size() > 2 * 4097);
	REQUIRE(road.tiles.size() < 3 * 4097);

	REQUIRE(RoadVehicle::CanAllocateItem());
	RoadVehicle *v = RoadVehicle::Create();
	v->owner = OWNER_NONE;
	v->roadtype = ROADTYPE_ROAD;
	v->compatible_roadtypes = RoadTypes{ROADTYPE_ROAD};
	v->tile = road.tiles.front();
	v->dest_tile = road.tiles.back();

	auto finds_path = [&](uint max_search_nodes) {
		AutoRestoreBackup<uint32_t> nodes(_settings_game.pf.yapf.max_search_nodes, max_search_nodes);
		bool path_found = false;
		RoadVehPathCache path_cache;
		YapfRoadVehicleChooseTrack(v, v->tile, DiagDirection::SW, TrackdirToTrackdirBits(Trackdir::X_SW), path_found, path_cache);
		return path_found;
	};

	/* The destination is in the third segment: the search visits the start and two segments before it gets there.
	 * With segments of 8192 tiles two visits would be enough. */
	CHECK(finds_path(3));
	CHECK_FALSE(finds_path(2));
}

TEST_CASE("A road longer than 4096 tiles can follow a junction on a map with a longer side", "[large_maps]")
{
	const Axis axis = GENERATE(Axis::X, Axis::Y);
	const DiagDirection forward = AxisToDiagDir(axis);
	const DiagDirection side = axis == Axis::X ? DiagDirection::SE : DiagDirection::SW;
	auto at = [axis](uint along, uint across) { return axis == Axis::X ? TileXY(along, across) : TileXY(across, along); };
	/* A straight road with a side road near its start. The search has to begin before the junction: the estimate of the
	 * node it begins with is not computed, so only a segment after the junction is compared with its parent. */
	const uint start = 2;
	const uint junction = 10;
	const uint end = 8000;

	ResetRoadTypes();
	Map::Allocate(axis == Axis::X ? 8192 : 64, axis == Axis::X ? 64 : 8192);
	InitializeLandscape();
	auto build = [](TileIndex tile, RoadBits bits) {
		MakeRoadNormal(tile, bits, ROADTYPE_ROAD, INVALID_ROADTYPE, TownID::Begin(), OWNER_NONE, OWNER_NONE);
	};
	for (uint i = 1; i <= end; i++) build(at(i, 1), AxisToRoadBits(axis));
	RoadBits bits = AxisToRoadBits(axis);
	bits.Set(DiagDirToRoadBits(side));
	build(at(junction, 1), bits);
	build(at(junction, 2), AxisToRoadBits(OtherAxis(axis)));

	REQUIRE(RoadVehicle::CanAllocateItem());
	RoadVehicle *v = RoadVehicle::Create();
	v->owner = OWNER_NONE;
	v->roadtype = ROADTYPE_ROAD;
	v->compatible_roadtypes = RoadTypes{ROADTYPE_ROAD};
	v->tile = at(start - 1, 1);
	v->dest_tile = at(end, 1);

	bool path_found = false;
	RoadVehPathCache path_cache;
	YapfRoadVehicleChooseTrack(v, at(start, 1), forward, TrackdirToTrackdirBits(DiagDirToDiagTrackdir(forward)), path_found, path_cache);
	CHECK(path_found);

	ResetUnderground();
	PoolBase::Clean(PoolType::Normal);
}

TEST_CASE("The small map's sparse zoom step reads a quarter of the tiles and misses nothing long", "[large_maps]")
{
	auto read = [](uint x, uint y) { return x % 4 == GetSmallMapReadColumn(y); };
	/* The longest path from any tile whose i-th tile is at \a step, none of whose tiles is read. */
	auto longest_miss = [&read](auto step) {
		uint worst = 0;
		for (uint x = 64; x < 68; x++) {
			for (uint y = 64; y < 68; y++) {
				uint n = 0;
				while (n < 32 && !read(x + step(n).first, y + step(n).second)) n++;
				worst = std::max(worst, n);
			}
		}
		return worst;
	};
	using Step = std::pair<int, int>;

	uint count = 0;
	for (uint y = 0; y < 4; y++) {
		for (uint x = 0; x < 4; x++) count += read(x, y);
	}
	CHECK(count == 4);

	/* Straight roads and tracks: any four tiles in a line are met. */
	CHECK(longest_miss([](int i) { return Step{i, 0}; }) == 3);
	CHECK(longest_miss([](int i) { return Step{0, i}; }) == 3);

	/* Diagonal tracks, which go from tile to tile in stairs: any eight tiles are met. */
	CHECK(longest_miss([](int i) { return Step{(i + 1) / 2, i / 2}; }) <= 7);
	CHECK(longest_miss([](int i) { return Step{i / 2, (i + 1) / 2}; }) <= 7);
	CHECK(longest_miss([](int i) { return Step{(i + 1) / 2, -(i / 2)}; }) <= 7);
	CHECK(longest_miss([](int i) { return Step{i / 2, -((i + 1) / 2)}; }) <= 7);

	/* Anything that covers a square of 3x3 tiles, such as most industries, is met. */
	for (uint x = 0; x < 4; x++) {
		for (uint y = 0; y < 4; y++) {
			bool met = false;
			for (uint i = 0; i < 3; i++) {
				for (uint j = 0; j < 3; j++) met |= read(x + i, y + j);
			}
			CHECK(met);
		}
	}
}

TEST_CASE("The small map's sparse zoom step names the largest towns that fit", "[large_maps]")
{
	/* A name of 50x8 pixels at (x, y). */
	auto name = [](uint32_t population, uint16_t town, int x, int y) {
		return SmallMapTownName{population, TownID(town), Rect{x, y, x + 49, y + 7}};
	};
	auto chosen = [](std::vector<SmallMapTownName> names) {
		std::vector<uint> result;
		for (TownID town : ChooseSmallMapTownNames(std::move(names))) result.push_back(town.base());
		std::ranges::sort(result);
		return result;
	};

	/* Of two names that overlap the larger town's is kept, wherever it stands in the list. */
	CHECK(chosen({name(100, 1, 0, 0), name(200, 2, 30, 4)}) == std::vector<uint>{2});
	CHECK(chosen({name(200, 2, 30, 4), name(100, 1, 0, 0)}) == std::vector<uint>{2});
	/* Of equal towns the one with the lower number. */
	CHECK(chosen({name(100, 7, 0, 0), name(100, 3, 30, 4)}) == std::vector<uint>{3});
	/* A name that was left out blocks no other one. */
	CHECK(chosen({name(300, 1, 0, 0), name(200, 2, 40, 0), name(100, 3, 80, 0)}) == std::vector<uint>{1, 3});
	/* Names that touch no other are all kept, also left of and above the middle. */
	CHECK(chosen({name(1, 1, -200, -100), name(1, 2, -150, -100), name(1, 3, -200, -92), name(1, 4, 0, 0)}) == std::vector<uint>{1, 2, 3, 4});
	/* One shared pixel is an overlap. */
	CHECK(chosen({name(2, 1, -50, -8), name(1, 2, -1, -1)}) == std::vector<uint>{1});

	/* Many towns: nothing chosen overlaps, and nothing left out would fit. */
	std::vector<SmallMapTownName> many;
	for (uint i = 0; i < 3000; i++) many.push_back(name(i * 7919 % 1009, i, static_cast<int>(i * 104729 % 2048) - 1024, static_cast<int>(i * 49999 % 1024)));
	const std::vector<uint> kept = chosen(many);
	auto overlaps = [](const Rect &a, const Rect &b) { return a.left <= b.right && b.left <= a.right && a.top <= b.bottom && b.top <= a.bottom; };
	uint errors = 0;
	for (const SmallMapTownName &a : many) {
		const bool is_kept = std::ranges::binary_search(kept, a.town.base());
		bool blocked = false;
		for (uint other : kept) {
			const SmallMapTownName &b = many[other];
			if (other == a.town.base() || !overlaps(a.box, b.box)) continue;
			if (b.population > a.population || (b.population == a.population && b.town.base() < a.town.base())) blocked = true;
			if (is_kept) errors++;
		}
		if (!is_kept && !blocked) errors++;
	}
	CHECK(errors == 0);
}

TEST_CASE("The small map keeps the colours of an area for one pass after the one that read it", "[large_maps]")
{
	SmallMapColourCache cache;
	cache.Resize(4096, 2048, 8);
	CHECK_FALSE(cache.Find(8, 16).has_value());

	cache.Store(8, 16, 0x11223344);
	CHECK(cache.Find(8, 16) == 0x11223344U);
	CHECK(cache.IsFromThisPass(8, 16));
	/* The area beside it, and one of the same square that starts elsewhere, as after a scroll, are others. */
	CHECK_FALSE(cache.Find(16, 16).has_value());
	CHECK_FALSE(cache.Find(8, 24).has_value());
	CHECK_FALSE(cache.Find(9, 16).has_value());
	CHECK_FALSE(cache.Find(8, 23).has_value());
	/* The last area of the map has its own place. */
	cache.Store(4095, 2047, 5);
	CHECK(cache.Find(4095, 2047) == 5U);
	CHECK(cache.Find(8, 16) == 0x11223344U);

	cache.StartPass();
	CHECK(cache.Find(8, 16) == 0x11223344U);
	CHECK_FALSE(cache.IsFromThisPass(8, 16));
	cache.StartPass();
	CHECK_FALSE(cache.Find(8, 16).has_value());

	cache.Store(8, 16, 1);
	cache.Clear();
	CHECK_FALSE(cache.Find(8, 16).has_value());

	/* Another zoom step or map starts afresh, the same one keeps what is there. */
	cache.Store(8, 16, 2);
	cache.Resize(4096, 2048, 8);
	CHECK(cache.Find(8, 16) == 2U);
	cache.Resize(4096, 2048, 16);
	CHECK_FALSE(cache.Find(8, 16).has_value());
	cache.Store(16, 16, 3);
	cache.Resize(2048, 4096, 16);
	CHECK_FALSE(cache.Find(16, 16).has_value());
}

TEST_CASE("The small map reads for a smaller share of the time on a map above 4096 by 4096", "[large_maps]")
{
	constexpr uint LARGEST_AS_BEFORE = 4096 * 4096;
	/* Three tenths of the time up to that size, a twentieth above it. */
	CHECK(GetSmallMapReadTime(20, 256 * 256) == 6000);
	CHECK(GetSmallMapReadTime(20, LARGEST_AS_BEFORE) == 6000);
	CHECK(GetSmallMapReadTime(40, LARGEST_AS_BEFORE * 2) == 2000);
	CHECK(GetSmallMapReadTime(40, 8192 * 8192) == 2000);
	/* At least a millisecond, so that a pass ends; never more than 8, however long the frame was. */
	CHECK(GetSmallMapReadTime(1, 256 * 256) == 1000);
	CHECK(GetSmallMapReadTime(16, 8192 * 8192) == 1000);
	CHECK(GetSmallMapReadTime(1000, 256 * 256) == 8000);
	CHECK(GetSmallMapReadTime(1000, 8192 * 8192) == 8000);
}

TEST_CASE("The small map redraws on the timer only when a whole redraw is short", "[large_maps]")
{
	using std::chrono::milliseconds;
	constexpr uint MAP = 1000;
	SmallMapRedrawCost cost;
	CHECK_FALSE(cost.IsShort()); // nothing drawn yet

	cost.Add(milliseconds(50), MAP);
	cost.EndFrame(MAP);
	CHECK(cost.IsShort());

	cost.Add(milliseconds(51), MAP);
	cost.EndFrame(MAP);
	CHECK_FALSE(cost.IsShort());

	/* The parts of one frame count together, as when another window splits the redraw. */
	cost.Add(milliseconds(10), MAP / 2);
	cost.Add(milliseconds(10), MAP / 2);
	cost.EndFrame(MAP);
	CHECK(cost.IsShort());

	/* A redraw of half the map stands for twice its time. */
	cost.Add(milliseconds(30), MAP / 2);
	cost.EndFrame(MAP);
	CHECK_FALSE(cost.IsShort());

	/* A small part, such as under a tooltip, says nothing, and nor does a frame without a redraw. */
	cost.Add(milliseconds(1), MAP / 4);
	cost.EndFrame(MAP);
	cost.EndFrame(MAP);
	CHECK_FALSE(cost.IsShort());
	cost.Add(milliseconds(5), MAP);
	cost.EndFrame(MAP);
	cost.Add(milliseconds(100), MAP / 4);
	cost.EndFrame(MAP);
	CHECK(cost.IsShort());
}

/** An industry of the tiles of \a layout, one row per string, 'i' being a tile of it, with its north corner at (x, y). */
static Industry *MakeTestIndustry(uint x, uint y, const std::vector<std::string_view> &layout)
{
	REQUIRE(Industry::CanAllocateItem());
	Industry *industry = Industry::Create(TileXY(x, y));
	industry->location.w = static_cast<uint16_t>(layout.front().size());
	industry->location.h = static_cast<uint16_t>(layout.size());
	uint row = 0;
	for (std::string_view line : layout) {
		for (uint column = 0; column < line.size(); column++) {
			if (line[column] == 'i') MakeIndustry(Tile(TileXY(x + column, y + row)), industry->index, 0, 0, WaterClass::Invalid);
		}
		row++;
	}
	return industry;
}

static std::set<std::pair<int, int>> SmallMapIndustryAreas(const Industry &industry, Point origin, int step)
{
	std::set<std::pair<int, int>> areas;
	std::vector<Point> found;
	GetSmallMapIndustryAreas(industry, origin, step, found);
	for (const Point area : found) CHECK(areas.emplace(area.x, area.y).second);
	return areas;
}

TEST_CASE("An industry is in the areas of the small map's sparse step that hold its tiles", "[large_maps]")
{
	Map::Allocate(64, 64);
	const std::vector<std::string_view> layout = GENERATE(
			std::vector<std::string_view>{"i"},
			std::vector<std::string_view>{"ii", "ii"},
			std::vector<std::string_view>{"iii", "iii", "iii"},
			std::vector<std::string_view>{"i..", "i..", "iii"},
			std::vector<std::string_view>{"..i", "...", "i.."});
	constexpr int STEP = SMALLMAP_SPARSE_ZOOM;

	/* Every position of the layout against the areas, among them those where it lies in up to four. */
	for (uint dx = 0; dx < STEP; dx++) {
		for (uint dy = 0; dy < STEP; dy++) {
			const uint x = 20 + dx;
			const uint y = 20 + dy;
			Industry *industry = MakeTestIndustry(x, y, layout);
			/* An origin before the industry, after it and off the map. */
			for (const Point origin : {Point{0, 0}, Point{45, 50}, Point{-7, -3}}) {
				std::set<std::pair<int, int>> expected;
				uint row = 0;
				for (std::string_view line : layout) {
					for (uint column = 0; column < line.size(); column++) {
						if (line[column] != 'i') continue;
						expected.emplace(static_cast<int>(std::floor((static_cast<int>(x + column) - origin.x) / static_cast<double>(STEP))),
								static_cast<int>(std::floor((static_cast<int>(y + row) - origin.y) / static_cast<double>(STEP))));
					}
					row++;
				}
				CHECK(SmallMapIndustryAreas(*industry, origin, STEP) == expected);
			}
			PoolBase::Clean(PoolType::Normal);
			Map::Allocate(64, 64);
		}
	}
}

TEST_CASE("The legend and the blinking decide the small map's mark of an industry", "[large_maps]")
{
	constexpr uint8_t COLOUR = 42;
	CHECK(GetSmallMapIndustryMark(true, false, false, COLOUR) == COLOUR);
	CHECK(GetSmallMapIndustryMark(true, false, true, COLOUR) == COLOUR);
	/* A highlighted type blinks between white and the ground. */
	CHECK(GetSmallMapIndustryMark(true, true, true, COLOUR) == PC_WHITE.p);
	CHECK_FALSE(GetSmallMapIndustryMark(true, true, false, COLOUR).has_value());
	/* A type the legend hides is not marked, highlighted or not. */
	CHECK_FALSE(GetSmallMapIndustryMark(false, false, false, COLOUR).has_value());
	CHECK_FALSE(GetSmallMapIndustryMark(false, true, true, COLOUR).has_value());
}

TEST_CASE("The kept industry marks of the small map give each part of the display the pixels of its areas", "[large_maps]")
{
	constexpr int STEP = SMALLMAP_SPARSE_ZOOM;
	const Point origin = GENERATE(Point{0, 0}, Point{45, 50}, Point{-37, -3});
	SmallMapIndustryMarks marks;
	CHECK_FALSE(marks.IsFor(origin));
	marks.Reset(origin, 256, 128, STEP);
	CHECK(marks.IsFor(origin));
	CHECK_FALSE(marks.IsFor({origin.x + 1, origin.y}));

	/* The areas that hold a tile of the map, among them those at its edge. */
	auto area = [](int offset) { return static_cast<int>(std::floor(offset / static_cast<double>(STEP))); };
	std::map<std::pair<int, int>, uint8_t> expected;
	for (int y = 0; y < 128; y += 5) {
		for (int x = 0; x < 256; x += 3) {
			const Point at{area(x - origin.x), area(y - origin.y)};
			const uint8_t colour = static_cast<uint8_t>(x + y * 7);
			marks.Set(at, colour); // the last one set of an area is shown
			expected[{at.x, at.y}] = colour;
		}
	}

	for (int subscroll = 0; subscroll < 4; subscroll++) {
		for (const Rect &part : {Rect{0, 0, 90, 40}, Rect{1, 1, 1, 1}, Rect{6, 3, 11, 9}, Rect{13, 8, 16, 8}, Rect{200, 100, 64, 24}}) {
			/* Here a Rect is left, top, width, height. */
			std::map<std::pair<int, int>, uint8_t> painted;
			for (const auto &[at, colour] : expected) {
				const int y = at.first + at.second - part.top;
				const int x = (at.second - at.first) * 2 - subscroll - 4 - part.left;
				for (int pos = std::max(x, 0); pos < std::min(x + 4, part.right); pos++) {
					if (y >= 0 && y < part.bottom) painted[{pos, y}] = colour;
				}
			}
			std::map<std::pair<int, int>, uint8_t> found;
			marks.ForEachPixel(part.left, part.top, part.right, part.bottom, subscroll, [&](int x, int y, uint8_t colour) {
				CHECK(found.emplace(std::pair{x, y}, colour).second);
			});
			CHECK(found == painted);
		}
	}

	marks.Forget();
	CHECK_FALSE(marks.IsFor(origin));
}
