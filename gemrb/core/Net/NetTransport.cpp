// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Net/NetTransport.h"

#include "Net/NetMessage.h"

#include <algorithm>
#include <chrono>

namespace GemRB {

// --- loopback ------------------------------------------------------------------------------

std::pair<std::unique_ptr<LoopbackTransport>, std::unique_ptr<LoopbackTransport>> LoopbackTransport::CreatePair()
{
	auto link = std::make_shared<Link>();
	return { std::unique_ptr<LoopbackTransport>(new LoopbackTransport(link, 0)),
		 std::unique_ptr<LoopbackTransport>(new LoopbackTransport(link, 1)) };
}

bool LoopbackTransport::Send(const std::vector<uint8_t>& message)
{
	if (link->closed || message.size() > NetMaxMessageSize) return false;
	link->queue[1 - side].push_back(message);
	return true;
}

bool LoopbackTransport::Receive(std::vector<uint8_t>& message)
{
	auto& queue = link->queue[side];
	if (queue.empty()) return false;
	message = std::move(queue.front());
	queue.pop_front();
	return true;
}

bool LoopbackTransport::IsOpen() const
{
	return !link->closed;
}

void LoopbackTransport::Close()
{
	link->closed = true;
}

// --- chaos ---------------------------------------------------------------------------------

ChaosTransport::ChaosTransport(std::unique_ptr<NetTransport> inner, uint64_t seed, unsigned int minDelay, unsigned int maxDelay, Clock clock)
	: inner(std::move(inner)), rng(seed), minDelay(minDelay), maxDelay(std::max(minDelay, maxDelay)), clock(std::move(clock))
{
	if (!this->clock) {
		this->clock = []() {
			using namespace std::chrono;
			return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
		};
	}
}

uint64_t ChaosTransport::NextRandom() noexcept
{
	// splitmix64: test traffic shaping only, never the simulation
	rng += 0x9E3779B97F4A7C15ULL;
	uint64_t z = rng;
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
	return z ^ (z >> 31);
}

bool ChaosTransport::Send(const std::vector<uint8_t>& message)
{
	return inner->Send(message);
}

void ChaosTransport::Pump()
{
	inner->Pump();
	uint64_t now = clock();
	std::vector<uint8_t> message;
	while (inner->Receive(message)) {
		uint64_t delay = minDelay + NextRandom() % (uint64_t(maxDelay - minDelay) + 1);
		held.push_back({ now + delay, arrivals++, NextRandom(), std::move(message) });
	}
}

bool ChaosTransport::Receive(std::vector<uint8_t>& message)
{
	Pump();
	uint64_t now = clock();
	auto best = held.end();
	for (auto it = held.begin(); it != held.end(); ++it) {
		if (it->releaseAt > now) continue;
		if (best == held.end() || it->releaseAt < best->releaseAt ||
		    (it->releaseAt == best->releaseAt && it->order < best->order)) {
			best = it;
		}
	}
	if (best == held.end()) return false;
	if (handedOutAny && best->arrival < lastHandedOut) ++reordered;
	lastHandedOut = std::max(lastHandedOut, best->arrival);
	handedOutAny = true;
	message = std::move(best->message);
	held.erase(best);
	return true;
}

bool ChaosTransport::IsOpen() const
{
	return inner->IsOpen();
}

void ChaosTransport::Close()
{
	inner->Close();
}

std::string ChaosTransport::Describe() const
{
	return "chaos(" + inner->Describe() + ")";
}

}
