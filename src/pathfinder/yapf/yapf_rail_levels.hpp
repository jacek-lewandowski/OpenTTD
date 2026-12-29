/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file yapf_rail_levels.hpp The rail searches over both levels: a place is a level and a tile.
 *
 * The surface search keeps its source, so what it does with a tile is written here a second time, for a location.
 * What reads no tile is inherited from the surface classes. A change to the costs of yapf_costrail.hpp belongs here
 * too; a test holds the two to the same answers on surface track. Part of yapf_rail.cpp, which includes it.
 */

#ifndef YAPF_RAIL_LEVELS_HPP
#define YAPF_RAIL_LEVELS_HPP

#include "yapf_rail_levels.h"
#include "../../underground/rail_location.h"

/** Key of a node: the level beside what the surface keeps. */
struct CYapfRailLevelsKey : CYapfNodeKeyTrackDir {
	MapLevel level;

	inline int CalcHash() const
	{
		return this->CYapfNodeKeyTrackDir::CalcHash() ^ (to_underlying(this->level) << (32 - MAP_LEVEL_BITS));
	}

	inline bool operator==(const CYapfRailLevelsKey &other) const
	{
		return this->level == other.level && this->CYapfNodeKeyTrackDir::operator==(other);
	}

	void Dump(DumpTarget &dmp) const
	{
		dmp.WriteValue("level", to_underlying(this->level));
		this->CYapfNodeKeyTrackDir::Dump(dmp);
	}
};

/** Key of a cached segment: level, tile and trackdir in 32 bits, which underground_type.h asserts they fit. */
struct CYapfRailLevelsSegmentKey {
	static constexpr uint LEVEL_SHIFT = 32 - MAP_LEVEL_BITS;

	uint32_t value;

	inline CYapfRailLevelsSegmentKey(const CYapfRailLevelsKey &node_key) :
			value((static_cast<uint32_t>(to_underlying(node_key.level)) << LEVEL_SHIFT) | (node_key.tile.base() << 4) | to_underlying(node_key.td)) {}

	inline int32_t CalcHash() const
	{
		return this->value;
	}

	inline bool operator==(const CYapfRailLevelsSegmentKey &other) const
	{
		return this->value == other.value;
	}

	void Dump(DumpTarget &dmp) const
	{
		dmp.WriteValue("value", this->value);
	}
};

/** Cached segment cost of the search over both levels. */
struct CYapfRailLevelsSegment {
	typedef CYapfRailLevelsSegmentKey Key;

	CYapfRailLevelsSegmentKey key;
	TileIndex last_tile = INVALID_TILE;
	Trackdir last_td = Trackdir::Invalid;
	MapLevel last_level = MapLevel::Surface;
	MapLevel last_signal_level = MapLevel::Surface;
	int cost = -1;
	TileIndex last_signal_tile = INVALID_TILE;
	Trackdir last_signal_td = Trackdir::Invalid;
	EndSegmentReasons end_segment_reason{};
	CYapfRailLevelsSegment *hash_next = nullptr;

	inline CYapfRailLevelsSegment(const Key &key) : key(key) {}

	inline const Key &GetKey() const { return this->key; }
	inline CYapfRailLevelsSegment *GetHashNext() { return this->hash_next; }
	inline void SetHashNext(CYapfRailLevelsSegment *next) { this->hash_next = next; }

	void Dump(DumpTarget &dmp) const
	{
		dmp.WriteStructT("key", &this->key);
		dmp.WriteValue("last_level", to_underlying(this->last_level));
		dmp.WriteTile("last_tile", this->last_tile);
		dmp.WriteEnumT("last_td", this->last_td);
		dmp.WriteValue("cost", this->cost);
		dmp.WriteTile("last_signal_tile", this->last_signal_tile);
		dmp.WriteEnumT("last_signal_td", this->last_signal_td);
		dmp.WriteEnumT("end_segment_reason", this->end_segment_reason);
	}
};

/** CYapfRailNode with a location for a tile. */
struct CYapfRailLevelsNode : CYapfNodeT<CYapfRailLevelsKey, CYapfRailLevelsNode> {
	typedef CYapfNodeT<CYapfRailLevelsKey, CYapfRailLevelsNode> base;
	typedef CYapfRailLevelsSegment CachedData;

	CYapfRailLevelsSegment *segment;
	uint16_t num_signals_passed;
	union {
		uint32_t inherited_flags;
		struct {
			bool target_seen;
			bool choice_seen;
			bool last_signal_was_red;
		} flags_s;
	} flags_u;
	SignalType last_red_signal_type;
	SignalType last_signal_type;

	inline void Set(CYapfRailLevelsNode *parent, MapLocation location, Trackdir td, bool is_choice)
	{
		this->base::Set(parent, location.tile, td, is_choice);
		this->key.level = location.level;
		this->segment = nullptr;
		if (parent == nullptr) {
			this->num_signals_passed      = 0;
			this->flags_u.inherited_flags = 0;
			this->last_red_signal_type    = SignalType::Block;
			/* As CYapfRailNode: a path signal first, so that reservations are counted from a waiting place. */
			this->last_signal_type        = SignalType::Path;
		} else {
			this->num_signals_passed      = parent->num_signals_passed;
			this->flags_u.inherited_flags = parent->flags_u.inherited_flags;
			this->last_red_signal_type    = parent->last_red_signal_type;
			this->last_signal_type        = parent->last_signal_type;
		}
		this->flags_u.flags_s.choice_seen |= is_choice;
	}

	inline MapLocation GetLocation() const { return {this->key.level, this->key.tile}; }

	inline TileIndex GetLastTile() const
	{
		assert(this->segment != nullptr);
		return this->segment->last_tile;
	}

	inline MapLocation GetLastLocation() const
	{
		assert(this->segment != nullptr);
		return {this->segment->last_level, this->segment->last_tile};
	}

	inline Trackdir GetLastTrackdir() const
	{
		assert(this->segment != nullptr);
		return this->segment->last_td;
	}

	inline void SetLastLocationTrackdir(MapLocation location, Trackdir td)
	{
		assert(this->segment != nullptr);
		this->segment->last_level = location.level;
		this->segment->last_tile = location.tile;
		this->segment->last_td = td;
	}

	/** As CYapfRailNode::IterateTiles. */
	template <class Tbase, class Tfunc, class Tpf>
	bool IterateTiles(const Train *v, Tpf &yapf, Tbase &obj, bool (Tfunc::*func)(MapLocation, Trackdir)) const
	{
		typename Tbase::TrackFollower follower{v, yapf.GetCompatibleRailTypes()};
		MapLocation cur = this->GetLocation();
		Trackdir  cur_td = this->base::GetTrackdir();

		while (cur != this->GetLastLocation() || cur_td != this->GetLastTrackdir()) {
			if (!((obj.*func)(cur, cur_td))) return false;

			if (!follower.Follow(cur, cur_td)) break;
			cur = {follower.new_level, follower.new_tile};
			assert(follower.new_td_bits.Count() == 1);
			cur_td = FindFirstTrackdir(follower.new_td_bits);
		}

		return (obj.*func)(cur, cur_td);
	}

	void Dump(DumpTarget &dmp) const
	{
		this->base::Dump(dmp);
		dmp.WriteStructT("segment", this->segment);
		dmp.WriteValue("num_signals_passed", this->num_signals_passed);
		dmp.WriteValue("target_seen", this->flags_u.flags_s.target_seen ? "Yes" : "No");
		dmp.WriteValue("choice_seen", this->flags_u.flags_s.choice_seen ? "Yes" : "No");
		dmp.WriteValue("last_signal_was_red", this->flags_u.flags_s.last_signal_was_red ? "Yes" : "No");
		dmp.WriteEnumT("last_red_signal_type", this->last_red_signal_type);
	}
};

typedef NodeList<CYapfRailLevelsNode, 8, 10> CRailLevelsNodeList;

/** Add the children of a node, one for each trackdir the follower found. */
template <class Tpf, class Tnode, class Tfollower>
inline void AddLevelsNodes(Tpf &pf, Tnode *parent, const Tfollower &follower)
{
	const bool is_choice = follower.new_td_bits.Count() > 1;
	for (Trackdir td : follower.new_td_bits) {
		Tnode &n = pf.CreateNewNode();
		n.Set(parent, {follower.new_level, follower.new_tile}, td, is_choice);
		pf.AddNewNode(n, follower);
	}
}

/** CYapfOriginTileTwoWayT with locations. */
template <class Types>
class CYapfOriginLevelsT {
public:
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::NodeList::Item Node; ///< this will be our node type

protected:
	/** @copydoc CYapfBaseT::Yapf */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

public:
	/** @copydoc CYapfOriginTileTwoWayT::SetOrigin */
	void SetOrigin(MapLocation forward, Trackdir forward_td, MapLocation reverse = OnSurface(INVALID_TILE),
			Trackdir reverse_td = Trackdir::Invalid, int reverse_penalty = 0)
	{
		if (forward.tile != INVALID_TILE && forward_td != Trackdir::Invalid) {
			Node &node = Yapf().CreateNewNode();
			node.Set(nullptr, forward, forward_td, false);
			Yapf().AddStartupNode(node);
		}
		if (reverse.tile != INVALID_TILE && reverse_td != Trackdir::Invalid) {
			Node &node = Yapf().CreateNewNode();
			node.Set(nullptr, reverse, reverse_td, false);
			node.cost = reverse_penalty;
			Yapf().AddStartupNode(node);
		}
	}
};

/** CYapfCostRailT for locations. */
template <class Types>
class CYapfCostRailLevelsT : public CYapfCostRailT<Types> {
public:
	typedef CYapfCostRailT<Types> SurfaceCost;
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::TrackFollower TrackFollower;
	typedef typename Types::NodeList::Item Node; ///< this will be our node type
	typedef typename Node::CachedData CachedData;

protected:
	/** Basic information on one location of a segment. */
	struct Step {
		MapLocation at = OnSurface(INVALID_TILE);
		Trackdir td = Trackdir::Invalid;
		TileType tile_type = TileType::Void; ///< Of the surface; void underground, where no tile type says anything.
		RailType rail_type = INVALID_RAILTYPE;

		Step() {}

		Step(MapLocation at, Trackdir td) : at(at), td(td),
				tile_type(at.level == MapLevel::Surface ? GetTileType(at.tile) : TileType::Void), rail_type(GetRailTypeAt(at)) {}
	};

	static inline bool IsAbove(MapLocation at) { return at.level == MapLevel::Surface; }

public:
	inline int SlopeCost(MapLocation at, Trackdir td)
	{
		if (IsAbove(at)) return this->SurfaceCost::SlopeCost(at.tile, td);
		return IsRailUphill(at, td) ? this->Yapf().PfGetSettings().rail_slope_penalty : 0;
	}

	inline int SwitchCost(MapLocation at1, MapLocation at2, DiagDirection exitdir)
	{
		/* A junction is plain track on the surface and any piece underground. */
		auto tracks = [](MapLocation at) {
			if (IsAbove(at)) return IsPlainRailTile(at.tile) ? GetTrackBits(at.tile) : TrackBits{};
			return TrackdirBitsToTrackBits(GetRailTrackStatus(at).trackdirs);
		};
		bool t1 = (tracks(at1) & DiagdirReachesTracks(ReverseDiagDir(exitdir))).Count() > 1;
		bool t2 = (tracks(at2) & DiagdirReachesTracks(exitdir)).Count() > 1;
		return t1 && t2 ? this->Yapf().PfGetSettings().rail_doubleslip_penalty : 0;
	}

	inline int OneTileCost(MapLocation at, Trackdir trackdir)
	{
		if (IsAbove(at)) return this->SurfaceCost::OneTileCost(at.tile, trackdir);
		return IsDiagonalTrackdir(trackdir) ? YAPF_TILE_LENGTH : YAPF_TILE_CORNER_LENGTH;
	}

	/** CYapfCostRailT::IsAnyStationTileReserved for a platform of either level. */
	inline bool IsAnyPlatformTileReserved(MapLocation at, Trackdir trackdir, int distance)
	{
		const TileIndexDiff diff = TileOffsByDiagDir(TrackdirToExitdir(ReverseTrackdir(trackdir)));
		for (; distance >= 0; distance--, at.tile += diff) {
			if (HasPlatformReservationAt(at)) return true;
		}
		return false;
	}

	inline int ReservationCost(Node &n, MapLocation at, Trackdir trackdir, int skipped)
	{
		if (n.num_signals_passed >= this->sig_look_ahead_costs.size() / 2) return 0;
		if (!IsPbsSignal(n.last_signal_type)) return 0;

		if (IsRailStationPlatformAt(at) && this->IsAnyPlatformTileReserved(at, trackdir, skipped)) {
			return this->Yapf().PfGetSettings().rail_pbs_station_penalty * (skipped + 1);
		} else if (TrackOverlapsTracks(GetReservedTrackbits(at), TrackdirToTrack(trackdir))) {
			int cost = this->Yapf().PfGetSettings().rail_pbs_cross_penalty;
			if (!IsDiagonalTrackdir(trackdir)) cost = (cost * YAPF_TILE_CORNER_LENGTH) / YAPF_TILE_LENGTH;
			return cost * (skipped + 1);
		}
		return 0;
	}

	int SignalCost(Node &n, MapLocation at, Trackdir trackdir)
	{
		int cost = 0;
		/* if there is one-way signal in the opposite direction, then it is not our way */
		if (HasSignalsAt(at)) {
			bool has_signal_against = HasSignalOnTrackdirAt(at, ReverseTrackdir(trackdir));
			bool has_signal_along = HasSignalOnTrackdirAt(at, trackdir);
			if (has_signal_against && !has_signal_along && GetSignalTypeAt(at, TrackdirToTrack(trackdir)) != SignalType::Path) {
				/* one-way signal in opposite direction */
				n.segment->end_segment_reason.Set(EndSegmentReason::DeadEnd);
			} else {
				if (has_signal_along) {
					SignalState sig_state = GetSignalStateAt(at, trackdir);
					SignalType sig_type = GetSignalTypeAt(at, TrackdirToTrack(trackdir));

					n.last_signal_type = sig_type;

					int look_ahead_cost = (n.num_signals_passed < this->sig_look_ahead_costs.size()) ? this->sig_look_ahead_costs[n.num_signals_passed] : 0;
					if (sig_state != SignalState::Red) {
						n.flags_u.flags_s.last_signal_was_red = false;
						if (look_ahead_cost < 0) cost -= look_ahead_cost;
					} else {
						if (!IsPbsSignal(sig_type) && this->Yapf().TreatFirstRedTwoWaySignalAsEOL() && n.flags_u.flags_s.choice_seen && has_signal_against && n.num_signals_passed == 0) {
							this->Yapf().PruneIntermediateNodeBranch(&n);
							n.segment->end_segment_reason.Set(EndSegmentReason::DeadEnd);
							this->Yapf().stopped_on_first_two_way_signal = true;
							return -1;
						}
						n.last_red_signal_type = sig_type;
						n.flags_u.flags_s.last_signal_was_red = true;

						if (!IsPbsSignal(sig_type) && look_ahead_cost > 0) cost += look_ahead_cost;

						if (n.num_signals_passed == 0) {
							switch (sig_type) {
								case SignalType::Combo:
								case SignalType::Exit:   cost += this->Yapf().PfGetSettings().rail_firstred_exit_penalty; break;
								case SignalType::Block:
								case SignalType::Entry:  cost += this->Yapf().PfGetSettings().rail_firstred_penalty; break;
								default: break;
							}
						}
					}

					n.num_signals_passed++;
					n.segment->last_signal_level = at.level;
					n.segment->last_signal_tile = at.tile;
					n.segment->last_signal_td = trackdir;
				}

				if (has_signal_against && IsPbsSignal(GetSignalTypeAt(at, TrackdirToTrack(trackdir)))) {
					cost += n.num_signals_passed < this->Yapf().PfGetSettings().rail_look_ahead_max_signals ? this->Yapf().PfGetSettings().rail_pbs_signal_back_penalty : 0;
				}
			}
		}
		return cost;
	}

	/** @copydoc CYapfBaseT::PfCalcCostFunc The steps and their order are those of CYapfCostRailT::PfCalcCost. */
	inline bool PfCalcCost(Node &n, const TrackFollower *follower)
	{
		assert(!n.flags_u.flags_s.target_seen);
		assert(follower->new_tile == n.key.tile && follower->new_level == n.key.level);
		assert(follower->new_td_bits.Test(n.key.td));

		bool has_parent = (n.parent != nullptr);

		CachedData &segment = *n.segment;
		bool is_cached_segment = (segment.cost >= 0);

		int parent_cost = has_parent ? n.parent->cost : 0;
		int transition_cost = 0;
		int extra_cost = 0;
		int segment_entry_cost = 0;
		int segment_cost = 0;

		const Train *v = this->Yapf().GetVehicle();

		Step cur(n.GetLocation(), n.key.td);
		Step prev = !has_parent ? Step() : Step(n.parent->GetLastLocation(), n.parent->GetLastTrackdir());

		EndSegmentReasons end_segment_reason{};

		TrackFollower follower_local{v, this->Yapf().GetCompatibleRailTypes()};

		if (!has_parent) {
			assert(!is_cached_segment);
			goto no_entry_cost;
		}

		for (;;) {
			transition_cost = this->Yapf().CurveCost(prev.td, cur.td);
			transition_cost += this->Yapf().SwitchCost(prev.at, cur.at, TrackdirToExitdir(prev.td));

			if (segment_cost == 0) {
				segment_entry_cost = transition_cost;

				if (is_cached_segment) {
					segment_cost = segment.cost;
					end_segment_reason = segment.end_segment_reason;
					if (segment.last_signal_tile != INVALID_TILE) {
						const MapLocation signal{segment.last_signal_level, segment.last_signal_tile};
						assert(HasSignalOnTrackdirAt(signal, segment.last_signal_td));
						bool is_red = (GetSignalStateAt(signal, segment.last_signal_td) == SignalState::Red);
						n.flags_u.flags_s.last_signal_was_red = is_red;
						if (is_red) n.last_red_signal_type = GetSignalTypeAt(signal, TrackdirToTrack(segment.last_signal_td));
					}
					cur = Step(n.GetLastLocation(), n.GetLastTrackdir());
					break;
				}
			} else {
				segment_cost += transition_cost;
			}

no_entry_cost: // jump here at the beginning if the node has no parent (it is the first node)

			segment_cost += this->Yapf().OneTileCost(cur.at, cur.td);
			segment_cost += YAPF_TILE_LENGTH * follower->tiles_skipped;
			segment_cost += this->Yapf().SlopeCost(cur.at, cur.td);
			segment_cost += this->Yapf().SignalCost(n, cur.at, cur.td);
			segment_cost += this->Yapf().ReservationCost(n, cur.at, cur.td, follower->tiles_skipped);

			end_segment_reason = segment.end_segment_reason;

			if (cur.at == prev.at) {
				assert(IsRailDepot(cur.at.tile));
				segment_cost += this->Yapf().PfGetSettings().rail_depot_reverse_penalty;

			} else if (IsAbove(cur.at) && IsRailDepotTile(cur.at.tile)) {
				end_segment_reason.Set(EndSegmentReason::Depot);

			} else if (cur.tile_type == TileType::Station && IsRailWaypoint(cur.at.tile)) {
				if (v->current_order.IsType(OT_GOTO_WAYPOINT) &&
						GetStationIndex(cur.at.tile) == v->current_order.GetDestination() &&
						!Waypoint::Get(v->current_order.GetDestination().ToStationID())->IsSingleTile()) {
					/* As on the surface, an occupied waypoint counts like a red signal, and the follower is neither the
					 * one of the 90 degree rule nor one that masks reserved track. */
					CFollowTrackRailLevels ft(v);
					MapLocation t = cur.at;
					Trackdir td = cur.td;
					uint max_tiles = 20;
					while (ft.Follow(t, td)) {
						const MapLocation next{ft.new_level, ft.new_tile};
						assert(t != next);
						t = next;
						if (t == cur.at || --max_tiles == 0) {
							td = Trackdir::Invalid;
							break;
						}
						if (ft.new_td_bits.Count() > 1) {
							td = Trackdir::Invalid;
							break;
						}
						td = RemoveFirstTrackdir(ft.new_td_bits);
						if (IsSafeWaitingPosition(v, t, td, true, _settings_game.pf.forbid_90_deg)) break;
					}

					if (td == Trackdir::Invalid ||
							!IsSafeWaitingPosition(v, t, td, true, _settings_game.pf.forbid_90_deg) ||
							!IsWaitingPositionFree(v, t, td, _settings_game.pf.forbid_90_deg)) {
						extra_cost += this->Yapf().PfGetSettings().rail_lastred_penalty;
					}
				}
				end_segment_reason.Set(EndSegmentReason::Waypoint);

			} else if (follower->is_station) {
				uint platform_length = follower->tiles_skipped + 1;
				segment_cost += this->Yapf().PfGetSettings().rail_station_penalty * platform_length;
				end_segment_reason.Set(EndSegmentReason::Station);

			} else if (TrackFollower::DoTrackMasking() && HasSignalsAt(cur.at)) {
				if (HasSignalOnTrackdirAt(cur.at, cur.td) && !IsPbsSignal(GetSignalTypeAt(cur.at, TrackdirToTrack(cur.td)))) {
					end_segment_reason.Set(EndSegmentReason::SafeTile);
				}
			}

			if (n.num_signals_passed < this->sig_look_ahead_costs.size())
			{
				int min_speed = 0;
				int max_speed = follower->GetSpeedLimit(&min_speed);
				int max_veh_speed = std::min<int>(v->GetDisplayMaxSpeed(), v->current_order.GetMaxSpeed());
				if (max_speed < max_veh_speed) {
					extra_cost += YAPF_TILE_LENGTH * (max_veh_speed - max_speed) * (4 + follower->tiles_skipped) / max_veh_speed;
				}
				if (min_speed > max_veh_speed) {
					extra_cost += YAPF_TILE_LENGTH * (min_speed - max_veh_speed);
				}
			}

			if (this->max_cost > 0 && (parent_cost + segment_entry_cost + segment_cost) > this->max_cost) {
				end_segment_reason.Set(EndSegmentReason::PathTooLong);
			}

			follower = &follower_local;
			follower_local.Init(v, this->Yapf().GetCompatibleRailTypes());

			if (!follower_local.Follow(cur.at, cur.td)) {
				assert(follower_local.err != TrackFollower::ErrorCode::None);
				if (follower_local.err == TrackFollower::ErrorCode::RailRoadType) {
					end_segment_reason.Set(EndSegmentReason::RailType);
				} else {
					end_segment_reason.Set(EndSegmentReason::DeadEnd);
				}

				if (TrackFollower::DoTrackMasking() && !HasOnewaySignalBlockingTrackdirAt(cur.at, cur.td)) {
					end_segment_reason.Set(EndSegmentReason::SafeTile);
				}
				break;
			}

			if (follower_local.new_td_bits.Count() > 1) {
				end_segment_reason.Set(EndSegmentReason::ChoiceFollows);
				break;
			}

			Step next({follower_local.new_level, follower_local.new_tile}, follower_local.new_td_bits.GetNthSetBit(0).value());

			if (TrackFollower::DoTrackMasking() && HasSignalsAt(next.at)) {
				if (HasSignalOnTrackdirAt(next.at, next.td) && IsPbsSignal(GetSignalTypeAt(next.at, TrackdirToTrack(next.td)))) {
					end_segment_reason.Set(EndSegmentReason::SafeTile);
				} else if (HasSignalOnTrackdirAt(next.at, ReverseTrackdir(next.td)) && GetSignalTypeAt(next.at, TrackdirToTrack(next.td)) == SignalType::PathOneWay) {
					end_segment_reason.Set({EndSegmentReason::SafeTile, EndSegmentReason::DeadEnd});
					extra_cost += this->Yapf().PfGetSettings().rail_lastred_exit_penalty;
				}
			}

			if (next.rail_type != cur.rail_type) {
				end_segment_reason.Set(EndSegmentReason::RailType);
				break;
			}

			if (next.at == n.GetLocation() && next.td == n.key.td) {
				end_segment_reason.Set(EndSegmentReason::InfiniteLoop);
				break;
			}

			if (segment_cost > SurfaceCost::MAX_SEGMENT_COST) {
				if (follower->new_level == MapLevel::Surface ? IsTileType(follower->new_tile, TileType::Railway) : !follower->is_station) {
					end_segment_reason.Set(EndSegmentReason::SegmentTooLong);
					break;
				}
			}

			if (end_segment_reason.Any()) break;

			prev = cur;
			cur = next;
		} // for (;;)

		if (end_segment_reason.Test(EndSegmentReason::PathTooLong)) return false;

		bool target_seen = false;
		if (end_segment_reason.Any(ESRF_POSSIBLE_TARGET)) {
			if (this->Yapf().PfDetectDestination(cur.at, cur.td)) target_seen = true;
		}

		if (!is_cached_segment) {
			segment.cost = segment_cost;
			segment.end_segment_reason = end_segment_reason & ESRF_CACHED_MASK;
			n.SetLastLocationTrackdir(cur.at, cur.td);
		}

		if (!target_seen && end_segment_reason.Any(ESRF_ABORT_PF_MASK)) return false;

		if (target_seen) {
			n.flags_u.flags_s.target_seen = true;
			if (n.flags_u.flags_s.last_signal_was_red) {
				if (n.last_red_signal_type == SignalType::Exit) {
					extra_cost += this->Yapf().PfGetSettings().rail_lastred_exit_penalty;
				} else if (!IsPbsSignal(n.last_red_signal_type)) {
					extra_cost += this->Yapf().PfGetSettings().rail_lastred_penalty;
				}
			}

			if (end_segment_reason.Test(EndSegmentReason::Station)) {
				const uint platform_length = GetRailPlatformLength(n.GetLastLocation(), ReverseDiagDir(TrackdirToExitdir(n.GetLastTrackdir())));
				extra_cost -= this->Yapf().PfGetSettings().rail_station_penalty * platform_length;
				extra_cost += this->PlatformLengthPenalty(platform_length);
			}
		}

		n.cost = parent_cost + segment_entry_cost + segment_cost + extra_cost;

		return true;
	}

	inline void ConnectNodeToCachedData(Node &n, CachedData &ci)
	{
		n.segment = &ci;
		if (n.segment->cost < 0) n.SetLastLocationTrackdir(n.GetLocation(), n.key.td);
	}
};

/** The destination of an order: a station may have platforms on either level, a waypoint and a depot are on the surface. */
template <class Types>
class CYapfDestinationTileOrStationLevelsT : public CYapfDestinationTileOrStationRailT<Types> {
public:
	typedef CYapfDestinationTileOrStationRailT<Types> Surface;
	typedef typename Types::NodeList::Item Node; ///< this will be our node type

private:
	/** For a station with platforms underground the box around its parts on both levels, else empty. */
	TileArea box{};

public:
	/** @copydoc CYapfDestinationTileOrStationRailT::SetDestination */
	void SetDestination(const Train *v)
	{
		this->Surface::SetDestination(v);

		this->box = {};
		if (!v->current_order.IsType(OT_GOTO_STATION)) return;
		const Station *st = Station::Get(v->current_order.GetDestination().ToStationID());
		if (st->underground_platforms.IsEmpty()) return;
		this->box = st->underground_platforms;
		if (st->train_station.IsEmpty()) return;
		this->box.Add(st->train_station.tile);
		this->box.Add(TileAddXY(st->train_station.tile, st->train_station.w - 1, st->train_station.h - 1));
	}

	/** @copydoc CYapfBaseT::PfDetectDestinationFunc */
	inline bool PfDetectDestination(Node &n)
	{
		return this->PfDetectDestination(n.GetLastLocation(), n.GetLastTrackdir());
	}

	inline bool PfDetectDestination(MapLocation at, Trackdir td)
	{
		if (at.level == MapLevel::Surface) return this->Surface::PfDetectDestination(at.tile, td);
		/* A platform underground has one track, so the trackdir that led onto it needs no asking. */
		return this->dest_station_id != StationID::Invalid() && GetRailStationAt(at) == this->dest_station_id;
	}

	/** @copydoc CYapfBaseT::PfCalcEstimateFunc */
	inline bool PfCalcEstimate(Node &n)
	{
		if (this->PfDetectDestination(n)) {
			n.estimate = n.cost;
			return true;
		}

		/* Platforms of two levels may lie far apart, so each node aims at the tile of the box nearest to it, which
		 * keeps the estimate no longer than the way. No ramp shortens the way over the map, so the distance on it
		 * stays a lower bound below as well. */
		TileIndex aim = this->dest_tile;
		if (!this->box.IsEmpty()) {
			const uint x = TileX(this->box.tile);
			const uint y = TileY(this->box.tile);
			aim = TileXY(Clamp<uint>(TileX(n.GetLastTile()), x, x + this->box.w - 1), Clamp<uint>(TileY(n.GetLastTile()), y, y + this->box.h - 1));
		}
		n.estimate = n.cost + OctileDistanceCost(n.GetLastTile(), n.GetLastTrackdir(), aim);
		assert(n.estimate >= n.parent->estimate);
		return true;
	}
};

/** Any depot; all stand on the surface. */
template <class Types>
class CYapfDestinationAnyDepotLevelsT : public CYapfDestinationAnyDepotRailT<Types> {
public:
	typedef typename Types::NodeList::Item Node; ///< this will be our node type

	/** @copydoc CYapfBaseT::PfDetectDestinationFunc */
	inline bool PfDetectDestination(Node &n)
	{
		return this->PfDetectDestination(n.GetLastLocation(), n.GetLastTrackdir());
	}

	inline bool PfDetectDestination(MapLocation at, Trackdir)
	{
		return at.level == MapLevel::Surface && IsRailDepotTile(at.tile);
	}
};

/** CYapfReserveTrack for locations. */
template <class Types>
class CYapfReserveTrackLevelsT {
public:
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::TrackFollower TrackFollower;
	typedef typename Types::NodeList::Item Node; ///< this will be our node type

protected:
	/** @copydoc CYapfBaseT::Yapf */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

private:
	MapLocation res_dest = OnSurface(INVALID_TILE); ///< The reservation target
	Trackdir res_dest_td = Trackdir::Invalid; ///< The reservation target trackdir
	Node *res_dest_node = nullptr; ///< The reservation target node
	MapLocation res_fail = OnSurface(INVALID_TILE); ///< Where the reservation failed
	Trackdir res_fail_td = Trackdir::Invalid; ///< The trackdir where the reservation failed
	MapLocation origin = OnSurface(INVALID_TILE); ///< Where our reservation will originate from

	std::vector<std::pair<MapLocation, Trackdir>> signals_set_to_red; ///< List of signals turned red during a path reservation.

	bool FindSafePositionProc(MapLocation at, Trackdir td)
	{
		if (IsSafeWaitingPosition(Yapf().GetVehicle(), at, td, true, !TrackFollower::Allow90degTurns())) {
			this->res_dest = at;
			this->res_dest_td = td;
			return false;   // Stop iterating segment
		}
		return true;
	}

	/**
	 * Reserve a railway platform. The location contains the failed one on abort.
	 * @param at The start location.
	 * @param dir The direction to reserve further tiles in.
	 * @return \c true iff reservation succeeded.
	 */
	bool ReserveRailStationPlatform(MapLocation &at, DiagDirection dir)
	{
		const MapLocation start = at;
		TileIndexDiff diff = TileOffsByDiagDir(dir);

		do {
			if (HasPlatformReservationAt(at)) return false;
			SetPlatformReservationAt(at, true);
			MarkTileDirtyByTile(at.tile);
			at.tile = TileAdd(at.tile, diff);
		} while (IsCompatiblePlatformAt(at, start) && at != this->origin);

		/* Add-on stations have their pictures on the surface alone, and the triggers read the surface tile. */
		if (start.level == MapLevel::Surface) {
			auto *st = Station::GetByTile(start.tile);
			TriggerStationRandomisation(st, start.tile, StationRandomTrigger::PathReservation);
			TriggerStationAnimation(st, start.tile, StationAnimationTrigger::PathReservation);
		}

		return true;
	}

	/**
	 * Reserve a single track/platform.
	 * @param at The start location.
	 * @param td The track direction that is to be reserved.
	 * @return \c true iff reservation succeeded.
	 */
	bool ReserveSingleTrack(MapLocation at, Trackdir td)
	{
		Trackdir rev_td = ReverseTrackdir(td);
		if (IsRailStationPlatformAt(at)) {
			if (!ReserveRailStationPlatform(at, TrackdirToExitdir(rev_td))) {
				/* Platform could not be reserved, undo. */
				this->res_fail = at;
				this->res_fail_td = td;
			}
		} else {
			if (!TryReserveRailTrack(at, TrackdirToTrack(td))) {
				/* Tile couldn't be reserved, undo. */
				this->res_fail = at;
				this->res_fail_td = td;
				return false;
			}

			/* Green path signal opposing the path? Turn to red. */
			if (HasPbsSignalOnTrackdirAt(at, rev_td) && GetSignalStateAt(at, rev_td) == SignalState::Green) {
				this->signals_set_to_red.emplace_back(at, rev_td);
				SetSignalStateAt(at, rev_td, SignalState::Red);
				MarkTileDirtyByTile(at.tile);
			}

			if (at.level == MapLevel::Surface && IsRailWaypointTile(at.tile)) {
				auto *st = BaseStation::GetByTile(at.tile);
				TriggerStationRandomisation(st, at.tile, StationRandomTrigger::PathReservation);
				TriggerStationAnimation(st, at.tile, StationAnimationTrigger::PathReservation);
			}
		}

		return at != this->res_dest || td != this->res_dest_td;
	}

	/**
	 * Unreserve a single track/platform. Stops when the previous failure is reached.
	 * @param at The start location.
	 * @param td The track direction that is to be unreserved.
	 * @return \c true iff the unreservation succeeded.
	 */
	bool UnreserveSingleTrack(MapLocation at, Trackdir td)
	{
		if (IsRailStationPlatformAt(at)) {
			const MapLocation start = at;
			TileIndexDiff diff = TileOffsByDiagDir(TrackdirToExitdir(ReverseTrackdir(td)));
			while ((at != this->res_fail || td != this->res_fail_td) && IsCompatiblePlatformAt(at, start)) {
				SetPlatformReservationAt(at, false);
				at.tile = TileAdd(at.tile, diff);
			}
		} else if (at != this->res_fail || td != this->res_fail_td) {
			UnreserveRailTrack(at, TrackdirToTrack(td));
		}
		return (at != this->res_dest || td != this->res_dest_td) && (at != this->res_fail || td != this->res_fail_td);
	}

public:
	/** @copydoc CYapfReserveTrack::SetReservationTarget */
	inline void SetReservationTarget(Node *node, MapLocation at, Trackdir td)
	{
		this->res_dest_node = node;
		this->res_dest = at;
		this->res_dest_td = td;
	}

	/** @copydoc CYapfReserveTrack::FindSafePositionOnNode */
	inline void FindSafePositionOnNode(Node *node)
	{
		assert(node->parent != nullptr);

		/* We will never pass more than two signals, no need to check for a safe tile. */
		if (node->parent->num_signals_passed >= 2) return;

		if (!node->IterateTiles(Yapf().GetVehicle(), Yapf(), *this, &CYapfReserveTrackLevelsT<Types>::FindSafePositionProc)) {
			this->res_dest_node = node;
		}
	}

	/** @copydoc CYapfReserveTrack::TryReservePath */
	bool TryReservePath(PBSTileInfo *target, MapLocation from)
	{
		this->res_fail = OnSurface(INVALID_TILE);
		this->origin = from;

		if (target != nullptr) {
			target->tile = this->res_dest.tile;
			target->level = this->res_dest.level;
			target->trackdir = this->res_dest_td;
			target->okay = false;
		}

		/* Don't bother if the target is reserved. */
		if (!IsWaitingPositionFree(Yapf().GetVehicle(), this->res_dest, this->res_dest_td)) return false;

		this->signals_set_to_red.clear();
		for (Node *node = this->res_dest_node; node->parent != nullptr; node = node->parent) {
			node->IterateTiles(Yapf().GetVehicle(), Yapf(), *this, &CYapfReserveTrackLevelsT<Types>::ReserveSingleTrack);
			if (this->res_fail.tile != INVALID_TILE) {
				/* Reservation failed, undo. */
				Node *fail_node = this->res_dest_node;
				const MapLocation stop = this->res_fail;
				do {
					/* If this is the node that failed, stop at the failed tile. */
					this->res_fail = fail_node == node ? stop : OnSurface(INVALID_TILE);
					fail_node->IterateTiles(Yapf().GetVehicle(), Yapf(), *this, &CYapfReserveTrackLevelsT<Types>::UnreserveSingleTrack);
				} while (fail_node != node && (fail_node = fail_node->parent) != nullptr);

				/* Re-instate green path signals we turned to red. */
				for (auto [at, td] : this->signals_set_to_red) {
					SetSignalStateAt(at, td, SignalState::Green);
				}

				return false;
			}
		}

		if (target != nullptr) target->okay = true;

		if (Yapf().CanUseGlobalCache(*this->res_dest_node)) {
			YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
		}

		return true;
	}
};

template <class Types>
class CYapfFollowRailLevelsT : public CYapfReserveTrackLevelsT<Types> {
public:
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::TrackFollower TrackFollower;
	typedef typename Types::NodeList::Item Node; ///< this will be our node type

protected:
	/** @copydoc CYapfBaseT::Yapf */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

public:
	/** @copydoc CYapfBaseT::PfFollowNodeFunc */
	inline void PfFollowNode(Node &old_node)
	{
		TrackFollower follower{Yapf().GetVehicle()};
		if (follower.Follow(old_node.GetLastLocation(), old_node.GetLastTrackdir())) AddLevelsNodes(Yapf(), &old_node, follower);
	}

	/** @copydoc CYapfBaseT::TransportTypeCharFunc */
	inline char TransportTypeChar() const
	{
		return 'u';
	}

	/** As CYapfFollowRailT::ChooseRailTrack. */
	inline Trackdir ChooseRailTrack(const Train *v, bool &path_found, bool reserve_track, PBSTileInfo *target, TileIndex *dest)
	{
		if (target != nullptr) target->tile = INVALID_TILE;
		if (dest != nullptr) *dest = INVALID_TILE;

		PBSTileInfo origin = FollowTrainReservation(v);
		Yapf().SetOrigin(origin.GetLocation(), origin.trackdir);
		Yapf().SetTreatFirstRedTwoWaySignalAsEOL(true);
		Yapf().SetDestination(v);

		path_found = Yapf().FindPath(v);

		Trackdir next_trackdir = Trackdir::Invalid;
		Node *node = Yapf().GetBestNode();
		if (node != nullptr) {
			this->SetReservationTarget(node, node->GetLastLocation(), node->GetLastTrackdir());

			Node *prev = nullptr;
			while (node->parent != nullptr) {
				prev = node;
				node = node->parent;

				this->FindSafePositionOnNode(prev);
			}
			if (prev == nullptr) return Trackdir::Invalid;
			next_trackdir = prev->GetTrackdir();

			if (reserve_track && path_found) {
				/* The caller takes this tile for a depot it may send the train to, and depots stand on the surface. */
				const MapLocation last = Yapf().GetBestNode()->GetLastLocation();
				if (dest != nullptr && last.level == MapLevel::Surface) *dest = last.tile;
				this->TryReservePath(target, node->GetLastLocation());
			}
		}

		path_found |= Yapf().stopped_on_first_two_way_signal;
		return next_trackdir;
	}

	/** As CYapfFollowRailT::CheckReverseTrain. */
	inline bool CheckReverseTrain(const Train *v, MapLocation t1, Trackdir td1, MapLocation t2, Trackdir td2, int reverse_penalty)
	{
		Yapf().SetOrigin(t1, td1, t2, td2, reverse_penalty);
		Yapf().SetTreatFirstRedTwoWaySignalAsEOL(false);
		Yapf().SetDestination(v);

		if (!Yapf().FindPath(v)) return false;

		Node *node = Yapf().GetBestNode();
		while (node->parent != nullptr) node = node->parent;
		return node->cost != 0;
	}
};

template <class Types>
class CYapfFollowAnyDepotRailLevelsT {
public:
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::TrackFollower TrackFollower;
	typedef typename Types::NodeList::Item Node; ///< this will be our node type

protected:
	/** @copydoc CYapfBaseT::Yapf */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

public:
	/** @copydoc CYapfBaseT::PfFollowNodeFunc */
	inline void PfFollowNode(Node &old_node)
	{
		TrackFollower follower{Yapf().GetVehicle()};
		if (follower.Follow(old_node.GetLastLocation(), old_node.GetLastTrackdir())) AddLevelsNodes(Yapf(), &old_node, follower);
	}

	/** @copydoc CYapfBaseT::TransportTypeCharFunc */
	inline char TransportTypeChar() const
	{
		return 'u';
	}

	/** As CYapfFollowAnyDepotRailT::FindNearestDepotTwoWay. */
	inline FindDepotData FindNearestDepotTwoWay(const Train *v, MapLocation t1, Trackdir td1, MapLocation t2, Trackdir td2, int max_penalty, int reverse_penalty)
	{
		Yapf().SetOrigin(t1, td1, t2, td2, reverse_penalty);
		Yapf().SetTreatFirstRedTwoWaySignalAsEOL(true);
		Yapf().SetDestination(v);
		Yapf().SetMaxCost(max_penalty);

		if (!Yapf().FindPath(v)) return FindDepotData();

		Node *n = Yapf().GetBestNode();
		Node *node = n;
		while (node->parent != nullptr) node = node->parent;
		return FindDepotData(n->GetLastTile(), n->cost, node->cost != 0);
	}
};

template <class Types>
class CYapfFollowAnySafeTileRailLevelsT : public CYapfReserveTrackLevelsT<Types> {
public:
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::TrackFollower TrackFollower;
	typedef typename Types::NodeList::Item Node; ///< this will be our node type

protected:
	/** @copydoc CYapfBaseT::Yapf */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

public:
	/** @copydoc CYapfBaseT::PfFollowNodeFunc */
	inline void PfFollowNode(Node &old_node)
	{
		TrackFollower follower{Yapf().GetVehicle(), Yapf().GetCompatibleRailTypes()};
		if (follower.Follow(old_node.GetLastLocation(), old_node.GetLastTrackdir()) && follower.MaskReservedTracks()) {
			AddLevelsNodes(Yapf(), &old_node, follower);
		}
	}

	/** @copydoc CYapfBaseT::TransportTypeCharFunc */
	inline char TransportTypeChar() const
	{
		return 'u';
	}

	/** As CYapfFollowAnySafeTileRailT::FindNearestSafeTile. */
	bool FindNearestSafeTile(const Train *v, MapLocation from, Trackdir td, bool override_railtype, bool dont_reserve)
	{
		Yapf().SetOrigin(from, td);
		Yapf().SetTreatFirstRedTwoWaySignalAsEOL(true);
		Yapf().SetDestination(v, override_railtype);

		if (!Yapf().FindPath(v)) return false;

		Node *node = Yapf().GetBestNode();
		this->SetReservationTarget(node, node->GetLastLocation(), node->GetLastTrackdir());

		Node *prev = nullptr;
		while (node->parent != nullptr) {
			prev = node;
			node = node->parent;

			this->FindSafePositionOnNode(prev);
		}

		return dont_reserve || this->TryReservePath(nullptr, node->GetLastLocation());
	}
};

/** Any free place to wait, on either level. */
template <class Types>
class CYapfDestinationAnySafeTileLevelsT : public CYapfDestinationRailBase {
public:
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::NodeList::Item Node; ///< this will be our node type
	typedef typename Types::TrackFollower TrackFollower;

	/** @copydoc CYapfBaseT::Yapf */
	Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

	/** @copydoc CYapfBaseT::PfDetectDestinationFunc */
	inline bool PfDetectDestination(Node &n)
	{
		return this->PfDetectDestination(n.GetLastLocation(), n.GetLastTrackdir());
	}

	inline bool PfDetectDestination(MapLocation at, Trackdir td)
	{
		return IsSafeWaitingPosition(Yapf().GetVehicle(), at, td, true, !TrackFollower::Allow90degTurns()) &&
				IsWaitingPositionFree(Yapf().GetVehicle(), at, td, !TrackFollower::Allow90degTurns());
	}

	/** @copydoc CYapfBaseT::PfCalcEstimateFunc */
	inline bool PfCalcEstimate(Node &n)
	{
		n.estimate = n.cost;
		return true;
	}
};

template <class Tpf_, class Ttrack_follower, template <class Types> class TdestinationT, template <class Types> class TfollowT>
struct CYapfRailLevels_TypesT {
	typedef CYapfRailLevels_TypesT<Tpf_, Ttrack_follower, TdestinationT, TfollowT> Types;

	typedef Tpf_                                Tpf;
	typedef Ttrack_follower                     TrackFollower;
	typedef CRailLevelsNodeList                 NodeList;
	typedef Train                               VehicleType;
	typedef CYapfBaseT<Types>                   PfBase;
	typedef TfollowT<Types>                     PfFollow;
	typedef CYapfOriginLevelsT<Types>           PfOrigin;
	typedef TdestinationT<Types>                PfDestination;
	typedef CYapfSegmentCostCacheGlobalT<Types> PfCache;
	typedef CYapfCostRailLevelsT<Types>         PfCost;
};

struct CYapfRailLevels     : CYapfRailBase<CYapfRailLevels_TypesT<CYapfRailLevels    , CFollowTrackRailLevels    , CYapfDestinationTileOrStationLevelsT, CYapfFollowRailLevelsT>> {};
struct CYapfRailLevelsNo90 : CYapfRailBase<CYapfRailLevels_TypesT<CYapfRailLevelsNo90, CFollowTrackRailLevelsNo90, CYapfDestinationTileOrStationLevelsT, CYapfFollowRailLevelsT>> {};

struct CYapfAnyDepotRailLevels     : CYapfRailBase<CYapfRailLevels_TypesT<CYapfAnyDepotRailLevels    , CFollowTrackRailLevels    , CYapfDestinationAnyDepotLevelsT, CYapfFollowAnyDepotRailLevelsT>> {};
struct CYapfAnyDepotRailLevelsNo90 : CYapfRailBase<CYapfRailLevels_TypesT<CYapfAnyDepotRailLevelsNo90, CFollowTrackRailLevelsNo90, CYapfDestinationAnyDepotLevelsT, CYapfFollowAnyDepotRailLevelsT>> {};

struct CYapfAnySafeTileRailLevels     : CYapfRailBase<CYapfRailLevels_TypesT<CYapfAnySafeTileRailLevels    , CFollowTrackFreeRailLevels    , CYapfDestinationAnySafeTileLevelsT, CYapfFollowAnySafeTileRailLevelsT>> {};
struct CYapfAnySafeTileRailLevelsNo90 : CYapfRailBase<CYapfRailLevels_TypesT<CYapfAnySafeTileRailLevelsNo90, CFollowTrackFreeRailLevelsNo90, CYapfDestinationAnySafeTileLevelsT, CYapfFollowAnySafeTileRailLevelsT>> {};

/**
 * Run a search, and where the game is set to report desyncs, run it without the segment cache too and compare.
 * @param what The name of the search in the report.
 * @param cached Whether the first run may use the cache.
 * @param run The search; told whether it is the one run that may change the game, the last one.
 */
template <class Tpf, class Trun>
static auto RunLevelsSearch(std::string_view what, bool cached, Trun run)
{
	Tpf pf1;
	if (!cached) pf1.DisableCache(true);
	const bool compare = IsVisibleSeverity(Facility::Desync, Severity::Warning);
	auto result1 = run(pf1, !compare);

	if (compare) {
		Tpf pf2;
		pf2.DisableCache(true);
		auto result2 = run(pf2, true);
		if (result1 != result2) {
			Debug(Facility::Desync, Severity::Warning, "warning: {} cache mismatch over both levels", what);
			DumpState(pf1, pf2);
		}
	}

	return result1;
}

Trackdir YapfLevelsChooseRailTrack(const Train *v, bool &path_found, bool reserve_track, PBSTileInfo *target, TileIndex *dest)
{
	auto run = [&](auto &pf, bool act) {
		bool found = false;
		Trackdir td = pf.ChooseRailTrack(v, found, reserve_track && act, act ? target : nullptr, act ? dest : nullptr);
		return std::pair{td, found};
	};
	const auto [td, found] = _settings_game.pf.forbid_90_deg
			? RunLevelsSearch<CYapfRailLevelsNo90>("ChooseRailTrack", true, run)
			: RunLevelsSearch<CYapfRailLevels>("ChooseRailTrack", true, run);
	path_found = found;
	return td;
}

bool YapfLevelsCheckReverse(const Train *v, MapLocation forward, Trackdir forward_td, MapLocation reverse, Trackdir reverse_td, int reverse_penalty)
{
	auto run = [&](auto &pf, bool) { return pf.CheckReverseTrain(v, forward, forward_td, reverse, reverse_td, reverse_penalty); };
	return _settings_game.pf.forbid_90_deg
			? RunLevelsSearch<CYapfRailLevelsNo90>("CheckReverseTrain", true, run)
			: RunLevelsSearch<CYapfRailLevels>("CheckReverseTrain", true, run);
}

FindDepotData YapfLevelsFindNearestDepot(const Train *v, MapLocation forward, Trackdir forward_td, MapLocation reverse, Trackdir reverse_td, int max_penalty, int reverse_penalty)
{
	auto run = [&](auto &pf, bool) {
		const FindDepotData data = pf.FindNearestDepotTwoWay(v, forward, forward_td, reverse, reverse_td, max_penalty, reverse_penalty);
		return std::tuple{data.tile, data.best_length, data.reverse};
	};
	/* As on the surface: a search for a depot within a distance does not use the cache. */
	const auto [tile, length, turned] = _settings_game.pf.forbid_90_deg
			? RunLevelsSearch<CYapfAnyDepotRailLevelsNo90>("FindNearestDepot", max_penalty == 0, run)
			: RunLevelsSearch<CYapfAnyDepotRailLevels>("FindNearestDepot", max_penalty == 0, run);
	return FindDepotData(tile, length, turned);
}

bool YapfLevelsFindNearestSafeTile(const Train *v, MapLocation location, Trackdir td, bool override_railtype)
{
	/* Not through RunLevelsSearch: the run that reserves can fail where the one that only looks does not. */
	auto run = [&]<class Tpf>() {
		Tpf pf1;
		if (!IsVisibleSeverity(Facility::Desync, Severity::Warning)) return pf1.FindNearestSafeTile(v, location, td, override_railtype, false);

		const bool looked = pf1.FindNearestSafeTile(v, location, td, override_railtype, true);
		Tpf pf2;
		pf2.DisableCache(true);
		const bool reserved = pf2.FindNearestSafeTile(v, location, td, override_railtype, false);
		if (looked != reserved) {
			Debug(Facility::Desync, Severity::Warning, "warning: FindSafeTile cache mismatch over both levels: {} vs {}", looked ? "T" : "F", reserved ? "T" : "F");
			DumpState(pf1, pf2);
		}
		return reserved;
	};
	return _settings_game.pf.forbid_90_deg ? run.template operator()<CYapfAnySafeTileRailLevelsNo90>() : run.template operator()<CYapfAnySafeTileRailLevels>();
}

#endif /* YAPF_RAIL_LEVELS_HPP */
