/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_view_util.h Windows with a map view of either level, for tests that click and drag in them. */

#ifndef UNDERGROUND_VIEW_UTIL_H
#define UNDERGROUND_VIEW_UTIL_H

#include "underground_test_util.h"

#include "../tilehighlight_func.h"
#include "../underground/underground_view.h"
#include "../viewport_func.h"
#include "../viewport_type.h"
#include "../widget_type.h"
#include "../window_func.h"
#include "../window_gui.h"
#include "../zoom_func.h"

/** A viewport of 640x480 pixels with the middle of the tile in its middle. */
inline ViewportData ViewOf(TileIndex tile, uint height, ZoomLevel zoom)
{
	ViewportData vp{};
	vp.left = 10;
	vp.top = 20;
	vp.width = 640;
	vp.height = 480;
	vp.zoom = zoom;
	vp.virtual_width = ScaleByZoom(vp.width, zoom);
	vp.virtual_height = ScaleByZoom(vp.height, zoom);
	const Point middle = RemapCoords(TileX(tile) * TILE_SIZE + TILE_SIZE / 2, TileY(tile) * TILE_SIZE + TILE_SIZE / 2, height * TILE_HEIGHT);
	vp.scrollpos_x = vp.virtual_left = middle.x - vp.virtual_width / 2;
	vp.scrollpos_y = vp.virtual_top = middle.y - vp.virtual_height / 2;
	return vp;
}

inline constexpr std::initializer_list<NWidgetPart> _nested_drag_test_widgets = {
	NWidget(WWT_PANEL, Colours::Grey, 0), SetMinimalSize(1, 1), EndContainer(),
};

inline WindowDesc _drag_test_desc(
	WindowPosition::Manual, {}, 0, 0,
	WindowClass::BuildToolbar, WindowClass::None,
	{},
	_nested_drag_test_widgets
);

/** A window of 640x480 pixels that is all viewport, of the given level, with the tile in its middle. */
struct DragTestView : Window {
	DragTestView(WindowNumber number, int x, MapLevel level, TileIndex tile) : Window(_drag_test_desc)
	{
		this->InitNested(number);
		this->left = x;
		this->top = 0;
		this->width = 640;
		this->height = 480;
		this->viewport = std::make_unique<ViewportData>(ViewOf(tile, 0, ZoomLevel::Normal));
		this->viewport->left = x;
		this->viewport->top = 0;
		if (level != MapLevel::Surface) {
			const Point scroll = ScrollPositionForLevel(*this->viewport, level);
			this->viewport->level = level;
			this->viewport->scrollpos_x = this->viewport->virtual_left = scroll.x;
			this->viewport->scrollpos_y = this->viewport->virtual_top = scroll.y;
		}
	}
};

/** Closes every window made by a test, whatever way the test ends. */
struct WindowCleanup {
	~WindowCleanup()
	{
		ResetObjectToPlace();
		UnInitWindowSystem();
	}
};

inline WindowDesc _toolbar_stub_desc(
	WindowPosition::Manual, {}, 0, 0,
	WindowClass::MainToolbar, WindowClass::None,
	{},
	_nested_drag_test_widgets
);

/** The main toolbar as far as opening a construction toolbar under it needs one. */
struct MainToolbarStub : Window {
	MainToolbarStub() : Window(_toolbar_stub_desc)
	{
		this->InitNested(0);
		this->left = this->top = 3000;
	}
};

#endif /* UNDERGROUND_VIEW_UTIL_H */
