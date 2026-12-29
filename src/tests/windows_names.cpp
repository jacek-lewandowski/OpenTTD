/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file windows_names.cpp The headers the fork adds or changes, read with the macros of the Windows headers in force.
 * A file that includes <windows.h> first reads them so, and only the build on Windows would show a clash. That the file
 * compiles is the check; a header the fork changes later belongs in the list.
 */

#include "../stdafx.h"

/* As windows.h, rpcndr.h and objbase.h define them; min and max are switched off by NOMINMAX. */
#define small char
#define hyper long long
#define near
#define far
#define interface struct

#include "../blitter/common.hpp"
#include "../command_type.h"
#include "../elrail_func.h"
#include "../framerate_type.h"
#include "../ground_vehicle.hpp"
#include "../gui.h"
#include "../map_func.h"
#include "../map_type.h"
#include "../newgrf_commons.h"
#include "../news_func.h"
#include "../news_type.h"
#include "../object_base.h"
#include "../object_cmd.h"
#include "../pathfinder/follow_track.hpp"
#include "../pathfinder/yapf/yapf_rail_levels.h"
#include "../pathfinder/yapf/yapf_ship_regions.h"
#include "../pbs.h"
#include "../rail.h"
#include "../rail_cmd.h"
#include "../road_func.h"
#include "../saveload/saveload.h"
#include "../signal_func.h"
#include "../smallmap_gui.h"
#include "../sound_func.h"
#include "../station_base.h"
#include "../station_func.h"
#include "../texteff.hpp"
#include "../tile_type.h"
#include "../tilearea_bitmap.h"
#include "../tilehighlight_type.h"
#include "../toolbar_gui.h"
#include "../train.h"
#include "../transparency.h"
#include "../tree_cmd.h"
#include "../tunnelbridge.h"
#include "../underground/draw_test.h"
#include "../underground/rail_location.h"
#include "../underground/ramp_mouth_map.h"
#include "../underground/underground_cmd.h"
#include "../underground/underground_company.h"
#include "../underground/underground_console.h"
#include "../underground/underground_map.h"
#include "../underground/underground_ramp.h"
#include "../underground/underground_ramp_gui.h"
#include "../underground/underground_station.h"
#include "../underground/underground_type.h"
#include "../underground/underground_view.h"
#include "../vehicle_base.h"
#include "../vehicle_func.h"
#include "../viewport_func.h"
#include "../viewport_type.h"
#include "../window_gui.h"
