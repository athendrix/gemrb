// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "MoviePlayer.h"

#include "Interface.h"

#include "GUI/Window.h"
#include "GUI/WindowManager.h"

#include <chrono>
#include <thread>

using namespace std::chrono;

namespace GemRB {

const TypeID MoviePlayer::ID = { "MoviePlayer" };

void MoviePlayer::SetSubtitles(std::unique_ptr<SubtitleSet> subs)
{
	subtitles = std::move(subs);
}

void MoviePlayer::EnableSubtitles(bool set)
{
	showSubtitles = set;
}

bool MoviePlayer::SubtitlesEnabled() const
{
	return showSubtitles && subtitles;
}

bool MoviePlayer::IsPlaying() const
{
	return isPlaying;
}

void MoviePlayer::Play(Window* win)
{
	Start(win, false);
	do {
		// taking over the application runloop...
		Step();
		// TODO: pass movie fps (and remove the cap from within the movie decoders)
	} while ((VideoDriver->SwapBuffers(0) == GEM_OK) && isPlaying);
	Finish();
}

void MoviePlayer::Start(Window* win, bool driven)
{
	assert(win);
	window = win;
	frameDriven = driven;
	nextFrameDue = microseconds(0);

	MoviePlayerControls* mpc = new MoviePlayerControls(*this);
	mpc->SetFrameSize(win->Dimensions());
	win->AddSubviewInFrontOfView(mpc);
	controls = mpc;

	// center over win
	const Region& winFrame = win->Frame();
	const Size& size = Dimensions();
	Point center(winFrame.w / 2 - size.w / 2, winFrame.h / 2 - size.h / 2);
	center = center + winFrame.origin;
	subtitleBuffer = nullptr;
	frameBuffer = VideoDriver->CreateBuffer(Region(center, size), movieFormat);

	if (subtitles) {
		// FIXME: arbitrary frame of my choosing, not sure there is a better method
		// this should probably at least be sized according to line height
		int y = std::min<int>(winFrame.h - center.y, winFrame.h - 50.0);
		Region subFrame(0, y, winFrame.w, 50.0);
		subtitleBuffer = VideoDriver->CreateBuffer(subFrame, Video::BufferFormat::DISPLAY_ALPHA);
	}

	// currently, our MoviePlayer implementation takes over the entire screen
	win->Focus(); // we bypass the WindowManager for drawing, but for event handling we need this
	isPlaying = true;
}

bool MoviePlayer::Step()
{
	if (!isPlaying || !frameBuffer) return false;
	// we could draw all the windows if we wanted to be able to have videos that aren't fullscreen
	// However, since we completely block the normal game loop we will bypass WindowManager drawing
	VideoDriver->PushDrawingBuffer(frameBuffer);
	// frame-driven: until the next frame is due the buffer keeps showing the last one
	if (!frameDriven || get_current_time() >= nextFrameDue) {
		if (DecodeFrame(*frameBuffer) == false) {
			Stop(); // error / end
		}
	}

	if (subtitles && showSubtitles) {
		assert(subtitleBuffer);
		// we purposely draw on the window, which may be larger than the video
		VideoDriver->PushDrawingBuffer(subtitleBuffer);
		subtitles->RenderInBuffer(*subtitleBuffer, framePos);
	}
	return isPlaying;
}

void MoviePlayer::Finish()
{
	if (window && controls) delete window->View::RemoveSubview(controls);
	controls = nullptr;
	window = nullptr;
	frameBuffer = nullptr;
	subtitleBuffer = nullptr;
}

void MoviePlayer::Stop()
{
	isPlaying = false;
	// update in case of early skipping
	if (core->GetWindowManager()) core->GetWindowManager()->FadeColor.a = 0;
}

microseconds MoviePlayer::get_current_time() const
{
	if (const uint64_t now = GetPresentationClock()) return microseconds(now);
	return duration_cast<microseconds>(steady_clock::now().time_since_epoch());
}

void MoviePlayer::timer_start()
{
	lastTime = get_current_time();
}

void MoviePlayer::timer_wait(microseconds frameWait)
{
	auto time = get_current_time();

	while (time - lastTime > frameWait) {
		time -= frameWait;
		video_frameskip++;
	}

	microseconds to_sleep = frameWait - (time - lastTime);
	if (frameDriven) {
		// the frame is due when the sleep would have ended
		nextFrameDue = time + to_sleep;
		lastTime = nextFrameDue;
		return;
	}
	std::this_thread::sleep_for(to_sleep);

	timer_start();
}

void MoviePlayer::WaitFor(microseconds wait)
{
	if (frameDriven) {
		nextFrameDue = get_current_time() + std::max(wait, microseconds(0));
		return;
	}
	std::this_thread::sleep_for(wait);
}

bool MoviePlayerControls::OnKeyPress(const KeyboardEvent& Key, unsigned short /*Mod*/)
{
	KeyboardKey keycode = Key.keycode;
	switch (keycode) {
		case 's':
			player.EnableSubtitles(!player.SubtitlesEnabled());
			break;
		default:
			player.Stop();
			break;
	}

	return true;
}

}
