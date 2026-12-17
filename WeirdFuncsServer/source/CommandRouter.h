#pragma once

#include "SharedUtils.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace WeirdFuncsServer {
	struct CommandContext {
		std::string command;
		std::string arguments;
		std::uint32_t playerId = 0;
		Shared::ServerPlayer* player = nullptr;
	};

	class CommandRouter {
	public:
		using Handler = void(*)(const CommandContext&);

		void Register(std::string command, Handler handler);
		bool Dispatch(std::string_view text, Shared::ServerPlayer* player) const;

	private:
		std::unordered_map<std::string, Handler> handlers;
	};
}
