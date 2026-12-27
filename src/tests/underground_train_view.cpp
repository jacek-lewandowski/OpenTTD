/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_train_view.cpp Where a viewport of either level sees a train, and how a window follows one. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_train_util.h"
#include "../underground/underground_view.h"
#include "../vehicle_gui.h"
#include "../viewport_func.h"
#include "../zoom_func.h"
#include "../safeguards.h"

namespace {

/** One screen pixel of the closest zoom in virtual coordinates. */
constexpr int PIXEL = ZOOM_BASE;

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

/** A viewport of 64 by 64 screen pixels with a point of the virtual screen in its middle. */
Viewport ViewAt(Point point, MapLevel level)
{
	Viewport vp{};
	vp.width = vp.height = 64;
	vp.zoom = ZoomLevel::Min;
	vp.virtual_width = vp.virtual_height = ScaleByZoom(64, vp.zoom);
	vp.virtual_left = point.x - vp.virtual_width / 2;
	vp.virtual_top = point.y - vp.virtual_height / 2;
	vp.level = level;
	return vp;
}

/** Where a viewport of the level of a vehicle draws the point of the map the vehicle is at. */
Point Drawn(const Vehicle *v)
{
	return MapToViewport(ViewAt({0, 0}, v->level), v->x_pos, v->y_pos, v->z_pos);
}

bool Straddles(const Train *train, uint behind_mouth)
{
	uint below = 0, above = 0;
	for (const Train *u = train; u != nullptr; u = u->Next()) {
		if (u->track == Track::Depot) return false;
		(u->level == MapLevel::Surface ? above : below)++;
	}
	return below >= behind_mouth && above >= 1;
}

/** A window with a viewport that is not the main one; the game's end of the test deletes it. */
struct SecondView : Window {
	static inline WindowDesc desc{WindowPosition::Manual, {}, 0, 0, WindowClass::ExtraViewport, WindowClass::None, {}, _nested_train_test_widgets};

	SecondView() : Window(desc)
	{
		this->InitNested(1);
	}

	void Init(std::variant<TileIndex, VehicleID> focus)
	{
		InitializeWindowViewport(this, 0, 0, 320, 200, focus, ZoomLevel::Normal);
	}
};

} // namespace

TEST_CASE("A train in a mouth is seen part by part, each on its own level", "[underground][view][train]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(down);
	AutoRestoreBackup mode(_game_mode, GameMode::Normal);
	TrainGame game;
	TrainLine line{down, 12};
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	/* Two parts on the ramp and two still above it. */
	game.RunUntil([&] { return Straddles(train, 2); });

	for (const Train *u = train; u != nullptr; u = u->Next()) {
		CAPTURE(u->index.base(), u->level, u->x_pos, u->y_pos, u->z_pos);
		const Point drawn = Drawn(u);
		/* Its box lies where its own level draws it, a part below on the plane: the ground here is 100 pixels higher. */
		const Point middle{(u->coord.left + u->coord.right) / 2, (u->coord.top + u->coord.bottom) / 2};
		CHECK(std::abs(middle.x - drawn.x) <= 24 * PIXEL);
		CHECK(std::abs(middle.y - drawn.y) <= 24 * PIXEL);

		const Vehicle *found = CheckClickOnVehicle(ViewAt(middle, u->level), 32, 32);
		REQUIRE(found != nullptr);
		CHECK(found->level == u->level);
		const MapLevel other = u->level == MapLevel::Surface ? MapLevel::Underground : MapLevel::Surface;
		const Vehicle *elsewhere = CheckClickOnVehicle(ViewAt(middle, other), 32, 32);
		if (elsewhere != nullptr) CHECK(elsewhere->level == other);
	}
}

TEST_CASE("A window that follows a train goes below with its front and comes up with it", "[underground][view][follow]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	CAPTURE(down);
	AutoRestoreBackup mode(_game_mode, GameMode::Normal);
	TrainGame game;
	TrainLine line{down, 2};
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	Window *main = GetMainWindow();
	SecondView *follower = new SecondView();
	follower->Init(train->index);
	SecondView *still = new SecondView();
	still->Init(line.Tile(0));
	main->viewport->follow_vehicle = train->index;

	game.Start(train);
	uint switches = 0;
	MapLevel last = MapLevel::Surface;
	game.RunUntil([&] { return line.Inside(train, line.Last()); }, [&] {
		const Vehicle *front = train->GetMovingFront();
		for (Window *w : {main, static_cast<Window *>(follower)}) {
			UpdateViewportPosition(w, 30);
			REQUIRE(w->viewport->level == front->level);
			REQUIRE(w->viewport->follow_vehicle == train->index);
			const Point pt = MapToViewport(*w->viewport, front->x_pos, front->y_pos, front->z_pos);
			REQUIRE(w->viewport->virtual_left == pt.x - w->viewport->virtual_width / 2);
			REQUIRE(w->viewport->virtual_top == pt.y - w->viewport->virtual_height / 2);
		}
		UpdateViewportPosition(still, 30);
		REQUIRE(still->viewport->level == MapLevel::Surface);
		if (front->level != last) switches++;
		last = front->level;
	});
	CHECK(switches == 2);
}

TEST_CASE("A window opened on a train below starts underground", "[underground][view][follow]")
{
	AutoRestoreBackup mode(_game_mode, GameMode::Normal);
	TrainGame game;
	TrainLine line{DiagDirection::NE, 2};
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0));
	game.Start(train);
	game.RunUntil([&] { return train->GetMovingFront()->level != MapLevel::Surface; });

	SecondView *view = new SecondView();
	view->Init(train->index);
	CHECK(view->viewport->level == MapLevel::Underground);
}
