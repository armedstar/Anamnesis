// SPDX-License-Identifier: GPL-3.0-or-later

#include "WavFile.hpp"

#include <cstring>
#include <fstream>

namespace {

struct Reader {
	const uint8_t* data;
	size_t size;
	size_t pos;
	bool ok;

	Reader(const uint8_t* data, size_t size) : data(data), size(size), pos(0), ok(true) {}

	bool need(size_t n) {
		if (!ok || pos + n > size) {
			ok = false;
			return false;
		}
		return true;
	}

	uint16_t u16() {
		if (!need(2))
			return 0;
		uint16_t v = (uint16_t)data[pos] | ((uint16_t)data[pos + 1] << 8);
		pos += 2;
		return v;
	}

	uint32_t u32() {
		if (!need(4))
			return 0;
		uint32_t v = (uint32_t)data[pos]
			| ((uint32_t)data[pos + 1] << 8)
			| ((uint32_t)data[pos + 2] << 16)
			| ((uint32_t)data[pos + 3] << 24);
		pos += 4;
		return v;
	}

	bool id(const char* s) {
		if (!need(4))
			return false;
		bool match = std::memcmp(data + pos, s, 4) == 0;
		pos += 4;
		return match;
	}
};

float decodeSample(const uint8_t* p, int format, int bits) {
	if (format == 3 && bits == 32) {
		float s;
		std::memcpy(&s, p, 4);
		return s;
	}
	if (format != 1)
		return 0.f;
	if (bits == 8)
		return ((int)p[0] - 128) / 128.f;
	if (bits == 16) {
		int16_t s = (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
		return (float)s / 32768.f;
	}
	if (bits == 24) {
		int32_t s = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16));
		if (s & 0x800000)
			s |= ~0xFFFFFF;
		return (float)s / 8388608.f;
	}
	if (bits == 32) {
		uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
		return (float)(int32_t)u / 2147483648.f;
	}
	return 0.f;
}

bool supportedPcm(int format, int bits) {
	if (format == 3)
		return bits == 32;
	if (format == 1)
		return bits == 8 || bits == 16 || bits == 24 || bits == 32;
	return false;
}

} // namespace

bool parseWav(const uint8_t* data, size_t size, WavData& out, std::string& error, int maxSeconds) {
	out = WavData();
	if (!data || size < 12) {
		error = "This is not a WAV file.";
		return false;
	}

	Reader r(data, size);
	if (!r.id("RIFF") || !r.ok) {
		error = "This is not a WAV file.";
		return false;
	}
	(void)r.u32();
	if (!r.id("WAVE")) {
		error = "This is not a WAV file.";
		return false;
	}

	int format = 0;
	int channels = 0;
	int sampleRate = 0;
	int bits = 0;
	int blockAlign = 0;
	bool haveFmt = false;
	const uint8_t* pcm = NULL;
	size_t pcmBytes = 0;

	while (r.ok && r.pos + 8 <= r.size) {
		if (!r.need(8))
			break;
		char chunkId[5] = {};
		std::memcpy(chunkId, r.data + r.pos, 4);
		r.pos += 4;
		uint32_t chunkSize = r.u32();
		if (!r.ok)
			break;
		if (r.pos + (size_t)chunkSize > r.size) {
			error = "This WAV file is truncated.";
			return false;
		}
		const uint8_t* payload = r.data + r.pos;
		size_t next = r.pos + (size_t)chunkSize;
		if (chunkSize & 1)
			next++;
		if (next > r.size)
			next = r.size;

		if (std::memcmp(chunkId, "fmt ", 4) == 0) {
			if (chunkSize < 16) {
				error = "This WAV file is truncated.";
				return false;
			}
			Reader f(payload, chunkSize);
			format = f.u16();
			channels = f.u16();
			sampleRate = (int)f.u32();
			(void)f.u32();
			blockAlign = f.u16();
			bits = f.u16();
			if (format == 0xFFFE) {
				if (chunkSize < 40 || !f.need(24)) {
					error = "This WAV uses an unsupported encoding. Use 8, 16, 24, or 32-bit PCM, or 32-bit float.";
					return false;
				}
				f.pos = 24;
				format = f.u16();
			}
			haveFmt = f.ok;
		}
		else if (std::memcmp(chunkId, "data", 4) == 0 && !pcm) {
			pcm = payload;
			pcmBytes = chunkSize;
		}

		r.pos = next;
	}

	if (!haveFmt || !pcm) {
		error = "This is not a WAV file.";
		return false;
	}
	if (channels < 1 || channels > 16 || sampleRate < 8000 || sampleRate > 384000 || blockAlign < 1) {
		error = "This WAV uses an unsupported encoding. Use 8, 16, 24, or 32-bit PCM, or 32-bit float.";
		return false;
	}
	if (!supportedPcm(format, bits)) {
		error = "This WAV uses an unsupported encoding. Use 8, 16, 24, or 32-bit PCM, or 32-bit float.";
		return false;
	}

	int bytesPerSample = bits / 8;
	if (blockAlign < channels * bytesPerSample) {
		error = "This WAV file is truncated.";
		return false;
	}

	int64_t frames = (int64_t)pcmBytes / blockAlign;
	if (frames <= 0) {
		error = "This WAV file contains no audio.";
		return false;
	}
	if (maxSeconds > 0) {
		int64_t cap = (int64_t)sampleRate * maxSeconds;
		if (frames > cap) {
			frames = cap;
			out.trimmed = true;
		}
	}

	int dstChannels = channels > 1 ? 2 : 1;
	out.sampleRate = sampleRate;
	out.channels = dstChannels;
	out.samples.resize((size_t)frames * (size_t)dstChannels);

	for (int64_t i = 0; i < frames; i++) {
		const uint8_t* frame = pcm + (size_t)i * (size_t)blockAlign;
		for (int c = 0; c < dstChannels; c++) {
			const uint8_t* s = frame + (size_t)c * (size_t)bytesPerSample;
			out.samples[(size_t)i * dstChannels + c] = decodeSample(s, format, bits);
		}
	}
	return true;
}

bool loadWavFile(const std::string& path, WavData& out, std::string& error, int maxSeconds) {
	std::ifstream in(path.c_str(), std::ios::binary);
	if (!in) {
		error = "Could not open the file.";
		return false;
	}
	in.seekg(0, std::ios::end);
	std::streamoff len = in.tellg();
	if (len < 12) {
		error = "This is not a WAV file.";
		return false;
	}
	if (len > 256 * 1024 * 1024) {
		error = "That file is too large. Sampler keeps up to 60 seconds.";
		return false;
	}
	in.seekg(0, std::ios::beg);
	std::vector<uint8_t> bytes((size_t)len);
	in.read((char*)bytes.data(), (std::streamsize)len);
	if (!in) {
		error = "Could not read the file.";
		return false;
	}
	return parseWav(bytes.data(), bytes.size(), out, error, maxSeconds);
}
