/*
 * Lab code for measurements, never part of the game: fork/tools/underground_lab.py adds it to openttd.cpp of a
 * scratch build. With OPENTTD_LAB_LOOPS=<file> every game loop is timed, how many trains run and how many of them
 * are underground is counted every 1000 loops, and the totals are written when the game ends.
 */
#include "train.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

struct LabLoops {
	const char *path = std::getenv("OPENTTD_LAB_LOOPS");
	std::vector<float> ms;
	std::vector<std::string> notes;

	~LabLoops()
	{
		if (this->path == nullptr) return;
		std::FILE *out = std::fopen(this->path, "w");
		if (out == nullptr) return;
		std::vector<float> sorted = this->ms;
		std::sort(sorted.begin(), sorted.end());
		const size_t over = std::count_if(sorted.begin(), sorted.end(), [](float x) { return x > 27; });
		if (!sorted.empty()) {
			fmt::print(out, "loops {} median_ms {:.3f} p99_ms {:.3f} max_ms {:.3f} over_27ms {}\n", sorted.size(), sorted[sorted.size() / 2],
					sorted[sorted.size() * 99 / 100], sorted.back(), over);
		}
		for (const std::string &note : this->notes) fmt::print(out, "{}\n", note);
		std::fclose(out);
	}
};
static LabLoops _lab_loops;

struct LabLoopTimer {
	std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

	~LabLoopTimer()
	{
		if (_lab_loops.path == nullptr) return;
		_lab_loops.ms.push_back(std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - this->start).count());
		if (_lab_loops.ms.size() % 1000 != 0) return;
		uint running = 0, below = 0, crashed = 0;
		for (const Train *t : Train::Iterate()) {
			if (!t->IsFrontEngine()) continue;
			crashed += t->vehstatus.Test(VehState::Crashed);
			if (t->vehstatus.Test(VehState::Stopped)) continue;
			running++;
			/* Only a build with the underground knows a vehicle's level. */
			below += []<class T>(const T *v) {
				if constexpr (requires { v->level; }) return to_underlying(v->GetMovingFront()->level) != 0;
				return false;
			}(t);
		}
		_lab_loops.notes.push_back(fmt::format("loop {} trains running {} underground {} crashed {}", _lab_loops.ms.size(), running, below, crashed));
	}
};
