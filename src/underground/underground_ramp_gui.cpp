/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_ramp_gui.cpp The ramp tool of the rail, road and tram toolbars. */

#include "../stdafx.h"
#include "underground_ramp_gui.h"
#include "underground_cmd.h"
#include "../command_func.h"
#include "../rail_map.h"
#include "../road_map.h"
#include "../settings_type.h"
#include "../slope_func.h"
#include "../sound_func.h"
#include "../strings_func.h"
#include "../tile_cmd.h"
#include "../tile_map.h"
#include "../tilehighlight_func.h"
#include "../track_func.h"
#include "../viewport_func.h"
#include "../window_func.h"
#include "../window_gui.h"

#include "../table/strings.h"
#include "../table/sprites.h"

#include "../safeguards.h"

/** The preview, while the ramp tool is over a tile. */
static std::optional<RampPreview> _preview;
/** The mouth just built: the pointer rests on it, and a red cross there would read as a failure. */
static TileIndex _built_mouth = INVALID_TILE;

const RampPreview *GetRampPreview()
{
	if (!_preview.has_value() || _special_mouse_mode != SpecialMouseMode::Presize) return nullptr;
	return &*_preview;
}

/** Whether what a ramp of a kind carries runs from the neighbouring tile on a side up to the tile. */
static bool LeadsTo(TileIndex tile, DiagDirection side, TransportType transport_type)
{
	const TileIndex next = AddTileIndexDiffCWrap(tile, TileIndexDiffCByDiagDir(side));
	if (next == INVALID_TILE || !IsValidTile(next)) return false;

	if (transport_type == TransportType::Rail) {
		const TrackBits tracks = TrackdirBitsToTrackBits(GetTileTrackStatus(next, TransportType::Rail, RoadTramType::Invalid).trackdirs);
		return tracks.Any(DiagdirReachesTracks(side));
	}
	/* A street may also end half way before the tile: the far half alone, which a sinking mouth completes. */
	const RoadBits towards = DiagDirToRoadBits(ReverseDiagDir(side));
	const RoadBits far_half = DiagDirToRoadBits(side);
	for (RoadTramType rtt : ROADTRAMTYPES_ALL) {
		const RoadBits bits = GetAnyRoadBits(next, rtt);
		if (bits.Any(towards) || bits == far_half) return true;
	}
	return false;
}

/** The edge of a tile nearest to a point within it. */
static DiagDirection NearestEdge(Point fract)
{
	const DiagDirectionIndexArray<int> distance{fract.x, static_cast<int>(TILE_SIZE) - 1 - fract.y, static_cast<int>(TILE_SIZE) - 1 - fract.x, fract.y};
	DiagDirection nearest = DiagDirection::Begin;
	for (DiagDirection dir : EnumRange(DiagDirection::End)) {
		if (distance[dir] < distance[nearest]) nearest = dir;
	}
	return nearest;
}

/**
 * The way a ramp descends when its mouth is put on a tile. A slope decides alone: the ramp runs into the hill. On flat
 * ground the way in is where the one track of a rail ramp, or road or tram of a road ramp, leads to the tile from;
 * with none or several, at the edge nearest to the pointer.
 */
DiagDirection ChooseRampDirection(TileIndex tile, TransportType transport_type, Point fract)
{
	const Slope tileh = GetTileSlope(tile);
	if (IsInclinedSlope(tileh)) return GetInclinedSlopeDirection(tileh);

	DiagDirection way_in = DiagDirection::Invalid;
	uint ways = 0;
	for (DiagDirection side : EnumRange(DiagDirection::End)) {
		if (!LeadsTo(tile, side, transport_type)) continue;
		way_in = side;
		ways++;
	}
	return ReverseDiagDir(ways == 1 ? way_in : NearestEdge(fract));
}

static void MarkPreviewDirty(const RampPreview &preview)
{
	for (TileIndex tile : preview.plan.run) MarkTileDirtyByTile(tile);
	for (TileIndex tile : {preview.plan.blocked, preview.plan.street}) {
		if (tile < Map::Size()) MarkTileDirtyByTile(tile);
	}
}

static bool SamePreview(const RampPreview &a, const RampPreview &b)
{
	return a.down == b.down && a.plan.run == b.plan.run && a.plan.blocked == b.plan.blocked &&
			a.plan.raise == b.plan.raise && a.plan.street == b.plan.street && a.plan.price == b.plan.price;
}

void HideRampPreview()
{
	if (!_preview.has_value()) return;
	MarkPreviewDirty(*_preview);
	_preview.reset();
	CloseWindowById(WindowClass::ToolTips, 0);
}

/** Show the run, its price and what is in the way for the tile under the pointer. */
void ShowRampPreview(Window *tool, Point pt, TransportType transport_type, RailType railtype, RoadType roadtype)
{
	const TileIndex tile = TileVirtXY(pt.x, pt.y);
	if (tile == _built_mouth) {
		HideRampPreview();
		return;
	}
	_built_mouth = INVALID_TILE;

	const Point fract{pt.x & static_cast<int>(TILE_UNIT_MASK), pt.y & static_cast<int>(TILE_UNIT_MASK)};
	RampPreview preview;
	preview.down = ChooseRampDirection(tile, transport_type, fract);
	preview.plan = PreviewRamp(tile, preview.down, transport_type, railtype, roadtype);

	const bool same = _preview.has_value() && SamePreview(*_preview, preview);
	if (!same && _preview.has_value()) MarkPreviewDirty(*_preview);
	_preview = std::move(preview);
	if (!same) MarkPreviewDirty(*_preview);

	/* A tile that no run can start from has no price and no length. */
	if (_preview->plan.price == 0) {
		if (!same) CloseWindowById(WindowClass::ToolTips, 0);
	} else if (!same || FindWindowById(WindowClass::ToolTips, 0) == nullptr) {
		GuiShowTooltips(tool, GetEncodedString(STR_MEASURE_RAMP, _preview->plan.price, _preview->plan.run.size()), TooltipCloseCondition::ExitViewport);
	}
}

void CcBuildRamp(Commands, const CommandCost &result, TileIndex tile)
{
	if (result.Failed()) return;

	_built_mouth = tile;
	HideRampPreview();
	if (_settings_client.sound.confirm) SndPlayTileFx(SND_1F_CONSTRUCTION_OTHER, tile);
	if (!_settings_client.gui.persistent_buildingtools) ResetObjectToPlace();
}

/** The click of the ramp tool: build what the preview shows for the point clicked. */
void PlaceRamp(Point pt, TransportType transport_type, RailType railtype, RoadType roadtype)
{
	const TileIndex tile = TileVirtXY(pt.x, pt.y);
	const Point fract{pt.x & static_cast<int>(TILE_UNIT_MASK), pt.y & static_cast<int>(TILE_UNIT_MASK)};
	Command<Commands::BuildRamp>::Post(STR_ERROR_CAN_T_BUILD_RAMP_HERE, CcBuildRamp,
			tile, ChooseRampDirection(tile, transport_type, fract), transport_type, railtype, roadtype);
}
