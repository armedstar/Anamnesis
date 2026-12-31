// SPDX-License-Identifier: GPL-3.0-or-later

#include "plugin.hpp"
#include "WavFile.hpp"

#include <osdialog.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <stdexcept>

static const int PEAK_BINS = 240;
static const float MAX_SECONDS = 60.f;
// Eurorack audio is typically ±5V. Patches can be hotter, so saves keep ±10V.
static const float AUDIO_VOLTS = 5.f;
static const float SAVE_VOLTS = 10.f;


struct Theme {
	NVGcolor ink;
	NVGcolor dim;
	NVGcolor button;
	NVGcolor buttonHover;
	NVGcolor buttonText;
	NVGcolor rec;
	NVGcolor play;
	NVGcolor loop;
	NVGcolor track;
	NVGcolor activeFill;
	NVGcolor activeText;
	NVGcolor screen;
	NVGcolor screenEdge;
	NVGcolor wave;
	NVGcolor waveRec;
	NVGcolor playhead;
	NVGcolor hint;
};


static Theme themeColors() {
	Theme t;
	t.ink = nvgRGB(0x1a, 0x12, 0x0c);
	t.dim = nvgRGB(0xc8, 0xc8, 0xc8);
	t.button = nvgRGB(0x1f, 0x1f, 0x1f);
	t.buttonHover = nvgRGB(0x2c, 0x2c, 0x2c);
	t.buttonText = nvgRGB(0xf5, 0xf5, 0xf5);
	t.track = nvgRGB(0x1f, 0x1f, 0x1f);
	t.activeFill = nvgRGB(0x2c, 0x2c, 0x2c);
	t.activeText = nvgRGB(0xf5, 0xf5, 0xf5);
	t.rec = nvgRGB(0xfe, 0x00, 0x00);
	t.play = nvgRGB(0x2f, 0xbe, 0x1c);
	t.loop = nvgRGB(0x5c, 0xc8, 0xff);
	t.screen = nvgRGB(0x00, 0x00, 0x00);
	t.screenEdge = nvgRGB(0x00, 0x00, 0x00);
	t.wave = nvgRGB(0xe4, 0xbb, 0xff);
	t.waveRec = nvgRGB(0xf0, 0xc8, 0xff);
	t.playhead = nvgRGB(0xf5, 0xf5, 0xf5);
	t.hint = nvgRGB(0x9a, 0x9a, 0x9a);
	return t;
}


static std::shared_ptr<Font> panelFont() {
	static std::shared_ptr<Font> font;
	if (!font)
		font = APP->window->loadFont(asset::plugin(pluginInstance, "res/K2D-Regular.ttf"));
	return font;
}


static void drawLabel(NVGcontext* vg, Vec pos, float size, int align, NVGcolor color, const std::string& text, float spacing = 0.f) {
	std::shared_ptr<Font> font = panelFont();
	if (!font || text.empty())
		return;
	nvgFontFaceId(vg, font->handle);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgTextLetterSpacing(vg, spacing);
	nvgFillColor(vg, color);
	nvgText(vg, pos.x, pos.y, text.c_str(), NULL);
}


static std::string formatTime(double seconds) {
	if (!(seconds > 0.0))
		seconds = 0.0;
	int centis = (int)std::floor(seconds * 100.0 + 0.5);
	int frac = centis % 100;
	int whole = centis / 100;
	int mins = whole / 60;
	int secs = whole % 60;
	if (mins > 99)
		mins = 99;
	return string::f("%02d:%02d:%02d", mins, secs, frac);
}


struct Clip {
	std::vector<float> samples;
	int channels = 1;
	float sampleRate = 48000.f;

	int frames() const {
		if (channels <= 0)
			return 0;
		return (int)(samples.size() / (size_t)channels);
	}

	void clear() {
		samples.clear();
		channels = 1;
		sampleRate = 48000.f;
	}
};


struct Sampler : Module {
	// One computer input, resampled onto the engine thread.
	// The ring buffer has a single producer (the device callback) and a single consumer (process).
	struct InputPort : audio::Port {
		dsp::SampleRateConverter<1> converter;
		dsp::RingBuffer<float, 16384> ring;
		float converted[8192];
		std::atomic<float> engineRate{48000.f};
		std::atomic<bool> running{false};
		int converterInRate = 0;
		int converterOutRate = 0;
		int underruns = 0;
		float held = 0.f;

		InputPort() {
			maxInputs = 1;
			maxOutputs = 0;
			// Port() opens the default device. Release it until the user picks an input,
			// so the module does not take over the output device on its own.
			setDeviceId(-1);
		}

		void processInput(const float* input, int inputStride, int frames) override {
			if (!running.load() || !input || frames <= 0 || inputStride <= 0)
				return;

			int outRate = (int)std::lround((double)engineRate.load());
			int inRate = (int)std::lround((double)getSampleRate());
			if (outRate < 8000)
				outRate = 48000;
			if (inRate < 8000)
				inRate = outRate;
			if (inRate != converterInRate || outRate != converterOutRate) {
				converter.setRates(inRate, outRate);
				converterInRate = inRate;
				converterOutRate = outRate;
			}

			int consumed = 0;
			while (consumed < frames) {
				int inFrames = frames - consumed;
				int outFrames = 8192;
				converter.process(input + (size_t)consumed * (size_t)inputStride, inputStride, &inFrames, converted, 1, &outFrames);
				if (inFrames <= 0)
					break;
				consumed += inFrames;
				for (int i = 0; i < outFrames; i++) {
					if (ring.full())
						break;
					float x = converted[i];
					if (!std::isfinite(x))
						x = 0.f;
					ring.push(x);
				}
			}
		}

		void onStartStream() override {
			ring.clear();
			running.store(true);
		}

		void onStopStream() override {
			running.store(false);
		}

		// Full-scale digital audio becomes ±5V, the same scale as an imported file.
		float read() {
			if (!running.load())
				return 0.f;
			while (ring.size() > 2048 && !ring.empty())
				ring.shift();
			if (ring.empty()) {
				underruns++;
				if (underruns > 128)
					held = 0.f;
				return held * AUDIO_VOLTS;
			}
			underruns = 0;
			held = ring.shift();
			return held * AUDIO_VOLTS;
		}
	};

	enum ParamId {
		SOURCE_PARAM,
		RECORD_PARAM,
		PLAY_PARAM,
		LOOP_PARAM,
		PARAMS_LEN
	};
	enum InputId {
		PLAY_INPUT,
		LOOP_INPUT,
		INPUTS_LEN
	};
	enum OutputId {
		LEFT_OUTPUT,
		RIGHT_OUTPUT,
		OUTPUTS_LEN
	};

	struct Snapshot {
		uint32_t knownGeneration = 0;
		uint32_t generation = 0;
		bool recording = false;
		bool fileMode = false;
		bool empty = true;
		bool copiedSamples = false;
		bool grow = false;
		float playhead = -1.f;
		int channels = 1;
		std::string caption;
		std::string time;
		std::string hint;
		std::vector<float> peakMin;
		std::vector<float> peakMax;
		std::vector<uint8_t> peakUsed;
		std::vector<float> samples;
	};

	Sampler() {
		config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, 0);

		configSwitch(SOURCE_PARAM, 0.f, 1.f, 0.f, "Source", {"Input", "File"});
		getParamQuantity(SOURCE_PARAM)->description = "Input uses the selected computer input. File plays an imported WAV.";
		getParamQuantity(SOURCE_PARAM)->randomizeEnabled = false;

		configButton(RECORD_PARAM, "Record");
		getParamQuantity(RECORD_PARAM)->description = "Start or stop recording. The R key does the same while the mouse is over the module or the module is selected.";
		configButton(PLAY_PARAM, "Play");
		getParamQuantity(PLAY_PARAM)->description = "Play from the beginning. Click again to stop. A trigger always restarts. Space starts and stops playback.";
		configSwitch(LOOP_PARAM, 0.f, 1.f, 0.f, "Loop", {"Off", "On"});
		getParamQuantity(LOOP_PARAM)->description = "Repeat until loop is turned off. Playback then finishes the current pass. The L key toggles loop.";
		getParamQuantity(LOOP_PARAM)->randomizeEnabled = false;

		configInput(PLAY_INPUT, "Play trigger");
		getInputInfo(PLAY_INPUT)->description = "Trigger to play from the beginning.";
		configInput(LOOP_INPUT, "Loop trigger");
		getInputInfo(LOOP_INPUT)->description = "Trigger to toggle looping.";

		configOutput(LEFT_OUTPUT, "Left");
		configOutput(RIGHT_OUTPUT, "Right");
	}

	bool isRecording() const {
		return recording.load();
	}

	bool isPlaying() const {
		return playing.load();
	}

	void snapshot(Snapshot& s) {
		std::lock_guard<std::mutex> lock(mutex);
		int source = sourceIndex();
		bool fileMode = source == 1;
		s.fileMode = fileMode;
		s.recording = recording.load();
		s.generation = generation;
		s.copiedSamples = false;
		s.grow = false;
		s.samples.clear();

		if (s.recording) {
			s.grow = true;
			s.empty = false;
			s.caption = "RECORDING";
			s.hint = "";
			s.peakMin = recMin;
			s.peakMax = recMax;
			s.peakUsed = recUsed;
			double elapsed = take.sampleRate > 0.f ? (double)take.frames() / (double)take.sampleRate : 0.0;
			s.time = formatTime(elapsed);
			s.playhead = maxFrames > 0 ? (float)take.frames() / (float)maxFrames : 0.f;
			if (s.playhead < 0.f)
				s.playhead = 0.f;
			if (s.playhead > 1.f)
				s.playhead = 1.f;
			return;
		}

		Clip& clip = fileMode ? fileClip : take;
		int frames = clip.frames();
		s.empty = frames <= 0;
		s.hint = "";
		if (s.empty)
			s.hint = fileMode ? "DROP A WAV FILE" : (inputPort.getDeviceId() < 0 ? "SELECT AN INPUT" : "READY TO RECORD");
		if (fileMode)
			s.caption = fileLabel.empty() ? (s.empty ? "" : "FILE") : fileLabel;
		else
			s.caption = s.empty ? "" : "INPUT";

		double duration = (frames > 0 && clip.sampleRate > 0.f) ? (double)frames / (double)clip.sampleRate : 0.0;
		s.playhead = -1.f;
		if (playing.load() && frames > 0 && clip.sampleRate > 0.f) {
			double elapsed = playPos / (double)clip.sampleRate;
			if (elapsed < 0.0)
				elapsed = 0.0;
			s.playhead = (float)(playPos / (double)frames);
			if (s.playhead < 0.f)
				s.playhead = 0.f;
			if (s.playhead > 1.f)
				s.playhead = 1.f;
			s.time = formatTime(elapsed);
		}
		else {
			s.time = formatTime(duration);
		}

		if (s.knownGeneration != generation) {
			s.samples = clip.samples;
			s.channels = clip.channels > 0 ? clip.channels : 1;
			s.copiedSamples = true;
		}
	}

	void loadWav(const std::string& path) {
		WavData data;
		std::string error;
		if (!loadWavFile(path, data, error, (int)MAX_SECONDS)) {
			osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK, error.c_str());
			return;
		}

		Clip clip;
		clip.channels = data.channels > 1 ? 2 : 1;
		clip.sampleRate = (float)data.sampleRate;
		clip.samples.resize(data.samples.size());
		for (size_t i = 0; i < data.samples.size(); i++)
			clip.samples[i] = data.samples[i] * AUDIO_VOLTS;

		std::string label = system::getStem(path);
		if (label.empty())
			label = system::getFilename(path);
		label = string::ellipsize(label, 14);

		{
			std::lock_guard<std::mutex> lock(mutex);
			fileClip = std::move(clip);
			filePath = path;
			fileLabel = label;
			recording.store(false);
			playing.store(false);
			playPos = 0.0;
			params[SOURCE_PARAM].setValue(1.f);
			lastSource = 1;
			generation++;
		}

		if (data.trimmed) {
			osdialog_message(OSDIALOG_INFO, OSDIALOG_OK,
				"The file is longer than 60 seconds. Imported the first 60 seconds.");
		}
	}

	void togglePlayback() {
		std::lock_guard<std::mutex> lock(mutex);
		if (recording.load())
			return;
		if (playing.load()) {
			playing.store(false);
			playPos = 0.0;
		}
		else {
			startPlayback();
		}
	}

	void toggleRecording() {
		std::lock_guard<std::mutex> lock(mutex);
		if (recording.load())
			stopRecording();
		else
			beginRecording(APP->engine->getSampleRate());
	}

	void toggleLoop() {
		float next = params[LOOP_PARAM].getValue() > 0.5f ? 0.f : 1.f;
		params[LOOP_PARAM].setValue(next);
	}

	void stopAll() {
		std::lock_guard<std::mutex> lock(mutex);
		if (recording.load())
			stopRecording();
		playing.store(false);
		playPos = 0.0;
		params[LOOP_PARAM].setValue(0.f);
	}

	void clearActive() {
		std::lock_guard<std::mutex> lock(mutex);
		recording.store(false);
		playing.store(false);
		playPos = 0.0;
		if (sourceIndex() == 1) {
			fileClip.clear();
			filePath.clear();
			fileLabel.clear();
		}
		else {
			take.clear();
		}
		generation++;
	}

	std::string fileDirectory() {
		std::lock_guard<std::mutex> lock(mutex);
		if (filePath.empty())
			return "";
		return system::getDirectory(filePath);
	}

	std::string fileMenuLabel() {
		std::lock_guard<std::mutex> lock(mutex);
		if (filePath.empty())
			return fileClip.frames() > 0 ? "File loaded" : "No file loaded";
		return system::getFilename(filePath);
	}

	void onReset(const ResetEvent& e) override {
		Module::onReset(e);
		std::lock_guard<std::mutex> lock(mutex);
		recording.store(false);
		playing.store(false);
		playPos = 0.0;
		lastSource = -1;
	}

	void onSampleRateChange(const SampleRateChangeEvent& e) override {
		std::lock_guard<std::mutex> lock(mutex);
		if (recording.load()) {
			recording.store(false);
			generation++;
		}
		(void)e;
	}

	json_t* dataToJson() override {
		Clip takeCopy;
		Clip fileCopy;
		std::string path;
		{
			std::lock_guard<std::mutex> lock(mutex);
			takeCopy = take;
			fileCopy = fileClip;
			path = filePath;
		}

		json_t* root = json_object();
		json_object_set_new(root, "audioInput", inputPort.toJson());
		json_object_set_new(root, "midi", midiInput.toJson());
		if (!path.empty()) {
			json_t* pathJ = json_string(path.c_str());
			if (pathJ)
				json_object_set_new(root, "filePath", pathJ);
		}
		if (json_t* takeJ = encodeClip(takeCopy))
			json_object_set_new(root, "take", takeJ);
		if (json_t* fileJ = encodeClip(fileCopy))
			json_object_set_new(root, "file", fileJ);
		return root;
	}

	void dataFromJson(json_t* rootJ) override {
		if (!json_is_object(rootJ))
			return;

		json_t* audioJ = json_object_get(rootJ, "audioInput");
		if (json_is_object(audioJ))
			inputPort.fromJson(audioJ);

		json_t* midiJ = json_object_get(rootJ, "midi");
		if (json_is_object(midiJ))
			midiInput.fromJson(midiJ);

		std::string path;
		json_t* pathJ = json_object_get(rootJ, "filePath");
		if (json_is_string(pathJ))
			path = json_string_value(pathJ);

		Clip newTake;
		Clip newFile;
		bool gotTake = decodeClip(json_object_get(rootJ, "take"), newTake);
		bool gotFile = decodeClip(json_object_get(rootJ, "file"), newFile);

		std::string label;
		if (!path.empty()) {
			label = system::getStem(path);
			if (label.empty())
				label = system::getFilename(path);
			label = string::ellipsize(label, 14);
		}

		std::lock_guard<std::mutex> lock(mutex);
		if (gotTake)
			take = std::move(newTake);
		if (gotFile)
			fileClip = std::move(newFile);
		filePath = path;
		fileLabel = label;
		recording.store(false);
		playing.store(false);
		playPos = 0.0;
		lastSource = -1;
		generation++;
	}

	void process(const ProcessArgs& args) override {
		// The UI reads the clips from another thread. Hold the mutex for the
		// whole sample so a load or a waveform copy never sees a half-written take.
		std::lock_guard<std::mutex> lock(mutex);
		inputPort.engineRate.store(args.sampleRate);

		if (recordButtonTrig.process(params[RECORD_PARAM].getValue())) {
			if (recording.load())
				stopRecording();
			else
				beginRecording(args.sampleRate);
		}

		// The button stops a take that's already running. A trigger always
		// restarts from the beginning, so a clock can retrigger the sample.
		if (playButtonTrig.process(params[PLAY_PARAM].getValue())) {
			if (playing.load() && !recording.load()) {
				playing.store(false);
				playPos = 0.0;
			}
			else {
				startPlayback();
			}
		}
		if (playInputTrig.process(inputs[PLAY_INPUT].getVoltage()))
			startPlayback();

		if (loopInputTrig.process(inputs[LOOP_INPUT].getVoltage())) {
			float next = params[LOOP_PARAM].getValue() > 0.5f ? 0.f : 1.f;
			params[LOOP_PARAM].setValue(next);
		}

		// A note-on from the selected controller restarts playback, same as the play trigger.
		// Transport keys are ignored here: on the computer keyboard, X, R, and L are also notes,
		// and those notes would start the sample again right after the shortcut stopped it.
		midi::Message msg;
		for (int n = 0; n < 16 && midiInput.tryPop(&msg, args.frame); n++) {
			if (msg.getStatus() == 0x9 && msg.getValue() > 0 && !midiPlaySuppressed())
				startPlayback();
		}

		int source = sourceIndex();
		if (lastSource >= 0 && source != lastSource && playing.load()) {
			playPos = 0.0;
			Clip& clip = source == 1 ? fileClip : take;
			if (clip.frames() <= 0)
				playing.store(false);
		}
		lastSource = source;

		float input = inputPort.read();
		if (!std::isfinite(input))
			input = 0.f;

		if (recording.load()) {
			if (take.frames() >= maxFrames)
				stopRecording();
			else
				appendTakeSample(input);
		}

		float left = 0.f;
		float right = 0.f;
		if (playing.load())
			renderPlayback(args.sampleRate, left, right);

		outputs[LEFT_OUTPUT].setVoltage(left);
		outputs[RIGHT_OUTPUT].setVoltage(right);
	}

private:
	Clip take;
	Clip fileClip;
	std::string filePath;
	std::string fileLabel;
	std::vector<float> recMin;
	std::vector<float> recMax;
	std::vector<uint8_t> recUsed;
	int maxFrames = 1;
	int lastSource = -1;
	uint32_t generation = 0;
	double playPos = 0.0;
	std::atomic<bool> recording{false};
	std::atomic<bool> playing{false};
	std::mutex mutex;

public:
	InputPort inputPort;
	midi::InputQueue midiInput;
	std::atomic<bool> suppressMidiPlay{false};
	std::atomic<double> ignoreMidiUntil{0.0};

	bool midiPlaySuppressed() {
		if (suppressMidiPlay.load())
			return true;
		return system::getTime() < ignoreMidiUntil.load();
	}

	void suppressMidiFromTransportKeys(bool held) {
		suppressMidiPlay.store(held);
	}

	void ignoreMidiBriefly() {
		ignoreMidiUntil.store(system::getTime() + 0.15);
	}

private:
	dsp::SchmittTrigger recordButtonTrig;
	dsp::SchmittTrigger playButtonTrig;
	dsp::SchmittTrigger playInputTrig;
	dsp::SchmittTrigger loopInputTrig;

	int sourceIndex() {
		return (int)std::round(params[SOURCE_PARAM].getValue());
	}

	void beginRecording(float sampleRate) {
		playing.store(false);
		playPos = 0.0;
		params[SOURCE_PARAM].setValue(0.f);
		lastSource = 0;
		take.clear();
		take.channels = 1;
		take.sampleRate = sampleRate > 0.f ? sampleRate : 48000.f;
		maxFrames = std::max(1, (int)std::lround((double)take.sampleRate * (double)MAX_SECONDS));
		take.samples.reserve((size_t)maxFrames);
		recMin.assign(PEAK_BINS, 0.f);
		recMax.assign(PEAK_BINS, 0.f);
		recUsed.assign(PEAK_BINS, 0);
		generation++;
		recording.store(true);
	}

	void stopRecording() {
		recording.store(false);
		generation++;
	}

	void appendTakeSample(float x) {
		take.samples.push_back(x);
		if ((int)recUsed.size() != PEAK_BINS || maxFrames <= 0)
			return;
		int frame = take.frames() - 1;
		int bin = (int)((int64_t)frame * PEAK_BINS / maxFrames);
		if (bin < 0)
			bin = 0;
		if (bin >= PEAK_BINS)
			bin = PEAK_BINS - 1;
		if (!recUsed[bin]) {
			recMin[bin] = x;
			recMax[bin] = x;
			recUsed[bin] = 1;
		}
		else {
			if (x < recMin[bin])
				recMin[bin] = x;
			if (x > recMax[bin])
				recMax[bin] = x;
		}
	}

	void startPlayback() {
		if (recording.load())
			return;
		Clip& clip = sourceIndex() == 1 ? fileClip : take;
		if (clip.frames() <= 0)
			return;
		playPos = 0.0;
		playing.store(true);
	}

	void renderPlayback(float engineRate, float& left, float& right) {
		Clip& clip = sourceIndex() == 1 ? fileClip : take;
		int channels = clip.channels;
		int frames = clip.frames();
		if (frames <= 0 || channels <= 0 || !(clip.sampleRate > 0.f) || !(engineRate > 0.f)) {
			playing.store(false);
			left = 0.f;
			right = 0.f;
			return;
		}

		double pos = playPos;
		if (pos < 0.0)
			pos = 0.0;
		if (pos >= frames)
			pos = (double)frames - 1.0;
		int i0 = (int)pos;
		int i1 = i0 + 1;
		float frac = (float)(pos - (double)i0);
		bool loop = params[LOOP_PARAM].getValue() > 0.5f;
		if (i1 >= frames) {
			if (loop)
				i1 = 0;
			else {
				i1 = i0;
				frac = 0.f;
			}
		}

		float l0 = clip.samples[(size_t)i0 * (size_t)channels];
		float l1 = clip.samples[(size_t)i1 * (size_t)channels];
		float r0 = channels > 1 ? clip.samples[(size_t)i0 * (size_t)channels + 1] : l0;
		float r1 = channels > 1 ? clip.samples[(size_t)i1 * (size_t)channels + 1] : l1;
		left = l0 + (l1 - l0) * frac;
		right = r0 + (r1 - r0) * frac;

		if (!loop) {
			double fade = 0.0015 * (double)clip.sampleRate;
			if ((double)frames > fade * 4.0) {
				float env = 1.f;
				if (pos < fade)
					env = (float)(pos / fade);
				double remain = (double)frames - pos;
				if (remain < fade) {
					float tail = (float)(remain / fade);
					if (tail < env)
						env = tail;
				}
				left *= env;
				right *= env;
			}
		}

		playPos += (double)clip.sampleRate / (double)engineRate;
		if (playPos >= (double)frames) {
			if (loop)
				playPos = std::fmod(playPos, (double)frames);
			else {
				playing.store(false);
				playPos = 0.0;
			}
		}
	}

	json_t* encodeClip(const Clip& clip) {
		int frames = clip.frames();
		if (frames <= 0 || clip.channels <= 0)
			return NULL;
		size_t count = clip.samples.size();
		std::vector<uint8_t> bytes(count * 2);
		for (size_t i = 0; i < count; i++) {
			float x = clip.samples[i] / SAVE_VOLTS;
			if (x > 1.f)
				x = 1.f;
			if (x < -1.f)
				x = -1.f;
			int v = (int)std::lround(x * 32767.f);
			if (v > 32767)
				v = 32767;
			if (v < -32767)
				v = -32767;
			bytes[i * 2] = (uint8_t)(v & 0xff);
			bytes[i * 2 + 1] = (uint8_t)((v >> 8) & 0xff);
		}
		std::string b64 = string::toBase64(bytes.data(), bytes.size());
		json_t* j = json_object();
		json_object_set_new(j, "sampleRate", json_real((double)clip.sampleRate));
		json_object_set_new(j, "channels", json_integer(clip.channels));
		json_object_set_new(j, "pcm", json_string(b64.c_str()));
		return j;
	}

	bool decodeClip(json_t* j, Clip& clip) {
		if (!json_is_object(j))
			return false;
		json_t* pcmJ = json_object_get(j, "pcm");
		if (!json_is_string(pcmJ))
			return false;
		int channels = (int)json_integer_value(json_object_get(j, "channels"));
		double rate = json_number_value(json_object_get(j, "sampleRate"));
		if ((channels != 1 && channels != 2) || !(rate >= 8000.0 && rate <= 384000.0))
			return false;

		std::vector<uint8_t> bytes;
		try {
			bytes = string::fromBase64(json_string_value(pcmJ));
		}
		catch (const std::exception&) {
			return false;
		}
		if (bytes.size() < 2 || (bytes.size() % (size_t)(channels * 2)) != 0)
			return false;

		size_t count = bytes.size() / 2;
		int64_t cap = (int64_t)rate * (int64_t)MAX_SECONDS * channels;
		if ((int64_t)count > cap)
			count = (size_t)cap;
		count -= count % (size_t)channels;
		if (count == 0)
			return false;

		clip.channels = channels;
		clip.sampleRate = (float)rate;
		clip.samples.resize(count);
		for (size_t i = 0; i < count; i++) {
			uint16_t u = (uint16_t)bytes[i * 2] | ((uint16_t)bytes[i * 2 + 1] << 8);
			clip.samples[i] = (float)(int16_t)u / 32767.f * SAVE_VOLTS;
		}
		return clip.frames() > 0;
	}
};


static void openImportDialog(Sampler* module) {
	if (!module)
		return;
	std::string dir = module->fileDirectory();
	osdialog_filters* filters = osdialog_filters_parse("WAV audio:wav");
	DEFER({
		if (filters)
			osdialog_filters_free(filters);
	});
	char* pathC = osdialog_file(OSDIALOG_OPEN, dir.empty() ? NULL : dir.c_str(), NULL, filters);
	if (!pathC)
		return;
	std::string path = pathC;
	std::free(pathC);
	module->loadWav(path);
}


struct Ink : TransparentWidget {
	std::string text;
	float fontSize = 11.f;
	bool dim = true;
	float spacing = 0.f;

	void draw(const DrawArgs& args) override {
		Theme t = themeColors();
		drawLabel(args.vg, Vec(box.size.x * 0.5f, box.size.y * 0.5f), fontSize,
			NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, dim ? t.dim : t.ink, text, spacing);
	}
};


struct WaveformDisplay : TransparentWidget {
	Sampler* module = NULL;
	uint32_t cachedGen = 0;
	bool recordingView = false;
	bool empty = true;
	bool grow = false;
	float playhead = -1.f;
	std::string caption;
	std::string timeText;
	std::string hint;
	std::vector<float> minP;
	std::vector<float> maxP;
	std::vector<uint8_t> usedP;

	void step() override {
		Widget::step();
		if (!module) {
			empty = true;
			hint = "SELECT AN INPUT";
			timeText = "00:00:00";
			caption.clear();
			playhead = -1.f;
			minP.clear();
			maxP.clear();
			usedP.clear();
			return;
		}

		Sampler::Snapshot s;
		s.knownGeneration = cachedGen;
		module->snapshot(s);
		recordingView = s.recording;
		caption = s.caption;
		timeText = s.time;
		hint = s.hint;
		playhead = s.playhead;
		empty = s.empty;
		grow = s.grow;
		if (s.recording) {
			minP = s.peakMin;
			maxP = s.peakMax;
			usedP = s.peakUsed;
		}
		else if (s.copiedSamples) {
			buildFit(s.samples, s.channels);
			cachedGen = s.generation;
		}
	}

	void buildFit(const std::vector<float>& samples, int channels) {
		if (channels < 1)
			channels = 1;
		int frames = (int)(samples.size() / (size_t)channels);
		if (frames <= 0) {
			minP.clear();
			maxP.clear();
			usedP.clear();
			return;
		}
		int bins = frames < PEAK_BINS ? frames : PEAK_BINS;
		minP.assign(bins, 0.f);
		maxP.assign(bins, 0.f);
		std::vector<uint8_t> seen(bins, 0);
		for (int i = 0; i < frames; i++) {
			int bin = (int)((int64_t)i * bins / frames);
			if (bin < 0)
				bin = 0;
			if (bin >= bins)
				bin = bins - 1;
			float v = samples[(size_t)i * (size_t)channels];
			if (channels > 1)
				v = 0.5f * (v + samples[(size_t)i * (size_t)channels + 1]);
			if (!seen[bin]) {
				minP[bin] = v;
				maxP[bin] = v;
				seen[bin] = 1;
			}
			else {
				if (v < minP[bin])
					minP[bin] = v;
				if (v > maxP[bin])
					maxP[bin] = v;
			}
		}
		usedP = seen;
	}

	void draw(const DrawArgs& args) override {
		Theme t = themeColors();
		NVGcontext* vg = args.vg;
		nvgSave(vg);

		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(vg, t.screen);
		nvgFill(vg);

		float footer = 18.f;
		float left = 3.f;
		float right = box.size.x - 3.f;
		float top = 6.f;
		float bottom = box.size.y - footer;
		float mid = (top + bottom) * 0.5f;
		float half = (bottom - top) * 0.5f;
		float span = right - left;

		nvgScissor(vg, 1.f, 1.f, box.size.x - 2.f, bottom - 1.f);

		if (!empty) {
			nvgBeginPath(vg);
			nvgMoveTo(vg, left, mid);
			nvgLineTo(vg, right, mid);
			nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 28));
			nvgStrokeWidth(vg, 1.f);
			nvgStroke(vg);
		}

		size_t bins = minP.size();
		if (maxP.size() < bins)
			bins = maxP.size();
		if (usedP.size() < bins)
			bins = usedP.size();
		int denom = grow ? PEAK_BINS : (int)bins;
		if (denom < 1)
			denom = 1;

		if (!empty && bins > 0) {
			nvgBeginPath(vg);
			for (size_t i = 0; i < bins; i++) {
				if (!usedP[i])
					continue;
				float nMax = maxP[i] / AUDIO_VOLTS;
				float nMin = minP[i] / AUDIO_VOLTS;
				if (nMax > 1.f) nMax = 1.f;
				if (nMax < -1.f) nMax = -1.f;
				if (nMin > 1.f) nMin = 1.f;
				if (nMin < -1.f) nMin = -1.f;
				float y1 = mid - nMax * half;
				float y2 = mid - nMin * half;
				if (y2 < y1) {
					float swap = y1;
					y1 = y2;
					y2 = swap;
				}
				if (y2 - y1 < 1.f) {
					y1 -= 0.5f;
					y2 += 0.5f;
				}
				float x = left + (((float)i + 0.5f) / (float)denom) * span;
				nvgRect(vg, x - 0.7f, y1, 1.4f, y2 - y1);
			}
			nvgFillColor(vg, recordingView ? t.waveRec : t.wave);
			nvgFill(vg);
		}

		if (playhead >= 0.f && span > 0.f) {
			float x = left + playhead * span;
			nvgBeginPath(vg);
			nvgMoveTo(vg, x, top);
			nvgLineTo(vg, x, bottom);
			nvgStrokeColor(vg, recordingView ? t.waveRec : t.playhead);
			nvgStrokeWidth(vg, 1.f);
			nvgStroke(vg);
		}

		if (!hint.empty()) {
			drawLabel(vg, Vec(box.size.x * 0.5f, mid), 11.f,
				NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, t.hint, hint);
		}

		nvgResetScissor(vg);

		drawLabel(vg, Vec(box.size.x * 0.5f, box.size.y - 9.f), 13.f,
			NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, t.playhead, timeText);

		nvgRestore(vg);
	}
};


static void appendInputMenu(Menu* menu, Sampler* module);

struct Dropdown : OpaqueWidget {
	bool hovered = false;

	void drawRow(NVGcontext* vg, const std::string& title, const std::string& value) {
		Theme t = themeColors();
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 0.f, 0.f, box.size.x, box.size.y, 3.f);
		nvgFillColor(vg, hovered ? t.buttonHover : t.button);
		nvgFill(vg);

		drawLabel(vg, Vec(8.f, box.size.y * 0.32f), 9.f,
			NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, nvgRGB(0xe0, 0x8a, 0x3c), title, 0.4f);
		drawLabel(vg, Vec(8.f, box.size.y * 0.72f), 14.f,
			NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, t.buttonText, string::ellipsize(value, 12));

		float cx = box.size.x - 12.f;
		float cy = box.size.y * 0.55f;
		nvgBeginPath(vg);
		nvgMoveTo(vg, cx - 4.f, cy - 2.f);
		nvgLineTo(vg, cx + 4.f, cy - 2.f);
		nvgLineTo(vg, cx, cy + 3.f);
		nvgClosePath(vg);
		nvgFillColor(vg, nvgRGB(0xcf, 0xcf, 0xcf));
		nvgFill(vg);
	}

	void onEnter(const event::Enter& e) override {
		hovered = true;
		OpaqueWidget::onEnter(e);
	}

	void onLeave(const event::Leave& e) override {
		hovered = false;
		OpaqueWidget::onLeave(e);
	}
};


struct SourceDropdown : Dropdown {
	Sampler* module = NULL;

	void draw(const DrawArgs& args) override {
		bool file = false;
		if (module)
			file = module->params[Sampler::SOURCE_PARAM].getValue() > 0.5f;
		drawRow(args.vg, "SOURCE", file ? "FILE" : "INPUT");
	}

	void onButton(const event::Button& e) override {
		if (e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT || !module)
			return;
		Sampler* sampler = module;
		Menu* menu = createMenu();
		menu->addChild(createCheckMenuItem("Input", "",
			[=]() { return sampler->params[Sampler::SOURCE_PARAM].getValue() < 0.5f; },
			[=]() { sampler->params[Sampler::SOURCE_PARAM].setValue(0.f); }
		));
		menu->addChild(createCheckMenuItem("File", "",
			[=]() { return sampler->params[Sampler::SOURCE_PARAM].getValue() > 0.5f; },
			[=]() { sampler->params[Sampler::SOURCE_PARAM].setValue(1.f); }
		));
		menu->addChild(new MenuSeparator);
		menu->addChild(createSubmenuItem("Audio input", "", [=](Menu* child) {
			appendInputMenu(child, sampler);
		}));
		menu->addChild(createMenuItem("Import WAV file", "", [=]() {
			openImportDialog(sampler);
		}));
		e.consume(this);
	}
};


struct MidiDropdown : Dropdown {
	Sampler* module = NULL;

	void draw(const DrawArgs& args) override {
		std::string value = "None";
		if (module && module->midiInput.getDeviceId() >= 0) {
			value = module->midiInput.getDeviceName(module->midiInput.getDeviceId());
			if (value.empty())
				value = "MIDI";
			int channel = module->midiInput.getChannel();
			if (channel >= 0)
				value += string::f(" %d", channel + 1);
		}
		drawRow(args.vg, "CONTROL", value);
	}

	void onButton(const event::Button& e) override {
		if (e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT || !module)
			return;
		Menu* menu = createMenu();
		appendMidiMenu(menu, &module->midiInput);
		e.consume(this);
	}
};


struct TransportButton : Switch {
	enum Kind { Rec, Play, Loop };
	Kind kind;
	bool hovered = false;

	explicit TransportButton(Kind kind) : kind(kind) {
		box.size = mm2px(Vec(21.5f, 10.f));
		momentary = kind != Loop;
	}

	void draw(const DrawArgs& args) override {
		Theme t = themeColors();
		Sampler* sampler = dynamic_cast<Sampler*>(module);
		NVGcontext* vg = args.vg;
		if (kind == Rec)
			drawRecord(vg, t, sampler && sampler->isRecording());
		else if (kind == Play)
			drawPlay(vg, t, sampler && sampler->isPlaying());
		else {
			ParamQuantity* q = getParamQuantity();
			drawLoop(vg, t, q && q->getValue() > 0.5f);
		}
	}

	void drawRecord(NVGcontext* vg, const Theme& t, bool on) {
		float cx = box.size.x * 0.5f;
		float cy = box.size.y * 0.5f;
		float radius = std::min(cx, cy) - 0.5f;
		nvgBeginPath(vg);
		nvgCircle(vg, cx, cy, radius);
		nvgFillColor(vg, nvgRGB(0x33, 0x33, 0x33));
		nvgFill(vg);
		nvgBeginPath(vg);
		nvgCircle(vg, cx, cy, radius * 0.72f);
		nvgFillColor(vg, nvgRGB(0x11, 0x11, 0x11));
		nvgFill(vg);
		nvgBeginPath(vg);
		if (on) {
			float s = radius * 0.34f;
			nvgRoundedRect(vg, cx - s, cy - s, s * 2.f, s * 2.f, 1.2f);
		}
		else {
			nvgCircle(vg, cx, cy, radius * 0.28f);
		}
		nvgFillColor(vg, t.rec);
		nvgFill(vg);
	}

	void drawIcon(NVGcontext* vg, const std::string& filename, float maxW, float maxH) {
		std::shared_ptr<window::Svg> svg = window::Svg::load(asset::plugin(pluginInstance, filename));
		if (!svg)
			return;
		Vec size = svg->getSize();
		if (!(size.x > 0.f) || !(size.y > 0.f))
			return;
		float scale = std::min(maxW / size.x, maxH / size.y);
		nvgSave(vg);
		nvgTranslate(vg, (box.size.x - size.x * scale) * 0.5f, (box.size.y - size.y * scale) * 0.5f);
		nvgScale(vg, scale, scale);
		svg->draw(vg);
		nvgRestore(vg);
	}

	void drawPlay(NVGcontext* vg, const Theme& t, bool on) {
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f, 4.f);
		nvgFillColor(vg, hovered ? t.buttonHover : t.button);
		nvgFill(vg);
		if (on) {
			float cx = box.size.x * 0.5f;
			float cy = box.size.y * 0.5f;
			float side = box.size.y * 0.36f;
			nvgBeginPath(vg);
			nvgRoundedRect(vg, cx - side * 0.5f, cy - side * 0.5f, side, side, 1.5f);
			nvgFillColor(vg, nvgRGB(0xff, 0xff, 0xff));
			nvgFill(vg);
		}
		else {
			drawIcon(vg, "res/play.svg", box.size.x * 0.62f, box.size.y * 0.72f);
		}
	}

	void drawLoop(NVGcontext* vg, const Theme& t, bool on) {
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f, 4.f);
		nvgFillColor(vg, on || hovered ? t.buttonHover : t.button);
		nvgFill(vg);
		if (on) {
			nvgStrokeColor(vg, t.loop);
			nvgStrokeWidth(vg, 1.f);
			nvgStroke(vg);
		}
		drawIcon(vg, "res/loop.svg", box.size.x * 0.78f, box.size.y * 0.62f);
	}

	void onEnter(const event::Enter& e) override {
		hovered = true;
		Switch::onEnter(e);
	}

	void onLeave(const event::Leave& e) override {
		hovered = false;
		Switch::onLeave(e);
	}
};


struct RecordButton : TransportButton {
	RecordButton() : TransportButton(Rec) {}
};


struct PlayButton : TransportButton {
	PlayButton() : TransportButton(Play) {}
};


struct LoopButton : TransportButton {
	LoopButton() : TransportButton(Loop) {}
};


static Ink* makeInk(Vec pos, Vec size, std::string text, float fontSize, bool dim) {
	Ink* ink = new Ink;
	ink->text = text;
	ink->fontSize = fontSize;
	ink->dim = dim;
	ink->box.pos = pos;
	ink->box.size = size;
	return ink;
}


static void appendInputMenu(Menu* menu, Sampler* module) {
	if (!menu || !module)
		return;
	Sampler::InputPort* port = &module->inputPort;
	std::vector<int> drivers = audio::getDriverIds();
	if (drivers.size() > 1) {
		for (int driverId : drivers) {
			audio::Driver* driver = audio::getDriver(driverId);
			if (!driver)
				continue;
			std::string driverName;
			try {
				driverName = driver->getName();
			}
			catch (Exception&) {
				continue;
			}
			menu->addChild(createCheckMenuItem(driverName, "",
				[=]() { return port->getDriverId() == driverId; },
				[=]() { port->setDriverId(driverId); }
			));
		}
		menu->addChild(new MenuSeparator);
	}

	bool any = false;
	for (int deviceId : port->getDeviceIds()) {
		int inputs = port->getDeviceNumInputs(deviceId);
		if (inputs <= 0)
			continue;
		any = true;
		std::string name = port->getDeviceName(deviceId);
		if (name.empty())
			name = string::f("Device %d", deviceId);
		if (inputs == 1) {
			menu->addChild(createCheckMenuItem(name, "",
				[=]() { return port->getDeviceId() == deviceId; },
				[=]() {
					port->inputOffset = 0;
					port->setDeviceId(deviceId);
				}
			));
		}
		else {
			menu->addChild(createSubmenuItem(name, "", [=](Menu* child) {
				for (int channel = 0; channel < inputs; channel++) {
					std::string label = string::f("Input %d", channel + 1);
					child->addChild(createCheckMenuItem(label, "",
						[=]() { return port->getDeviceId() == deviceId && port->inputOffset == channel; },
						[=]() {
							port->inputOffset = channel;
							if (port->getDeviceId() != deviceId)
								port->setDeviceId(deviceId);
						}
					));
				}
			}));
		}
	}
	if (!any)
		menu->addChild(createMenuLabel("No inputs found"));
	menu->addChild(new MenuSeparator);
	menu->addChild(createCheckMenuItem("None", "",
		[=]() { return port->getDeviceId() < 0; },
		[=]() { port->setDeviceId(-1); }
	));
}


static bool widgetInside(widget::Widget* inner, widget::Widget* outer) {
	for (widget::Widget* w = inner; w; w = w->parent) {
		if (w == outer)
			return true;
	}
	return false;
}


struct SamplerWidget : ModuleWidget {
	bool spaceWasDown = false;
	bool recordWasDown = false;
	bool loopWasDown = false;
	bool stopWasDown = false;

	explicit SamplerWidget(Sampler* module) {
		setModule(module);
		setPanel(createPanel(
			asset::plugin(pluginInstance, "res/Sampler.svg"),
			asset::plugin(pluginInstance, "res/Sampler-dark.svg")));

		addChild(createWidget<ThemedScrew>(Vec(RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ThemedScrew>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ThemedScrew>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
		addChild(createWidget<ThemedScrew>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

		const float margin = 2.0f;
		const float contentW = 41.7f;

		SourceDropdown* source = createWidget<SourceDropdown>(mm2px(Vec(margin, 6.15f)));
		source->box.size = mm2px(Vec(contentW, 8.53f));
		source->module = module;
		addChild(source);

		MidiDropdown* midi = createWidget<MidiDropdown>(mm2px(Vec(margin, 16.56f)));
		midi->box.size = mm2px(Vec(contentW, 8.41f));
		midi->module = module;
		addChild(midi);

		WaveformDisplay* display = createWidget<WaveformDisplay>(mm2px(Vec(margin, 27.48f)));
		display->box.size = mm2px(Vec(contentW, 45.05f));
		display->module = module;
		addChild(display);

		RecordButton* record = createParam<RecordButton>(mm2px(Vec(15.68f, 78.11f)), module, Sampler::RECORD_PARAM);
		record->box.size = mm2px(Vec(13.44f, 13.44f));
		addParam(record);

		PlayButton* play = createParam<PlayButton>(mm2px(Vec(3.03f, 95.75f)), module, Sampler::PLAY_PARAM);
		play->box.size = mm2px(Vec(18.7f, 10.16f));
		addParam(play);
		LoopButton* loop = createParam<LoopButton>(mm2px(Vec(23.19f, 95.75f)), module, Sampler::LOOP_PARAM);
		loop->box.size = mm2px(Vec(18.58f, 10.16f));
		addParam(loop);

		addChild(makeInk(mm2px(Vec(3.09f, 109.6f)), mm2px(Vec(12.f, 4.f)), "trig", 11.f, false));
		addChild(makeInk(mm2px(Vec(21.93f, 109.6f)), mm2px(Vec(12.f, 4.f)), "L", 11.f, false));
		addChild(makeInk(mm2px(Vec(32.47f, 109.6f)), mm2px(Vec(12.f, 4.f)), "R", 11.f, false));
		addInput(createInputCentered<ThemedPJ301MPort>(mm2px(Vec(9.09f, 118.46f)), module, Sampler::PLAY_INPUT));
		addOutput(createOutputCentered<ThemedPJ301MPort>(mm2px(Vec(27.93f, 118.46f)), module, Sampler::LEFT_OUTPUT));
		addOutput(createOutputCentered<ThemedPJ301MPort>(mm2px(Vec(38.47f, 118.46f)), module, Sampler::RIGHT_OUTPUT));
	}

	void appendContextMenu(Menu* menu) override {
		Sampler* mod = dynamic_cast<Sampler*>(module);
		if (!mod)
			return;
		menu->addChild(new MenuSeparator);
		menu->addChild(createSubmenuItem("Audio input", "", [mod](Menu* child) {
			appendInputMenu(child, mod);
		}));
		menu->addChild(createMenuLabel(mod->fileMenuLabel()));
		menu->addChild(createMenuItem("Import WAV file", "", [mod]() {
			openImportDialog(mod);
		}));
		menu->addChild(createMenuItem("Clear sample", "", [mod]() {
			mod->clearActive();
		}));
	}

	void onPathDrop(const event::PathDrop& e) override {
		Sampler* mod = dynamic_cast<Sampler*>(module);
		if (!mod || e.paths.empty())
			return;
		mod->loadWav(e.paths[0]);
		e.consume(this);
	}

	void step() override {
		ModuleWidget::step();
		pollShortcuts();
	}

	void pollShortcuts() {
		Sampler* mod = dynamic_cast<Sampler*>(module);
		if (!mod || !APP->window || !APP->window->win)
			return;

		GLFWwindow* win = APP->window->win;
		bool spaceDown = glfwGetKey(win, GLFW_KEY_SPACE) == GLFW_PRESS;
		bool recordDown = glfwGetKey(win, GLFW_KEY_R) == GLFW_PRESS;
		bool loopDown = glfwGetKey(win, GLFW_KEY_L) == GLFW_PRESS;
		bool stopDown = glfwGetKey(win, GLFW_KEY_X) == GLFW_PRESS;

		mod->suppressMidiFromTransportKeys(recordDown || loopDown || stopDown);

		if (!shortcutsActive()) {
			spaceWasDown = spaceDown;
			recordWasDown = recordDown;
			loopWasDown = loopDown;
			stopWasDown = stopDown;
			return;
		}

		if (spaceDown && !spaceWasDown) {
			mod->ignoreMidiBriefly();
			mod->togglePlayback();
		}
		if (recordDown && !recordWasDown) {
			mod->ignoreMidiBriefly();
			mod->toggleRecording();
		}
		if (loopDown && !loopWasDown) {
			mod->ignoreMidiBriefly();
			mod->toggleLoop();
		}
		if (stopDown && !stopWasDown) {
			mod->ignoreMidiBriefly();
			mod->stopAll();
		}

		mod->suppressMidiFromTransportKeys(recordDown || loopDown || stopDown);

		spaceWasDown = spaceDown;
		recordWasDown = recordDown;
		loopWasDown = loopDown;
		stopWasDown = stopDown;
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		ModuleWidget::onHoverKey(e);
		if (e.isConsumed())
			return;
		if (e.action != GLFW_PRESS && e.action != GLFW_REPEAT)
			return;
		if ((e.mods & RACK_MOD_MASK) != 0)
			return;

		Sampler* mod = dynamic_cast<Sampler*>(module);
		if (!mod)
			return;

		bool space = e.key == GLFW_KEY_SPACE;
		bool record = e.keyName == "r";
		bool loop = e.keyName == "l";
		bool stop = e.keyName == "x";
		if (!space && !record && !loop && !stop)
			return;

		// Consume the key so Rack's computer-keyboard MIDI device does not also
		// turn X, R, or L into a note that starts playback again.
		if (e.action == GLFW_PRESS) {
			mod->ignoreMidiBriefly();
			if (space && !spaceWasDown)
				mod->togglePlayback();
			else if (record && !recordWasDown)
				mod->toggleRecording();
			else if (loop && !loopWasDown)
				mod->toggleLoop();
			else if (stop && !stopWasDown)
				mod->stopAll();
			if (space)
				spaceWasDown = true;
			if (record)
				recordWasDown = true;
			if (loop)
				loopWasDown = true;
			if (stop)
				stopWasDown = true;
			mod->suppressMidiFromTransportKeys(record || loop || stop || recordWasDown || loopWasDown || stopWasDown);
		}
		e.consume(this);
	}

	bool shortcutsActive() {
		if (!APP->scene || !APP->event)
			return false;
		if (APP->scene->browser && APP->scene->browser->isVisible())
			return false;
		if ((APP->window->getMods() & RACK_MOD_MASK) != 0)
			return false;
		if (glfwGetWindowAttrib(APP->window->win, GLFW_FOCUSED) == 0)
			return false;

		widget::Widget* hovered = APP->event->getHoveredWidget();
		if (hovered && widgetInside(hovered, this))
			return true;

		if (!APP->scene->rack || !APP->scene->rack->isSelected(this))
			return false;
		// A selected module can be played from the keyboard while the pointer
		// is on the rack, but not while it is over a different module.
		if (!hovered)
			return true;
		if (widgetInside(hovered, APP->scene->rackScroll)) {
			for (widget::Widget* w = hovered; w; w = w->parent) {
				ModuleWidget* other = dynamic_cast<ModuleWidget*>(w);
				if (other && other != this)
					return false;
			}
			return true;
		}
		return false;
	}
};


Model* modelSampler = createModel<Sampler, SamplerWidget>("Sampler");
