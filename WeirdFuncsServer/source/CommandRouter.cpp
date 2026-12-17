#include "CommandRouter.h"

#include <utility>

namespace WeirdFuncsServer {
	void CommandRouter::Register(std::string command, Handler handler) {
		handlers[std::move(command)] = handler;
	}

	bool CommandRouter::Dispatch(std::string_view text, Shared::ServerPlayer* player) const {
		if (text.empty() || text.front() != '/') {
			return false;
		}

		const std::size_t separator = text.find_first_of(" \t");
		const std::string command(text.substr(0, separator));
		const auto it = handlers.find(command);
		if (it == handlers.end()) {
			return false;
		}

		CommandContext context;
		context.command = command;
		context.player = player;
		context.playerId = player ? player->id : 0;
		if (separator != std::string_view::npos) {
			const std::size_t firstArgument = text.find_first_not_of(" \t", separator);
			if (firstArgument != std::string_view::npos) {
				context.arguments = std::string(text.substr(firstArgument));
			}
		}

		it->second(context);
		return true;
	}
}
