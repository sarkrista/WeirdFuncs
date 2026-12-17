#pragma once

#include "miniaudio.h"
#include "MinHook.h"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#pragma comment(lib, "winmm.lib")

// Won't work if either player hasn't bound a voice key in F9:
// coop.asi disables the entire voice system when unbound, blocking incoming audio too.
// ...wish I'd discovered that much sooner

// TODO: option to mix original input w/ playing audio
// TODO: playable links

namespace Soundpad {
	constexpr std::size_t kMaxSlots = 16;
	constexpr std::size_t kPacketSamples = 320;
	constexpr std::size_t kPacketBytes = kPacketSamples * sizeof(std::int16_t);
	constexpr ma_uint32 kNetSampleRate = 16000;
	constexpr ma_uint32 kLocalSampleRate = 44100;

	using WaveInAddBuffer_t = MMRESULT(WINAPI*)(HWAVEIN hwi, LPWAVEHDR pwh, UINT cbwh);
	using GetAsyncKeyState_t = SHORT(WINAPI*)(int vKey);

	struct HeaderSlot {
		LPWAVEHDR hdr = nullptr;
		LPSTR realData = nullptr;
		std::int16_t dummyData[kPacketSamples]{};
	};

	inline WaveInAddBuffer_t originalWaveInAddBuffer = nullptr;
	inline GetAsyncKeyState_t originalGetAsyncKeyState = nullptr;

	inline ma_decoder netDecoder{};
	inline ma_decoder localDecoder{};
	inline ma_device localDevice{};

	inline bool isPlaying = false;
	inline bool hasLocalDevice = false;
	inline std::mutex audioMutex;

	inline float netVolume = 1.0f;
	inline float localVolume = 0.35f;
	// TODO: read from coop
	inline int coopVoiceKey = 0x7A; // F11

	inline HeaderSlot slots[kMaxSlots]{};
	inline std::size_t slotCount = 0;

	inline void DbgLog(const char* msg) {
		FILE* file = nullptr;
		fopen_s(&file, "soundpad_debug.txt", "a");
		if (file) {
			std::fprintf(file, "%s\n", msg);
			std::fflush(file);
			std::fclose(file);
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

		ma_uint64 framesRead = 0;
		ma_decoder_read_pcm_frames(&localDecoder, output, frameCount, &framesRead);

		auto* samples = static_cast<std::int16_t*>(output);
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

						ma_uint64 framesRead = 0;
						ma_result res = ma_decoder_read_pcm_frames(&netDecoder, pcmOut, kPacketSamples, &framesRead);

						if (framesRead > 0 && netVolume != 1.0f) {
							for (ma_uint64 i = 0; i < framesRead; ++i) {
								pcmOut[i] = static_cast<std::int16_t>(std::clamp(pcmOut[i] * netVolume, -32768.0f, 32767.0f));
							}
						}

						pwh->lpData = reinterpret_cast<LPSTR>(slot->dummyData);

						if (res != MA_SUCCESS || framesRead < kPacketSamples) {
							ma_decoder_uninit(&netDecoder);
							isPlaying = false;
							DbgLog("Track ended!");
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
		if (isPlaying && vKey == coopVoiceKey) {
			return static_cast<SHORT>(0x8000);
		}

		return originalGetAsyncKeyState(vKey);
	}

	inline void Stop() {
		std::lock_guard<std::mutex> lock(audioMutex);
		if (hasLocalDevice) {
			ma_device_uninit(&localDevice);
			ma_decoder_uninit(&localDecoder);
			hasLocalDevice = false;
		}
		if (isPlaying) {
			ma_decoder_uninit(&netDecoder);
			isPlaying = false;
		}
	}

	inline bool Play(const char* filePath, std::string& outError) {
		Stop();

		std::lock_guard<std::mutex> lock(audioMutex);

		ma_decoder_config netCfg = ma_decoder_config_init(ma_format_s16, 1, kNetSampleRate);
		ma_result res = ma_decoder_init_file(filePath, &netCfg, &netDecoder);
		if (res != MA_SUCCESS) {
			outError = "Failed to open audio file (code " + std::to_string(res) + ")";
			return false;
		}

		ma_decoder_config localCfg = ma_decoder_config_init(ma_format_s16, 2, kLocalSampleRate);
		if (ma_decoder_init_file(filePath, &localCfg, &localDecoder) == MA_SUCCESS) {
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

		isPlaying = true;
		DbgLog("Play started! Feeding audio buffers...");
		return true;
	}

	inline void Update() {
		if (!isPlaying && hasLocalDevice) {
			std::lock_guard<std::mutex> lock(audioMutex);
			if (!isPlaying && hasLocalDevice) {
				ma_device_uninit(&localDevice);
				ma_decoder_uninit(&localDecoder);
				hasLocalDevice = false;
			}
		}
	}

	inline bool Init() {
		MH_CreateHookApi(L"winmm.dll", "waveInAddBuffer", reinterpret_cast<void*>(&HookedWaveInAddBuffer), reinterpret_cast<void**>(&originalWaveInAddBuffer));
		MH_CreateHookApi(L"user32.dll", "GetAsyncKeyState", reinterpret_cast<void*>(&HookedGetAsyncKeyState), reinterpret_cast<void**>(&originalGetAsyncKeyState));
		MH_EnableHook(MH_ALL_HOOKS);
		DbgLog("Init OK: waveInAddBuffer slot-redirect + GetAsyncKeyState hooks installed!");
		return true;
	}
}
