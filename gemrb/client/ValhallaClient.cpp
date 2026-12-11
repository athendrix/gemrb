// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ValhallaClient.h"

#include "Command.h"
#include "FogRenderer.h"
#include "Game.h"
#include "Interface.h"
#include "Map.h"
#include "ValhallaServer.h"

#include "GUI/GameControl.h"

#include <algorithm>
#include <vector>

namespace GemRB {

ValhallaClient::ValhallaClient() = default;
ValhallaClient::~ValhallaClient() = default;

bool ValhallaClient::Start(InterfaceConfig settings, std::string* error)
{
	// the server's headless start (no video, audio or GUI scripts) with the demo game as the
	// mirror's shell; the mirror never ticks, so deterministic mode changes nothing here
	if (!Valhalla::Server::StartEngine(std::move(settings), 0, error)) return false;
	Game* game = core->GetGame();
	if (!game) {
		if (error) *error = "no game";
		return false;
	}
	game->GetCommandQueue().Clear();
	game->GetCommandQueue().networked = true;
	fog = std::make_unique<FogRenderer>(core->config.SpriteFoW);
	started = true;
	return true;
}

bool ValhallaClient::ApplyView(const uint8_t* data, size_t size, uint64_t nowMs)
{
	if (!started || !world.ApplyView(std::vector<uint8_t>(data, data + size), nowMs)) return false;
	Game* game = core->GetGame();
	presenter.Apply(world, *game);
	const std::vector<uint32_t> changed = world.TakeChangedDetails();
	if (!changed.empty()) presenter.ApplyDetails(world, *game, changed);
	presenter.PresentEvents(world.TakeEvents());
	return true;
}

void ValhallaClient::Render(uint64_t nowMs)
{
	if (!started || !world.HasView()) return;
	presenter.Interpolate(world, world.Alpha(nowMs, tickMs));
	GameControl* gc = core->GetGameControl();
	Map* area = core->GetGame()->GetCurrentArea();
	// what the game window's GameControl::DrawSelf() does: the map, its animations, actors and fog
	if (gc && area) area->DrawMap(gc->Viewport(), *fog, 0);
}

std::vector<uint8_t> ValhallaClient::TakeCommands(size_t maxBytes)
{
	std::vector<uint8_t> list;
	Game* game = started ? core->GetGame() : nullptr;
	if (!game) return list;
	CommandQueue& queue = game->GetCommandQueue();
	if (!queue.Pending()) return list;
	// the longest prefix that fits (Valhalla keeps one list per tick)
	std::vector<Command> pending = queue.PendingCommands();
	size_t take = std::min<size_t>(pending.size(), Valhalla::MaxCommandsPerSubmit);
	while (take > 0) {
		list = SerializeCommands(std::vector<Command>(pending.begin(), pending.begin() + std::ptrdiff_t(take)));
		if (list.size() <= maxBytes) break;
		--take;
	}
	if (take == 0) {
		// a single command too long to send: dropped
		list.clear();
		take = 1;
	}
	queue.Clear();
	for (size_t i = take; i < pending.size(); ++i) {
		queue.Insert(pending[i]);
	}
	return list;
}

std::string ValhallaClient::Check() const
{
	if (!started) return "not started";
	return presenter.Check(world, *core->GetGame());
}

}
