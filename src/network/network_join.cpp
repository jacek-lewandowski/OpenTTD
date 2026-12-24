/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file network_join.cpp What the server knows about a client that is joining. */

#include "../stdafx.h"

#include "network_join.h"

#include "../safeguards.h"

/**
 * Take the client's report of how much of the map it has, and size the window to the rate at which
 * it arrived over the last #RATE_TIME. Before that much time has passed, the bytes themselves count
 * as the rate of one such time, so that the window of a fast client grows with every report.
 * @param received Payload bytes the client says it received.
 * @param now When the report arrived.
 * @return False if that is more than was queued for sending or less than reported before, so the report cannot be true.
 */
bool MapTransferProgress::Confirm(uint32_t received, TimePoint now)
{
	if (received > this->queued || received < this->confirmed) return false;
	this->confirmed = received;

	while (this->reports.size() > 1 && now - this->reports[1].time >= RATE_TIME) this->reports.pop_front();

	const Report &since = this->reports.front();
	std::chrono::duration<double> taken = std::max<std::chrono::steady_clock::duration>(now - since.time, RATE_TIME);
	this->window = std::max(MIN_WINDOW, static_cast<size_t>((received - since.received) * (WINDOW_TIME / taken)));

	this->reports.push_back({now, received});
	return true;
}

/**
 * Judge the download, to be called every frame while the client has not confirmed the whole map.
 * Each counted second asks the minimum rate, or what waited if that is less. A client is dropped
 * when it confirmed nothing for #WINDOW counted seconds, when it owes #WINDOW seconds of the
 * minimum rate over the whole download, or when in a second in which it confirmed something the
 * last #WINDOW counted seconds brought less than asked of them. The debt stops one that sends its
 * confirmations in bursts, timed so that the other two rules never see it.
 * @param frame The frame.
 * @param waiting Map data ready on the server and not yet confirmed.
 * @param confirmed Bytes the client has confirmed.
 * @param min_rate Bytes per second asked of the client, 0 asks only for a sign of progress.
 * @return True if the client is to be dropped.
 */
bool DownloadWatch::TooSlow(uint32_t frame, size_t waiting, uint32_t confirmed, size_t min_rate)
{
	if (this->start.has_value() && frame - *this->start < SECOND) return false;

	bool too_slow = false;
	if (this->start.has_value()) {
		uint32_t got = confirmed - this->confirmed_at_start;
		if (got > 0) this->silent = 0;

		/* No more can be asked than there was to take. */
		size_t owed_now = std::min(min_rate, this->waiting_at_start);
		/* What is confirmed beyond the debt is not saved up for later. */
		this->debt += owed_now;
		this->debt -= std::min<uint64_t>(this->debt, got);

		if (this->waiting_at_start > 0) {
			this->seconds.push_back({owed_now, got});
			if (this->seconds.size() > WINDOW) this->seconds.pop_front();

			if (got == 0) {
				too_slow = ++this->silent >= WINDOW;
			} else if (this->seconds.size() == WINDOW) {
				uint64_t owed = 0, total = 0;
				for (const Second &second : this->seconds) {
					owed += second.owed;
					total += second.got;
				}
				too_slow = total < owed;
			}

			if (min_rate > 0 && this->debt >= static_cast<uint64_t>(min_rate) * WINDOW) too_slow = true;
		}
	}

	this->start = frame;
	this->waiting_at_start = waiting;
	this->confirmed_at_start = confirmed;
	return too_slow;
}

/**
 * Note how far behind the client says it is.
 * @param frame The frame of the server.
 * @param distance Frames between the server and the client.
 */
void CatchUpWatch::Report(uint32_t frame, uint32_t distance)
{
	if (distance >= this->closest) return;
	this->closest = distance;
	this->gain = frame;
}

/**
 * Judge the catch-up, to be called every frame.
 * @param frame The frame.
 * @param paused Whether the game is paused for joining.
 * @return True if the client is to be dropped.
 */
bool CatchUpWatch::TooSlow(uint32_t frame, bool paused)
{
	if (!paused) {
		this->paused_since.reset();
		return frame - this->gain >= NO_GAIN_LIMIT;
	}

	/* A paused game has next to nothing to catch up, so only the whole time of the pause counts. */
	this->gain = frame;
	if (!this->paused_since.has_value()) this->paused_since = frame;
	return frame - *this->paused_since >= PAUSED_LIMIT;
}

/**
 * How long a client may take to load the map it received; it says nothing while it loads.
 * @param tiles Tiles of the map.
 * @return 60 s and 4 s for every 1024x1024 tiles, in network frames.
 */
uint32_t LoadingAllowance(uint64_t tiles)
{
	return NetworkFramesIn(std::chrono::milliseconds(60000 + 4000 * tiles / (1024 * 1024)));
}
