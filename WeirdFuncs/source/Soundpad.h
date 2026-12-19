#pragma once

#define NOMINMAX
#include "miniaudio.h"
#include "MinHook.h"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "winmm.lib")

// Won't work if either player hasn't bound a voice key in F9:
// coop.asi disables the entire voice system when unbound, blocking incoming audio too.

namespace Soundpad {
	namespace fs = std::filesystem;

	constexpr std::size_t kMaxSlots = 16;
	constexpr std::size_t kPacketSamples = 320;
	constexpr std::size_t kPacketBytes = kPacketSamples * sizeof(std::int16_t);
	constexpr ma_uint32 kNetSampleRate = 16000;
	constexpr ma_uint32 kLocalSampleRate = 44100;

	constexpr const char* kConfigFile = "soundpad\\soundpad_dirs.txt";
	constexpr const char* kYtDlpPath = "soundpad\\yt-dlp.exe";
	constexpr const char* kFfmpegPath = "soundpad\\ffmpeg.exe";
	constexpr std::size_t kStreamStartThresholdFrames = kLocalSampleRate * 3 / 2;

	using WaveInAddBuffer_t = MMRESULT(WINAPI*)(HWAVEIN hwi, LPWAVEHDR pwh, UINT cbwh);
	using GetAsyncKeyState_t = SHORT(WINAPI*)(int vKey);
	using MessageCallback_t = std::function<void(const std::string&)>;

	struct HeaderSlot {
		LPWAVEHDR hdr = nullptr;
		LPSTR realData = nullptr;
		std::int16_t dummyData[kPacketSamples]{};
	};

	struct StreamState {
		bool active = false;
		bool startedPlayback = false;
		bool downloadFinished = false;
		bool downloadFailed = false;
		std::string errorMsg;

		std::vector<std::int16_t> pcmStereo44k;
		std::size_t localReadFrame = 0;
		double netReadFramePos = 0.0;

		HANDLE hProcess = nullptr;
		std::thread worker;

		HANDLE hJob = nullptr;
	};

	inline WaveInAddBuffer_t originalWaveInAddBuffer = nullptr;
	inline GetAsyncKeyState_t originalGetAsyncKeyState = nullptr;
	inline MessageCallback_t onMessage = nullptr;

	inline ma_decoder netDecoder{};
	inline ma_decoder localDecoder{};
	inline ma_device localDevice{};

	inline bool isPlaying = false;
	inline bool isPaused = false;
	inline bool trackFinished = false;
	inline bool hasLocalDevice = false;
	inline bool hasActiveDecoders = false;
	inline std::mutex audioMutex;

	inline float netVolume = 1.0f;
	inline float localVolume = 0.35f;
	inline int coopVoiceKey = 0x7A; // F11

	inline HeaderSlot slots[kMaxSlots]{};
	inline std::size_t slotCount = 0;

	inline StreamState stream;

	inline std::vector<fs::path> sourceDirs;
	inline std::vector<fs::path> pendingChoices;
	inline std::vector<fs::path> currentFolderPlaylist;
	inline int currentPlaylistIndex = -1;
	inline std::deque<std::string> trackQueue;
	inline bool autoPlayFolderNext = false;

	inline void Notify(const std::string& msg) {
		if (onMessage) {
			onMessage(msg);
		}
	}

	inline void DbgLog(const char* msg) {
		FILE* file = nullptr;
		fopen_s(&file, "soundpad_debug.txt", "a");
		if (file) {
			std::fprintf(file, "%s\n", msg);
			std::fflush(file);
			std::fclose(file);
		}
	}

	inline std::string ToLower(std::string s) {
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
			return static_cast<char>(std::tolower(c));
			});
		return s;
	}

	inline bool IsUrl(const std::string& s) {
		return s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0;
	}

	inline bool IsDirectAudioUrl(const std::string& url) {
		std::string lower = ToLower(url);
		auto qPos = lower.find('?');
		if (qPos != std::string::npos) lower = lower.substr(0, qPos);
		auto endsWith = [&](const char* ext) {
			std::size_t len = std::strlen(ext);
			return lower.size() >= len && lower.compare(lower.size() - len, len, ext) == 0;
			};
		return endsWith(".mp3") || endsWith(".wav") || endsWith(".ogg") || endsWith(".flac") || endsWith(".m4a") || endsWith(".aac");
	}

	inline bool IsSupportedAudio(const fs::path& p) {
		if (!p.has_extension()) return false;
		std::string ext = ToLower(p.extension().string());
		return ext == ".mp3" || ext == ".wav" || ext == ".flac" || ext == ".ogg";
	}

	inline void SaveConfig() {
		std::ofstream out(kConfigFile, std::ios::trunc);
		for (const auto& dir : sourceDirs) {
			out << dir.string() << "\n";
		}
	}

	inline void LoadConfig() {
		sourceDirs.clear();
		std::ifstream in(kConfigFile);
		std::string line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.empty()) continue;
			fs::path p(line);
			std::error_code ec;
			if (fs::exists(p, ec) && fs::is_directory(p, ec)) {
				sourceDirs.push_back(p);
			}
		}
	}

	inline bool AddDirectory(const std::string& dirStr, std::string& outMsg) {
		fs::path p(dirStr);
		std::error_code ec;
		if (!fs::exists(p, ec) || !fs::is_directory(p, ec)) {
			outMsg = "Directory does not exist.";
			return false;
		}
		p = fs::weakly_canonical(p, ec);
		for (const auto& existing : sourceDirs) {
			if (existing == p) {
				outMsg = "Directory is already in the list.";
				return false;
			}
		}
		sourceDirs.push_back(p);
		SaveConfig();
		outMsg = "Added source folder: " + p.string();
		return true;
	}

	inline bool RemoveDirectory(const std::string& dirStr, std::string& outMsg) {
		std::error_code ec;
		fs::path p = fs::weakly_canonical(fs::path(dirStr), ec);
		auto it = std::remove(sourceDirs.begin(), sourceDirs.end(), p);
		if (it == sourceDirs.end()) {
			outMsg = "Directory not found in list.";
			return false;
		}
		sourceDirs.erase(it, sourceDirs.end());
		SaveConfig();
		outMsg = "Removed source folder.";
		return true;
	}

	inline std::vector<fs::path> FindMatches(const std::string& query) {
		std::vector<fs::path> matches;
		fs::path direct(query);
		std::error_code ec;

		if (fs::exists(direct, ec) && fs::is_regular_file(direct, ec)) {
			matches.push_back(fs::weakly_canonical(direct, ec));
			return matches;
		}

		std::string qLower = ToLower(query);
		for (const auto& dir : sourceDirs) {
			if (!fs::exists(dir, ec)) continue;
			for (const auto& entry : fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
				if (entry.is_regular_file(ec) && IsSupportedAudio(entry.path())) {
					std::string stemLower = ToLower(entry.path().stem().string());
					std::string nameLower = ToLower(entry.path().filename().string());
					if (stemLower == qLower || nameLower == qLower || stemLower.find(qLower) != std::string::npos) {
						matches.push_back(fs::weakly_canonical(entry.path(), ec));
					}
				}
			}
		}
		return matches;
	}

	inline void BuildFolderPlaylist(const fs::path& activeFile) {
		currentFolderPlaylist.clear();
		currentPlaylistIndex = -1;

		fs::path parent = activeFile.parent_path();
		std::error_code ec;
		if (!fs::exists(parent, ec)) return;

		for (const auto& entry : fs::directory_iterator(parent, ec)) {
			if (entry.is_regular_file(ec) && IsSupportedAudio(entry.path())) {
				currentFolderPlaylist.push_back(fs::weakly_canonical(entry.path(), ec));
			}
		}

		std::sort(currentFolderPlaylist.begin(), currentFolderPlaylist.end());
		for (std::size_t i = 0; i < currentFolderPlaylist.size(); ++i) {
			if (currentFolderPlaylist[i] == activeFile) {
				currentPlaylistIndex = static_cast<int>(i);
				break;
			}
		}
	}

	inline HeaderSlot* GetSlot(LPWAVEHDR pwh) {
		for (std::size_t i = 0; i < slotCount; ++i) {
			if (slots[i].hdr == pwh) {
				return &slots[i];
			}
		}
		if (slotCount < kMaxSlots) {
			slots[slotCount].hdr = pwh;
			slots[slotCount].realData = pwh->lpData;
			return &slots[slotCount++];
		}
		return nullptr;
	}

	inline void LocalDataCallback(ma_device* device, void* output, const void* input, ma_uint32 frameCount) {
		(void)device;
		(void)input;

		auto* samples = static_cast<std::int16_t*>(output);
		if (!isPlaying || isPaused) {
			std::fill(samples, samples + frameCount * 2, static_cast<std::int16_t>(0));
			return;
		}

		if (stream.active) {
			std::lock_guard<std::mutex> lock(audioMutex);
			std::size_t totalFrames = stream.pcmStereo44k.size() / 2;
			std::size_t avail = (stream.localReadFrame < totalFrames) ? (totalFrames - stream.localReadFrame) : 0;
			std::size_t toCopy = (std::min)(static_cast<std::size_t>(frameCount), avail);

			for (std::size_t i = 0; i < toCopy * 2; ++i) {
				float s = stream.pcmStereo44k[stream.localReadFrame * 2 + i] * localVolume;
				samples[i] = static_cast<std::int16_t>(std::clamp(s, -32768.0f, 32767.0f));
			}
			stream.localReadFrame += toCopy;

			if (toCopy < frameCount) {
				std::fill(samples + toCopy * 2, samples + frameCount * 2, static_cast<std::int16_t>(0));
			}
			return;
		}

		ma_uint64 framesRead = 0;
		ma_decoder_read_pcm_frames(&localDecoder, output, frameCount, &framesRead);

		if (framesRead > 0 && localVolume != 1.0f) {
			ma_uint64 totalSamples = framesRead * 2;
			for (ma_uint64 i = 0; i < totalSamples; ++i) {
				samples[i] = static_cast<std::int16_t>(std::clamp(samples[i] * localVolume, -32768.0f, 32767.0f));
			}
		}

		if (framesRead < frameCount) {
			std::fill(samples + framesRead * 2, samples + frameCount * 2, static_cast<std::int16_t>(0));
		}
	}

	inline MMRESULT WINAPI HookedWaveInAddBuffer(HWAVEIN hwi, LPWAVEHDR pwh, UINT cbwh) {
		if (pwh && pwh->dwBufferLength == kPacketBytes) {
			HeaderSlot* slot = GetSlot(pwh);
			if (slot) {
				if (isPlaying) {
					std::lock_guard<std::mutex> lock(audioMutex);
					if (isPlaying) {
						auto* pcmOut = reinterpret_cast<std::int16_t*>(slot->realData);
						std::memset(pcmOut, 0, kPacketBytes);
						pwh->lpData = reinterpret_cast<LPSTR>(slot->dummyData);

						if (!isPaused) {
							if (stream.active) {
								constexpr double step = static_cast<double>(kLocalSampleRate) / static_cast<double>(kNetSampleRate);
								std::size_t totalFrames = stream.pcmStereo44k.size() / 2;
								std::size_t written = 0;

								while (written < kPacketSamples) {
									std::size_t idx = static_cast<std::size_t>(stream.netReadFramePos);
									if (idx >= totalFrames) break;

									std::int32_t l = stream.pcmStereo44k[idx * 2];
									std::int32_t r = stream.pcmStereo44k[idx * 2 + 1];
									float mono = ((l + r) * 0.5f) * netVolume;
									pcmOut[written++] = static_cast<std::int16_t>(std::clamp(mono, -32768.0f, 32767.0f));
									stream.netReadFramePos += step;
								}

								if (stream.downloadFinished && static_cast<std::size_t>(stream.netReadFramePos) >= totalFrames) {
									isPlaying = false;
									isPaused = false;
									trackFinished = true;
									DbgLog("Stream ended!");
								}
							}
							else if (hasActiveDecoders) {
								ma_uint64 framesRead = 0;
								ma_result res = ma_decoder_read_pcm_frames(&netDecoder, pcmOut, kPacketSamples, &framesRead);

								if (framesRead > 0 && netVolume != 1.0f) {
									for (ma_uint64 i = 0; i < framesRead; ++i) {
										pcmOut[i] = static_cast<std::int16_t>(std::clamp(pcmOut[i] * netVolume, -32768.0f, 32767.0f));
									}
								}

								if (res != MA_SUCCESS || framesRead < kPacketSamples) {
									ma_decoder_uninit(&netDecoder);
									hasActiveDecoders = false;
									isPlaying = false;
									isPaused = false;
									trackFinished = true;
									DbgLog("Track ended!");
								}
							}
						}
					}
				}
				else {
					pwh->lpData = slot->realData;
				}
			}
		}

		return originalWaveInAddBuffer(hwi, pwh, cbwh);
	}

	inline SHORT WINAPI HookedGetAsyncKeyState(int vKey) {
		if (isPlaying && !isPaused && vKey == coopVoiceKey) {
			return static_cast<SHORT>(0x8000);
		}
		return originalGetAsyncKeyState(vKey);
	}

	inline void StopStreamWorker() {
		HANDLE procToKill = nullptr;
		{
			std::lock_guard<std::mutex> lock(audioMutex);
			stream.active = false;
			procToKill = stream.hProcess;
			stream.hProcess = nullptr;
		}
		if (procToKill) {
			TerminateProcess(procToKill, 1);
			CloseHandle(procToKill);
		}
		if (stream.worker.joinable()) {
			stream.worker.join();
		}
		std::lock_guard<std::mutex> lock(audioMutex);
		stream.pcmStereo44k.clear();
		stream.pcmStereo44k.shrink_to_fit();
		stream.startedPlayback = false;
		stream.downloadFinished = false;
		stream.downloadFailed = false;
		stream.localReadFrame = 0;
		stream.netReadFramePos = 0.0;
	}

	inline void StreamWorkerThread(std::string cmdLine) {
		SECURITY_ATTRIBUTES sa{};
		sa.nLength = sizeof(sa);
		sa.bInheritHandle = TRUE;

		HANDLE hReadPipe = nullptr;
		HANDLE hWritePipe = nullptr;
		if (!CreatePipe(&hReadPipe, &hWritePipe, &sa, 0)) {
			std::lock_guard<std::mutex> lock(audioMutex);
			stream.errorMsg = "Failed to create pipe for stream.";
			stream.downloadFailed = true;
			return;
		}
		SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);

		STARTUPINFOA si{};
		si.cb = sizeof(si);
		si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
		si.wShowWindow = SW_HIDE;
		si.hStdOutput = hWritePipe;
		si.hStdError = nullptr;

		PROCESS_INFORMATION pi{};
		std::vector<char> mutableCmd(cmdLine.begin(), cmdLine.end());
		mutableCmd.push_back('\0');

		if (!CreateProcessA(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
			CloseHandle(hReadPipe);
			CloseHandle(hWritePipe);
			std::lock_guard<std::mutex> lock(audioMutex);
			stream.errorMsg = "Failed to start yt-dlp / ffmpeg process.";
			stream.downloadFailed = true;
			return;
		}

		HANDLE hJob = nullptr;

		CloseHandle(hWritePipe);
		CloseHandle(pi.hThread);

		{
			std::lock_guard<std::mutex> lock(audioMutex);
			if (!stream.active) {
				TerminateProcess(pi.hProcess, 1);
				CloseHandle(pi.hProcess);
				CloseHandle(hReadPipe);
				return;
			}
			stream.hProcess = pi.hProcess;
		}

		constexpr std::size_t kChunkBytes = 16384;
		std::uint8_t buffer[kChunkBytes];
		std::uint8_t leftoverByte = 0;
		bool hasLeftover = false;

		while (true) {
			DWORD bytesRead = 0;
			BOOL ok = ReadFile(hReadPipe, buffer, kChunkBytes, &bytesRead, nullptr);
			if (!ok || bytesRead == 0) {
				break;
			}

			std::lock_guard<std::mutex> lock(audioMutex);
			if (!stream.active) break;

			std::size_t offset = 0;
			if (hasLeftover) {
				std::int16_t sample = static_cast<std::int16_t>(leftoverByte | (buffer[0] << 8));
				stream.pcmStereo44k.push_back(sample);
				hasLeftover = false;
				offset = 1;
			}

			std::size_t remaining = bytesRead - offset;
			std::size_t sampleCount = remaining / 2;
			const auto* samplesPtr = reinterpret_cast<const std::int16_t*>(buffer + offset);
			stream.pcmStereo44k.insert(stream.pcmStereo44k.end(), samplesPtr, samplesPtr + sampleCount);

			if (remaining % 2 != 0) {
				leftoverByte = buffer[bytesRead - 1];
				hasLeftover = true;
			}
		}

		CloseHandle(hReadPipe);

		std::lock_guard<std::mutex> lock(audioMutex);
		if (stream.hProcess) {
			CloseHandle(stream.hProcess);
			stream.hProcess = nullptr;
		}
		stream.downloadFinished = true;
		if (stream.pcmStereo44k.empty() && stream.active) {
			stream.errorMsg = "Stream returned no audio (invalid link or blocked).";
			stream.downloadFailed = true;
		}
	}

	inline void StopAudioDevicesInternal() {
		if (hasLocalDevice) {
			ma_device_uninit(&localDevice);
			if (hasActiveDecoders) {
				ma_decoder_uninit(&localDecoder);
			}
			hasLocalDevice = false;
		}
		if (hasActiveDecoders) {
			ma_decoder_uninit(&netDecoder);
			hasActiveDecoders = false;
		}
		isPlaying = false;
		isPaused = false;
		trackFinished = false;
	}

	inline void Stop(bool clearQueue = true) {
		StopStreamWorker();
		std::lock_guard<std::mutex> lock(audioMutex);
		StopAudioDevicesInternal();
		if (clearQueue) {
			trackQueue.clear();
		}
	}

	inline bool StartUrlStream(const std::string& url, std::string& outError) {
		std::error_code ec;
		if (!fs::exists(kFfmpegPath, ec)) {
			outError = "Missing soundpad\\ffmpeg.exe for link playback.";
			return false;
		}

		bool direct = IsDirectAudioUrl(url);
		if (!direct && !fs::exists(kYtDlpPath, ec)) {
			outError = "Missing soundpad\\yt-dlp.exe for YouTube/platform links.";
			return false;
		}

		Stop(false);

		std::string cmd;
		if (direct) {
			cmd = "cmd.exe /c \"\"" + std::string(kFfmpegPath) + "\" -nostdin -loglevel quiet -i \"" + url + "\" -f s16le -ar 44100 -ac 2 pipe:1\"";
		}
		else {
			cmd = "cmd.exe /c \"\"" + std::string(kYtDlpPath) + "\" --no-playlist --no-check-certificates --match-filter \"duration < 900\" -f \"bestaudio[abr<=128]/bestaudio\" -o - \"" + url + "\" | \"" + std::string(kFfmpegPath) + "\" -nostdin -loglevel quiet -i pipe:0 -f s16le -ar 44100 -ac 2 pipe:1\"";
		}

		{
			std::lock_guard<std::mutex> lock(audioMutex);
			stream.active = true;
			stream.startedPlayback = false;
			stream.downloadFinished = false;
			stream.downloadFailed = false;
			stream.pcmStereo44k.clear();
			stream.pcmStereo44k.reserve(kLocalSampleRate * 2 * 60);
			stream.localReadFrame = 0;
			stream.netReadFramePos = 0.0;
		}

		Notify("Buffering stream...");
		stream.worker = std::thread(StreamWorkerThread, std::move(cmd));
		return true;
	}

	inline bool PlayFileInternal(const fs::path& filePath, std::string& outError, bool silentNotify = false) {
		StopStreamWorker();

		std::lock_guard<std::mutex> lock(audioMutex);
		StopAudioDevicesInternal();

		std::string pathStr = filePath.string();
		ma_decoder_config netCfg = ma_decoder_config_init(ma_format_s16, 1, kNetSampleRate);
		ma_result res = ma_decoder_init_file(pathStr.c_str(), &netCfg, &netDecoder);
		if (res != MA_SUCCESS) {
			outError = "Failed to open audio file (code " + std::to_string(res) + ")";
			return false;
		}

		ma_decoder_config localCfg = ma_decoder_config_init(ma_format_s16, 2, kLocalSampleRate);
		if (ma_decoder_init_file(pathStr.c_str(), &localCfg, &localDecoder) == MA_SUCCESS) {
			ma_device_config devCfg = ma_device_config_init(ma_device_type_playback);
			devCfg.playback.format = ma_format_s16;
			devCfg.playback.channels = 2;
			devCfg.sampleRate = kLocalSampleRate;
			devCfg.dataCallback = LocalDataCallback;
			devCfg.wasapi.noAutoConvertSRC = MA_TRUE;

			if (ma_device_init(nullptr, &devCfg, &localDevice) == MA_SUCCESS) {
				ma_device_start(&localDevice);
				hasLocalDevice = true;
			}
			else {
				ma_decoder_uninit(&localDecoder);
			}
		}

		hasActiveDecoders = true;
		isPlaying = true;
		isPaused = false;
		trackFinished = false;
		BuildFolderPlaylist(filePath);
		if (!silentNotify) {
			Notify("Playing: " + filePath.filename().string());
		}
		return true;
	}

	inline bool Play(const std::string& query, std::string& outError) {
		pendingChoices.clear();

		if (IsUrl(query)) {
			return StartUrlStream(query, outError);
		}

		auto matches = FindMatches(query);
		if (matches.empty()) {
			outError = "Track not found: " + query;
			return false;
		}

		if (matches.size() == 1) {
			return PlayFileInternal(matches[0], outError);
		}

		pendingChoices = std::move(matches);
		Notify("Multiple tracks found. Type a number to select:");
		for (std::size_t i = 0; i < pendingChoices.size(); ++i) {
			Notify(std::to_string(i + 1) + ". " + pendingChoices[i].string());
		}
		return true;
	}

	inline bool SelectChoice(std::size_t oneBasedIndex, std::string& outError) {
		if (pendingChoices.empty()) {
			outError = "No pending track selection.";
			return false;
		}
		if (oneBasedIndex == 0 || oneBasedIndex > pendingChoices.size()) {
			outError = "Invalid selection number.";
			return false;
		}
		fs::path chosen = pendingChoices[oneBasedIndex - 1];
		pendingChoices.clear();
		return PlayFileInternal(chosen, outError);
	}

	inline bool HasPendingChoices() {
		return !pendingChoices.empty();
	}

	inline bool TogglePause() {
		std::lock_guard<std::mutex> lock(audioMutex);
		if (!isPlaying) return false;
		isPaused = !isPaused;
		return true;
	}

	inline void SetVolume(int percent) {
		float clamped = std::clamp(percent, 0, 200) / 100.0f;
		netVolume = clamped;
		localVolume = clamped * 0.35f;
	}

	inline void SetNetVolume(int percent) {
		netVolume = std::clamp(percent, 0, 200) / 100.0f;
	}

	inline void SetLocalVolume(int percent) {
		localVolume = std::clamp(percent, 0, 200) / 100.0f;
	}

	inline bool Seek(const std::string& arg, std::string& outError) {
		std::lock_guard<std::mutex> lock(audioMutex);
		if (!isPlaying) {
			outError = "Nothing is playing.";
			return false;
		}

		bool isRelative = (!arg.empty() && (arg[0] == '+' || arg[0] == '-'));
		double targetSeconds = 0.0;

		if (arg.find(':') != std::string::npos) {
			std::vector<int> parts;
			std::stringstream ss(arg);
			std::string item;
			while (std::getline(ss, item, ':')) {
				try {
					parts.push_back(std::stoi(item));
				}
				catch (...) {
					outError = "Invalid timecode format.";
					return false;
				}
			}
			if (parts.size() == 2) {
				targetSeconds = parts[0] * 60.0 + parts[1];
			}
			else if (parts.size() == 3) {
				targetSeconds = parts[0] * 3600.0 + parts[1] * 60.0 + parts[2];
			}
			else {
				outError = "Invalid timecode format.";
				return false;
			}
		}
		else {
			try {
				double val = std::stod(arg);
				if (isRelative) {
					double curSec = 0.0;
					if (stream.active) {
						curSec = static_cast<double>(stream.localReadFrame) / kLocalSampleRate;
					}
					else {
						ma_uint64 curFrame = 0;
						ma_decoder_get_cursor_in_pcm_frames(&netDecoder, &curFrame);
						curSec = static_cast<double>(curFrame) / kNetSampleRate;
					}
					targetSeconds = (std::max)(0.0, curSec + val);
				}
				else {
					targetSeconds = (std::max)(0.0, val);
				}
			}
			catch (...) {
				outError = "Invalid seek value.";
				return false;
			}
		}

		if (stream.active) {
			std::size_t totalFrames = stream.pcmStereo44k.size() / 2;
			std::size_t targetFrame = static_cast<std::size_t>(targetSeconds * kLocalSampleRate);
			if (targetFrame >= totalFrames) {
				outError = "Cannot seek past buffered stream.";
				return false;
			}
			stream.localReadFrame = targetFrame;
			stream.netReadFramePos = static_cast<double>(targetFrame);
			return true;
		}

		ma_uint64 netTargetFrame = static_cast<ma_uint64>(targetSeconds * kNetSampleRate);
		if (ma_decoder_seek_to_pcm_frame(&netDecoder, netTargetFrame) != MA_SUCCESS) {
			outError = "Seek failed (out of range or unsupported format).";
			return false;
		}

		if (hasLocalDevice) {
			ma_uint64 localTargetFrame = static_cast<ma_uint64>(targetSeconds * kLocalSampleRate);
			ma_decoder_seek_to_pcm_frame(&localDecoder, localTargetFrame);
		}

		return true;
	}

	inline bool Enqueue(const std::string& query, std::string& outError) {
		if (IsUrl(query)) {
			if (!isPlaying && !stream.active && trackQueue.empty()) {
				return StartUrlStream(query, outError);
			}
			trackQueue.push_back(query);
			Notify("Added link to queue (#" + std::to_string(trackQueue.size()) + ")");
			return true;
		}

		auto matches = FindMatches(query);
		if (matches.empty()) {
			outError = "Track not found for queue: " + query;
			return false;
		}
		if (matches.size() > 1) {
			outError = "Multiple tracks matched. Specify a more exact name for queue.";
			return false;
		}

		if (!isPlaying && !stream.active && trackQueue.empty()) {
			return PlayFileInternal(matches[0], outError);
		}

		trackQueue.push_back(matches[0].string());
		Notify("Added to queue (#" + std::to_string(trackQueue.size()) + "): " + matches[0].filename().string());
		return true;
	}

	inline bool Next(std::string& outError) {
		if (!trackQueue.empty()) {
			std::string nextSource = trackQueue.front();
			trackQueue.pop_front();
			if (IsUrl(nextSource)) {
				return StartUrlStream(nextSource, outError);
			}
			fs::path p(nextSource);
			if (PlayFileInternal(p, outError, true)) {
				Notify("Next (queue): " + p.filename().string());
				return true;
			}
			return false;
		}
		if (currentFolderPlaylist.size() <= 1) {
			outError = "No next track available.";
			return false;
		}
		if (currentPlaylistIndex >= 0) {
			int total = static_cast<int>(currentFolderPlaylist.size());
			int nextIdx = (currentPlaylistIndex + 1) % total;
			if (PlayFileInternal(currentFolderPlaylist[nextIdx], outError, true)) {
				Notify("Next [" + std::to_string(nextIdx + 1) + "/" + std::to_string(total) + "]: " + currentFolderPlaylist[nextIdx].filename().string());
				return true;
			}
			return false;
		}
		outError = "No next track available.";
		return false;
	}

	inline bool Prev(std::string& outError) {
		if (currentFolderPlaylist.size() <= 1) {
			outError = "No previous track available.";
			return false;
		}
		if (currentPlaylistIndex >= 0) {
			int total = static_cast<int>(currentFolderPlaylist.size());
			int prevIdx = (currentPlaylistIndex - 1 + total) % total;
			if (PlayFileInternal(currentFolderPlaylist[prevIdx], outError, true)) {
				Notify("Prev [" + std::to_string(prevIdx + 1) + "/" + std::to_string(total) + "]: " + currentFolderPlaylist[prevIdx].filename().string());
				return true;
			}
			return false;
		}
		outError = "No previous track available.";
		return false;
	}

	inline void Update() {
		bool startStreamNow = false;
		std::string streamErr;

		{
			std::lock_guard<std::mutex> lock(audioMutex);
			if (stream.active) {
				if (stream.downloadFailed) {
					streamErr = stream.errorMsg;
				}
				else if (!stream.startedPlayback) {
					std::size_t bufferedFrames = stream.pcmStereo44k.size() / 2;
					if (bufferedFrames >= kStreamStartThresholdFrames || (stream.downloadFinished && bufferedFrames > 0)) {
						stream.startedPlayback = true;
						startStreamNow = true;
					}
				}
			}
		}

		if (!streamErr.empty()) {
			StopStreamWorker();
			Notify(streamErr);
			return;
		}

		if (startStreamNow) {
			std::lock_guard<std::mutex> lock(audioMutex);
			ma_device_config devCfg = ma_device_config_init(ma_device_type_playback);
			devCfg.playback.format = ma_format_s16;
			devCfg.playback.channels = 2;
			devCfg.sampleRate = kLocalSampleRate;
			devCfg.dataCallback = LocalDataCallback;
			devCfg.wasapi.noAutoConvertSRC = MA_TRUE;

			if (ma_device_init(nullptr, &devCfg, &localDevice) == MA_SUCCESS) {
				ma_device_start(&localDevice);
				hasLocalDevice = true;
			}
			isPlaying = true;
			isPaused = false;
			Notify("Playing stream!");
		}

		bool needNext = false;
		bool needStopWorker = false;
		{
			std::lock_guard<std::mutex> lock(audioMutex);
			if (!isPlaying && hasLocalDevice) {
				ma_device_uninit(&localDevice);
				if (hasActiveDecoders) {
					ma_decoder_uninit(&localDecoder);
					hasActiveDecoders = false;
				}
				hasLocalDevice = false;
			}
			if (trackFinished) {
				trackFinished = false;
				needNext = true;
				if (stream.active) {
					needStopWorker = true;
				}
			}
		}

		if (needStopWorker) {
			StopStreamWorker();
		}

		if (needNext) {
			std::string err;
			if (!trackQueue.empty()) {
				std::string nextSource = trackQueue.front();
				trackQueue.pop_front();
				if (IsUrl(nextSource)) {
					StartUrlStream(nextSource, err);
				}
				else {
					PlayFileInternal(fs::path(nextSource), err);
				}
			}
			else if (autoPlayFolderNext && !currentFolderPlaylist.empty()) {
				Next(err);
			}
		}
	}

	inline bool Init(MessageCallback_t msgCallback = nullptr) {
		onMessage = std::move(msgCallback);
		LoadConfig();
		MH_CreateHookApi(L"winmm.dll", "waveInAddBuffer", reinterpret_cast<void*>(&HookedWaveInAddBuffer), reinterpret_cast<void**>(&originalWaveInAddBuffer));
		MH_CreateHookApi(L"user32.dll", "GetAsyncKeyState", reinterpret_cast<void*>(&HookedGetAsyncKeyState), reinterpret_cast<void**>(&originalGetAsyncKeyState));
		MH_EnableHook(MH_ALL_HOOKS);
		DbgLog("Init OK!");
		return true;
	}

	inline void Shutdown(bool fromDllDetach = true) {
		onMessage = nullptr;

		HANDLE procToKill = nullptr;
		{
			std::lock_guard<std::mutex> lock(audioMutex);
			stream.active = false;
			procToKill = stream.hProcess;
			stream.hProcess = nullptr;
		}
		if (procToKill) {
			TerminateProcess(procToKill, 1);
			CloseHandle(procToKill);
		}
		if (stream.worker.joinable()) {
			if (fromDllDetach) {
				stream.worker.detach();
			}
			else {
				stream.worker.join();
			}
		}

		{
			std::lock_guard<std::mutex> lock(audioMutex);
			StopAudioDevicesInternal();
			trackQueue.clear();
			pendingChoices.clear();
			currentFolderPlaylist.clear();
			stream.pcmStereo44k.clear();
			stream.pcmStereo44k.shrink_to_fit();
		}

		MH_DisableHook(MH_ALL_HOOKS);
		MH_RemoveHook(MH_ALL_HOOKS);
		DbgLog("Shutdown OK!");
	}
}
