#include "ServerHooks.h"
#include "ChatTypes.h"
#include "CommandRouter.h"
#include "MinHook.h"
#include "SharedUtils.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>

using namespace Shared;

// Due to method of injection the script works with server instance created by the game only;
// launching via exe file directly will not pick up the script.

namespace coop::log {
	enum class Level : int { Debug = 0, Info = 1, Warn = 2, Error = 3 };
}

namespace WeirdFuncsServer {
	namespace {
		constexpr std::uintptr_t kLogWriteRva = 0x00031390;
		constexpr std::uintptr_t kHandleChatRva = 0x0000cd40;
		constexpr std::uintptr_t kSendChatRva = 0x0000b420;

		constexpr const char* kStylesConfigFile = "WeirdFuncsStyles.cfg";
		constexpr const char* kDefaultMsgFormat = "{prefix}{nickcolor}{nick} ({id}): {msgcolor}{msg}";

		struct PlayerChatStyle {
			std::string customNick;
			std::string nickColor;
			std::string msgColor = "{FFEEFF}";
			std::string prefix;
			std::string format = kDefaultMsgFormat;
		};

		using LogWrite_t = void(__cdecl*)(coop::log::Level lvl, const char* fmt, ...);
		using SendChat_t = void(__thiscall*)(void* thisPtr, ServerPlayer* to, uint8_t fromId, uint32_t rgba, const LibcxxString* text, const LibcxxString* en);
		using HandleChat_t = void(__thiscall*)(void* thisPtr, ServerPlayer* player, const LibcxxString& rawText);

		LogWrite_t logWrite = nullptr;
		SendChat_t originalSendChat = nullptr;
		HandleChat_t originalHandleChat = nullptr;

		CommandRouter router;
		bool hooksInstalled = false;
		bool useFormatting = true;

		void* serverPtr = nullptr;
		uint8_t systemFromId = 0xFF;

		std::unordered_map<std::string, PlayerChatStyle> playerStyles;
		std::unordered_map<uint8_t, std::string> idToProfileKey;

		void Log(const char* message) {
			FILE* log = nullptr;
			fopen_s(&log, "WeirdFuncsServer.log", "a");
			if (log) {
				std::fprintf(log, "%s\n", message);
				std::fclose(log);
			}
		}

		const char* GetDefaultSlotColor(uint8_t id) {
			switch (id % 4) {
			case 0: return "{CCFFAA}";
			case 1: return "{FFAACC}";
			case 2: return "{AACCFF}";
			case 3: return "{FFCCAA}";
			default: return "{FFFFFF}";
			}
		}

		bool TryNormalizeHexColor(const std::string& input, std::string& outTag) {
			std::string hex = input;
			if (hex.empty()) {
				return true;
			}

			while (!hex.empty() && hex.front() == ' ') {
				hex.erase(hex.begin());
			}
			while (!hex.empty() && hex.back() == ' ') {
				hex.pop_back();
			}

			if (hex.size() == 8 && hex.front() == '{' && hex.back() == '}') {
				hex = hex.substr(1, 6);
			}
			else if (hex.size() == 7 && hex.front() == '#') {
				hex = hex.substr(1, 6);
			}

			if (hex.size() != 6) {
				return false;
			}

			for (char& c : hex) {
				if (!std::isxdigit(static_cast<unsigned char>(c))) {
					return false;
				}
				c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
			}

			outTag = "{" + hex + "}";
			return true;
		}

		void ReplaceAll(std::string& str, const std::string& from, const std::string& to) {
			if (from.empty()) {
				return;
			}

			size_t pos = 0;
			while ((pos = str.find(from, pos)) != std::string::npos) {
				str.replace(pos, from.length(), to);
				pos += to.length();
			}
		}

		std::string NormalizeProfileKey(const char* rawName) {
			std::string key = (rawName && rawName[0] != '\0') ? rawName : "default";
			std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) {
				return static_cast<char>(std::tolower(c));
				});
			return key;
		}

		void BindPlayerProfile(ServerPlayer* player) {
			if (!player) {
				return;
			}

			idToProfileKey[player->id] = NormalizeProfileKey(player->name.c_str());
		}

		PlayerChatStyle& GetStyleBySenderId(uint8_t senderId) {
			auto it = idToProfileKey.find(senderId);
			std::string key = (it != idToProfileKey.end()) ? it->second : "default";
			return playerStyles[key];
		}

		std::string FormatChatMessage(ServerPlayer* player, const char* rawMsg) {
			uint8_t id = player ? player->id : 0;
			PlayerChatStyle& style = GetStyleBySenderId(id);

			std::string nick = style.customNick;
			if (nick.empty()) {
				const char* realName = (player && player->name.c_str()[0] != '\0') ? player->name.c_str() : "Player";
				nick = realName;
			}

			std::string nickColor = style.nickColor.empty() ? GetDefaultSlotColor(id) : style.nickColor;

			std::string prefixPart = style.prefix;
			if (!prefixPart.empty() && prefixPart.back() != ' ') {
				prefixPart += ' ';
			}

			std::string result = style.format;
			ReplaceAll(result, "{prefix}", prefixPart);
			ReplaceAll(result, "{nickcolor}", nickColor);
			ReplaceAll(result, "{nick}", nick);
			ReplaceAll(result, "{id}", std::to_string(id));
			ReplaceAll(result, "{msgcolor}", style.msgColor);
			ReplaceAll(result, "{msg}", rawMsg ? rawMsg : "");

			return result;
		}

		void SaveChatStyles() {
			std::ofstream out(kStylesConfigFile, std::ios::trunc);
			if (!out.is_open()) {
				Log("Failed to open WeirdFuncsStyles.cfg for writing");
				return;
			}

			out << "use_formatting=" << (useFormatting ? "1" : "0") << "\n";

			for (const auto& [key, style] : playerStyles) {
				out << "player=" << key
					<< "|customNick=" << style.customNick
					<< "|nickColor=" << style.nickColor
					<< "|msgColor=" << style.msgColor
					<< "|prefix=" << style.prefix
					<< "|format=" << style.format << "\n";
			}
		}

		void LoadChatStyles() {
			std::ifstream in(kStylesConfigFile);
			if (!in.is_open()) {
				return;
			}

			playerStyles.clear();
			std::string line;
			while (std::getline(in, line)) {
				if (line.rfind("use_formatting=", 0) == 0) {
					useFormatting = (line.substr(15) == "1");
					continue;
				}

				if (line.rfind("player=", 0) == 0) {
					std::string payload = line.substr(7);
					std::stringstream ss(payload);
					std::string token;
					std::string key;
					PlayerChatStyle style;

					bool first = true;
					while (std::getline(ss, token, '|')) {
						if (first) {
							key = token;
							first = false;
							continue;
						}
						size_t eq = token.find('=');
						if (eq == std::string::npos) {
							continue;
						}

						std::string field = token.substr(0, eq);
						std::string val = token.substr(eq + 1);

						if (field == "customNick") style.customNick = val;
						else if (field == "nickColor") style.nickColor = val;
						else if (field == "msgColor") style.msgColor = val;
						else if (field == "prefix") style.prefix = val;
						else if (field == "format") style.format = val;
					}

					if (!key.empty()) {
						playerStyles[key] = style;
					}
				}
			}

			Log("Chat styles loaded from WeirdFuncsStyles.cfg");
		}

		void SendSystemChat(const char* message, ServerPlayer* target = nullptr, uint32_t rgba = kWeirdColor) {
			if (!serverPtr || !originalSendChat || !message) {
				return;
			}

			LibcxxString strText(message);
			LibcxxString strEn("");
			originalSendChat(serverPtr, target, systemFromId, rgba, &strText, &strEn);
		}

		void ShowWFSHelp(ServerPlayer* target) {
			SendSystemChat("/setplayermsgformat <id> <format | reset> — sets message format for target.", target);
			SendSystemChat("/useformatting <on | off> — global formatting toggle; chat formatting is visual only.", target);
			SendSystemChat("/nick <newNick | reset> — changes nick appearance.", target);
			SendSystemChat("/nickcolor <RRGGBB | reset> — changes nick color.", target);
			SendSystemChat("/msgcolor <RRGGBB | reset> — changes message color.", target);
			SendSystemChat("/prefix <prefix | reset> — sets the value before your nick.", target);
			SendSystemChat("/format <format | reset> — sets custom message format.", target);
			SendSystemChat("/rawmsg <msg> — sends raw message in chat(no sender).", target);
			SendSystemChat("/testmsg <msg> — sends the message visible for sender only.", target);
		}

		void OnUseFormatting(const CommandContext& context) {
			std::string arg = context.arguments;
			std::transform(arg.begin(), arg.end(), arg.begin(), [](unsigned char c) {
				return static_cast<char>(std::tolower(c));
				});

			if (arg == "on" || arg == "1" || arg == "true") {
				useFormatting = true;
			}
			else if (arg == "off" || arg == "0" || arg == "false") {
				useFormatting = false;
			}
			else {
				useFormatting = !useFormatting;
			}

			std::string reply = std::string(context.player->name.c_str()) +
				"(" + std::to_string(context.player->id) + ")" +
				" turned chat formatting " + (useFormatting ? "{CCFFAA}on" : "{FFCCAA}off");

			SaveChatStyles();
			SendSystemChat(reply.c_str());
		}

		void OnNick(const CommandContext& context) {
			uint8_t id = static_cast<uint8_t>(context.playerId);
			if (context.arguments.empty() || context.arguments == "reset") {
				GetStyleBySenderId(id).customNick.clear();
				SaveChatStyles();
				SendSystemChat("Custom nickname reset to default", context.player);
				return;
			}

			GetStyleBySenderId(id).customNick = context.arguments;
			std::string reply = "Nickname set to: " + context.arguments;
			SaveChatStyles();
			SendSystemChat(reply.c_str(), context.player);
		}

		void OnNickColor(const CommandContext& context) {
			uint8_t id = static_cast<uint8_t>(context.playerId);
			if (context.arguments.empty() || context.arguments == "reset") {
				GetStyleBySenderId(id).nickColor.clear();
				SaveChatStyles();
				SendSystemChat("Nickname color reset to slot default", context.player);
				return;
			}

			std::string tag;
			if (!TryNormalizeHexColor(context.arguments, tag)) {
				SendSystemChat("Invalid HEX color. Usage: /nickcolor <RRGGBB|reset>", context.player);
				return;
			}

			GetStyleBySenderId(id).nickColor = tag;
			std::string reply = "Nickname color updated: " + tag + context.arguments;
			SaveChatStyles();
			SendSystemChat(reply.c_str(), context.player);
		}

		void OnMsgColor(const CommandContext& context) {
			uint8_t id = static_cast<uint8_t>(context.playerId);
			if (context.arguments.empty() || context.arguments == "reset") {
				GetStyleBySenderId(id).msgColor = "{FFEEFF}";
				SaveChatStyles();
				SendSystemChat("Message color reset to {FFEEFF}FFEEFF", context.player);
				return;
			}

			std::string tag;
			if (!TryNormalizeHexColor(context.arguments, tag)) {
				SendSystemChat("Invalid HEX color. Usage: /msgcolor <RRGGBB|reset>", context.player);
				return;
			}

			GetStyleBySenderId(id).msgColor = tag;
			std::string reply = "Message color updated: " + tag + context.arguments;
			SaveChatStyles();
			SendSystemChat(reply.c_str(), context.player);
		}

		void OnPrefix(const CommandContext& context) {
			uint8_t id = static_cast<uint8_t>(context.playerId);
			if (context.arguments.empty() || context.arguments == "reset") {
				GetStyleBySenderId(id).prefix.clear();
				SaveChatStyles();
				SendSystemChat("Prefix removed", context.player);
				return;
			}

			GetStyleBySenderId(id).prefix = context.arguments;
			std::string reply = "Prefix set to: " + context.arguments;
			SaveChatStyles();
			SendSystemChat(reply.c_str(), context.player);
		}

		void OnFormat(const CommandContext& context) {
			uint8_t id = static_cast<uint8_t>(context.playerId);
			if (context.arguments.empty() || context.arguments == "reset") {
				GetStyleBySenderId(id).format = kDefaultMsgFormat;
				SaveChatStyles();
				SendSystemChat("Chat format reset to default", context.player);
				return;
			}

			if (context.arguments.find("{msg}") == std::string::npos) {
				SendSystemChat("Format must contain {msg} placeholder! Example: {prefix}{nickcolor}{nick}: {msgcolor}{msg}", context.player);
				return;
			}

			GetStyleBySenderId(id).format = context.arguments;
			SaveChatStyles();
			SendSystemChat("Chat format updated", context.player);
		}

		void OnTestMsg(const CommandContext& context) {
			if (!context.player) {
				return;
			}

			const char* sample = context.arguments.empty() ? "Test formatted message" : context.arguments.c_str();
			std::string preview = FormatChatMessage(context.player, sample);
			SendSystemChat(preview.c_str(), context.player);
		}

		void OnRawMsg(const CommandContext& context) {
			if (context.arguments.empty()) {
				SendSystemChat("Usage: /rawmsg <message>", context.player);
				return;
			}

			char logBuf[256]{};
			std::snprintf(logBuf, sizeof(logBuf), "[/rawmsg] %s", context.arguments.c_str());
			Log(logBuf);

			SendSystemChat(context.arguments.c_str(), context.player);
		}

		void OnSetPlayerMsgFormat(const CommandContext& context) {
			if (context.arguments.empty()) {
				SendSystemChat("Usage: /setplayermsgformat <id> <format | reset>", context.player);
				return;
			}

			std::istringstream iss(context.arguments);
			int parsedId = -1;
			if (!(iss >> parsedId) || parsedId < 0 || parsedId > 255) {
				SendSystemChat("Invalid player ID", context.player);
				return;
			}

			uint8_t targetId = static_cast<uint8_t>(parsedId);
			auto it = idToProfileKey.find(targetId);
			if (it == idToProfileKey.end()) {
				SendSystemChat("Player with this ID not found (or hasn't chatted yet)", context.player);
				return;
			}

			std::string msgFormat;
			std::getline(iss >> std::ws, msgFormat);

			PlayerChatStyle& targetStyle = playerStyles[it->second];

			if (msgFormat.empty() || msgFormat == "reset") {
				targetStyle.format = kDefaultMsgFormat;
				SaveChatStyles();
				SendSystemChat("Player chat format reset to default", context.player);
				return;
			}

			if (msgFormat.find("{msg}") == std::string::npos) {
				SendSystemChat(
					"Format must contain {msg} placeholder! Example: {prefix}{nickcolor}{nick}: {msgcolor}{msg}",
					context.player);
				return;
			}

			targetStyle.format = msgFormat;
			uint8_t operatorId = context.player ? context.player->id : 0;
			std::string reply = "ID[" + std::to_string(operatorId) + "] changed msg format of ID[" + std::to_string(targetId) + "]";

			SaveChatStyles();
			SendSystemChat(reply.c_str());
		}

		void __fastcall HookedSendChat(void* thisPtr, void* /*edx*/, ServerPlayer* to, uint8_t fromId, uint32_t rgba, const LibcxxString* text, const LibcxxString* en) {
			serverPtr = thisPtr;

			if (fromId > 3) {
				systemFromId = fromId;
			}

			char buf[256]{};
			std::snprintf(buf, sizeof(buf), "[HOOK SendChat] this=%p to=%p fromId=%u (sysId=%u) rgba=0x%X", thisPtr, to, fromId, systemFromId, rgba);
			Log(buf);

			if (originalSendChat) {
				originalSendChat(thisPtr, to, fromId, rgba, text, en);
			}
		}

		void __fastcall HookedHandleChat(void* thisPtr, void* /*edx*/, ServerPlayer* player, const LibcxxString& rawText) {
			serverPtr = thisPtr;
			BindPlayerProfile(player);

			const char* msg = rawText.c_str();
			if (!msg || msg[0] == '\0') {
				if (originalHandleChat) {
					originalHandleChat(thisPtr, player, rawText);
				}
				return;
			}

			if (msg[0] == '/') {
				if (router.Dispatch(msg, player)) {
					return;
				}

				if (std::strncmp(msg, "/help", 5) == 0 && (msg[5] == '\0' || msg[5] == ' ')) {
					if (originalHandleChat) {
						originalHandleChat(thisPtr, player, rawText);
					}

					ShowWFSHelp(player);
					return;
				}

				if (originalHandleChat) {
					originalHandleChat(thisPtr, player, rawText);
				}
				return;
			}

			if (useFormatting) {
				std::string formatted = FormatChatMessage(player, msg);
				SendSystemChat(formatted.c_str());

				if (logWrite && player) {
					std::string safeLog = formatted;
					ReplaceAll(safeLog, "%", "%%");
					logWrite(coop::log::Level::Info, "<%s> %s", player->name.c_str(), safeLog.c_str());
				}

				return;
			}

			if (originalHandleChat) {
				originalHandleChat(thisPtr, player, rawText);
			}
		}
	}

	bool IsCurrentProcessCoopServer() {
		char exePath[MAX_PATH]{};
		if (!GetModuleFileNameA(nullptr, exePath, MAX_PATH)) {
			return false;
		}
		std::string path(exePath);
		for (char& c : path) {
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}
		return path.find("coop-server.exe") != std::string::npos;
	}

	bool InstallServerHooks() {
		if (hooksInstalled) {
			return true;
		}

		if (!IsCurrentProcessCoopServer()) {
			Log("Skipped: current process is not coop-server.exe");
			return false;
		}

		HMODULE serverModule = GetModuleHandleA(nullptr);
		if (!serverModule) {
			Log("Failed to get coop-server.exe base address");
			return false;
		}

		char baseLog[128]{};
		std::snprintf(baseLog, sizeof(baseLog), "coop-server.exe base at 0x%p (%s)", serverModule, kScriptVersion);
		Log(baseLog);

		LoadChatStyles();

		router.Register("/setplayermsgformat", &OnSetPlayerMsgFormat);
		router.Register("/useformatting", &OnUseFormatting);
		router.Register("/nick", &OnNick);
		router.Register("/nickcolor", &OnNickColor);
		router.Register("/msgcolor", &OnMsgColor);
		router.Register("/prefix", &OnPrefix);
		router.Register("/format", &OnFormat);
		router.Register("/rawmsg", &OnRawMsg);
		router.Register("/testmsg", &OnTestMsg);

		if (MH_Initialize() != MH_OK) {
			Log("MinHook initialization failed");
			return false;
		}

		logWrite = reinterpret_cast<LogWrite_t>(reinterpret_cast<std::uintptr_t>(serverModule) + kLogWriteRva);

		auto sendChatAddress = reinterpret_cast<LPVOID>(reinterpret_cast<std::uintptr_t>(serverModule) + kSendChatRva);
		auto handleChatAddress = reinterpret_cast<LPVOID>(reinterpret_cast<std::uintptr_t>(serverModule) + kHandleChatRva);

		if (MH_CreateHook(sendChatAddress, &HookedSendChat, reinterpret_cast<LPVOID*>(&originalSendChat)) != MH_OK) {
			Log("MH_CreateHook failed for SendChat; check RVA and calling convention");
			MH_Uninitialize();
			return false;
		}

		if (MH_CreateHook(handleChatAddress, &HookedHandleChat, reinterpret_cast<LPVOID*>(&originalHandleChat)) != MH_OK) {
			Log("MH_CreateHook failed for HandleChat; check RVA and calling convention");
			MH_Uninitialize();
			return false;
		}

		if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
			Log("MH_EnableHook failed");
			MH_Uninitialize();
			return false;
		}

		hooksInstalled = true;
		Log("server chat hooks installed successfully");
		return true;
	}

	void RemoveServerHooks() {
		if (!hooksInstalled) {
			return;
		}
		MH_DisableHook(MH_ALL_HOOKS);
		MH_Uninitialize();
		originalSendChat = nullptr;
		originalHandleChat = nullptr;
		serverPtr = nullptr;
		logWrite = nullptr;
		hooksInstalled = false;
		Log("server chat hooks removed");
	}
}
