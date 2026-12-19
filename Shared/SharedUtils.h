#pragma once

#include <cstddef>
#include <cstdint>

namespace Shared {
	inline constexpr const char* kScriptVersion = "v0.3.6";
	inline constexpr std::uint32_t kWeirdColor = 0xFFFFCCCC;

	struct LibcxxString {
		union {
			struct {
				std::uint8_t sizeAndFlag;
				char data[11];
			} s;
			struct {
				std::size_t cap;
				std::size_t size;
				char* data;
			} l;
		};

		LibcxxString(const char* str = "");
		~LibcxxString();

		LibcxxString(const LibcxxString&) = delete;
		LibcxxString& operator=(const LibcxxString&) = delete;

		const char* c_str() const;
	};

	struct ServerPlayer {
		bool used;               // +0x00
		bool joined;             // +0x01
		std::uint8_t pad0[2];    // +0x02
		void* peer;              // +0x04
		std::uint8_t id;         // +0x08
		std::uint8_t pad1[3];    // +0x09
		LibcxxString name;       // +0x0C
		bool isHost;             // +0x18
		std::uint8_t status;     // +0x19
	};

	static_assert(offsetof(ServerPlayer, id) == 0x08, "id offset mismatch");
	static_assert(offsetof(ServerPlayer, name) == 0x0C, "name offset mismatch");
	static_assert(offsetof(ServerPlayer, isHost) == 0x18, "isHost offset mismatch");

	std::uintptr_t FindPattern(const char* pattern, const char* mask);
}
