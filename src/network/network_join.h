/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file network_join.h What the server knows about a client that is joining. No sockets here, so it can be tested. */

#ifndef NETWORK_JOIN_H
#define NETWORK_JOIN_H

#include <chrono>
#include <deque>
#include <optional>

#include "../gfx_type.h"
#include "../timer/timer_game_tick.h"

/**
 * Counts of the map bytes of one transfer to a joining client, and how much of the map may be on its
 * way to it. A later error waits behind everything on the way, so that is kept to what the client
 * takes in a few seconds.
 */
class MapTransferProgress {
public:
	using TimePoint = std::chrono::steady_clock::time_point; ///< A moment of the server.

	static constexpr size_t MIN_WINDOW = 64 * 1024; ///< The least that may be on the way; holds any packet.
	static constexpr std::chrono::seconds WINDOW_TIME{4}; ///< The window is what the client takes in this time.
	static constexpr std::chrono::seconds RATE_TIME{1}; ///< The least time the rate is measured over.

	/**
	 * Begin counting a transfer.
	 * @param start When it began.
	 */
	explicit MapTransferProgress(TimePoint start = {}) : reports{{start, 0}} {}

	/**
	 * Note map data queued for sending, which the socket may take later.
	 * @param bytes Payload bytes of the queued map packets.
	 */
	void AddQueued(size_t bytes) { this->queued += bytes; }

	/**
	 * Whether this much more may be queued without the unconfirmed data outgrowing the window.
	 * @param bytes Payload bytes of a map packet.
	 * @return True if it may.
	 */
	bool MayQueue(size_t bytes) const { return this->queued + bytes <= this->confirmed + this->window; }

	bool Confirm(uint32_t received, TimePoint now);

	/** Get how much map data may be queued and not confirmed. @return The count in bytes. */
	size_t Window() const { return this->window; }

	/** Get the payload bytes queued for sending. @return The count. */
	size_t Queued() const { return this->queued; }

	/** Get the payload bytes the client last reported. @return The count. */
	uint32_t Confirmed() const { return this->confirmed; }

private:
	size_t queued = 0; ///< Payload bytes queued for sending.
	uint32_t confirmed = 0; ///< Payload bytes the client last reported.
	size_t window = MIN_WINDOW; ///< Payload bytes that may be queued and not confirmed.

	/** What the client had at a moment. */
	struct Report {
		TimePoint time; ///< When the server learnt it.
		uint32_t received; ///< Payload bytes the client had.
	};
	std::deque<Report> reports; ///< The reports of the last #RATE_TIME and the one before them.
};

/**
 * Network frames that make up a time. Joining is timed in frames: a server busy with its own work
 * plays none, so the client is not charged for it.
 * @param time The time.
 * @return The whole number of frames.
 */
constexpr uint32_t NetworkFramesIn(std::chrono::milliseconds time) { return static_cast<uint32_t>(time.count() / MILLISECONDS_PER_TICK); }

/**
 * Judges a download by what the client confirms of the map data that waits for it. A second counts
 * only when data waited at its start, so a server still preparing the map charges nothing.
 */
class DownloadWatch {
public:
	static constexpr uint32_t SECOND = NetworkFramesIn(std::chrono::seconds(1)); ///< Frames judged as one second.
	static constexpr size_t WINDOW = 30; ///< Counted seconds over which the client is judged.

	bool TooSlow(uint32_t frame, size_t waiting, uint32_t confirmed, size_t min_rate);

private:
	/** A counted second. */
	struct Second {
		size_t owed; ///< Bytes the client had to confirm in it.
		uint32_t got; ///< Bytes it did confirm.
	};
	std::deque<Second> seconds; ///< The last #WINDOW counted seconds.
	uint64_t debt = 0; ///< Bytes asked of the client in all counted seconds and not made up since.
	size_t silent = 0; ///< Counted seconds since the client last confirmed anything more.
	std::optional<uint32_t> start; ///< Frame at which the running second began.
	size_t waiting_at_start = 0; ///< Map data waiting for the client when it began.
	uint32_t confirmed_at_start = 0; ///< What the client had confirmed when it began.
};

/** Judges how a client that has loaded the map catches up with the server. */
class CatchUpWatch {
public:
	static constexpr uint32_t PAUSED_LIMIT = NetworkFramesIn(std::chrono::seconds(60)); ///< Frames a paused game waits.
	static constexpr uint32_t NO_GAIN_LIMIT = NetworkFramesIn(std::chrono::seconds(30)); ///< Frames without coming closer.

	/**
	 * Begin watching.
	 * @param frame The frame at which the client had loaded the map.
	 */
	explicit CatchUpWatch(uint32_t frame = 0) : gain(frame) {}

	void Report(uint32_t frame, uint32_t distance);
	bool TooSlow(uint32_t frame, bool paused);

private:
	std::optional<uint32_t> paused_since; ///< Frame at which the running pause was first seen.
	uint32_t gain; ///< Frame since which the client has not come closer to a running game.
	uint32_t closest = UINT32_MAX; ///< The smallest distance to the server it has reported.
};

uint32_t LoadingAllowance(uint64_t tiles);

/**
 * Whether a client is near enough to the server to take part in the game: at most a day behind.
 * The server activates a client whose acknowledgement shows this, so before its first sync check a
 * client only acknowledges a frame for which this is false, which no later server frame makes true.
 * @param client_frame The frame the client is at.
 * @param server_frame The frame of the server.
 * @return True if the client has caught up.
 */
constexpr bool HasCaughtUp(uint32_t client_frame, uint32_t server_frame) { return client_frame + Ticks::DAY_TICKS >= server_frame; }

/** The longest a client that has not joined runs frames without reading the network. */
static constexpr std::chrono::milliseconds CATCH_UP_SLICE{400};

/**
 * Whether a client that is behind stops running frames for now, to read and write the network.
 * A joined client never does: a picture is drawn after each slice, so slices would limit the frames a
 * slow computer runs per picture until it fell too far behind.
 * @param joined Whether the client has joined the game.
 * @param spent The time it has been running frames for.
 * @return True if it stops.
 */
constexpr bool CatchUpSliceOver(bool joined, std::chrono::steady_clock::duration spent) { return !joined && spent >= CATCH_UP_SLICE; }

#endif /* NETWORK_JOIN_H */
