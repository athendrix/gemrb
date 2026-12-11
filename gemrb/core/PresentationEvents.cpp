// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PresentationEvents.h"

namespace GemRB {

namespace {
	PresentationSink* presentationSink = nullptr;
}

void SetPresentationSink(PresentationSink* sink) noexcept
{
	presentationSink = sink;
}

PresentationSink* GetPresentationSink() noexcept
{
	return presentationSink;
}

}
