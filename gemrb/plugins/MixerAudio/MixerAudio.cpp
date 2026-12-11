// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The "mixer" audio driver (fork/CLIENT.md, M5): GemRB's sounds and streams mixed in software,
// on demand, without threads or an audio device. The Valhalla client module pulls 48 kHz stereo
// once per tick (MixerOutput) and hands it to audio_stream_track: effects on one track, music
// on the other, so the player's sliders work. Music and ambients are fed from the host's tick
// (Interface::PumpAudio) instead of threads.
//
// Sounds keep their decoded format (mono or stereo, any rate) and are resampled while mixing
// (linear interpolation). Positional sounds are panned and attenuated by their distance from the
// listener, as the SDL driver does with Mix_SetPosition: no attenuation at the listener, silence
// at the sound's mute distance.

#include "Audio/AudioBackend.h"
#include "Audio/MixerOutput.h"
#include "Logging/Logging.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace GemRB {

namespace {

	// at most this much decoded sound per buffer (10 minutes of 48 kHz stereo), and per stream queue
	constexpr size_t MaxBufferSamples = size_t(48000) * 2 * 600;
	constexpr size_t MaxStreamFrames = size_t(MixerOutput::Rate) * 10;
	// streams ask for more when less than this is queued (MusicLoop feeds 125 ms per call)
	constexpr size_t StreamLowFrames = MixerOutput::Rate / 4;

	int16_t Saturate(int32_t v)
	{
		return int16_t(std::max(-32768, std::min(32767, v)));
	}

}

class MixerBuffer : public SoundBufferHandle {
public:
	MixerBuffer(std::vector<int16_t>&& samples, uint8_t channels, uint32_t rate)
		: samples(std::move(samples)), channels(channels), rate(rate) {}

	// what the buffer cache asks (BufferInUse): still being played
	bool Disposable() override { return users > 0; }

	size_t Frames() const { return samples.size() / channels; }

	std::vector<int16_t> samples;
	uint8_t channels;
	uint32_t rate;
	unsigned int users = 0; // voices playing it
};

class MixerBackend;

class MixerVoice : public SoundSourceHandle {
public:
	MixerVoice(const AudioPlaybackConfig& config, const MixerBackend& mixer)
		: config(config), mixer(mixer) {}
	~MixerVoice() override { MixerVoice::Stop(); }

	bool operator==(const SoundSourceHandle& other) override { return this == &other; }

	bool Enqueue(Holder<SoundBufferHandle> buffer) override
	{
		auto mixed = std::dynamic_pointer_cast<MixerBuffer>(buffer);
		if (!mixed || mixed->samples.empty()) return false;
		// a new sound replaces what played (the SDL driver's channels behave alike)
		Stop();
		current = std::move(mixed);
		++current->users;
		position = 0;
		return true;
	}

	const AudioPoint& GetPosition() const override { return config.position; }
	bool HasFinishedPlaying() const override { return !current; }
	bool IsSpatial() const override { return config.spatial; }
	void Reconfigure(const AudioPlaybackConfig& newConfig) override { config = newConfig; }

	void Stop() override
	{
		if (current) --current->users;
		current.reset();
	}

	void StopLooping() override { config.loop = false; }
	void SetOccluded(bool) override {}
	void SetPitch(int) override {}
	void SetPosition(const AudioPoint& p) override { config.position = p; }
	void SetVolume(int volume) override { config.masterVolume = volume; }

	/** Adds `frames` 48 kHz stereo frames into out. */
	void MixInto(int32_t* out, uint32_t frames);

private:
	AudioPlaybackConfig config;
	const MixerBackend& mixer;
	Holder<MixerBuffer> current;
	uint64_t position = 0; // in source frames, 32.32 fixed point
};

class MixerStream : public SoundStreamSourceHandle {
public:
	bool Feed(const AudioBufferFormat& format, const char* memory, size_t size) override
	{
		if (format.bits != 16 || format.channels < 1 || format.channels > 2 || format.sampleRate == 0 || !memory) return false;
		const size_t inFrames = size / (2 * size_t(format.channels));
		if (inFrames == 0) return true;
		// to 48 kHz stereo now: streams arrive in small pieces, sounds are mixed from their own format
		const uint64_t step = (uint64_t(format.sampleRate) << 32) / MixerOutput::Rate;
		const size_t outFrames = size_t((uint64_t(inFrames) << 32) / step);
		Compact();
		if (queue.size() / 2 - read / 2 + outFrames > MaxStreamFrames) return true; // full: dropped
		const int16_t* in = reinterpret_cast<const int16_t*>(memory);
		uint64_t pos = 0;
		for (size_t i = 0; i < outFrames; ++i) {
			const size_t at = size_t(pos >> 32);
			if (at >= inFrames) break;
			const size_t next = std::min(at + 1, inFrames - 1);
			const int32_t f = int32_t((pos >> 16) & 0xFFFF);
			for (int c = 0; c < 2; ++c) {
				const int ch = format.channels == 2 ? c : 0;
				const int32_t a = in[at * format.channels + size_t(ch)];
				const int32_t b = in[next * format.channels + size_t(ch)];
				queue.push_back(int16_t(a + (((b - a) * f) >> 16)));
			}
			pos += step;
		}
		return true;
	}

	bool HasProcessed() override { return Queued() < StreamLowFrames; }
	void Pause() override { paused = true; }
	void Resume() override { paused = false; }
	void Reclaim() override { paused = false; }

	void Stop() override
	{
		queue.clear();
		read = 0;
	}

	void SetVolume(int value) override { volume = std::max(0, std::min(100, value)); }

	size_t Queued() const { return (queue.size() - read) / 2; }

	void MixInto(int32_t* out, uint32_t frames)
	{
		if (paused) return;
		const size_t n = std::min<size_t>(frames, Queued());
		const int32_t gain = volume * 256 / 100;
		for (size_t i = 0; i < n * 2; ++i) {
			out[i] += (int32_t(queue[read + i]) * gain) >> 8;
		}
		read += n * 2;
	}

private:
	void Compact()
	{
		if (read == 0) return;
		if (read >= queue.size()) {
			queue.clear();
		} else if (read > queue.size() / 2) {
			queue.erase(queue.begin(), queue.begin() + std::ptrdiff_t(read));
		} else {
			return;
		}
		read = 0;
	}

	std::vector<int16_t> queue; // 48 kHz stereo
	size_t read = 0;
	int volume = 100;
	bool paused = false;
};

class MixerBackend : public AudioBackend,
		     public MixerOutput {
public:
	~MixerBackend() override
	{
		if (MixerOutput::Get() == this) MixerOutput::Set(nullptr);
	}

	bool Init() override
	{
		MixerOutput::Set(this);
		return true;
	}

	Holder<SoundSourceHandle> CreatePlaybackSource(const AudioPlaybackConfig& config, bool) override
	{
		Housekeeping();
		auto voice = MakeHolder<MixerVoice>(config, *this);
		voices.emplace_back(voice);
		return voice;
	}

	Holder<SoundStreamSourceHandle> CreateStreamable(const AudioPlaybackConfig&, size_t) override
	{
		auto stream = MakeHolder<MixerStream>();
		streams.emplace_back(stream);
		return stream;
	}

	Holder<SoundBufferHandle> LoadSound(ResourceHolder<SoundMgr> resource, const AudioPlaybackConfig&) override
	{
		if (!resource) return {};
		const uint8_t channels = resource->GetChannels();
		const uint32_t rate = resource->GetSampleRate();
		const size_t count = resource->GetNumSamples();
		if (channels < 1 || channels > 2 || rate == 0 || rate > 192000 || count == 0 || count > MaxBufferSamples) return {};
		std::vector<int16_t> samples(count);
		const size_t got = resource->read_samples(samples.data(), count);
		samples.resize(got - got % channels);
		if (samples.empty()) return {};
		return MakeHolder<MixerBuffer>(std::move(samples), channels, rate);
	}

	const AudioPoint& GetListenerPosition() const override { return listener; }
	void SetListenerPosition(const AudioPoint& p) override { listener = p; }
	StreamMode GetStreamMode() const override { return StreamMode::POLLING; }
	bool Threaded() const override { return false; }

	void Mix(int16_t* music, int16_t* effects, uint32_t frames) override
	{
		frames = std::min(frames, MaxFrames);
		musicSum.assign(size_t(frames) * 2, 0);
		effectSum.assign(size_t(frames) * 2, 0);
		Housekeeping();
		for (const auto& weak : streams) {
			if (auto stream = weak.lock()) stream->MixInto(musicSum.data(), frames);
		}
		for (const auto& weak : voices) {
			if (auto voice = weak.lock()) voice->MixInto(effectSum.data(), frames);
		}
		for (size_t i = 0; i < size_t(frames) * 2; ++i) {
			if (music) music[i] = Saturate(musicSum[i]);
			if (effects) effects[i] = Saturate(effectSum[i]);
		}
	}

private:
	void Housekeeping()
	{
		const auto gone = [](const auto& weak) { return weak.expired(); };
		voices.erase(std::remove_if(voices.begin(), voices.end(), gone), voices.end());
		streams.erase(std::remove_if(streams.begin(), streams.end(), gone), streams.end());
	}

	AudioPoint listener;
	std::vector<std::weak_ptr<MixerVoice>> voices;
	std::vector<std::weak_ptr<MixerStream>> streams;
	std::vector<int32_t> musicSum;
	std::vector<int32_t> effectSum;
};

void MixerVoice::MixInto(int32_t* out, uint32_t frames)
{
	if (!current) return;
	// gains in 1/256: volume, then for positional sounds distance and pan
	int32_t gain = std::max(0, config.masterVolume) * std::max(0, config.channelVolume) * 256 / 10000;
	int32_t left = gain;
	int32_t right = gain;
	if (config.spatial) {
		const AudioPoint& l = mixer.GetListenerPosition();
		const double dx = double(config.position.x) - double(l.x);
		const double dy = double(config.position.y) - double(l.y);
		const double distance = std::sqrt(dx * dx + dy * dy);
		const double mute = std::max<double>(1, config.muteDistance);
		const double near = std::max(0.0, 1.0 - distance / mute);
		const double pan = distance > 0 ? dx / distance : 0; // -1 left .. 1 right
		left = int32_t(gain * near * std::min(1.0, 1.0 - pan));
		right = int32_t(gain * near * std::min(1.0, 1.0 + pan));
	}
	const MixerBuffer& buf = *current;
	const size_t length = buf.Frames();
	const uint64_t step = (uint64_t(buf.rate) << 32) / MixerOutput::Rate;
	const int16_t* s = buf.samples.data();
	for (uint32_t i = 0; i < frames; ++i) {
		size_t at = size_t(position >> 32);
		if (at >= length) {
			if (!config.loop) {
				Stop();
				return;
			}
			position -= uint64_t(length) << 32;
			at = size_t(position >> 32);
			if (at >= length) {
				Stop();
				return;
			}
		}
		const size_t next = at + 1 < length ? at + 1 : (config.loop ? 0 : at);
		const int32_t f = int32_t((position >> 16) & 0xFFFF);
		int32_t a;
		int32_t b;
		if (buf.channels == 2) {
			a = s[at * 2] + (((s[next * 2] - s[at * 2]) * f) >> 16);
			b = s[at * 2 + 1] + (((s[next * 2 + 1] - s[at * 2 + 1]) * f) >> 16);
		} else {
			a = s[at] + (((s[next] - s[at]) * f) >> 16);
			b = a;
		}
		out[i * 2] += (a * left) >> 8;
		out[i * 2 + 1] += (b * right) >> 8;
		position += step;
	}
}

}

#include "plugindef.h"

GEMRB_PLUGIN(0x3A1C5E7, "Software Mixer Audio Driver")
PLUGIN_DRIVER(MixerBackend, "mixer")
END_PLUGIN()
