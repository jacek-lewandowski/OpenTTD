/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_ramp_gui.h The ramp tool: which way its ramp goes, what it shows before the click, and the click. */

#ifndef UNDERGROUND_RAMP_GUI_H
#define UNDERGROUND_RAMP_GUI_H

#include "../command_type.h"
#include "underground_ramp.h"

struct Window;

/** What the armed ramp tool shows on the map. */
struct RampPreview {
	DiagDirection down = DiagDirection::Invalid; ///< The way the ramp would descend.
	RampPlan plan;
};

const RampPreview *GetRampPreview();
DiagDirection ChooseRampDirection(TileIndex tile, TransportType transport_type, Point fract);
void ShowRampPreview(Window *tool, Point pt, TransportType transport_type, RailType railtype, RoadType roadtype);
void HideRampPreview();
void PlaceRamp(Point pt, TransportType transport_type, RailType railtype, RoadType roadtype);
CommandCallback CcBuildRamp;

#endif /* UNDERGROUND_RAMP_GUI_H */
