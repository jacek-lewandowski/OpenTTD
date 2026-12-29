/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_view.cpp Where a viewport of either level shows the tiles of the map. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../command_func.h"
#include "mock_environment.h"
#include "../gfx_func.h"
#include "../openttd.h"
#include "../newgrf_roadstop.h"
#include "../error.h"
#include "../hotkeys.h"
#include "../rail_gui.h"
#include "../road_gui.h"
#include "../road_map.h"
#include "../rail_map.h"
#include "../signs_base.h"
#include "../sound_func.h"
#include "../station_base.h"
#include "../settings_type.h"
#include "../station_map.h"
#include "../tilehighlight_func.h"
#include "../tilehighlight_type.h"
#include "../transparency.h"
#include "../tree_map.h"
#include "../water_map.h"
#include "../underground/underground_cmd.h"
#include "../underground/underground_ramp_gui.h"
#include "../underground/underground_view.h"
#include "../viewport_func.h"
#include "../viewport_kdtree.h"
#include "../widgets/rail_widget.h"
#include "../widgets/road_widget.h"
#include "../widget_type.h"
#include "../window_func.h"
#include "../window_gui.h"
#include "../zoom_func.h"
#include "underground_view_util.h"
#include "../safeguards.h"

extern EventState VpHandlePlaceSizingDrag();

namespace {

struct ViewFixture : UndergroundFixture {
	AutoRestoreBackup<uint8_t> height_limit{_settings_game.construction.map_height_limit, uint8_t{60}};

	explicit ViewFixture(uint height)
	{
		for (TileIndex tile : Map::Iterate()) SetTileHeight(tile, height);
	}
};

/** The same viewport on another level, scrolled as switching scrolls it. */
ViewportData Switched(const ViewportData &from, MapLevel level)
{
	const Point scroll = ScrollPositionForLevel(from, level);
	ViewportData vp{};
	static_cast<Viewport &>(vp) = from;
	vp.level = level;
	vp.scrollpos_x = vp.virtual_left = scroll.x;
	vp.scrollpos_y = vp.virtual_top = scroll.y;
	return vp;
}

/** The tile a click at the given offset from the middle of the viewport hits. */
TileIndex Clicked(const ViewportData &vp, int dx, int dy)
{
	const Point pt = TranslateXYToTileCoord(vp, vp.left + vp.width / 2 + dx, vp.top + vp.height / 2 + dy);
	return TileVirtXY(pt.x, pt.y);
}

/** The tile that lies on the screen, on the surface, where the underground view shows the given one. */
TileIndex SurfaceTileAt(TileIndex below, uint height)
{
	const uint shift = (height + 1) * TILE_HEIGHT / 2 / TILE_SIZE;
	return TileXY(TileX(below) + shift, TileY(below) + shift);
}

/** A tool that works on both levels and notes the level it is told when the mouse is released. */
struct DragTestTool : Window {
	std::optional<MapLevel> posted_level;

	explicit DragTestTool(WindowNumber number) : Window(_drag_test_desc)
	{
		this->InitNested(number);
		this->left = this->top = 2000;
	}

	MapLevels GetPlacementLevels() const override { return {MapLevel::Surface, MapLevel::Underground}; }
	void OnPlaceObject([[maybe_unused]] Point pt, TileIndex tile) override { VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_DEMOLISH_AREA); }
	void OnPlaceMouseUp(ViewportPlaceMethod, ViewportDragDropSelectionProcess, Point, TileIndex, TileIndex) override { this->posted_level = GetPlacementLevel(); }
};

static WindowDesc _main_stub_desc(
	WindowPosition::Manual, {}, 0, 0,
	WindowClass::MainWindow, WindowClass::None,
	{},
	_nested_drag_test_widgets
);

/** The main window as far as going somewhere needs one. */
struct MainViewStub : Window {
	explicit MainViewStub(TileIndex tile) : Window(_main_stub_desc)
	{
		this->InitNested(0);
		this->viewport = std::make_unique<ViewportData>(ViewOf(tile, 12, ZoomLevel::Normal));
	}
};

/** A game in which the company of the fixture has a road or tram toolbar open beside one view of the given level. */
struct RoadToolbarFixture : ViewFixture {
	AutoRestoreBackup<CompanyID> local_backup{_local_company, _current_company};
	AutoRestoreBackup<GameMode> mode_backup{_game_mode, GameMode::Normal};
	AutoRestoreBackup<bool> terraform_backup{_settings_client.gui.link_terraform_toolbar, false};
	AutoRestoreBackup<uint8_t> error_backup{_settings_client.gui.errmsg_duration, uint8_t{5}};
	WindowCleanup cleanup;
	/* A command posted by a tool shows its price at the pointer, which has no picture without the user interface. */
	AutoRestoreBackup<std::vector<CursorSprite>> cursor_backup{_cursor.sprites, {CursorSprite{0, PAL_NONE, 0, 0}}};
	const TileIndex tile = TileXY(30, 34);
	Window *toolbar;
	DragTestView *view;

	RoadToolbarFixture(RoadType roadtype, MapLevel level) : ViewFixture(0)
	{
		LoadEnglish();
		/* A game loads the stop classes at its start; the stop and waypoint pickers list them. */
		RoadStopClass::Reset();
		new MainToolbarStub();
		this->toolbar = ShowBuildRoadToolbar(roadtype);
		REQUIRE(this->toolbar != nullptr);
		this->toolbar->left = this->toolbar->top = 2000;
		/* Greyed out while no road vehicle exists, as in a game before the first is on offer. */
		for (WidgetID widget : {WID_ROT_DEPOT, WID_ROT_BUILD_WAYPOINT, WID_ROT_BUS_STATION, WID_ROT_TRUCK_STATION}) {
			this->toolbar->SetWidgetDisabledState(widget, false);
		}
		this->view = new DragTestView(1, 0, level, this->tile);
		_cursor.pos = {320, 240};
	}

	/** Press the button of a tool, as a click and as its hotkey do, and click the middle of the view. */
	void Use(WidgetID widget)
	{
		this->toolbar->OnClick({}, widget, 1);
		/* A picker of the tool may have opened where the pointer is. */
		for (Window *w : Window::Iterate()) {
			if (w != this->view) w->left = w->top = 2000;
		}
		HandleViewportClicked(*this->view->viewport, _cursor.pos.x, _cursor.pos.y);
	}

	/** Let go of the mouse button where the drag started. */
	void Release()
	{
		UpdateTileSelection();
		VpHandlePlaceSizingDrag();
	}

	Money Funds() const { return Company::Get(_local_company)->money; }
};

} // namespace

TEST_CASE("Underground, dynamite is the only tool of the road and tram toolbars", "[underground][tools]")
{
	MockEnvironment::Instance();
	const RoadType roadtype = GENERATE(ROADTYPE_ROAD, ROADTYPE_TRAM);
	CAPTURE(to_underlying(roadtype));
	RoadToolbarFixture f(roadtype, MapLevel::Underground);
	const MapLevels both{MapLevel::Surface, MapLevel::Underground};

	/* No button after the last tool of the unmodified game, and no key that stood for one. */
	CHECK(f.toolbar->GetWidget<NWidgetBase>(WID_ROT_CONVERT_ROAD + 1) == nullptr);
	CHECK(f.toolbar->window_desc.hotkeys->CheckMatch('Y') == -1);

	uint tools = 0;
	for (WidgetID widget = WID_ROT_ROAD_X; widget <= WID_ROT_CONVERT_ROAD; widget++) {
		/* The remove and the one-way button change what another tool does. */
		if (widget == WID_ROT_REMOVE || widget == WID_ROT_ONE_WAY) continue;
		if (f.toolbar->GetWidget<NWidgetBase>(widget) == nullptr) continue;
		CAPTURE(widget);
		tools++;
		REQUIRE_FALSE(f.toolbar->IsWidgetDisabled(widget));

		const auto pieces = GetUndergroundPieces();
		const auto map = MapArrays();
		const Money money = f.Funds();
		f.Use(widget);
		CHECK(f.toolbar->GetPlacementLevels() == (widget == WID_ROT_DEMOLISH ? both : MapLevels{MapLevel::Surface}));
		if (widget != WID_ROT_DEMOLISH) {
			CHECK(FindWindowById(WindowClass::ErrorMessage, 0) != nullptr);
		}
		f.Release();
		CHECK(GetUndergroundPieces() == pieces);
		CHECK(MapArrays() == map);
		CHECK(f.Funds() == money);
		CloseWindowById(WindowClass::ErrorMessage, 0);
		ResetObjectToPlace();
	}
	CHECK(tools == 11);
}

TEST_CASE("The dynamite of the road and tram toolbars removes what was built underground", "[underground][tools]")
{
	MockEnvironment::Instance();
	const RoadType roadtype = GENERATE(ROADTYPE_ROAD, ROADTYPE_TRAM);
	CAPTURE(to_underlying(roadtype));
	RoadToolbarFixture f(roadtype, MapLevel::Underground);
	/* The tile under the pointer, which the flat view shows where the surface view does not. */
	const Point pt = TranslateXYToTileCoord(*f.view->viewport, _cursor.pos.x, _cursor.pos.y);
	const TileIndex under = TileVirtXY(pt.x, pt.y);
	REQUIRE(Command<Commands::BuildUndergroundRoad>::Do(DoCommandFlag::Execute, under, roadtype, ROAD_X).Succeeded());

	f.Use(WID_ROT_DEMOLISH);
	f.Release();
	CHECK(GetUndergroundPieces().empty());
}

TEST_CASE("On the surface the road and tram toolbars build as before", "[underground][tools]")
{
	MockEnvironment::Instance();
	const RoadType roadtype = GENERATE(ROADTYPE_ROAD, ROADTYPE_TRAM);
	CAPTURE(to_underlying(roadtype));
	RoadToolbarFixture f(roadtype, MapLevel::Surface);
	const Money money = f.Funds();

	f.Use(WID_ROT_ROAD_X);
	f.Release();
	CHECK(IsNormalRoadTile(f.tile));
	CHECK(f.Funds() < money);
	CHECK(GetUndergroundPieces().empty());
}

TEST_CASE("The rail toolbar's ramp still works in both views", "[underground][tools]")
{
	MockEnvironment::Instance();
	ViewFixture fixture(0);
	AutoRestoreBackup<CompanyID> local_backup{_local_company, _current_company};
	AutoRestoreBackup<GameMode> mode_backup{_game_mode, GameMode::Normal};
	AutoRestoreBackup<bool> terraform_backup{_settings_client.gui.link_terraform_toolbar, false};
	WindowCleanup cleanup;
	LoadEnglish();
	new MainToolbarStub();

	Window *toolbar = ShowBuildRailToolbar(RAILTYPE_RAIL);
	REQUIRE(toolbar != nullptr);
	toolbar->OnClick({}, WID_RAT_BUILD_RAMP, 1);
	CHECK(toolbar->GetPlacementLevels() == MapLevels{MapLevel::Surface, MapLevel::Underground});
}

TEST_CASE("A drag keeps its level until its tool has acted on the release", "[underground][view][drag]")
{
	MockEnvironment::Instance();
	ViewFixture fixture(0);
	WindowCleanup cleanup;
	const MapLevel start = GENERATE(MapLevel::Surface, MapLevel::Underground);
	const MapLevel other = start == MapLevel::Surface ? MapLevel::Underground : MapLevel::Surface;
	/* Released over the window of the other level, then where there is no window at all. */
	const int release_x = GENERATE(640 + 320, 5000);
	CAPTURE(to_underlying(start), release_x);

	const TileIndex tile = TileXY(30, 34);
	auto *tool = new DragTestTool(0);
	auto *started_in = new DragTestView(1, 0, start, tile);
	new DragTestView(2, 640, other, tile);

	_cursor.pos = {320, 240};
	SetObjectToPlaceWnd(SPR_CURSOR_MOUSE, PAL_NONE, HT_RECT, tool);
	HandleViewportClicked(*started_in->viewport, _cursor.pos.x, _cursor.pos.y);
	REQUIRE(GetPlacementLevel() == start);

	_cursor.pos = {release_x, 240};
	UpdateTileSelection();
	VpHandlePlaceSizingDrag();

	REQUIRE(tool->posted_level.has_value());
	CHECK(*tool->posted_level == start);
	/* The drag is over, so the pointer decides again. */
	CHECK(GetPlacementLevel() == (release_x == 5000 ? MapLevel::Surface : other));
}

TEST_CASE("Closing the ramp tool's toolbar forgets what it showed", "[underground][view][ramp]")
{
	MockEnvironment::Instance();
	ViewFixture fixture(2);
	WindowCleanup cleanup;
	const TileIndex tile = TileXY(30, 34);
	const Point pt{static_cast<int>(TileX(tile) * TILE_SIZE) + 4, static_cast<int>(TileY(tile) * TILE_SIZE) + 8};

	auto *tool = new DragTestTool(0);
	SetObjectToPlaceWnd(SPR_CURSOR_MOUSE, PAL_NONE, HT_SPECIAL, tool);
	ShowRampPreview(tool, pt, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE);
	REQUIRE(GetRampPreview() != nullptr);

	/* The window is closed, not only the tool put away: the game then tells the window nothing. */
	tool->Close();
	/* Armed again, the tool has shown nothing until the pointer reaches it; what was kept of the closed one would
	 * count as painted already, and most of it would never be. */
	auto *again = new DragTestTool(1);
	SetObjectToPlaceWnd(SPR_CURSOR_MOUSE, PAL_NONE, HT_SPECIAL, again);
	CHECK(GetRampPreview() == nullptr);
}

TEST_CASE("Switching level keeps the tile in the middle and a click hits the tile under it", "[underground][view]")
{
	const uint height = GENERATE(0u, 12u, 53u);
	CAPTURE(height);
	ViewFixture fixture(height);
	const TileIndex tile = TileXY(30, 34);

	for (ZoomLevel zoom : {ZoomLevel::Min, ZoomLevel::In2x, ZoomLevel::Normal, ZoomLevel::Out2x, ZoomLevel::Out4x, ZoomLevel::Out8x}) {
		CAPTURE(to_underlying(zoom));
		const ViewportData surface = ViewOf(tile, height, zoom);
		REQUIRE(Clicked(surface, 0, 0) == tile);

		const ViewportData below = Switched(surface, MapLevel::Underground);
		CHECK(Clicked(below, 0, 0) == tile);

		/* Another tile, seen where the underground view draws it. */
		const TileIndex other = TileXY(31, 33);
		const Point drawn = MapToViewport(below, TileX(other) * TILE_SIZE + TILE_SIZE / 2, TileY(other) * TILE_SIZE + TILE_SIZE / 2, height * TILE_HEIGHT);
		const Point middle{below.virtual_left + below.virtual_width / 2, below.virtual_top + below.virtual_height / 2};
		CHECK(Clicked(below, UnScaleByZoom(drawn.x - middle.x, zoom), UnScaleByZoom(drawn.y - middle.y, zoom)) == other);

		const ViewportData above = Switched(below, MapLevel::Surface);
		CHECK(Clicked(above, 0, 0) == tile);
		CHECK(abs(above.scrollpos_x - surface.scrollpos_x) <= 8 * static_cast<int>(ZOOM_BASE));
		CHECK(abs(above.scrollpos_y - surface.scrollpos_y) <= 8 * static_cast<int>(ZOOM_BASE));
	}
}

TEST_CASE("The underground is one flat plane below any ground", "[underground][view]")
{
	ViewFixture fixture(12);
	ViewportData vp = ViewOf(TileXY(30, 34), 12, ZoomLevel::Normal);
	vp.level = MapLevel::Underground;
	const Point low = MapToViewport(vp, 100, 200, 0);
	const Point high = MapToViewport(vp, 100, 200, 12 * TILE_HEIGHT);
	CHECK(low.x == high.x);
	CHECK(low.y == high.y);
	CHECK(low.y == RemapCoords(100, 200, UNDERGROUND_PLANE_Z).y);
	const Point back = ViewportToMap(vp, low.x, low.y, true);
	CHECK(back.x == 100);
	CHECK(back.y == 200);
}

TEST_CASE("The flat map draws tiles whose ground only fits a slope", "[underground][view]")
{
	UndergroundFixture fixture;
	AutoRestoreBackup<DisplayOptions> details(_display_opt, DisplayOptions{DisplayOption::FullDetail});
	const TileIndex tile = TileXY(10, 10);
	TileInfo ti{};
	ti.x = TileX(tile) * TILE_SIZE;
	ti.y = TileY(tile) * TILE_SIZE;
	ti.tile = tile;
	ti.tileh = SLOPE_FLAT;
	ti.z = UNDERGROUND_PLANE_Z;

	SetViewportGroundMode(ViewportGroundMode::FlatMap);
	/* Track beside the water of a flooded coast. */
	for (Track track : {Track::Upper, Track::Lower, Track::Left, Track::Right}) {
		MakeRailNormal(tile, _current_company, TrackBits{track}, RAILTYPE_RAIL);
		SetRailGroundType(tile, RailGroundType::HalfTileWater);
		DrawFlatMapTile(&ti);
	}
	/* A shore, bare and with trees. */
	MakeShore(tile);
	DrawFlatMapTile(&ti);
	MakeTree(tile, TREE_TEMPERATE, 0, TreeGrowthStage::Growing1, TreeGround::Shore, 0);
	DrawFlatMapTile(&ti);
	SetViewportGroundMode(ViewportGroundMode::Normal);
	SUCCEED();
}

TEST_CASE("The shape of the half of a dock on land is drawn on the flat tile", "[underground][view]")
{
	MockEnvironment::Instance();
	UndergroundFixture fixture;
	const TileIndex tile = TileXY(10, 10);
	MakeDock(tile, _current_company, StationID{0}, DiagDirection::NE, WaterClass::Sea);
	TileInfo ti{};
	ti.x = TileX(tile) * TILE_SIZE;
	ti.y = TileY(tile) * TILE_SIZE;
	ti.tile = tile;
	ti.tileh = SLOPE_FLAT;
	ti.z = UNDERGROUND_PLANE_Z;

	SetViewportGroundMode(ViewportGroundMode::Shapes);
	DrawShapeTile(&ti);
	SetViewportGroundMode(ViewportGroundMode::Normal);
	SUCCEED();
}

TEST_CASE("A sign lies on the plane below its place and is clicked there", "[underground][view][names]")
{
	MockEnvironment::Instance();
	const uint height = GENERATE(0u, 53u);
	CAPTURE(height);
	ViewFixture fixture(height);
	WindowCleanup cleanup;
	AutoRestoreBackup<DisplayOptions> display(_display_opt, DisplayOptions{DisplayOption::ShowSigns});
	AutoRestoreBackup<GameMode> mode(_game_mode, GameMode::Normal);
	const TileIndex tile = TileXY(30, 34);
	const int x = TileX(tile) * TILE_SIZE;
	const int y = TileY(tile) * TILE_SIZE;
	const int z = height * TILE_HEIGHT;

	/* A sign of a game script, which a player's click finds but cannot open. It is filed as
	 * Sign::UpdateVirtCoord files it, without the name it takes from the game's language. */
	REQUIRE(Sign::CanAllocateItem());
	Sign *si = Sign::Create(OWNER_DEITY, x, y, z, "Here");
	_viewport_sign_kdtree.Build<ViewportSignKdtreeItem *>(nullptr, nullptr);
	const Point filed = RemapCoords(x, y, z);
	si->sign.UpdatePosition(filed.x, filed.y - 6 * ZOOM_BASE, z, "Here");
	_viewport_sign_kdtree.Insert(ViewportSignKdtreeItem::MakeSign(si->index));

	for (ZoomLevel zoom : {ZoomLevel::Min, ZoomLevel::In2x, ZoomLevel::Normal, ZoomLevel::Out2x, ZoomLevel::Out4x, ZoomLevel::Out8x}) {
		CAPTURE(to_underlying(zoom));
		ViewportData vp = Switched(ViewOf(tile, height, zoom), MapLevel::Underground);
		const auto click = [&](int virtual_x, int virtual_y) {
			return HandleViewportClicked(vp, vp.left + UnScaleByZoom(virtual_x - vp.virtual_left, zoom), vp.top + UnScaleByZoom(virtual_y - vp.virtual_top, zoom));
		};

		/* The sign stands six pixels of the normal zoom above its place, here on the plane. */
		const Point place = MapToViewport(vp, x, y, z);
		CHECK(click(si->sign.center, place.y - 6 * ZOOM_BASE + ScaleByZoom(2, zoom)));
		/* Where the surface draws it there is nothing, unless both are under the pointer. */
		const int drawn_on_surface = si->sign.top + ScaleByZoom(2, zoom);
		const int sign_on_plane = place.y - static_cast<int>(6 * ZOOM_BASE);
		if (drawn_on_surface < sign_on_plane - ScaleByZoom(20, zoom)) CHECK_FALSE(click(si->sign.center, drawn_on_surface));
	}
}

TEST_CASE("The cargo flow meets a station where the view shows its place", "[underground][view][names]")
{
	const uint height = GENERATE(0u, 53u);
	CAPTURE(height);
	ViewFixture fixture(height);
	const TileIndex tile = TileXY(30, 34);
	REQUIRE(Station::CanAllocateItem());
	const Station *st = Station::Create(tile);

	for (ZoomLevel zoom : {ZoomLevel::Min, ZoomLevel::In2x, ZoomLevel::Normal, ZoomLevel::Out2x, ZoomLevel::Out4x, ZoomLevel::Out8x}) {
		CAPTURE(to_underlying(zoom));
		const ViewportData vp = Switched(ViewOf(tile, height, zoom), MapLevel::Underground);
		const Point middle = GetViewportStationMiddle(vp, st);
		const Point place = MapToViewport(vp, TileX(tile) * TILE_SIZE, TileY(tile) * TILE_SIZE, height * TILE_HEIGHT);
		CHECK(middle.x == UnScaleByZoom(place.x - vp.virtual_left, zoom) + vp.left);
		CHECK(middle.y == UnScaleByZoom(place.y - vp.virtual_top, zoom) + vp.top);
	}
}

TEST_CASE("An underground view hears the place it shows", "[underground][view][sound]")
{
	MockEnvironment::Instance();
	ViewFixture fixture(53);
	WindowCleanup cleanup;
	const TileIndex tile = TileXY(30, 34);
	new DragTestView(1, 0, MapLevel::Underground, tile);
	Window *w = FindWindowById(WindowClass::BuildToolbar, 1);
	const Point scroll = ScrollPositionForLevel(Switched(ViewOf(tile, 53, ZoomLevel::Normal), MapLevel::Underground), MapLevel::Underground);
	w->viewport->scrollpos_x = w->viewport->virtual_left = scroll.x;
	w->viewport->scrollpos_y = w->viewport->virtual_top = scroll.y;

	/* What a sound of the tile looks like to the player of sounds. */
	const auto hear = [](TileIndex source) {
		const int x = TileX(source) * TILE_SIZE + TILE_SIZE / 2;
		const int y = TileY(source) * TILE_SIZE - TILE_SIZE / 2;
		const Point pt = RemapCoords(x, y, 53 * TILE_HEIGHT);
		const Point pt2 = RemapCoords(x, y + 2 * TILE_SIZE, 53 * TILE_HEIGHT);
		return HearMapSound({pt.x, pt.y, pt2.x, pt2.y}, 53 * TILE_HEIGHT);
	};

	const std::optional<SoundHearing> own = hear(tile);
	REQUIRE(own.has_value());
	CHECK(own->panning == Approx(0.5).margin(0.05));
	CHECK_FALSE(hear(SurfaceTileAt(tile, 53)).has_value());
}

TEST_CASE("Going to a thing shows the surface, going to a place keeps the level", "[underground][view][scroll]")
{
	MockEnvironment::Instance();
	ViewFixture fixture(12);
	WindowCleanup cleanup;
	const TileIndex tile = TileXY(30, 34);
	MainViewStub *main = new MainViewStub(tile);

	SetViewportLevel(main, MapLevel::Underground);
	ScrollMainWindowToTile(TileXY(20, 20), true);
	CHECK(main->viewport->level == MapLevel::Underground);

	CHECK(ScrollMainWindowToThing(TileXY(40, 40)));
	CHECK(main->viewport->level == MapLevel::Surface);

	/* Already there, but on the other level: the view still changes. */
	SetViewportLevel(main, MapLevel::Underground);
	CHECK(ScrollMainWindowToThing(TileXY(40, 40)));
	CHECK(main->viewport->level == MapLevel::Surface);
}
