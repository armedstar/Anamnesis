// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone checks for the WAV reader. Not part of the plugin build.

#include "WavFile.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int failures = 0;

static void expect(bool cond, const char* message) {
	if (!cond) {
		std::printf("FAIL %s\n", message);
		failures++;
	}
}

static void push16(std::vector<uint8_t>& b, uint16_t v) {
	b.push_back((uint8_t)(v & 0xff));
	b.push_back((uint8_t)((v >> 8) & 0xff));
}

static void push32(std::vector<uint8_t>& b, uint32_t v) {
	b.push_back((uint8_t)(v & 0xff));
	b.push_back((uint8_t)((v >> 8) & 0xff));
	b.push_back((uint8_t)((v >> 16) & 0xff));
	b.push_back((uint8_t)((v >> 24) & 0xff));
}

static void finishRiff(std::vector<uint8_t>& b) {
	uint32_t size = (uint32_t)b.size() - 8;
	b[4] = (uint8_t)(size & 0xff);
	b[5] = (uint8_t)((size >> 8) & 0xff);
	b[6] = (uint8_t)((size >> 16) & 0xff);
	b[7] = (uint8_t)((size >> 24) & 0xff);
}

static std::vector<uint8_t> riffHeader() {
	std::vector<uint8_t> b;
	b.insert(b.end(), {'R', 'I', 'F', 'F'});
	push32(b, 0);
	b.insert(b.end(), {'W', 'A', 'V', 'E'});
	return b;
}

static void checkClose(float got, float want, const char* message) {
	expect(std::fabs(got - want) < 0.0005f, message);
}

static void testPcm16Mono() {
	std::vector<uint8_t> b = riffHeader();
	b.insert(b.end(), {'f', 'm', 't', ' '});
	push32(b, 16);
	push16(b, 1);
	push16(b, 1);
	push32(b, 44100);
	push32(b, 44100 * 2);
	push16(b, 2);
	push16(b, 16);
	b.insert(b.end(), {'d', 'a', 't', 'a'});
	push32(b, 8);
	push16(b, 0);
	push16(b, 16384);
	push16(b, (uint16_t)-32768);
	push16(b, 32767);
	finishRiff(b);

	WavData wav;
	std::string error;
	expect(parseWav(b.data(), b.size(), wav, error, 60), "pcm16 parses");
	expect(wav.channels == 1, "pcm16 channels");
	expect(wav.sampleRate == 44100, "pcm16 rate");
	expect(wav.frames() == 4, "pcm16 frames");
	expect(!wav.trimmed, "pcm16 not trimmed");
	checkClose(wav.samples[0], 0.f, "pcm16 0");
	checkClose(wav.samples[1], 0.5f, "pcm16 0.5");
	checkClose(wav.samples[2], -1.f, "pcm16 -1");
	checkClose(wav.samples[3], 32767.f / 32768.f, "pcm16 almost 1");
}

static void testStereoJunkAndPad() {
	std::vector<uint8_t> b = riffHeader();
	b.insert(b.end(), {'J', 'U', 'N', 'K'});
	push32(b, 1);
	b.push_back(0x7f);
	b.push_back(0x00);
	b.insert(b.end(), {'f', 'm', 't', ' '});
	push32(b, 16);
	push16(b, 1);
	push16(b, 2);
	push32(b, 48000);
	push32(b, 48000 * 4);
	push16(b, 4);
	push16(b, 16);
	b.insert(b.end(), {'d', 'a', 't', 'a'});
	push32(b, 8);
	push16(b, 16384);
	push16(b, -16384);
	push16(b, 0);
	push16(b, 32767);
	finishRiff(b);

	WavData wav;
	std::string error;
	expect(parseWav(b.data(), b.size(), wav, error, 60), "stereo parses");
	expect(wav.channels == 2, "stereo channels");
	expect(wav.frames() == 2, "stereo frames");
	checkClose(wav.samples[0], 0.5f, "stereo L");
	checkClose(wav.samples[1], -0.5f, "stereo R");
	checkClose(wav.samples[2], 0.f, "stereo L2");
}

static void testFloat32() {
	std::vector<uint8_t> b = riffHeader();
	b.insert(b.end(), {'f', 'm', 't', ' '});
	push32(b, 16);
	push16(b, 3);
	push16(b, 1);
	push32(b, 22050);
	push32(b, 22050 * 4);
	push16(b, 4);
	push16(b, 32);
	float sample = -0.25f;
	b.insert(b.end(), {'d', 'a', 't', 'a'});
	push32(b, 4);
	const uint8_t* raw = (const uint8_t*)&sample;
	b.insert(b.end(), raw, raw + 4);
	finishRiff(b);

	WavData wav;
	std::string error;
	expect(parseWav(b.data(), b.size(), wav, error, 60), "float parses");
	expect(wav.frames() == 1, "float frames");
	checkClose(wav.samples[0], -0.25f, "float value");
}

static void testPcm24() {
	std::vector<uint8_t> b = riffHeader();
	b.insert(b.end(), {'f', 'm', 't', ' '});
	push32(b, 16);
	push16(b, 1);
	push16(b, 1);
	push32(b, 48000);
	push32(b, 48000 * 3);
	push16(b, 3);
	push16(b, 24);
	b.insert(b.end(), {'d', 'a', 't', 'a'});
	push32(b, 3);
	b.push_back(0x00);
	b.push_back(0x00);
	b.push_back(0x40);
	finishRiff(b);

	WavData wav;
	std::string error;
	expect(parseWav(b.data(), b.size(), wav, error, 60), "pcm24 parses");
	checkClose(wav.samples[0], 0.5f, "pcm24 0.5");
}

static void testExtensible() {
	std::vector<uint8_t> b = riffHeader();
	b.insert(b.end(), {'f', 'm', 't', ' '});
	push32(b, 40);
	push16(b, 0xFFFE);
	push16(b, 1);
	push32(b, 8000);
	push32(b, 8000 * 2);
	push16(b, 2);
	push16(b, 16);
	push16(b, 22);
	push16(b, 16);
	push32(b, 0);
	// KSDATAFORMAT_SUBTYPE_PCM
	push16(b, 1);
	push16(b, 0);
	push16(b, 0);
	push16(b, 0x0010);
	b.push_back(0x80);
	b.push_back(0x00);
	b.push_back(0x00);
	b.push_back(0xaa);
	b.push_back(0x00);
	b.push_back(0x38);
	b.push_back(0x9b);
	b.push_back(0x71);
	b.insert(b.end(), {'d', 'a', 't', 'a'});
	push32(b, 2);
	push16(b, 16384);
	finishRiff(b);

	WavData wav;
	std::string error;
	expect(parseWav(b.data(), b.size(), wav, error, 60), error.c_str());
	expect(wav.frames() == 1, "extensible frames");
	checkClose(wav.samples[0], 0.5f, "extensible value");
}

static void testTrim() {
	std::vector<uint8_t> b = riffHeader();
	b.insert(b.end(), {'f', 'm', 't', ' '});
	push32(b, 16);
	push16(b, 1);
	push16(b, 1);
	push32(b, 8000);
	push32(b, 16000);
	push16(b, 2);
	push16(b, 16);
	int frames = 8000 * 2;
	b.insert(b.end(), {'d', 'a', 't', 'a'});
	push32(b, (uint32_t)frames * 2);
	for (int i = 0; i < frames; i++)
		push16(b, 1000);
	finishRiff(b);

	WavData wav;
	std::string error;
	expect(parseWav(b.data(), b.size(), wav, error, 1), "trim parses");
	expect(wav.trimmed, "trim flag");
	expect(wav.frames() == 8000, "trim keeps one second");
}

static void testReject() {
	WavData wav;
	std::string error;
	const uint8_t junk[] = {'n', 'o', 'p', 'e', 'n', 'o', 'p', 'e', 'n', 'o', 'p', 'e'};
	expect(!parseWav(junk, sizeof junk, wav, error, 60), "rejects non-wav");
	expect(!parseWav(NULL, 0, wav, error, 60), "rejects empty");
}

int main() {
	testPcm16Mono();
	testStereoJunkAndPad();
	testFloat32();
	testPcm24();
	testExtensible();
	testTrim();
	testReject();
	if (failures) {
		std::printf("%d failed\n", failures);
		return 1;
	}
	std::printf("wav tests passed\n");
	return 0;
}
