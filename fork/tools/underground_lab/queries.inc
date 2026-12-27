/*
 * Lab code for measurements, never part of the game: fork/tools/underground_lab.py appends it to yapf_rail.cpp of
 * a scratch build. It asks the surface's own searches the same list of queries, drawn from a fixed seed, in every
 * build: the unmodified one and one with the underground, where a search of the surface may hand itself over.
 * Nothing is reserved and nothing is changed.
 */
#include "../../order_base.h"
#include "../../station_base.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>

namespace {

struct LabPlace {
	TileIndex tile = INVALID_TILE;
	Trackdir td = Trackdir::Invalid;
};

struct LabAnswer {
	bool found = false;
	int cost = -1;
	int closed = 0;
	int open = 0;
	uint32_t path = 2166136261u; ///< A hash of the way, node by node.
	bool handed = false;         ///< The search of the surface gave itself up for the one over both levels.
	double us = 0;               ///< Time of the search alone; no part of the answer.
};

/** A temporary order to a station, so that the destination classes of the search see it. */
struct LabOrder {
	Vehicle *v;
	Order saved;
	LabOrder(const Vehicle *cv, StationID station) : v(const_cast<Vehicle *>(cv)), saved(v->current_order) { v->current_order.MakeGoToStation(station); }
	~LabOrder() { v->current_order = saved; }
};

/** The search itself, by a name of its own, so that callgrind counts it and nothing else. */
template <class Tpf, class Trun>
[[gnu::noinline]] bool LabCounted(Tpf &pf, Trun &run)
{
	return run(pf);
}

/** Run one search as the game's own entry does, and say what it found. */
template <class Tpf, class Trun>
LabAnswer LabRun(bool cache, Trun &&run)
{
	LabAnswer a;
	Tpf pf;
	/* Builds with the underground search give up at a ramp only where their entry says so. */
	if constexpr (requires { pf.hands_over; }) pf.hands_over = true;
	pf.DisableCache(!cache);
	const auto before = std::chrono::steady_clock::now();
	a.found = LabCounted(pf, run);
	a.us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - before).count();
	if constexpr (requires { pf.handed_over; }) a.handed = pf.handed_over;
	a.closed = pf.nodes.ClosedCount();
	a.open = pf.nodes.OpenCount();
	auto *node = pf.GetBestNode();
	if (node == nullptr) return a;
	a.cost = node->cost;
	auto mix = [&a](uint32_t x) { a.path = (a.path ^ x) * 16777619u; };
	for (auto *n = node; n != nullptr; n = n->parent) {
		mix(n->GetTile().base());
		mix(to_underlying(n->GetTrackdir()));
		mix(n->GetLastTile().base());
		mix(to_underlying(n->GetLastTrackdir()));
	}
	return a;
}

} // namespace

/**
 * Ask the queries and write one line an answer.
 * @param out Where the answers go.
 * @param scale How many times 600 route choices, 200 reversings, 100 depot and 100 safe place searches, with and
 *              without the segment cache.
 */
void LabSurfaceQueries(std::FILE *out, int scale)
{
	std::vector<const Train *> trains;
	std::vector<LabPlace> places;
	std::vector<StationID> stations;
	for (const Train *t : Train::Iterate()) if (t->IsPrimaryVehicle()) trains.push_back(t);
	for (const Station *st : Station::Iterate()) if (!st->train_station.IsEmpty()) stations.push_back(st->index);
	for (const auto tile : Map::Iterate()) {
		if (!IsPlainRailTile(tile)) continue;
		for (Track track : GetTrackBits(tile)) {
			for (Trackdir td : TrackToTrackdirBits(track)) places.push_back({tile, td});
		}
	}
	fmt::print(out, "# trains={} places={} stations={}\n", trains.size(), places.size(), stations.size());
	if (trains.empty() || places.empty() || stations.empty()) return;

	std::mt19937 rng(20261226);
	auto pick = [&rng](const auto &v) -> const auto & { return v[rng() % v.size()]; };
	/* A search starts on track the train could stand on: the same owner and a rail type it runs on. */
	auto place = [&](const Train *t) {
		for (int i = 0; i < 200; i++) {
			const LabPlace &p = pick(places);
			if (GetTileOwner(p.tile) == t->owner && t->compatible_railtypes.Test(GetRailType(p.tile))) return p;
		}
		return LabPlace{};
	};
	const bool no90 = _settings_game.pf.forbid_90_deg;
	/* Times go to a file of their own: the answers of two builds are compared line by line. */
	const char *times_path = std::getenv("OPENTTD_LAB_TIMES");
	std::FILE *times = times_path == nullptr ? nullptr : std::fopen(times_path, "w");
	auto report = [&](std::string_view kind, int n, const LabAnswer &a) {
		if (times != nullptr) fmt::print(times, "{} {} {:.3f}\n", kind, n, a.us);
		fmt::print(out, "{} {} found={} cost={} path={:08x} closed={} open={} handed={}\n", kind, n, a.found ? 1 : 0, a.cost, a.path, a.closed, a.open, a.handed ? 1 : 0);
	};

	for (bool cache : {true, false}) {
		/* The same questions with the cache and without it. */
		const std::mt19937 again = rng;
		const std::string_view suffix = cache ? "" : "-nocache";
		for (int n = 0; n < 600 * scale; n++) {
			const Train *t = pick(trains);
			const LabPlace o = place(t);
			const StationID station = pick(stations);
			if (o.tile == INVALID_TILE) continue;
			LabOrder order(t, station);
			auto ask = [&](auto &pf) {
				pf.SetOrigin(o.tile, o.td, INVALID_TILE, Trackdir::Invalid, 1);
				pf.SetTreatFirstRedTwoWaySignalAsEOL(true);
				pf.SetDestination(t);
				return pf.FindPath(t);
			};
			report(fmt::format("choose{}", suffix), n, no90 ? LabRun<CYapfRailNo90>(cache, ask) : LabRun<CYapfRail>(cache, ask));
		}
		for (int n = 0; n < 200 * scale; n++) {
			const Train *t = pick(trains);
			const LabPlace a = place(t), b = place(t);
			const StationID station = pick(stations);
			if (a.tile == INVALID_TILE || b.tile == INVALID_TILE) continue;
			LabOrder order(t, station);
			auto ask = [&](auto &pf) { return pf.CheckReverseTrain(t, a.tile, a.td, b.tile, b.td, 1); };
			report(fmt::format("reverse{}", suffix), n, no90 ? LabRun<CYapfRailNo90>(cache, ask) : LabRun<CYapfRail>(cache, ask));
		}
		for (int n = 0; n < 100 * scale; n++) {
			const Train *t = pick(trains);
			const LabPlace a = place(t), b = place(t);
			const int limit = (rng() % 2 == 0) ? 0 : 4000;
			if (a.tile == INVALID_TILE || b.tile == INVALID_TILE) continue;
			auto ask = [&](auto &pf) { return pf.FindNearestDepotTwoWay(t, a.tile, a.td, b.tile, b.td, limit, YAPF_INFINITE_PENALTY).tile != INVALID_TILE; };
			/* As the game: no cache for a depot within a distance. */
			report(fmt::format("depot{}", suffix), n, no90 ? LabRun<CYapfAnyDepotRailNo90>(cache && limit == 0, ask) : LabRun<CYapfAnyDepotRail>(cache && limit == 0, ask));
		}
		for (int n = 0; n < 100 * scale; n++) {
			const Train *t = pick(trains);
			const LabPlace a = place(t);
			if (a.tile == INVALID_TILE) continue;
			auto ask = [&](auto &pf) { return pf.FindNearestSafeTile(t, a.tile, a.td, false, true); };
			report(fmt::format("safe{}", suffix), n, no90 ? LabRun<CYapfAnySafeTileRailNo90>(cache, ask) : LabRun<CYapfAnySafeTileRail>(cache, ask));
		}
		if (cache) rng = again;
	}
	if (times != nullptr) std::fclose(times);
}
