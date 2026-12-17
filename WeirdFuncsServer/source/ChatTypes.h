#pragma once

#include <cstddef>
#include <cstdint>

namespace WeirdFuncsServer {
	struct GameString {
		union {
			struct {
				std::uint8_t sizeAndFlag = 0;
				char data[11]{};
			} shortString{};
			struct {
				std::size_t capacity;
				std::size_t size;
				char* data;
			} longString;
		};

		const char* c_str() const {
			if (shortString.sizeAndFlag & 1) {
				return longString.data ? longString.data : "";
			}
			return shortString.data;
		}
	};
}
