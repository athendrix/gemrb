// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ValhallaDisplay.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace GemRB {
namespace Valhalla {

	namespace {

		constexpr int MaxSide = 8192;

		std::string Trim(const std::string& v)
		{
			const size_t a = v.find_first_not_of(" \t\r");
			const size_t b = v.find_last_not_of(" \t\r");
			return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
		}

		// "[W, H]" with two whole numbers in 1..MaxSide
		bool ParsePair(const std::string& value, Size& out)
		{
			const std::string v = Trim(value);
			if (v.size() < 5 || v.front() != '[' || v.back() != ']') return false;
			const std::string inner = v.substr(1, v.size() - 2);
			const size_t comma = inner.find(',');
			if (comma == std::string::npos) return false;
			const auto number = [](const std::string& s, int& n) {
				const std::string t = Trim(s);
				if (t.empty() || t.size() > 5 || t.find_first_not_of("0123456789") != std::string::npos) return false;
				n = std::atoi(t.c_str());
				return n >= 1 && n <= MaxSide;
			};
			int w = 0;
			int h = 0;
			if (!number(inner.substr(0, comma), w) || !number(inner.substr(comma + 1), h)) return false;
			out = Size(w, h);
			return true;
		}

	}

	DisplaySpec ParseManifestDisplay(const std::string& toml, DisplaySpec spec)
	{
		bool inDisplay = false;
		size_t at = 0;
		while (at < toml.size()) {
			size_t end = toml.find('\n', at);
			if (end == std::string::npos) end = toml.size();
			std::string line = toml.substr(at, end - at);
			at = end + 1;
			const size_t hash = line.find('#');
			if (hash != std::string::npos) line.resize(hash);
			line = Trim(line);
			if (line.empty()) continue;
			if (line.front() == '[') {
				inDisplay = line == "[display]";
				continue;
			}
			if (!inDisplay) continue;
			const size_t eq = line.find('=');
			if (eq == std::string::npos) continue;
			const std::string key = Trim(line.substr(0, eq));
			const std::string value = line.substr(eq + 1);
			Size size;
			if (!ParsePair(value, size)) continue;
			if (key == "logical_size") {
				spec.logical = size;
			} else if (key == "min_size") {
				spec.min = size;
			} else if (key == "max_size") {
				spec.max = size;
			}
		}
		// usable whatever the file said
		spec.min.w = std::min(spec.min.w, spec.max.w);
		spec.min.h = std::min(spec.min.h, spec.max.h);
		return spec;
	}

	Size ScreenForDisplay(const Size& display, const DisplaySpec& spec, const Size& gameMin, int pixelScale)
	{
		double w = display.w;
		double h = display.h;
		if (display.w <= 0 || display.h <= 0 || display.w > MaxSide || display.h > MaxSide) {
			w = spec.logical.w;
			h = spec.logical.h;
		}
		const int k = std::max(1, std::min(pixelScale, 8));
		w /= k;
		h /= k;
		// at least the game's (and the ROM's) smallest screen, the aspect kept: the host fits the frame
		const double needW = std::max(gameMin.w, spec.min.w);
		const double needH = std::max(gameMin.h, spec.min.h);
		const double grow = std::max({ 1.0, needW / w, needH / h });
		w *= grow;
		h *= grow;
		// at most max_size (fb_present's limit), the aspect kept as far as the minimum allows
		const double shrink = std::min({ 1.0, spec.max.w / w, spec.max.h / h });
		w *= shrink;
		h *= shrink;
		const auto side = [](double v, double lo, int hi) {
			const int n = int(std::ceil(v - 1e-6));
			return std::min(std::max(n, int(lo)), hi);
		};
		return Size(side(w, std::min<double>(needW, spec.max.w), spec.max.w), side(h, std::min<double>(needH, spec.max.h), spec.max.h));
	}

	Point PointerToFrame(int16_t x, int16_t y, uint8_t xFrac, uint8_t yFrac, const Size& frame, const Size& logical)
	{
		if (frame.w <= 0 || frame.h <= 0 || logical.w <= 0 || logical.h <= 0) return Point();
		// the safe area, as the host computes it for this frame (valhalla_format Display::safe_area)
		const double k = std::min(double(frame.w) / logical.w, double(frame.h) / logical.h);
		const double ox = (frame.w - logical.w * k) * 0.5;
		const double oy = (frame.h - logical.h * k) * 0.5;
		const double fx = ox + (x + xFrac / 256.0) * k;
		const double fy = oy + (y + yFrac / 256.0) * k;
		return Point(int(std::floor(std::min(std::max(fx, -1.0), double(frame.w)))), int(std::floor(std::min(std::max(fy, -1.0), double(frame.h)))));
	}

	void FrameToPointer(const Point& p, const Size& frame, const Size& logical, int16_t& x, int16_t& y, uint8_t& xFrac, uint8_t& yFrac)
	{
		const double k = std::min(double(frame.w) / logical.w, double(frame.h) / logical.h);
		const double ox = (frame.w - logical.w * k) * 0.5;
		const double oy = (frame.h - logical.h * k) * 0.5;
		const auto split = [](double v, int16_t& whole, uint8_t& frac) {
			const double f = std::floor(v);
			whole = int16_t(f);
			frac = uint8_t(std::min(255.0, std::floor((v - f) * 256.0)));
		};
		split((p.x + 0.5 - ox) / k, x, xFrac);
		split((p.y + 0.5 - oy) / k, y, yFrac);
	}

}
}
