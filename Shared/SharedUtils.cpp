#include "SharedUtils.h"

#include <Windows.h>

#include <cstdint>
#include <cstring>

namespace Shared {
	LibcxxString::LibcxxString(const char* str) {
		std::memset(this, 0, sizeof(LibcxxString));
		if (!str) {
			str = "";
		}

		std::size_t len = std::strlen(str);
		if (len <= 10) {
			s.sizeAndFlag = static_cast<std::uint8_t>(len << 1);
			std::memcpy(s.data, str, len + 1);
		}
		else {
			std::size_t allocSize = (len + 16) & ~15;
			char* buf = static_cast<char*>(HeapAlloc(GetProcessHeap(), 0, allocSize));
			if (buf) {
				std::memcpy(buf, str, len + 1);
				l.cap = allocSize | 1;
				l.size = len;
				l.data = buf;
			}
		}
	}

	LibcxxString::~LibcxxString() {
		if ((s.sizeAndFlag & 1) && l.data) {
			HeapFree(GetProcessHeap(), 0, l.data);
		}
	}

	const char* LibcxxString::c_str() const {
		return (s.sizeAndFlag & 1) ? (l.data ? l.data : "") : s.data;
	}

	std::uintptr_t FindPattern(const char* pattern, const char* mask) {
		HMODULE module = GetModuleHandleA(nullptr);
		if (!module) {
			return 0;
		}

		auto* dos = reinterpret_cast<PIMAGE_DOS_HEADER>(module);
		auto* nt = reinterpret_cast<PIMAGE_NT_HEADERS>(reinterpret_cast<std::uintptr_t>(module) + dos->e_lfanew);
		std::size_t size = nt->OptionalHeader.SizeOfImage;
		auto* bytes = reinterpret_cast<std::uint8_t*>(module);
		std::size_t patLen = std::strlen(mask);

		if (size < patLen) {
			return 0;
		}

		for (std::size_t i = 0; i <= size - patLen; i++) {
			bool found = true;
			for (std::size_t j = 0; j < patLen; j++) {
				if (mask[j] != '?' && pattern[j] != static_cast<char>(bytes[i + j])) {
					found = false;
					break;
				}
			}
			if (found) {
				return reinterpret_cast<std::uintptr_t>(&bytes[i]);
			}
		}

		return 0;
	}
}
