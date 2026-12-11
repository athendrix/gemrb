// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ClientWorld.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace GemRB {

void ClientWorld::Index(const Valhalla::ViewData& view, std::unordered_map<uint32_t, std::pair<size_t, size_t>>& index) const
{
	index.clear();
	for (size_t a = 0; a < view.areas.size(); ++a) {
		const auto& actors = view.areas[a].actors;
		for (size_t i = 0; i < actors.size(); ++i) {
			index.emplace(actors[i].id, std::make_pair(a, i)); // the first wins for a duplicated ID
		}
	}
}

bool ClientWorld::ApplyView(std::vector<uint8_t> bytes, uint64_t nowMs)
{
	Valhalla::ViewData view;
	if (!Valhalla::DecodeView(bytes.data(), bytes.size(), view)) return false;
	if (hasView) {
		previous = std::move(latest);
		previousIndex = std::move(latestIndex);
		hasPrevious = true;
	}
	latest = std::move(view);
	latestBytes = std::move(bytes);
	Index(latest, latestIndex);
	hasView = true;
	latestArrival = nowMs;
	++views;
	return true;
}

bool ClientWorld::ApplyEvent(const uint8_t* data, size_t size)
{
	Valhalla::EventData event;
	if (!Valhalla::DecodeEvent(data, size, event)) return false;
	if (event.type == Valhalla::EventType::Detail) {
		Valhalla::DetailBlob blob;
		if (assembler.Add(event, blob)) {
			const uint32_t subject = blob.subject;
			if (details.size() >= MaxDetails && details.find(subject) == details.end()) {
				details.erase(details.begin()); // a server sending sheets of thousands: keep a bound
			}
			details[subject] = std::move(blob);
			if (std::find(changedDetails.begin(), changedDetails.end(), subject) == changedDetails.end()) {
				changedDetails.push_back(subject);
			}
			++detailGeneration;
		}
		return true;
	}
	switch (event.type) {
		case Valhalla::EventType::DialogOpen:
			if (!dialogue.open) dialogue = Dialogue();
			dialogue.open = true; // again for a linked dialogue: the state follows
			dialogue.resource = event.resource;
			dialogue.initiator = event.speaker;
			dialogue.partner = event.target;
			break;
		case Valhalla::EventType::DialogState:
			dialogue.open = true;
			dialogue.shown = true;
			dialogue.serial = event.serial;
			dialogue.speaker = event.speaker;
			dialogue.strref = event.strref;
			dialogue.text = event.text;
			dialogue.choices = event.choices;
			dialogue.choiceRefs = event.choiceRefs;
			dialogue.button = event.button;
			dialogue.buttonChoice = event.buttonChoice;
			break;
		case Valhalla::EventType::DialogClose:
			dialogue = Dialogue();
			break;
		case Valhalla::EventType::TextScreen:
			++textScreen.count;
			textScreen.tick = event.tick;
			textScreen.chapter = event.chapter;
			textScreen.resource = event.resource;
			break;
		default:
			break;
	}
	if (pending.size() >= MaxPendingEvents) pending.pop_front();
	pending.push_back(std::move(event));
	return true;
}

const Valhalla::ViewActor* ClientWorld::Actor(uint32_t id) const
{
	auto it = latestIndex.find(id);
	if (it == latestIndex.end()) return nullptr;
	return &latest.areas[it->second.first].actors[it->second.second];
}

bool ClientWorld::Interpolate(uint32_t id, float alpha, Pose& pose) const
{
	auto it = latestIndex.find(id);
	if (it == latestIndex.end()) return false;
	const Valhalla::ViewActor& now = latest.areas[it->second.first].actors[it->second.second];
	pose.actor = &now;
	pose.area = it->second.first;
	pose.x = now.x;
	pose.y = now.y;
	if (!hasPrevious || (latest.flags & uint8_t(Valhalla::ViewFlag::Paused))) return true;
	auto was = previousIndex.find(id);
	if (was == previousIndex.end()) return true;
	const Valhalla::ViewActor& before = previous.areas[was->second.first].actors[was->second.second];
	if (previous.areas[was->second.first].name != latest.areas[it->second.first].name) return true;
	if (std::abs(now.x - before.x) > JumpDistance || std::abs(now.y - before.y) > JumpDistance) return true;
	alpha = std::min(1.0F, std::max(0.0F, alpha));
	pose.x = before.x + int(float(now.x - before.x) * alpha + (now.x >= before.x ? 0.5F : -0.5F));
	pose.y = before.y + int(float(now.y - before.y) * alpha + (now.y >= before.y ? 0.5F : -0.5F));
	return true;
}

float ClientWorld::Alpha(uint64_t nowMs, unsigned int tickMs) const
{
	if (!hasView || tickMs == 0) return 1.0F;
	const uint64_t elapsed = nowMs > latestArrival ? nowMs - latestArrival : 0;
	return std::min(1.0F, float(elapsed) / float(tickMs));
}

std::vector<Valhalla::EventData> ClientWorld::TakeEvents()
{
	std::vector<Valhalla::EventData> out(std::make_move_iterator(pending.begin()), std::make_move_iterator(pending.end()));
	pending.clear();
	return out;
}

const Valhalla::DetailBlob* ClientWorld::Detail(uint32_t subject) const
{
	auto it = details.find(subject);
	return it == details.end() ? nullptr : &it->second;
}

std::vector<uint32_t> ClientWorld::TakeChangedDetails()
{
	std::vector<uint32_t> out;
	out.swap(changedDetails);
	return out;
}

}
