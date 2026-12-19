#include "MinHook.h"
#include "plugin.h"
#include "CClothes.h"
#include "CFont.h"
#include "CModelInfo.h"
#include "CPad.h"
#include "CPickups.h"
#include "CPlayerPed.h"
#include "CSprite.h"
#include "CStreaming.h"
#include "CTimer.h"
#include "CVehicle.h"
#include "CWeaponInfo.h"
#include "CWorld.h"
#include "extensions/ScriptCommands.h"
#include "SharedUtils.h"

#define MINIAUDIO_IMPLEMENTATION
#include "Soundpad.h"

#include <windows.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

using namespace Shared;
using namespace plugin;

class WeirdFuncs {
public:
	using PlayersInstance_t = void* (__cdecl*)();
	using PlayersGet_t = void* (__thiscall*)(void* pThis, unsigned char id);
	using PlayersGotoPlayer_t = void(__thiscall*)(void* pThis, void* otherPlayer);
	using PlayersBringPlayer_t = void(__thiscall*)(void* pThis, unsigned char id);
	using HandleChatSubmit_t = void(__cdecl*)(const LibcxxString& text);
	using ChatAdd_t = void(__thiscall*)(void* chatThis, const LibcxxString& text, std::uint32_t argb);

	static constexpr std::uintptr_t kPlayersInstanceRva = 0x0001CAC0;
	static constexpr std::uintptr_t kPlayersGetRva = 0x0001D0F0;
	static constexpr std::uintptr_t kGotoPlayerRva = 0x0002DF80;
	static constexpr std::uintptr_t kBringPlayerRva = 0x0002E410;
	static constexpr std::uintptr_t kChatAddRva = 0x00163260;
	static constexpr std::uintptr_t kChatSubmitRva = 0x00004D70;

	static inline PlayersInstance_t playersInstance = nullptr;
	static inline PlayersGet_t playersGet = nullptr;
	static inline PlayersGotoPlayer_t gotoPlayer = nullptr;
	static inline PlayersBringPlayer_t bringPlayer = nullptr;

	static inline HandleChatSubmit_t originalHandleChatSubmit = nullptr;
	static inline ChatAdd_t originalChatAdd = nullptr;
	static inline void* chatInstance = nullptr;

	// Distortion
	static inline bool enablePeds = false;
	static inline float pedSpeed = 0.013f;
	static inline float pedStrength = 0.15f;

	static inline bool enableVehicles = false;
	static inline float vehSpeed = 0.013f;
	static inline float vehStrength = 0.15f;

	// Paintings state
	static inline bool paintModeActive = false;
	static inline int targetColor1 = -1;
	static inline int targetColor2 = -1;
	static inline float paintProgress = 0.0f;
	static inline CVehicle* lastPaintedVeh = nullptr;
	static inline unsigned int lastSprayTime = 0;

	static inline const std::vector<unsigned short> singSpeechIds = {
		336
	};

	static inline const std::vector<unsigned short> tauntSpeechIds = {
		47, 25, 16, 34, 122
	};

	// TODO: make this togglable (it overwrites server formatting)
	static inline std::string customMsgColor;

	static void SendLocalChat(const char* msg, std::uint32_t color) {
		if (chatInstance && originalChatAdd) {
			LibcxxString str(msg);
			originalChatAdd(chatInstance, str, color);
		}
	}

	static bool ParsePlayerId(const char* args, unsigned char& id) {
		if (!args || args[0] == '\0') {
			return false;
		}

		unsigned int value = 0;
		for (const char* current = args; *current != '\0'; ++current) {
			if (*current < '0' || *current > '9') {
				return false;
			}
			value = value * 10 + static_cast<unsigned int>(*current - '0');
			if (value > 255) {
				return false;
			}
		}

		id = static_cast<unsigned char>(value);
		return true;
	}

	static void HandlePlayerMovementCommand(const char* args, bool bring) {
		unsigned char targetId = 0;
		if (!ParsePlayerId(args, targetId)) {
			SendLocalChat(bring ? "Usage: /wbring <id>" : "Usage: /wtp <id>", kWeirdColor);
			return;
		}

		if (!playersInstance || !playersGet || (!bring && !gotoPlayer) || (bring && !bringPlayer)) {
			SendLocalChat("Player movement is unavailable", kWeirdColor);
			return;
		}

		void* players = playersInstance();
		void* target = players ? playersGet(players, targetId) : nullptr;
		if (!target) {
			SendLocalChat("Player not found", kWeirdColor);
			return;
		}

		if (bring) {
			bringPlayer(players, targetId); // broken since v0.3.5, requires client-side patch
		}
		else {
			gotoPlayer(players, target);
		}
	}

	static void HandleDropArmorCommand() {
		CPlayerPed* player = FindPlayerPed();
		if (!player || player->m_nPedFlags.bInVehicle) {
			SendLocalChat("Exit the car to drop armor", kWeirdColor);
			return;
		}

		if (player->m_fArmour < 99.9f) {
			SendLocalChat("Armor is damaged thus it can't be dropped", kWeirdColor);
			return;
		}

		CVector pos = player->TransformFromObjectSpace(CVector(0.0f, 2.0f, 0.0f));
		CPickups::GenerateNewOne(pos, 1242, 3, 0, 0, false, nullptr);

		player->m_fArmour = 0.0f;
	}

	static void HandleDropCurrentWeaponCommand(const char* argsStr = "") {
		CPlayerPed* player = FindPlayerPed();
		if (!player || player->m_nPedFlags.bInVehicle) {
			return;
		}

		int activeSlot = player->m_nActiveWeaponSlot;
		CWeapon& weapon = player->m_aWeapons[activeSlot];
		eWeaponType weaponType = weapon.m_eWeaponType;

		if (weaponType == WEAPON_UNARMED || weapon.m_nTotalAmmo <= 0) {
			return;
		}

		unsigned int totalAmmo = weapon.m_nTotalAmmo;
		unsigned int ammoToDrop = totalAmmo;
		bool dropAll = true;

		if (argsStr && argsStr[0] != '\0') {
			int requestedAmmo = std::atoi(argsStr);
			if (requestedAmmo <= 0) {
				SendLocalChat("Ammo amount can't be a negative number", kWeirdColor);
				return;
			}

			if (static_cast<unsigned int>(requestedAmmo) < totalAmmo) {
				ammoToDrop = static_cast<unsigned int>(requestedAmmo);
				dropAll = false;
			}
		}

		CWeaponInfo* wInfo = CWeaponInfo::GetWeaponInfo(weaponType, player->GetWeaponSkill(weaponType));
		int modelId = wInfo ? wInfo->m_nModelId1 : -1;

		if (modelId > 0) {
			CVector pos = player->TransformFromObjectSpace(CVector(0.0f, 2.0f, 0.0f));
			CPickups::GenerateNewOne(pos, modelId, 3, ammoToDrop, 0, false, nullptr);
		}

		if (dropAll) {
			player->ClearWeapon(weaponType);

			eWeaponType nextWeapon = WEAPON_UNARMED;
			for (int slot = activeSlot + 1; slot < 13; ++slot) {
				CWeapon& w = player->m_aWeapons[slot];
				if (w.m_eWeaponType != WEAPON_UNARMED && w.m_nTotalAmmo > 0) {
					nextWeapon = w.m_eWeaponType;
					break;
				}
			}

			if (nextWeapon == WEAPON_UNARMED) {
				for (int slot = 1; slot < activeSlot; ++slot) {
					CWeapon& w = player->m_aWeapons[slot];
					if (w.m_eWeaponType != WEAPON_UNARMED && w.m_nTotalAmmo > 0) {
						nextWeapon = w.m_eWeaponType;
						break;
					}
				}
			}

			player->SetCurrentWeapon(nextWeapon);
		}
		else {
			weapon.m_nTotalAmmo -= ammoToDrop;
			if (weapon.m_nAmmoInClip > weapon.m_nTotalAmmo) {
				weapon.m_nAmmoInClip = weapon.m_nTotalAmmo;
			}
		}
	}

	static void HandleDropMoneyCommand(const char* argsStr) {
		if (!argsStr || argsStr[0] == '\0') {
			SendLocalChat("Specify the exact amount of money", kWeirdColor);
			return;
		}

		int amount = std::atoi(argsStr);
		if (amount <= 0) {
			SendLocalChat("Money amount can't be a negative number", kWeirdColor);
			return;
		}

		CPlayerPed* player = FindPlayerPed();
		if (!player || player->m_nPedFlags.bInVehicle) {
			SendLocalChat("Exit the car to drop money", kWeirdColor);
			return;
		}

		CPlayerInfo& playerInfo = CWorld::Players[CWorld::PlayerInFocus];
		if (playerInfo.m_nMoney < amount) {
			amount = playerInfo.m_nMoney;
		}

		playerInfo.m_nMoney -= amount;

		CVector pos = player->TransformFromObjectSpace(CVector(0.0f, 2.0f, 0.0f));
		CPickups::GenerateNewOne(pos, 1212, 8, static_cast<unsigned int>(amount), 0, false, nullptr);
	}

	static void CancelPaintMode(const char* reasonMsg = nullptr) {
		paintModeActive = false;
		paintProgress = 0.0f;
		lastPaintedVeh = nullptr;
		if (reasonMsg) {
			SendLocalChat(reasonMsg, kWeirdColor);
		}
	}

	static bool ParseColorArg(const char* arg, int& outColor) {
		if (!arg || arg[0] == '\0') {
			return false;
		}

		if (std::strcmp(arg, "-") == 0) {
			outColor = -1;
			return true;
		}

		for (std::size_t i = 0; arg[i] != '\0'; ++i) {
			if (arg[i] < '0' || arg[i] > '9') {
				return false;
			}
		}

		int val = std::atoi(arg);
		if (val < 0 || val > 127) {
			return false;
		}

		outColor = val;
		return true;
	}

	static void HandlePaintCommand(const char* argsStr) {
		if (paintModeActive && (!argsStr || argsStr[0] == '\0')) {
			CancelPaintMode("Painting canceled manually");
			return;
		}

		CPlayerPed* player = FindPlayerPed();
		if (!player) {
			return;
		}

		CWeapon& spraySlot = player->m_aWeapons[9];
		if (spraySlot.m_eWeaponType != WEAPON_SPRAYCAN || spraySlot.m_nTotalAmmo < 100) {
			SendLocalChat("Need more spray (at least 100 units) to perform painting", kWeirdColor);
			return;
		}

		char arg1[16]{};
		char arg2[16]{};
		int parsed = argsStr
			? sscanf_s(argsStr, "%15s %15s", arg1, static_cast<unsigned>(_countof(arg1)), arg2, static_cast<unsigned>(_countof(arg2)))
			: 0;

		if (parsed < 1) {
			SendLocalChat("/paint <color1>", kWeirdColor);
			return;
		}

		int c1 = -1;
		int c2 = -1;

		if (!ParseColorArg(arg1, c1)) {
			SendLocalChat("Only color IDs available are 0-127", kWeirdColor);
			return;
		}

		if (parsed >= 2 && !ParseColorArg(arg2, c2)) {
			SendLocalChat("Only color IDs available are 0-127", kWeirdColor);
			return;
		}

		if (c1 == -1 && c2 == -1) {
			return;
		}

		targetColor1 = c1;
		targetColor2 = c2;
		paintProgress = 0.0f;
		lastPaintedVeh = nullptr;
		lastSprayTime = CTimer::m_snTimeInMilliseconds;
		paintModeActive = true;

		SendLocalChat("Spray the car", kWeirdColor);
	}

	static void ProcessSprayPainting() {
		if (!paintModeActive) {
			return;
		}

		CPlayerPed* player = FindPlayerPed();
		if (!player) {
			return;
		}

		if (player->m_nPedFlags.bInVehicle) {
			CancelPaintMode("Painting canceled since you are busy right now...");
			return;
		}

		if (CTimer::m_snTimeInMilliseconds - lastSprayTime > 10000) {
			CancelPaintMode("Painting canceled, timed out");
			return;
		}

		CWeapon& spraySlot = player->m_aWeapons[9];
		if (spraySlot.m_nTotalAmmo <= 0) {
			CancelPaintMode("Painting canceled, ran out of spray");
			return;
		}

		int activeSlot = player->m_nActiveWeaponSlot;
		if (player->m_aWeapons[activeSlot].m_eWeaponType != WEAPON_SPRAYCAN) {
			return;
		}

		CPad* pad = CPad::GetPad(0);
		if (!pad || !pad->NewState.ButtonCircle) {
			return;
		}

		lastSprayTime = CTimer::m_snTimeInMilliseconds;

		CVector startPos = player->TransformFromObjectSpace(CVector(0.0f, 0.3f, 0.2f));
		CVector endPos = player->TransformFromObjectSpace(CVector(0.0f, 3.0f, 0.0f));

		CColPoint colPoint;
		CEntity* hitEntity = nullptr;

		if (CWorld::ProcessLineOfSight(startPos, endPos, colPoint, hitEntity, false, true, false, false, false, false, false, false)) {
			if (hitEntity && hitEntity->m_nType == ENTITY_TYPE_VEHICLE) {
				auto* veh = static_cast<CVehicle*>(hitEntity);

				if (veh->m_vecMoveSpeed.Magnitude() > 0.05f || veh->m_pDriver != nullptr) {
					return;
				}

				if (lastPaintedVeh != veh) {
					lastPaintedVeh = veh;
					paintProgress = 0.0f;
				}

				float deltaSeconds = CTimer::ms_fTimeStep / 50.0f;
				paintProgress += 25.0f * deltaSeconds;

				if (paintProgress >= 100.0f) {
					int c1 = (targetColor1 >= 0) ? targetColor1 : veh->m_nPrimaryColor;
					int c2 = (targetColor2 >= 0) ? targetColor2 : veh->m_nSecondaryColor;

					Command<Commands::CHANGE_CAR_COLOUR>(veh, c1, c2);

					veh->m_nVehicleFlags.bHasBeenOwnedByPlayer = 1;
					veh->m_nAlarmState = 0;

					CancelPaintMode();
				}
			}
		}
	}

	static void RenderPaintProgress() {
		if (!paintModeActive) {
			return;
		}

		CPlayerPed* player = FindPlayerPed();
		if (!player) {
			return;
		}

		CVector worldPos = player->GetPosition() + CVector(0.0f, 0.0f, 1.1f);
		if (lastPaintedVeh) {
			worldPos = lastPaintedVeh->GetPosition() + CVector(0.0f, 0.0f, 1.1f);
		}
		else {
			CVector startPos = player->TransformFromObjectSpace(CVector(0.0f, 0.3f, 0.2f));
			CVector endPos = player->TransformFromObjectSpace(CVector(0.0f, 3.0f, 0.0f));
			CColPoint colPoint;
			CEntity* hitEntity = nullptr;
			if (CWorld::ProcessLineOfSight(startPos, endPos, colPoint, hitEntity, false, true, false, false, false, false, false, false)) {
				if (hitEntity && hitEntity->m_nType == ENTITY_TYPE_VEHICLE) {
					worldPos = hitEntity->GetPosition() + CVector(0.0f, 0.0f, 1.1f);
				}
			}
		}

		RwV3d rwWorld = { worldPos.x, worldPos.y, worldPos.z };
		RwV3d screenPos;
		float w = 0.0f;
		float h = 0.0f;

		float drawX = RsGlobal.maximumWidth * 0.5f;
		float drawY = RsGlobal.maximumHeight * 0.80f;
		if (CSprite::CalcScreenCoors(rwWorld, &screenPos, &w, &h, true, true)) {
			drawX = screenPos.x;
			drawY = screenPos.y;
		}

		char prevOutline = CFont::m_nFontOutline;
		char prevOutlineSize = CFont::m_nFontOutlineSize;
		CFont::m_nFontOutline = 1;
		CFont::m_nFontOutlineSize = 1;

		CFont::SetOrientation(ALIGN_CENTER);
		CFont::SetFontStyle(FONT_SUBTITLES);
		CFont::SetDropColor(CRGBA(0, 0, 0, 255));
		CFont::SetBackground(false, false);

		int pct = static_cast<int>(paintProgress);
		if (pct > 100) {
			pct = 100;
		}

		char bufProgress[64];
		sprintf_s(bufProgress, "Painting: %d%%", pct);
		CFont::SetScale(0.45f, 0.95f);
		CFont::SetColor(CRGBA(255, 222, 222, 255));
		CFont::PrintString(drawX, drawY, bufProgress);

		char c1Str[16];
		char c2Str[16];
		if (targetColor1 >= 0) {
			sprintf_s(c1Str, "%d", targetColor1);
		}
		else {
			strcpy_s(c1Str, "Keep");
		}

		if (targetColor2 >= 0) {
			sprintf_s(c2Str, "%d", targetColor2);
		}
		else {
			strcpy_s(c2Str, "Keep");
		}

		char bufColors[64];
		sprintf_s(bufColors, "Color 1: %s | Color 2: %s", c1Str, c2Str);
		CFont::SetScale(0.36f, 0.78f);
		CFont::SetColor(CRGBA(233, 222, 222, 255));
		CFont::PrintString(drawX, drawY + 22.0f, bufColors);

		CFont::SetScale(0.33f, 0.72f);
		CFont::SetColor(CRGBA(222, 200, 200, 220));
		CFont::PrintString(drawX, drawY + 40.0f, "use '/paint' to cancel");

		CFont::m_nFontOutline = prevOutline;
		CFont::m_nFontOutlineSize = prevOutlineSize;
	}

	// TODO: warn about skin breaking if try to change clothes or haircut with different from CJ
	// I'll leave this as unique funny one tho because other skins still will act normal on switch
	// and broken one saves for the session :)

	// TODO: /repairskin command?

	static void HandleSkinCommand(const char* argsStr) {
		if (!argsStr || argsStr[0] == '\0') {
			SendLocalChat("/skin <id>", kWeirdColor);
			return;
		}

		int skinId = std::atoi(argsStr);
		if (skinId < 0 || skinId > 311) {
			SendLocalChat("Skin ID is out of range (0-311)", kWeirdColor);
			return;
		}

		if (!CModelInfo::GetModelInfo(skinId)) {
			SendLocalChat("No model found for this ID", kWeirdColor);
			return;
		}

		CPlayerPed* player = FindPlayerPed();
		if (!player) {
			return;
		}

		if (player->m_nPedFlags.bInVehicle) {
			SendLocalChat("Exit the car to change the skin", kWeirdColor);
			return;
		}

		if (skinId == 0) {
			player->SetModelIndex(0);
			CClothes::RebuildPlayer(player, false);
			return;
		}

		CStreaming::RequestModel(skinId, 2);
		CStreaming::LoadAllRequestedModels(false);

		player->SetModelIndex(skinId);

		CStreaming::SetModelIsDeletable(skinId);
	}

	// TODO: remove cooldown? ain't sure it's worth it, crash risks for such command
	// TODO: add separate taunt IDs for driving state
	static void HandleSpeechListCommand(const char* argsStr, const std::vector<unsigned short>& list) {
		CPlayerPed* player = FindPlayerPed();
		if (!player || list.empty()) {
			return;
		}

		int index = -1;
		if (argsStr && argsStr[0] != '\0') {
			index = std::atoi(argsStr);
			// TODO: specify accurate IDs list to provide user rich info
			if (index < 0 || index >= static_cast<int>(list.size())) {
				SendLocalChat("Bad speech ID", kWeirdColor);
				return;
			}
		}
		else {
			static bool seeded = false;
			if (!seeded) {
				std::srand(static_cast<unsigned int>(std::time(nullptr)));
				seeded = true;
			}
			index = std::rand() % list.size();
		}

		unsigned short speechId = list[index];
		player->Say(speechId, 0, 1.0f, true, true, false);
	}

	// TODO: sync light coronas with cars (if cars distortion is active)
	static void CalculateSquashScale(float speed, float strength, std::uintptr_t offset, float& outScaleXY, float& outScaleZ) {
		static const auto startTime = std::chrono::high_resolution_clock::now();
		auto now = std::chrono::high_resolution_clock::now();

		double timeMs = std::chrono::duration<double, std::milli>(now - startTime).count();
		double safeOffset = static_cast<double>(offset % 10000);
		double phase = (timeMs + safeOffset) * speed;

		float wave = static_cast<float>(std::sin(phase)) * strength;

		outScaleZ = 1.0f + wave;
		if (outScaleZ < 0.1f) {
			outScaleZ = 0.1f;
		}

		outScaleXY = 1.0f - wave * 0.5f;
		if (outScaleXY < 0.1f) {
			outScaleXY = 0.1f;
		}
	}

	static void ApplyMatrixScale(RwMatrix* matrix, float scaleXY, float scaleZ) {
		if (!matrix) {
			return;
		}

		matrix->right.x *= scaleXY;
		matrix->right.y *= scaleXY;
		matrix->right.z *= scaleXY;

		matrix->up.x *= scaleXY;
		matrix->up.y *= scaleXY;
		matrix->up.z *= scaleXY;

		matrix->at.x *= scaleZ;
		matrix->at.y *= scaleZ;
		matrix->at.z *= scaleZ;
	}

	static void HandleWeirdHelpCommand() {
		SendLocalChat("<WeirdFuncs Help>", 0xFFFFFFFF);
		SendLocalChat("/droparmor - works with full one only", kWeirdColor);
		SendLocalChat("/dropgun <ammo> - if not specified, drops fully", kWeirdColor);
		SendLocalChat("/dropmoney <amount> - drops money", kWeirdColor);
		SendLocalChat("/skin <id> - sets skin", kWeirdColor);
		SendLocalChat("/paint <color1> <color2> - use spray can; use '-' to skip first color", kWeirdColor);
		SendLocalChat("/sing - random song humming", kWeirdColor);
		SendLocalChat("/taunt - random phrase speaking", kWeirdColor);
		SendLocalChat("/wtp <id> - teleports to a player", kWeirdColor);
		//SendLocalChat("/wbring <id> - brings a player to you", kWeirdColor);
		SendLocalChat("/distortcars - applies funny squashing effect on vehicle models", kWeirdColor);
		SendLocalChat("/distortpeds - applies funny squashing effect on peds models", kWeirdColor);
		SendLocalChat("/play <path or name> - plays audio in voice chat", kWeirdColor);
		SendLocalChat("/stop - stops audio playback and clears queue", kWeirdColor);
		SendLocalChat("/pause - pauses or resumes playback", kWeirdColor);
		SendLocalChat("/volume <0-200> - sets playback volume (%)", kWeirdColor);
		SendLocalChat("/seek <+sec | -sec | mm:ss> - seeks current track", kWeirdColor);
		SendLocalChat("/queue <path or name> - adds track to playback queue", kWeirdColor);
		SendLocalChat("/next - skips to next track", kWeirdColor);
		SendLocalChat("/prev - skips to previous track", kWeirdColor);
		SendLocalChat("/adddir <path> - saves folder for quick track search", kWeirdColor);
		SendLocalChat(("<For SA : COOP " + std::string(kScriptVersion) + ">").c_str(), 0xFFFFAACC);
	}

	static void __fastcall HookedChatAdd(void* chatThis, void* /*edx*/, const LibcxxString& text, std::uint32_t argb) {
		chatInstance = chatThis;
		originalChatAdd(chatThis, text, argb);
	}

	static void __cdecl HookedHandleChatSubmit(const LibcxxString& text) {
		const char* cmdText = text.c_str();

		// TODO: add animations for drop type commands?
		if (cmdText && cmdText[0] != '\0') {
			if (Soundpad::HasPendingChoices()) {
				if (std::isdigit(static_cast<unsigned char>(cmdText[0]))) {
					try {
						std::size_t pos = 0;
						std::size_t choice = std::stoul(cmdText, &pos);
						if (cmdText[pos] == '\0') {
							std::string err;
							if (!Soundpad::SelectChoice(choice, err)) {
								SendLocalChat(err.c_str(), kWeirdColor);
							}
							return;
						}
					}
					catch (...) {}
				}

				Soundpad::pendingChoices.clear();
			}

			if (std::strncmp(cmdText, "/play ", 6) == 0) {
				std::string source = cmdText + 6;
				if (source.size() >= 2 && source.front() == '"' && source.back() == '"') {
					source = source.substr(1, source.size() - 2);
				}
				if (source.empty()) {
					SendLocalChat("Usage: /play <path_or_name>", kWeirdColor);
					return;
				}
				std::string err;
				if (!Soundpad::Play(source, err)) {
					SendLocalChat(err.c_str(), kWeirdColor);
				}
				return;
			}

			if (std::strcmp(cmdText, "/stop") == 0) {
				Soundpad::Stop();
				SendLocalChat("Playback stopped.", kWeirdColor);
				return;
			}

			if (std::strcmp(cmdText, "/pause") == 0) {
				if (Soundpad::TogglePause()) {
					SendLocalChat(Soundpad::isPaused ? "Playback paused." : "Playback resumed.", kWeirdColor);
				}
				else {
					SendLocalChat("Nothing is playing.", kWeirdColor);
				}
				return;
			}

			if (std::strncmp(cmdText, "/volume ", 8) == 0) {
				try {
					int vol = std::stoi(cmdText + 8);
					Soundpad::SetVolume(vol);
					SendLocalChat(("Volume set to " + std::to_string(std::clamp(vol, 0, 200)) + "%").c_str(), kWeirdColor);
				}
				catch (...) {
					SendLocalChat("Usage: /volume <0-200>", kWeirdColor);
				}
				return;
			}

			if (std::strncmp(cmdText, "/seek ", 6) == 0) {
				std::string err;
				if (Soundpad::Seek(cmdText + 6, err)) {
					SendLocalChat("Seeked.", kWeirdColor);
				}
				else {
					SendLocalChat(err.c_str(), kWeirdColor);
				}
				return;
			}

			if (std::strncmp(cmdText, "/queue ", 7) == 0) {
				std::string source = cmdText + 7;
				if (source.size() >= 2 && source.front() == '"' && source.back() == '"') {
					source = source.substr(1, source.size() - 2);
				}
				std::string err;
				if (!Soundpad::Enqueue(source, err)) {
					SendLocalChat(err.c_str(), kWeirdColor);
				}
				return;
			}

			if (std::strcmp(cmdText, "/next") == 0) {
				std::string err;
				if (!Soundpad::Next(err)) {
					SendLocalChat(err.c_str(), kWeirdColor);
				}
				return;
			}

			if (std::strcmp(cmdText, "/prev") == 0) {
				std::string err;
				if (!Soundpad::Prev(err)) {
					SendLocalChat(err.c_str(), kWeirdColor);
				}
				return;
			}

			if (std::strncmp(cmdText, "/adddir ", 8) == 0) {
				std::string dir = cmdText + 8;
				if (dir.size() >= 2 && dir.front() == '"' && dir.back() == '"') {
					dir = dir.substr(1, dir.size() - 2);
				}
				std::string msg;
				Soundpad::AddDirectory(dir, msg);
				SendLocalChat(msg.c_str(), kWeirdColor);
				return;
			}

			if (std::strncmp(cmdText, "/wtp ", 5) == 0) {
				HandlePlayerMovementCommand(cmdText + 5, false);
				return;
			}

			if (std::strncmp(cmdText, "/wbring ", 8) == 0) {
				HandlePlayerMovementCommand(cmdText + 8, true);
				return;
			}

			if (std::strcmp(cmdText, "/droparmor") == 0) {
				HandleDropArmorCommand();
				return;
			}

			if (std::strcmp(cmdText, "/dropgun") == 0 || std::strncmp(cmdText, "/dropgun ", 9) == 0) {
				const char* args = (std::strlen(cmdText) > 9) ? (cmdText + 9) : "";
				HandleDropCurrentWeaponCommand(args);
				return;
			}

			if (std::strcmp(cmdText, "/dropmoney") == 0 || std::strncmp(cmdText, "/dropmoney ", 11) == 0) {
				const char* args = (std::strlen(cmdText) > 11) ? (cmdText + 11) : "";
				HandleDropMoneyCommand(args);
				return;
			}

			if (std::strcmp(cmdText, "/paint") == 0 || std::strncmp(cmdText, "/paint ", 7) == 0) {
				const char* args = (std::strlen(cmdText) > 7) ? (cmdText + 7) : "";
				HandlePaintCommand(args);
				return;
			}

			if (std::strncmp(cmdText, "/skin ", 6) == 0) {
				HandleSkinCommand(cmdText + 6);
				return;
			}

			if (std::strcmp(cmdText, "/sing") == 0 || std::strncmp(cmdText, "/sing ", 6) == 0) {
				const char* args = (std::strlen(cmdText) > 6) ? (cmdText + 6) : "";
				HandleSpeechListCommand(args, singSpeechIds);
				return;
			}

			if (std::strcmp(cmdText, "/taunt") == 0 || std::strncmp(cmdText, "/taunt ", 7) == 0) {
				const char* args = (std::strlen(cmdText) > 7) ? (cmdText + 7) : "";
				HandleSpeechListCommand(args, tauntSpeechIds);
				return;
			}

			if (std::strcmp(cmdText, "/whelp") == 0) {
				HandleWeirdHelpCommand();
				return;
			}

			if (std::strcmp(cmdText, "/distortcars") == 0) {
				enableVehicles = !enableVehicles;
				SendLocalChat(enableVehicles ? "Vehicle distortion enabled" : "Vehicle distortion disabled", kWeirdColor);
				return;
			}

			// TODO: sync drivers with their cars (if both distortions are active)
			if (std::strcmp(cmdText, "/distortpeds") == 0) {
				enablePeds = !enablePeds;
				SendLocalChat(enablePeds ? "Peds distortion enabled" : "Peds distortion disabled", kWeirdColor);
				return;
			}

			if (std::strcmp(cmdText, "/setmsgcolor") == 0 || std::strncmp(cmdText, "/setmsgcolor ", 13) == 0) {
				const char* arg = (std::strlen(cmdText) > 13) ? (cmdText + 13) : "";

				if (arg[0] == '\0' || _stricmp(arg, "off") == 0 || _stricmp(arg, "reset") == 0) {
					customMsgColor.clear();
					SendLocalChat("Message color: OFF (default)", kWeirdColor);
					return;
				}

				if (arg[0] == '#') {
					++arg;
				}

				bool validHex = (std::strlen(arg) == 6);
				for (int i = 0; i < 6 && validHex; ++i) {
					char c = arg[i];
					if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
						validHex = false;
					}
				}

				if (!validHex) {
					SendLocalChat("Usage: /setmsgcolor <RRGGBB> or /setmsgcolor off", kWeirdColor);
					return;
				}

				customMsgColor = arg;
				std::string confirm = "Message color set to {" + customMsgColor + "}#" + customMsgColor;
				SendLocalChat(confirm.c_str(), kWeirdColor);
				return;
			}

			if (cmdText[0] != '/' && !customMsgColor.empty()) {
				std::string coloredMsg = "{" + customMsgColor + "}" + cmdText;
				LibcxxString newText(coloredMsg.c_str());
				originalHandleChatSubmit(newText);
				return;
			}
		}

		originalHandleChatSubmit(text);
	}

	BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
		if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
			DisableThreadLibraryCalls(hModule);
		}
		else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
			Soundpad::Shutdown(true);
		}
		return TRUE;
	}

	static DWORD WINAPI InitThread(LPVOID) {
		FILE* log = nullptr;
		fopen_s(&log, "weird_log.txt", "w");
		if (log) {
			std::fprintf(log, "Requires SA:COOP (https://github.com/Karimov-Akbar/sa-coop) %s\n", kScriptVersion);
			std::fprintf(log, "1. DLL loaded. Waiting for coop.asi...\n");
			std::fflush(log);
		}

		HMODULE coopModule = nullptr;
		for (int i = 0; i < 100; ++i) {
			coopModule = GetModuleHandleA("coop.asi");
			if (coopModule) {
				break;
			}
			Sleep(100);
		}

		if (log) {
			std::fprintf(log, "2. coop.asi handle: 0x%p\n", coopModule);
			std::fflush(log);
		}

		if (!coopModule) {
			if (log) {
				std::fclose(log);
			}
			return 0;
		}
		Sleep(500);

		std::uintptr_t coopBase = reinterpret_cast<std::uintptr_t>(coopModule);
		playersInstance = reinterpret_cast<PlayersInstance_t>(coopBase + kPlayersInstanceRva);
		playersGet = reinterpret_cast<PlayersGet_t>(coopBase + kPlayersGetRva);
		gotoPlayer = reinterpret_cast<PlayersGotoPlayer_t>(coopBase + kGotoPlayerRva);
		bringPlayer = reinterpret_cast<PlayersBringPlayer_t>(coopBase + kBringPlayerRva);

		std::uintptr_t addrChatAdd = coopBase + kChatAddRva;
		std::uintptr_t addrChatSubmit = coopBase + kChatSubmitRva;

		if (log) {
			std::fprintf(log, "3. addrChatAdd: 0x%X | addrChatSubmit: 0x%X\n", addrChatAdd, addrChatSubmit);
			std::fflush(log);
		}

		if (MH_Initialize() == MH_OK) {
			if (addrChatAdd) {
				MH_STATUS s1 = MH_CreateHook(reinterpret_cast<LPVOID>(addrChatAdd), &HookedChatAdd, reinterpret_cast<LPVOID*>(&originalChatAdd));
				MH_EnableHook(reinterpret_cast<LPVOID>(addrChatAdd));
				if (log) {
					std::fprintf(log, "4. Hook ChatAdd status: %d\n", s1);
					std::fflush(log);
				}
			}
			if (addrChatSubmit) {
				MH_STATUS s2 = MH_CreateHook(reinterpret_cast<LPVOID>(addrChatSubmit), &HookedHandleChatSubmit, reinterpret_cast<LPVOID*>(&originalHandleChatSubmit));
				MH_EnableHook(reinterpret_cast<LPVOID>(addrChatSubmit));
				if (log) {
					std::fprintf(log, "5. Hook ChatSubmit status: %d\n", s2);
					std::fflush(log);
				}
			}
		}

		if (log) {
			std::fclose(log);
		}

		Soundpad::Init();
		return 0;
	}

	WeirdFuncs() {
		HANDLE thread = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
		if (thread) {
			CloseHandle(thread);
		}

		Soundpad::Init([](const std::string& msg) {
			SendLocalChat(msg.c_str(), kWeirdColor);
			});

		Events::gameProcessEvent += []() {
			ProcessSprayPainting();
			Soundpad::Update();
			};
		Events::drawingEvent += RenderPaintProgress;

		Events::vehicleRenderEvent.before += [](CVehicle* vehicle) {
			if (!enableVehicles || !vehicle || !vehicle->m_pRwClump) {
				return;
			}

			auto* frame = reinterpret_cast<RwFrame*>(vehicle->m_pRwClump->object.parent);
			if (frame) {
				float scaleXY = 1.0f;
				float scaleZ = 1.0f;
				CalculateSquashScale(vehSpeed, vehStrength, reinterpret_cast<std::uintptr_t>(vehicle), scaleXY, scaleZ);

				RwMatrix* matrix = RwFrameGetMatrix(frame);
				CBaseModelInfo* modelInfo = CModelInfo::GetModelInfo(vehicle->m_nModelIndex);
				float bottomZ = (modelInfo && modelInfo->m_pColModel)
					? modelInfo->m_pColModel->m_boundBox.m_vecMin.z
					: -0.9f;

				float offsetZ = -bottomZ * (scaleZ - 1.0f);

				matrix->pos.x += matrix->at.x * offsetZ;
				matrix->pos.y += matrix->at.y * offsetZ;
				matrix->pos.z += matrix->at.z * offsetZ;

				ApplyMatrixScale(matrix, scaleXY, scaleZ);
				RwFrameUpdateObjects(frame);
			}
			};

		Events::pedRenderEvent.before += [](CPed* ped) {
			if (!enablePeds || !ped || !ped->m_pRwClump) {
				return;
			}

			RpHAnimHierarchy* hierarchy = GetAnimHierarchyFromSkinClump(ped->m_pRwClump);
			if (!hierarchy) {
				return;
			}

			RwMatrix* boneMatrices = RpHAnimHierarchyGetMatrixArray(hierarchy);
			if (!boneMatrices || hierarchy->numNodes <= 0) {
				return;
			}

			float scaleXY = 1.0f;
			float scaleZ = 1.0f;
			CalculateSquashScale(pedSpeed, pedStrength, reinterpret_cast<std::uintptr_t>(ped), scaleXY, scaleZ);

			RwV3d pivotPos = boneMatrices[0].pos;
			float minZ = boneMatrices[0].pos.z;
			for (int i = 1; i < hierarchy->numNodes; ++i) {
				if (boneMatrices[i].pos.z < minZ) {
					minZ = boneMatrices[i].pos.z;
				}
			}
			pivotPos.z = minZ - 0.08f;

			for (int i = 0; i < hierarchy->numNodes; ++i) {
				RwV3dNormalize(&boneMatrices[i].right, &boneMatrices[i].right);
				RwV3dNormalize(&boneMatrices[i].up, &boneMatrices[i].up);
				RwV3dNormalize(&boneMatrices[i].at, &boneMatrices[i].at);

				boneMatrices[i].right.x *= scaleXY;
				boneMatrices[i].right.y *= scaleXY;
				boneMatrices[i].right.z *= scaleZ;

				boneMatrices[i].up.x *= scaleXY;
				boneMatrices[i].up.y *= scaleXY;
				boneMatrices[i].up.z *= scaleZ;

				boneMatrices[i].at.x *= scaleXY;
				boneMatrices[i].at.y *= scaleXY;
				boneMatrices[i].at.z *= scaleZ;

				boneMatrices[i].pos.x = pivotPos.x + (boneMatrices[i].pos.x - pivotPos.x) * scaleXY;
				boneMatrices[i].pos.y = pivotPos.y + (boneMatrices[i].pos.y - pivotPos.y) * scaleXY;
				boneMatrices[i].pos.z = pivotPos.z + (boneMatrices[i].pos.z - pivotPos.z) * scaleZ;
			}
			};
	}
} WeirdFuncsPlugin;
