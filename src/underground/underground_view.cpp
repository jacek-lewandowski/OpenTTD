/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_view.cpp The underground seen as a plan: a dark flat map of the surface with what is built below on it. */

#include "../stdafx.h"
#include "underground_view.h"
#include "rail_location.h"
#include "underground_map.h"
#include "ramp_mouth_map.h"
#include "../bridge_map.h"
#include "../company_func.h"
#include "../core/backup_type.hpp"
#include "../elrail_func.h"
#include "../industry_map.h"
#include "../landscape.h"
#include "../newgrf_railtype.h"
#include "../object_map.h"
#include "../openttd.h"
#include "../settings_type.h"
#include "../sprite.h"
#include "../rail.h"
#include "../rail_map.h"
#include "../road.h"
#include "../road_func.h"
#include "../road_map.h"
#include "../station_func.h"
#include "../station_map.h"
#include "../tilehighlight_func.h"
#include "../transparency.h"
#include "../tile_cmd.h"
#include "../tunnelbridge_map.h"
#include "../viewport_func.h"
#include "../water.h"
#include "../water_map.h"

#include "../table/airporttile_ids.h"
#include "../table/sprites.h"

#include "../safeguards.h"

Point MapToViewport(const Viewport &vp, int x, int y, int z)
{
	return RemapCoords(x, y, vp.level == MapLevel::Surface ? z : UNDERGROUND_PLANE_Z);
}

Point ViewportToMap(const Viewport &vp, int virtual_x, int virtual_y, bool clamp_to_map)
{
	if (vp.level == MapLevel::Surface) return InverseRemapCoords2(virtual_x, virtual_y, clamp_to_map);

	/* The plane is flat, so the plain inverse projection is exact once its depth is taken off. */
	Point pt = InverseRemapCoords(virtual_x, virtual_y);
	pt.x += UNDERGROUND_PLANE_Z / 2;
	pt.y += UNDERGROUND_PLANE_Z / 2;
	if (clamp_to_map) {
		const int min_coord = _settings_game.construction.freeform_edges ? TILE_SIZE : 0;
		pt.x = Clamp<int>(pt.x, min_coord, Map::MaxX() * TILE_SIZE - 1);
		pt.y = Clamp<int>(pt.y, min_coord, Map::MaxY() * TILE_SIZE - 1);
	}
	return pt;
}

/**
 * How much lower than the surface a view of a level draws what lies over ground of a height, in virtual coordinates.
 * Names, signs and sounds are placed on the surface and moved down by this, so they keep one position.
 */
int LevelDrop(MapLevel level, int ground_z)
{
	if (level == MapLevel::Surface) return 0;
	return RemapCoords(0, 0, UNDERGROUND_PLANE_Z).y - RemapCoords(0, 0, ground_z).y;
}

/** The scroll position that shows the same place in the middle of the viewport on another level. */
Point ScrollPositionForLevel(const ViewportData &vp, MapLevel level)
{
	if (level == vp.level) return {vp.scrollpos_x, vp.scrollpos_y};

	const Point place = ViewportToMap(vp, vp.scrollpos_x + vp.virtual_width / 2, vp.scrollpos_y + vp.virtual_height / 2, true);
	Viewport target = vp;
	target.level = level;
	const Point middle = MapToViewport(target, place.x, place.y, level == MapLevel::Surface ? GetSlopePixelZ(place.x, place.y) : 0);
	return {middle.x - vp.virtual_width / 2, middle.y - vp.virtual_height / 2};
}

/** Switch the level a window shows. A drag in progress is dropped with its tool, and a followed vehicle is let go. */
void SetViewportLevel(Window *w, MapLevel level)
{
	ViewportData &vp = *w->viewport;
	if (vp.level == level) return;

	if (_special_mouse_mode == SpecialMouseMode::Sizing || _special_mouse_mode == SpecialMouseMode::Dragging) ResetObjectToPlace();

	vp.CancelFollow(*w);
	const Point scroll = ScrollPositionForLevel(vp, level);
	vp.level = level;
	/* The whole viewport is drawn anew, so its pixels must not be moved as for a scroll. */
	vp.scrollpos_x = vp.dest_scrollpos_x = vp.virtual_left = scroll.x;
	vp.scrollpos_y = vp.dest_scrollpos_y = vp.virtual_top = scroll.y;
	RebuildViewportOverlay(w);
	w->SetDirty();
}

/**
 * Put a window that follows a vehicle on the level the vehicle's front is on; it goes on following.
 * @return Whether the level changed.
 */
bool ShowFollowedLevel(Window *w, MapLevel level)
{
	ViewportData &vp = *w->viewport;
	if (vp.level == level) return false;

	/* A drag in this window cannot go on over another level. One elsewhere is not the follower's business. */
	if ((_special_mouse_mode == SpecialMouseMode::Sizing || _special_mouse_mode == SpecialMouseMode::Dragging) &&
			FindWindowFromPt(_cursor.pos.x, _cursor.pos.y) == w) {
		ResetObjectToPlace();
	}

	vp.level = level;
	RebuildViewportOverlay(w);
	w->SetDirty();
	return true;
}

/** Give a viewport made for a screenshot the level of the viewport it copies. */
void CopyViewportLevel(const Viewport &from, Viewport &to)
{
	to.level = from.level;
}

/**
 * Whether a view of a level shows a tile of a station at a tile. Parts on the surface are seen on both levels, as
 * shapes on the flat map; platforms underground only from underground.
 */
bool IsStationShownAt(MapLevel view, TileIndex tile, StationID station)
{
	if (IsTileType(tile, TileType::Station) && GetStationIndex(tile) == station) return true;
	return view != MapLevel::Surface && GetRailStationAt({view, tile}) == station;
}

/** One piece of flat track, without any ground under it. */
static void DrawTrackPiece(const RailTypeInfo *rti, Track track, PaletteID pal = PAL_NONE)
{
	SpriteID image;
	if (rti->UsesOverlay()) {
		static const EnumIndexArray<RailTrackOffset, Track, Track::End> offsets{
			RailTrackOffset::X, RailTrackOffset::Y, RailTrackOffset::N, RailTrackOffset::S, RailTrackOffset::W, RailTrackOffset::E,
		};
		image = GetCustomRailSprite(rti, INVALID_TILE, RailSpriteType::Overlay) + offsets[track];
	} else {
		const auto &sprites = rti->base_sprites;
		switch (track) {
			case Track::X: image = sprites.single_x; break;
			case Track::Y: image = sprites.single_y; break;
			case Track::Upper: image = sprites.single_n; break;
			case Track::Lower: image = sprites.single_s; break;
			case Track::Left: image = sprites.single_w; break;
			case Track::Right: image = sprites.single_e; break;
			default: NOT_REACHED();
		}
	}
	DrawGroundSprite(image, pal);
}

/** Plain grey where a building stands; its shape is drawn over it. */
static void DrawBuildingPatch()
{
	DrawGroundSprite(SPR_FLAT_GRASS_TILE, PALETTE_UNDERGROUND_PATCH);
}

/** Flat ground with straight track of a surface tile along an axis. */
static void DrawFlatTrack(const TileInfo *ti, Axis axis, bool snow)
{
	const RailTypeInfo *rti = GetRailTypeInfo(GetRailType(ti->tile));
	const SpriteID ground = snow ? SPR_FLAT_SNOW_DESERT_TILE : SPR_FLAT_GRASS_TILE;
	if (rti->UsesOverlay()) {
		DrawGroundSprite(ground, PAL_NONE);
		DrawGroundSprite(GetCustomRailSprite(rti, ti->tile, RailSpriteType::Overlay) + (axis == Axis::X ? RailTrackOffset::X : RailTrackOffset::Y), PAL_NONE);
	} else {
		DrawGroundSprite(rti->base_sprites.track_y + (axis == Axis::X ? 1 : 0) + (snow ? rti->snow_offset : 0), PAL_NONE);
	}
}

/** Flat ground with the road and tram of a surface tile. */
static void DrawFlatRoad(const TileInfo *ti, RoadBits bits, Roadside roadside, bool snow)
{
	const RoadType road = GetRoadTypeRoad(ti->tile);
	const RoadType tram = GetRoadTypeTram(ti->tile);
	DrawRoadGroundSprites(ti, road == INVALID_ROADTYPE ? RoadBits{} : bits, tram == INVALID_ROADTYPE ? RoadBits{} : bits,
			road == INVALID_ROADTYPE ? nullptr : GetRoadTypeInfo(road), tram == INVALID_ROADTYPE ? nullptr : GetRoadTypeInfo(tram), roadside, snow);
}

/** The grey platforms of a rail station, taken from the game's plain platform layout. */
static void DrawFlatPlatforms(const TileInfo *ti)
{
	const RailTypeInfo *rti = GetRailTypeInfo(GetRailType(ti->tile));
	const DrawTileSprites *layout = GetStationTileLayout(StationType::Rail, GetRailStationAxis(ti->tile) == Axis::X ? 0 : 1);
	for (const DrawTileSeqStruct &part : layout->GetSequence()) {
		if (!part.IsParentSprite()) continue;
		DrawGroundSpriteAt((part.image.sprite & SPRITE_MASK) + rti->GetRailtypeSpriteOffset(), PALETTE_UNDERGROUND_DARK_GREY,
				part.origin.x, part.origin.y, part.origin.z);
	}
}

/** A station's ground: water, track with platforms or street. Its buildings are shapes. */
static void DrawFlatStation(const TileInfo *ti)
{
	const TileIndex tile = ti->tile;
	if (IsBuoy(tile) || IsOilRig(tile)) {
		DrawWaterClassGround(ti);
	} else if (IsDock(tile)) {
		/* The sloped half on land has the ground of the coast beside it. */
		if (IsTileFlat(tile)) {
			DrawWaterClassGround(ti);
		} else {
			DrawGroundSprite(SPR_FLAT_GRASS_TILE, PAL_NONE);
		}
	} else if (IsAirport(tile)) {
		DrawBuildingPatch();
	} else if (HasStationRail(tile)) {
		DrawFlatTrack(ti, GetRailStationAxis(tile), false);
		if (IsRailStation(tile)) DrawFlatPlatforms(ti);
	} else if (IsDriveThroughStopTile(tile)) {
		DrawFlatRoad(ti, AxisToRoadBits(GetDriveThroughStopAxis(tile)), Roadside::Paved, false);
	} else if (IsBayRoadStopTile(tile)) {
		DrawFlatRoad(ti, DiagDirToRoadBits(GetBayRoadStopDir(tile)), Roadside::Paved, false);
	} else {
		DrawGroundSprite(SPR_FLAT_GRASS_TILE, PAL_NONE);
	}
}

/** The end of a bridge or tunnel as flat track, road or water. */
static void DrawFlatTunnelBridgeEnd(const TileInfo *ti)
{
	const TileIndex tile = ti->tile;
	const Axis axis = DiagDirToAxis(GetTunnelBridgeDirection(tile));
	const bool snow = HasTunnelBridgeSnowOrDesert(tile);
	switch (GetTunnelBridgeTransportType(tile)) {
		case TransportType::Rail: DrawFlatTrack(ti, axis, snow); break;
		case TransportType::Road: DrawFlatRoad(ti, AxisToRoadBits(axis), Roadside::Grass, snow); break;
		default: DrawGroundSprite(SPR_FLAT_WATER_TILE, PAL_NONE); break; // an aqueduct
	}
}

/**
 * Draw the ground of one tile of the flat map. The viewport recolours what is drawn and drops everything that
 * stands on the ground, so most tiles are drawn by their own procedure.
 * @param ti The tile, flat at the height of the plane.
 */
void DrawFlatMapTile(TileInfo *ti)
{
	const TileIndex tile = ti->tile;
	const TileType type = tile == INVALID_TILE ? TileType::Void : GetTileType(tile);
	switch (type) {
		case TileType::House:
			DrawBuildingPatch();
			return;

		case TileType::Industry:
		case TileType::Object:
			/* Owned land is ground with a sign, not a building. */
			if (type == TileType::Object && IsObjectType(tile, OBJECT_OWNED_LAND)) break;
			/* What was built on a coast keeps its water class, but stands on land of its own. */
			if (IsTileOnWater(tile) && IsTileFlat(tile)) {
				DrawWaterClassGround(ti);
			} else {
				DrawBuildingPatch();
			}
			return;

		case TileType::Station:
			DrawFlatStation(ti);
			return;

		case TileType::TunnelBridge:
			DrawFlatTunnelBridgeEnd(ti);
			return;

		case TileType::RampMouth:
			/* The ramp seen from below covers it. */
			DrawGroundSprite(HasRampMouthSnowOrDesert(tile) ? SPR_FLAT_SNOW_DESERT_TILE : SPR_FLAT_GRASS_TILE, PAL_NONE);
			return;

		case TileType::Railway:
			if (!IsPlainRail(tile)) {
				DrawBuildingPatch();
				return;
			}
			if (GetRailGroundType(tile) != RailGroundType::HalfTileWater) break;
			/* The ground of a flooded coast is drawn from its slope, which a flat tile does not have. */
			DrawGroundSprite(SPR_FLAT_GRASS_TILE, PAL_NONE);
			for (Track track : GetTrackBits(tile)) DrawTrackPiece(GetRailTypeInfo(GetRailType(tile)), track);
			return;

		case TileType::Road:
			if (!IsRoadDepot(tile)) break;
			DrawBuildingPatch();
			return;

		case TileType::Water:
			if (!IsLock(tile)) break;
			DrawWaterClassGround(ti);
			return;

		default:
			break;
	}
	_tile_type_procs[type]->draw_tile_proc(ti);
}

/** Whether something that is seen as a shape stands on the tile: a building, a station, a depot or an object. */
static bool HasShape(TileIndex tile)
{
	switch (GetTileType(tile)) {
		case TileType::House:
		case TileType::Industry:
		case TileType::Station:
			return true;

		case TileType::Object:
			return !IsObjectType(tile, OBJECT_OWNED_LAND);

		case TileType::Railway:
			return !IsPlainRail(tile);

		case TileType::Road:
			return IsRoadDepot(tile);

		case TileType::Water:
			return IsShipDepot(tile);

		default:
			return false;
	}
}

/** The pavement under the default industries, which the sprite table has no name for. */
static constexpr SpriteID SPR_INDUSTRY_PAVEMENT = 2022;

/** Whether a picture is only ground, with nothing standing in it. */
bool IsPlainGround(SpriteID image)
{
	switch (image & SPRITE_MASK) {
		case SPR_CONCRETE_GROUND:
		case SPR_FLAT_BARE_LAND:
		case SPR_INDUSTRY_PAVEMENT:
		case SPR_FLAT_GRASS_TILE:
		case SPR_FLAT_SNOW_DESERT_TILE:
			return true;

		default:
			return false;
	}
}

/**
 * Whether the pictures of the default buildings of this tile may be its ground: industries have pits, yards and pens
 * with nothing standing above them, and the small airport's terminals and the small headquarters are drawn so.
 */
static bool BuildsInItsGround(TileIndex tile)
{
	if (IsTileType(tile, TileType::Industry)) return true;
	if (IsTileType(tile, TileType::Object)) return IsObjectType(tile, OBJECT_HQ);
	if (!IsTileType(tile, TileType::Station) || !IsAirport(tile)) return false;

	const StationGfx gfx = GetAirportGfx(tile);
	return gfx == APT_SMALL_BUILDING_1 || gfx == APT_SMALL_BUILDING_2 || gfx == APT_SMALL_BUILDING_3;
}

/**
 * Draw the shape of what stands on a tile, after its ground on the flat map. The viewport turns every picture
 * the tile's own procedure puts on the ground into glass and lines, so add-on buildings need nothing of their own.
 * @param ti The tile, flat at the height of the plane.
 */
void DrawShapeTile(const TileInfo *ti)
{
	if (ti->tile == INVALID_TILE || !HasShape(ti->tile)) return;

	/* What the player hides or makes transparent on the surface does not change the shapes. Wires are no
	 * part of a building, and the drawing code already leaves invisible ones out. */
	AutoRestoreBackup<TransparencyOptions> transparency(_transparency_opt, TransparencyOptions{TransparencyOption::Catenary});
	AutoRestoreBackup<TransparencyOptions> invisibility(_invisibility_opt, TransparencyOptions{TransparencyOption::Catenary});

	if (BuildsInItsGround(ti->tile)) SetViewportGroundMode(ViewportGroundMode::ShapesFromGround);
	TileInfo copy = *ti;
	_tile_type_procs[GetTileType(ti->tile)]->draw_tile_proc(&copy);
	SetViewportGroundMode(ViewportGroundMode::Shapes);
}

/** A line across an end of a ramp. It reaches into the next tile, whose track is drawn later, so it is no ground sprite. */
static void DrawRampBar(const TileInfo *ti, SpriteID image)
{
	static constexpr SpriteBounds bounds{{}, {TILE_SIZE, TILE_SIZE, 0}, {}};
	AddSortableSpriteToDraw(image, PAL_NONE, ti->x, ti->y, ti->z, bounds);
}

/** The lines of a ramp; the mouth's bar is yellow, the bar where the plane begins white. */
static void DrawRampMarks(const TileInfo *ti, const UndergroundPiece &piece)
{
	const DiagDirection up = ReverseDiagDir(piece.ramp_down);
	DrawGroundSprite(SPR_UNDERGROUND_SIDE_LINES + to_underlying(DiagDirToAxis(piece.ramp_down)), PAL_NONE);
	DrawGroundSprite(SPR_UNDERGROUND_RAMP_ARROW + to_underlying(up), PAL_NONE);
	/* Only the first tile of a ramp lies below its mouth: a ramp takes its whole run to itself. */
	if (IsRampMouthTile(ti->tile)) DrawRampBar(ti, SPR_UNDERGROUND_MOUTH_BAR + to_underlying(up));
	if (piece.ramp_top == 0) DrawRampBar(ti, SPR_UNDERGROUND_PLANE_BAR + to_underlying(piece.ramp_down));
}

/** The road type info of a part of a piece, \c nullptr if the piece lacks it. */
static const RoadTypeInfo *GetRoadPartInfo(const UndergroundPiece &piece, RoadTramType rtt)
{
	const UndergroundRoad &road = piece.road[to_underlying(rtt)];
	return road.bits.None() ? nullptr : GetRoadTypeInfo(road.type);
}

/**
 * Road and tramway on the plane or a ramp: a paved street, with the rails of a tram in it, or on the plane a tramway's
 * rails alone.
 * The tile above has no say, so add-on sprites are asked without one.
 */
static void DrawUndergroundRoad(const TileInfo *ti, const UndergroundPiece &piece)
{
	const RoadTypeInfo *road = GetRoadPartInfo(piece, RoadTramType::Road);
	const RoadTypeInfo *tram = GetRoadPartInfo(piece, RoadTramType::Tram);
	const RoadBits road_bits = piece.road[to_underlying(RoadTramType::Road)].bits;
	const RoadBits tram_bits = piece.road[to_underlying(RoadTramType::Tram)].bits;
	TileInfo below = *ti;
	below.tile = INVALID_TILE;

	if (road != nullptr) {
		DrawRoadGroundSprites(&below, road_bits, tram_bits, road, tram, Roadside::Paved, false);
	} else if (piece.kind == UndergroundKind::Ramp) {
		/* A tramway alone on a ramp runs in the plain street, so that the ramp shows. */
		DrawRoadGroundSprites(&below, tram_bits, tram_bits, GetRoadTypeInfo(ROADTYPE_ROAD), tram, Roadside::Paved, false);
	} else {
		DrawRoadOverlays(&below, PAL_NONE, nullptr, tram, 0, GetRoadSpriteOffset(SLOPE_FLAT, tram_bits));
	}
}

/** The wires of the road and tram types that have them, in the colour of each owner. */
static void DrawUndergroundRoadCatenary(const TileInfo *ti, const UndergroundPiece &piece)
{
	TileInfo below = *ti;
	below.tile = INVALID_TILE;
	for (RoadTramType rtt : ROADTRAMTYPES_ALL) {
		const UndergroundRoad &road = piece.road[to_underlying(rtt)];
		if (road.bits.Any() && HasRoadCatenaryDrawn(road.type)) DrawRoadCatenarySprites(&below, road.type, road.bits, road.owner);
	}
}

/** The signals of a piece, standing on the plane as the pictures of the track do, on a ramp too. */
static void DrawUndergroundSignals(const TileInfo *ti, const UndergroundRail &rail, const RailTypeInfo *rti)
{
	for (const SignalPlace &place : SIGNAL_PLACES) {
		/* The bit of this place alone. */
		const uint8_t bit = 1U << place.signalbit;
		if ((GetSignalBits(place.track, rail.signals) & bit) == 0) continue;
		DrawSignal(ti->tile, rti, place, static_cast<SignalType>(GB(rail.signal_types, to_underlying(place.track) * 3, 3)),
				rail.semaphores.Test(place.track) ? SignalVariant::Semaphore : SignalVariant::Electric,
				(GetSignalBits(place.track, rail.green) & bit) != 0 ? SignalState::Green : SignalState::Red, ti->z);
	}
}

/**
 * The platforms beside the track of a station underground: the game's plain ones, whatever stations the company
 * builds above. As those above, they follow the player's setting for seeing through station buildings.
 */
static void DrawUndergroundPlatforms(const TileInfo *ti, const UndergroundRail &rail, const RailTypeInfo *rti)
{
	const Axis axis = rail.tracks.Test(Track::X) ? Axis::X : Axis::Y;
	DrawRailTileSeq(ti, GetStationTileLayout(StationType::Rail, to_underlying(axis)), TransparencyOption::Buildings,
			rti->GetRailtypeSpriteOffset(), 0, GetCompanyPalette(rail.owner));
}

/**
 * Draw what is built underground at a tile.
 * @param ti The tile, flat at the height of the plane.
 */
void DrawUndergroundTile(const TileInfo *ti)
{
	const UndergroundPiece *piece = GetUndergroundPiece({MapLevel::Underground, ti->tile});
	if (piece == nullptr) return;

	/* A ramp has lines at its sides, an arrow that points up, and a bar at each end. */
	const bool ramp = piece->kind == UndergroundKind::Ramp;
	if (piece->rail.tracks.None()) {
		DrawUndergroundRoad(ti, *piece);
		if (ramp) DrawRampMarks(ti, *piece);
		DrawUndergroundRoadCatenary(ti, *piece);
		return;
	}

	/* A rail ramp has a floor of its own as well; the street of a road ramp is one. */
	if (ramp) DrawGroundSprite(SPR_CONCRETE_GROUND, PALETTE_TO_BARE_LAND);

	const RailTypeInfo *rti = GetRailTypeInfo(piece->rail.type);
	for (Track track : piece->rail.tracks) DrawTrackPiece(rti, track);
	/* Reserved track is marked as on the surface, by the player's setting. */
	if (_game_mode != GameMode::Menu && _settings_client.gui.show_track_reservation) {
		for (Track track : piece->rail.reservation) DrawTrackPiece(rti, track, PALETTE_CRASH);
	}
	if (ramp) DrawRampMarks(ti, *piece);
	if (HasRailCatenaryDrawn(piece->rail.type)) DrawUndergroundCatenary(ti, piece->rail.type, piece->rail.tracks);
	DrawUndergroundSignals(ti, piece->rail, rti);
	if (piece->kind == UndergroundKind::Platform) DrawUndergroundPlatforms(ti, piece->rail, rti);
}
