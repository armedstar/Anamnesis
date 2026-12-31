// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <vector>
#include <stdint.h>

// Interleaved samples in the range -1..1.
struct WavData {
	std::vector<float> samples;
	int channels = 0;
	int sampleRate = 0;
	// True when the file was longer than the import limit and only the start was kept.
	bool trimmed = false;

	int frames() const {
		if (channels <= 0)
			return 0;
		return (int)(samples.size() / (size_t)channels);
	}
};

// maxSeconds <= 0 keeps the whole file. A positive limit keeps the start of longer files.
bool parseWav(const uint8_t* data, size_t size, WavData& out, std::string& error, int maxSeconds = 60);
bool loadWavFile(const std::string& path, WavData& out, std::string& error, int maxSeconds = 60);
