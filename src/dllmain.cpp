#include <Windows.h>
#include "mod.hpp"

namespace {
    HANDLE g_initThread = nullptr;

    DWORD WINAPI InitThreadProc(LPVOID param) {
        auto moduleHandle = static_cast<HMODULE>(param);
        bsb::Mod::Instance().Initialize(moduleHandle);
        return 0;
    }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID /*reserved*/) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hModule);
        g_initThread = CreateThread(nullptr, 0, InitThreadProc, hModule, 0, nullptr);
        break;

    case DLL_PROCESS_DETACH:
        bsb::Mod::Instance().Shutdown();
        if (g_initThread) {
            CloseHandle(g_initThread);
            g_initThread = nullptr;
        }
        break;

    default:
        break;
    }
    return TRUE;
}
