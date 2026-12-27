/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_station_gui.cpp Building, removing and ordering to platforms underground with the mouse. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_station_util.h"
#include "underground_view_util.h"
#include "mock_environment.h"
#include "../error.h"
#include "../gfx_func.h"
#include "../order_base.h"
#include "../rail_gui.h"
#include "../widgets/order_widget.h"
#include "../widgets/rail_widget.h"
#include "../widgets/station_widget.h"
#include "../safeguards.h"

extern EventState VpHandlePlaceSizingDrag();
extern const Station *_viewport_highlight_station;
void ShowOrdersWindow(const Vehicle *v);

namespace {

/** A screen to place a window on that a tool opens. */
struct ScreenOfSize {
	int width = _screen.width;
	int height = _screen.height;

	ScreenOfSize(int w, int h) { Set(w, h); }
	~ScreenOfSize() { Set(this->width, this->height); }

	static void Set(int w, int h)
	{
		_screen.width = w;
		_screen.height = h;
		ScreenSizeChanged();
	}
};

/** A game with the rail toolbar open beside a view of the surface and a view of the underground of the same place. */
struct StationToolGame : StationGame {
	AutoRestoreBackup<bool> terraform{_settings_client.gui.link_terraform_toolbar, false};
	AutoRestoreBackup<bool> persistent{_settings_client.gui.persistent_buildingtools, true};
	AutoRestoreBackup<bool> dragdrop{_settings_client.gui.station_dragdrop, true};
	AutoRestoreBackup<bool> coverage{_settings_client.gui.station_show_coverage, true};
	AutoRestoreBackup<uint8_t> tracks{_settings_client.gui.station_numtracks, uint8_t{1}};
	AutoRestoreBackup<uint8_t> length{_settings_client.gui.station_platlength, uint8_t{3}};
	AutoRestoreBackup<uint8_t> errors{_settings_client.gui.errmsg_duration, uint8_t{5}};
	/* A command posted by a tool shows its price at the pointer, which has no picture without the user interface. */
	AutoRestoreBackup<std::vector<CursorSprite>> cursor{_cursor.sprites, {CursorSprite{0, PAL_NONE, 0, 0}}};
	AutoRestoreBackup<Point> pointer{_cursor.pos};
	AutoRestoreBackup<ControlInputs> input{_input_pressed, {}};
	ScreenOfSize screen{1920, 1080};
	Window *toolbar;
	DragTestView *surface;
	DragTestView *below;

	StationToolGame()
	{
		_local_company = this->company->index;
		new MainToolbarStub();
		this->toolbar = ShowBuildRailToolbar(RAILTYPE_RAIL);
		REQUIRE(this->toolbar != nullptr);
		this->surface = new DragTestView(1, 0, MapLevel::Surface, TileXY(30, 34));
		this->below = new DragTestView(2, 640, MapLevel::Underground, TileXY(30, 34));
		this->Away();
	}

	~StationToolGame() { ResetObjectToPlace(); }

	/** Keep the windows that are not views from lying under the pointer. */
	void Away()
	{
		for (Window *w : Window::Iterate()) {
			if (w != this->surface && w != this->below && w->window_class != WindowClass::MainWindow) w->left = w->top = 3000;
		}
	}

	void Select(WidgetID widget)
	{
		this->toolbar->OnClick({}, widget, 1);
		this->Away();
	}

	/** Move the pointer over the middle of a tile in a view. */
	void PointAt(const DragTestView *view, uint x, uint y)
	{
		const Viewport &vp = *view->viewport;
		const Point at = MapToViewport(vp, x * TILE_SIZE + TILE_SIZE / 2, y * TILE_SIZE + TILE_SIZE / 2, 0);
		_cursor.pos = {vp.left + UnScaleByZoom(at.x - vp.virtual_left, vp.zoom), vp.top + UnScaleByZoom(at.y - vp.virtual_top, vp.zoom)};
		UpdateTileSelection();
	}

	/** Press the mouse button on a tile of a view, move to another and let go. */
	void Drag(const DragTestView *view, uint x, uint y, uint to_x, uint to_y)
	{
		this->PointAt(view, x, y);
		HandleViewportClicked(*view->viewport, _cursor.pos.x, _cursor.pos.y);
		if (_special_mouse_mode != SpecialMouseMode::Sizing) return;
		_input_pressed.Set(ControlInput::Left);
		this->PointAt(view, to_x, to_y);
		VpHandlePlaceSizingDrag();
		_input_pressed.Reset(ControlInput::Left);
		VpHandlePlaceSizingDrag();
		this->Away();
	}

	void Click(const DragTestView *view, uint x, uint y) { this->Drag(view, x, y, x, y); }

	/** What the picker of the station tool does while the pointer rests on a tile. */
	const Station *Highlighted(const DragTestView *view, uint x, uint y)
	{
		this->PointAt(view, x, y);
		Window *picker = FindWindowById(WindowClass::BuildStation, TransportType::Rail);
		REQUIRE(picker != nullptr);
		_thd.dirty |= 1;
		picker->OnRealtimeTick(1);
		return _viewport_highlight_station;
	}

	Money Funds() const { return this->company->money; }
};

/** Whether the tiles of a row hold platforms underground of one station, which is returned; else none. */
StationID PlatformRow(uint x, uint y, uint length)
{
	const StationID station = GetRailStationAt(Below(x, y));
	for (uint i = 0; i < length; i++) {
		if (GetRailStationAt(Below(x + i, y)) != station) return StationID::Invalid();
	}
	return station;
}

/** The window to join a station, and the choice of its n-th row: 0 builds a new station. */
void PickRow(uint row)
{
	Window *join = FindWindowById(WindowClass::JoinStation, 0);
	REQUIRE(join != nullptr);
	const NWidgetBase *panel = join->GetWidget<NWidgetBase>(WID_JS_PANEL);
	const Point pt{static_cast<int>(panel->pos_x) + 1,
			static_cast<int>(panel->pos_y + WidgetDimensions::scaled.framerect.top + row * join->resize.step_height) + 1};
	join->OnClick(pt, WID_JS_PANEL, 1);
}

uint JoinRows()
{
	Window *join = FindWindowById(WindowClass::JoinStation, 0);
	REQUIRE(join != nullptr);
	return join->GetScrollbar(WID_JS_SCROLLBAR)->GetCount();
}

} // namespace

TEST_CASE("The station tool of the rail toolbar works on both levels, the waypoint tool does not", "[underground][tools][station]")
{
	StationToolGame f;

	f.Select(WID_RAT_BUILD_STATION);
	CHECK(f.toolbar->GetPlacementLevels() == MapLevels{MapLevel::Surface, MapLevel::Underground});
	f.Select(WID_RAT_BUILD_WAYPOINT);
	CHECK(f.toolbar->GetPlacementLevels() == MapLevels{MapLevel::Surface});
}

TEST_CASE("A drag and a click of the station tool build platforms on the level of the view", "[underground][tools][station]")
{
	StationToolGame f;
	const bool drag = GENERATE(true, false);
	CAPTURE(drag);
	_settings_client.gui.station_dragdrop = drag;
	f.Select(WID_RAT_BUILD_STATION);

	const Money money = f.Funds();
	const CommandCost quote = Command<Commands::BuildUndergroundRailStation>::Do({}, TileXY(30, 34), RAILTYPE_RAIL, Axis::X, 1, 3, StationID::Invalid(), false);
	REQUIRE(quote.Succeeded());
	const auto map = MapArrays();
	if (drag) {
		f.Drag(f.below, 30, 34, 32, 34);
	} else {
		f.Click(f.below, 30, 34);
	}
	CHECK(Station::IsValidID(PlatformRow(30, 34, 3)));
	CHECK(money - f.Funds() == quote.GetCost());
	CHECK(MapArrays() == map);

	/* The same tool in the other view builds where it always has. */
	if (drag) {
		f.Drag(f.surface, 30, 38, 32, 38);
	} else {
		f.Click(f.surface, 30, 38);
	}
	for (uint x = 30; x <= 32; x++) CHECK(HasStationTileRail(TileXY(x, 38)));
	CHECK(PlatformRow(30, 38, 3) == StationID::Invalid());
}

TEST_CASE("The station picked in the join window gets platforms on the level that was clicked", "[underground][tools][station]")
{
	StationToolGame f;
	/* One station to join, which the platforms do not touch. */
	const StationID station = BuildSurfaceRail(30, 30, 3, StationID::Invalid())->index;
	const bool drag = GENERATE(true, false);
	const bool pick = GENERATE(true, false);
	CAPTURE(drag, pick);
	_settings_client.gui.station_dragdrop = drag;
	f.Select(WID_RAT_BUILD_STATION);

	const Money money = f.Funds();
	_input_pressed.Set(ControlInput::Ctrl);
	if (drag) {
		f.Drag(f.below, 30, 34, 32, 34);
	} else {
		f.Click(f.below, 30, 34);
	}
	_input_pressed.Reset(ControlInput::Ctrl);
	REQUIRE(JoinRows() == 2);
	CHECK(GetUndergroundPieces().empty());

	/* The pointer leaves for the window, and then the view of the other level. */
	f.PointAt(f.surface, 30, 34);
	if (pick) {
		PickRow(1);
		CHECK(PlatformRow(30, 34, 3) == station);
		CHECK(f.Funds() < money);
	} else {
		CloseWindowById(WindowClass::JoinStation, 0);
		CHECK(GetUndergroundPieces().empty());
		CHECK(f.Funds() == money);
	}
	CHECK(FindWindowById(WindowClass::JoinStation, 0) == nullptr);
	for (uint x = 30; x <= 32; x++) CHECK_FALSE(IsTileType(TileXY(x, 34), TileType::Station));
}

TEST_CASE("The join window and the highlight see stations on both levels", "[underground][tools][station]")
{
	StationToolGame f;
	f.Select(WID_RAT_BUILD_STATION);

	SECTION("a station underground, seen by the tool on the surface") {
		const StationID station = Platforms(TileXY(30, 36), TileXY(32, 36));
		CHECK(f.Highlighted(f.surface, 31, 35) == Station::Get(station));
		_input_pressed.Set(ControlInput::Ctrl);
		f.Drag(f.surface, 30, 40, 32, 40);
		_input_pressed.Reset(ControlInput::Ctrl);
		REQUIRE(JoinRows() == 2);
		PickRow(1);
		CHECK(Station::GetByTile(TileXY(30, 40))->index == station);
	}

	SECTION("a station on the surface, seen by the tool underground") {
		const StationID station = BuildSurfaceRail(30, 36, 3, StationID::Invalid())->index;
		CHECK(f.Highlighted(f.below, 31, 35) == Station::Get(station));
		_input_pressed.Set(ControlInput::Ctrl);
		f.Drag(f.below, 30, 40, 32, 40);
		_input_pressed.Reset(ControlInput::Ctrl);
		REQUIRE(JoinRows() == 2);
		PickRow(1);
		CHECK(PlatformRow(30, 40, 3) == station);
	}

	SECTION("underground, a station above the pointer does not hide a second one beside it") {
		BuildSurfaceRail(30, 36, 3, StationID::Invalid());
		const StationID beside = Platforms(TileXY(30, 37), TileXY(32, 37), StationID::Invalid(), true);
		/* The command refuses a platform next to two stations, so none of them is marked as joining. */
		REQUIRE(Command<Commands::BuildUndergroundRailStation>::Do({}, TileXY(31, 36), RAILTYPE_RAIL, Axis::X, 1, 1, StationID::Invalid(), false).Failed());
		CHECK(f.Highlighted(f.below, 31, 36) == nullptr);
		CHECK(f.Highlighted(f.below, 31, 37) == Station::Get(beside));
	}

	SECTION("underground, a platform under the pointer is the one marked") {
		const StationID station = Platforms(TileXY(30, 36), TileXY(32, 36));
		BuildSurfaceRail(30, 37, 3, StationID::Invalid());
		CHECK(f.Highlighted(f.below, 31, 36) == Station::Get(station));
	}
}

TEST_CASE("The remove tool takes platforms of the level that was clicked only", "[underground][tools][station]")
{
	StationToolGame f;
	const StationID station = BuildSurfaceRail(30, 34, 3, StationID::Invalid())->index;
	REQUIRE(Platforms(TileXY(30, 34), TileXY(32, 34), station) == station);
	f.Select(WID_RAT_BUILD_STATION);
	/* The button redraws the selection, which there is once the pointer has been over a view. */
	f.PointAt(f.surface, 30, 30);
	f.Select(WID_RAT_REMOVE);
	const bool below = GENERATE(true, false);
	CAPTURE(below);

	const Money money = f.Funds();
	f.Drag(below ? f.below : f.surface, 30, 34, 32, 34);
	for (uint x = 30; x <= 32; x++) {
		CHECK(IsTileType(TileXY(x, 34), TileType::Station) == below);
		CHECK((GetRailStationAt(Below(x, 34)) == station) != below);
	}
	CHECK(f.Funds() != money);
}

TEST_CASE("A click in a view underground orders a train to the platform", "[underground][tools][station]")
{
	StationToolGame f;
	ResetObjectToPlace();
	const TileIndex depot = TileXY(20, 34);
	REQUIRE(Command<Commands::BuildRailDepot>::Do(STATION_EXECUTE, depot, RAILTYPE_RAIL, DiagDirection::SW).Succeeded());
	const Train *train = f.BuildTrain(depot);

	/* A station underground, with another one directly above it. */
	const StationID under = Platforms(TileXY(30, 34), TileXY(32, 34), StationID::Invalid(), true);
	const StationID above = BuildSurfaceRail(30, 34, 3, StationID::Invalid())->index;
	REQUIRE(under != above);

	ShowOrdersWindow(train);
	Window *orders = FindWindowById(WindowClass::VehicleOrders, train->index);
	REQUIRE(orders != nullptr);
	orders->OnDropdownSelect(WID_O_GOTO, 0, 0);
	f.Away();
	CHECK(orders->GetPlacementLevels() == MapLevels{MapLevel::Surface, MapLevel::Underground});

	auto destinations = [train] {
		std::vector<StationID> stations;
		for (const Order &order : train->Orders()) stations.push_back(order.GetDestination().ToStationID());
		return stations;
	};
	/* The plane beside the platforms is nothing to go to. */
	f.Click(f.below, 31, 36);
	CHECK(destinations().empty());
	f.Click(f.below, 31, 34);
	CHECK(destinations() == std::vector<StationID>{under});
	CHECK(FindWindowById(WindowClass::ErrorMessage, 0) == nullptr);
	orders->OnDropdownSelect(WID_O_GOTO, 0, 0);
	f.Click(f.surface, 31, 34);
	CHECK(destinations().size() == 2);
	const std::vector<StationID> both = destinations();
	CHECK(std::ranges::find(both, above) != both.end());
}
