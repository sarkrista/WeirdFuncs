#include "ServerHooks.h"

#include <windows.h>
#include <TlHelp32.h>

#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace {
	FILE* logFile = nullptr;
	std::mutex logMutex;

	std::string GetLogPath(HMODULE module) {
		char path[MAX_PATH]{};
		GetModuleFileNameA(module, path, MAX_PATH);
		std::string dir(path);
		return dir.substr(0, dir.find_last_of("\\/") + 1) + "WeirdFuncsServer.log";
	}

	void InitLog(HMODULE module) {
		std::lock_guard<std::mutex> lock(logMutex);
		if (!logFile) {
			std::string path = GetLogPath(module);
			fopen_s(&logFile, path.c_str(), "a");
		}
	}

	void WriteLog(const char* fmt, ...) {
		std::lock_guard<std::mutex> lock(logMutex);
		if (!logFile) {
			return;
		}

		va_list args;
		va_start(args, fmt);
		std::vfprintf(logFile, fmt, args);
		va_end(args);
		std::fprintf(logFile, "\n");
		std::fflush(logFile);
	}

	void CloseLog() {
		std::lock_guard<std::mutex> lock(logMutex);
		if (logFile) {
			std::fclose(logFile);
			logFile = nullptr;
		}
	}

	bool IsRunningInCoopServer() {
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

	bool InjectSelfByPid(DWORD pid, const char* selfDllPath) {
		HANDLE process = OpenProcess(
			PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
			FALSE,
			pid);

		if (!process) {
			WriteLog("[Watcher] OpenProcess failed for PID %lu (err=%lu)", pid, GetLastError());
			return false;
		}

		size_t allocSize = std::strlen(selfDllPath) + 1;
		LPVOID remoteMem = VirtualAllocEx(process, nullptr, allocSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
		if (!remoteMem) {
			CloseHandle(process);
			return false;
		}

		if (!WriteProcessMemory(process, remoteMem, selfDllPath, allocSize, nullptr)) {
			VirtualFreeEx(process, remoteMem, 0, MEM_RELEASE);
			CloseHandle(process);
			return false;
		}

		HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
		auto loadLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(kernel32, "LoadLibraryA"));

		HANDLE thread = CreateRemoteThread(process, nullptr, 0, loadLib, remoteMem, 0, nullptr);
		if (!thread) {
			WriteLog("[Watcher] CreateRemoteThread failed for PID %lu (err=%lu)", pid, GetLastError());
			VirtualFreeEx(process, remoteMem, 0, MEM_RELEASE);
			CloseHandle(process);
			return false;
		}

		WaitForSingleObject(thread, 5000);
		CloseHandle(thread);
		VirtualFreeEx(process, remoteMem, 0, MEM_RELEASE);
		CloseHandle(process);
		return true;
	}

	DWORD WINAPI WatcherThread(LPVOID module) {
		char selfPath[MAX_PATH]{};
		GetModuleFileNameA(static_cast<HMODULE>(module), selfPath, MAX_PATH);
		WriteLog("[Watcher] Started inside host process %lu, watching for coop-server.exe...", GetCurrentProcessId());

		DWORD lastInjectedPid = 0;

		for (;;) {
			DWORD currentPid = 0;
			HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
			if (snap != INVALID_HANDLE_VALUE) {
				PROCESSENTRY32 pe{};
				pe.dwSize = sizeof(pe);
				if (Process32First(snap, &pe)) {
					do {
						if (_wcsicmp(pe.szExeFile, L"coop-server.exe") == 0) {
							currentPid = pe.th32ProcessID;
							break;
						}
					} while (Process32Next(snap, &pe));
				}
				CloseHandle(snap);
			}

			if (currentPid != 0 && currentPid != lastInjectedPid) {
				Sleep(1000);
				if (InjectSelfByPid(currentPid, selfPath)) {
					lastInjectedPid = currentPid;
					WriteLog("[Watcher] Successfully injected into coop-server.exe (PID %lu)", currentPid);
				}
			}
			else if (currentPid == 0) {
				lastInjectedPid = 0;
			}

			Sleep(500);
		}
	}

	DWORD WINAPI ServerInitThread(LPVOID module) {
		char selfPath[MAX_PATH]{};
		GetModuleFileNameA(static_cast<HMODULE>(module), selfPath, MAX_PATH);
		WriteLog("[Server] WeirdFuncsServer loaded from %s into coop-server.exe (PID %lu)", selfPath, GetCurrentProcessId());

		WeirdFuncsServer::InstallServerHooks();
		return 0;
	}
}

extern "C" __declspec(dllexport) BOOL WINAPI WeirdFuncsServerInitialize() {
	return TRUE;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID lpReserved) {
	if (reason == DLL_PROCESS_ATTACH) {
		DisableThreadLibraryCalls(module);
		InitLog(module);

		auto threadProc = IsRunningInCoopServer() ? ServerInitThread : WatcherThread;
		HANDLE thread = CreateThread(nullptr, 0, threadProc, module, 0, nullptr);
		if (thread) {
			CloseHandle(thread);
		}
	}
	else if (reason == DLL_PROCESS_DETACH && lpReserved == nullptr) {
		if (IsRunningInCoopServer()) {
			WeirdFuncsServer::RemoveServerHooks();
		}
		CloseLog();
	}
	return TRUE;
}
