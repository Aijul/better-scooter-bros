#include <Windows.h>
#include <ShlObj.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int kIdPathEdit = 101;
constexpr int kIdBrowseBtn = 102;
constexpr int kIdOnlyInVehicleChk = 103;
constexpr int kIdAutoEnterChk = 104;
constexpr int kIdStayInCarChk = 105;
constexpr int kIdDebugLogChk = 106;
constexpr int kIdInstallBtn = 107;
constexpr int kIdUninstallBtn = 108;
constexpr int kIdBuildAsiBtn = 109;
constexpr int kIdConfigBtn = 110;
constexpr int kIdStatusLabel = 111;

constexpr UINT kMsgBuildFinished = WM_APP + 1;

HWND g_pathEdit = nullptr;
HWND g_onlyInVehicleChk = nullptr;
HWND g_autoEnterChk = nullptr;
HWND g_stayInCarChk = nullptr;
HWND g_debugLogChk = nullptr;
HWND g_buildAsiBtn = nullptr;
HWND g_statusLabel = nullptr;

std::atomic<bool> g_buildInProgress{false};

std::filesystem::path GetInstallerDirectory() {
    wchar_t buffer[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (len == 0) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buffer).parent_path();
}

std::wstring GetSelectedPath() {
    const int length = GetWindowTextLengthW(g_pathEdit);
    if (length <= 0) {
        return L"";
    }
    std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
    GetWindowTextW(g_pathEdit, text.data(), length + 1);
    text.resize(static_cast<std::size_t>(length));
    return text;
}

void SetStatus(const std::wstring& message) {
    if (g_statusLabel) {
        SetWindowTextW(g_statusLabel, message.c_str());
    }
}

bool IsChecked(HWND checkbox) {
    return SendMessageW(checkbox, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

void SetChecked(HWND checkbox, bool checked) {
    SendMessageW(checkbox, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
}

std::filesystem::path ResolveInstallSubdir(const std::filesystem::path& targetDir) {
    std::error_code ec;
    const auto pluginsDir = targetDir / L"plugins";
    if (std::filesystem::exists(pluginsDir, ec) && std::filesystem::is_directory(pluginsDir, ec)) {
        return pluginsDir;
    }
    return targetDir;
}

bool HasAsiLoader(const std::filesystem::path& gameDir) {
    std::error_code ec;
    return std::filesystem::exists(gameDir / L"xinput1_4.dll", ec) ||
           std::filesystem::exists(gameDir / L"dinput8.dll", ec) ||
           std::filesystem::exists(gameDir / L"version.dll", ec);
}

std::string Trim(std::string value) {
    auto notSpace = [](unsigned char ch) { return !std::isspace(ch); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
    value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
    return value;
}

std::string ToLower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}

bool ParseBool(const std::string& raw, bool fallback) {
    const std::string lower = ToLower(Trim(raw));
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") return true;
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off") return false;
    return fallback;
}

void LoadIniIntoCheckboxes(const std::filesystem::path& iniPath) {
    std::ifstream file(iniPath);
    if (!file.is_open()) {
        return;
    }

    std::string line;
    while (std::getline(file, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') {
            continue;
        }
        const auto eqPos = line.find('=');
        if (eqPos == std::string::npos) {
            continue;
        }
        const std::string key = ToLower(Trim(line.substr(0, eqPos)));
        const std::string val = Trim(line.substr(eqPos + 1));

        if (key == "onlywheninsidevehicle") {
            SetChecked(g_onlyInVehicleChk, ParseBool(val, true));
        } else if (key == "autoentervehicleoncall") {
            SetChecked(g_autoEnterChk, ParseBool(val, false));
        } else if (key == "stayinvehicleduringrepair") {
            SetChecked(g_stayInCarChk, ParseBool(val, true));
        } else if (key == "debuglog") {
            SetChecked(g_debugLogChk, ParseBool(val, false));
        }
    }
}

bool WriteIniFromCheckboxes(const std::filesystem::path& iniPath) {
    std::ofstream file(iniPath, std::ios::trunc);
    if (!file.is_open()) {
        return false;
    }

    file << "; Better Scooter Bros Configuration\n\n"
         << "[General]\n"
         << "Enabled=true\n"
         << "DebugLog=" << (IsChecked(g_debugLogChk) ? "true" : "false") << "\n\n"
         << "[VehicleBehavior]\n"
         << "; Only activate stay-in-vehicle behavior when the player is already inside a vehicle\n"
         << "OnlyWhenInsideVehicle=" << (IsChecked(g_onlyInVehicleChk) ? "true" : "false") << "\n"
         << "; Automatically enter the nearby/target vehicle every time you call Scooter Bros\n"
         << "AutoEnterVehicleOnCall=" << (IsChecked(g_autoEnterChk) ? "true" : "false") << "\n"
         << "; Prevent the character from being forced out of the car when fixing it from inside\n"
         << "StayInVehicleDuringRepair=" << (IsChecked(g_stayInCarChk) ? "true" : "false") << "\n\n"
         << "[Advanced]\n"
         << "; JOAAT32 hash of the Scooter Bros script thread (verified 1.0.2.1: 0xAD7C5F4A)\n"
         << "ScooterBrosScriptHash=0xAD7C5F4A\n";

    return file.good();
}

std::filesystem::path FindSourceRoot() {
    std::error_code ec;
    std::filesystem::path dir = GetInstallerDirectory();
    for (int depth = 0; depth < 4; ++depth) {
        if (std::filesystem::exists(dir / L"CMakeLists.txt", ec)) {
            return dir;
        }
        if (!dir.has_parent_path() || dir.parent_path() == dir) {
            break;
        }
        dir = dir.parent_path();
    }
    return {};
}

bool RunCommandSync(const std::wstring& commandLine, const std::filesystem::path& workingDir, DWORD& outExitCode) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    std::wstring mutableCmd = commandLine;

    const BOOL ok = CreateProcessW(
        nullptr,
        mutableCmd.data(),
        nullptr,
        nullptr,
        FALSE,
        CREATE_NO_WINDOW,
        nullptr,
        workingDir.c_str(),
        &si,
        &pi);

    if (!ok) {
        outExitCode = GetLastError();
        return false;
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &outExitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return outExitCode == 0;
}

void HandleBuildAsi(HWND owner) {
    if (g_buildInProgress.exchange(true)) {
        return;
    }

    const std::filesystem::path sourceRoot = FindSourceRoot();
    if (sourceRoot.empty()) {
        g_buildInProgress.store(false);
        MessageBoxW(
            owner,
            L"CMakeLists.txt was not found near the installer.\n\nTo build BetterScooterBros.asi from source, run the installer from your cloned repository folder (with CMake and a C++20 compiler installed).",
            L"Build ASI",
            MB_OK | MB_ICONINFORMATION);
        return;
    }

    EnableWindow(g_buildAsiBtn, FALSE);
    SetStatus(L"Building BetterScooterBros.asi via CMake (please wait)...");

    std::thread([owner, sourceRoot]() {
        DWORD exitCode = 0;
        bool success = RunCommandSync(L"cmake -B build -A x64", sourceRoot, exitCode);
        if (success) {
            success = RunCommandSync(L"cmake --build build --config Release --target BetterScooterBros", sourceRoot, exitCode);
        }

        if (success) {
            std::error_code ec;
            const auto builtAsi = sourceRoot / L"build" / L"Release" / L"BetterScooterBros.asi";
            const auto destAsi = GetInstallerDirectory() / L"BetterScooterBros.asi";
            if (std::filesystem::exists(builtAsi, ec) && builtAsi != destAsi) {
                std::filesystem::copy_file(builtAsi, destAsi, std::filesystem::copy_options::overwrite_existing, ec);
            }
        }

        PostMessageW(owner, kMsgBuildFinished, success ? 1 : 0, static_cast<LPARAM>(exitCode));
    }).detach();
}

void BrowseForGameFolder(HWND owner) {
    BROWSEINFOW bi{};
    bi.hwndOwner = owner;
    bi.lpszTitle = L"Select your sixth title game directory";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;

    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) {
        return;
    }

    wchar_t path[MAX_PATH]{};
    if (SHGetPathFromIDListW(pidl, path)) {
        SetWindowTextW(g_pathEdit, path);
        const auto installDir = ResolveInstallSubdir(std::filesystem::path(path));
        LoadIniIntoCheckboxes(installDir / L"BetterScooterBros.ini");
        SetStatus(L"Directory selected. Choose options and click Install.");
    }
    CoTaskMemFree(pidl);
}

void HandleInstall(HWND owner) {
    const std::wstring targetStr = GetSelectedPath();
    if (targetStr.empty()) {
        MessageBoxW(owner, L"Please choose your sixth title game directory first.", L"Better Scooter Bros", MB_OK | MB_ICONWARNING);
        return;
    }

    const std::filesystem::path targetDir(targetStr);
    std::error_code ec;
    if (!std::filesystem::exists(targetDir, ec) || !std::filesystem::is_directory(targetDir, ec)) {
        MessageBoxW(owner, L"The selected directory does not exist.", L"Better Scooter Bros", MB_OK | MB_ICONERROR);
        return;
    }

    const std::filesystem::path sourceDir = GetInstallerDirectory();
    const std::filesystem::path asiSource = sourceDir / L"BetterScooterBros.asi";
    if (!std::filesystem::exists(asiSource, ec)) {
        MessageBoxW(
            owner,
            L"BetterScooterBros.asi was not found next to the installer.\nExtract the full release zip or click \"Build ASI\" first.",
            L"Better Scooter Bros",
            MB_OK | MB_ICONERROR);
        return;
    }

    const std::filesystem::path installDir = ResolveInstallSubdir(targetDir);

    const std::vector<std::wstring> requiredFiles = {
        L"BetterScooterBros.asi"
    };

    for (const auto& filename : requiredFiles) {
        const auto src = sourceDir / filename;
        const auto dst = installDir / filename;
        if (std::filesystem::exists(src, ec)) {
            std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) {
                const std::wstring err = L"Failed to copy " + filename + L".\nTry running as administrator if the game is in Program Files.";
                MessageBoxW(owner, err.c_str(), L"Better Scooter Bros", MB_OK | MB_ICONERROR);
                SetStatus(L"Install failed.");
                return;
            }
        }
    }

    // Write the user's selected checkbox options directly into BetterScooterBros.ini.
    const auto iniDst = installDir / L"BetterScooterBros.ini";
    if (!WriteIniFromCheckboxes(iniDst)) {
        MessageBoxW(owner, L"Installed ASI, but failed to write BetterScooterBros.ini.", L"Better Scooter Bros", MB_OK | MB_ICONWARNING);
    }

    SetStatus(L"Installed to: " + installDir.wstring());

    std::wstring doneMsg = L"Better Scooter Bros was installed successfully to:\n" + installDir.wstring();
    if (!HasAsiLoader(targetDir)) {
        doneMsg += L"\n\nNote: VISE (xinput1_4.dll) or another ASI loader (dinput8.dll / version.dll) was not detected in the game directory. Make sure VISE is installed so the mod loads.";
    }
    MessageBoxW(owner, doneMsg.c_str(), L"Better Scooter Bros", MB_OK | MB_ICONINFORMATION);
}

void HandleUninstall(HWND owner) {
    const std::wstring targetStr = GetSelectedPath();
    if (targetStr.empty()) {
        MessageBoxW(owner, L"Please choose your sixth title game directory first.", L"Better Scooter Bros", MB_OK | MB_ICONWARNING);
        return;
    }

    const std::filesystem::path targetDir(targetStr);
    std::error_code ec;
    if (!std::filesystem::exists(targetDir, ec) || !std::filesystem::is_directory(targetDir, ec)) {
        MessageBoxW(owner, L"The selected directory does not exist.", L"Better Scooter Bros", MB_OK | MB_ICONERROR);
        return;
    }

    const std::vector<std::filesystem::path> searchDirs = {
        targetDir,
        targetDir / L"plugins"
    };

    const std::vector<std::wstring> modFiles = {
        L"BetterScooterBros.asi",
        L"BetterScooterBros.ini",
        L"signatures.ini",
        L"BetterScooterBros.log"
    };

    int removedCount = 0;
    for (const auto& dir : searchDirs) {
        if (!std::filesystem::exists(dir, ec)) {
            continue;
        }
        for (const auto& filename : modFiles) {
            const auto filePath = dir / filename;
            if (std::filesystem::exists(filePath, ec)) {
                if (std::filesystem::remove(filePath, ec)) {
                    ++removedCount;
                }
            }
        }
    }

    if (removedCount > 0) {
        SetStatus(L"Uninstalled (" + std::to_wstring(removedCount) + L" files removed).");
        const std::wstring msg = L"Better Scooter Bros was uninstalled (" + std::to_wstring(removedCount) + L" files removed).";
        MessageBoxW(owner, msg.c_str(), L"Better Scooter Bros", MB_OK | MB_ICONINFORMATION);
    } else {
        SetStatus(L"No Better Scooter Bros files found in that directory.");
        MessageBoxW(owner, L"No Better Scooter Bros files were found in the selected directory.", L"Better Scooter Bros", MB_OK | MB_ICONINFORMATION);
    }
}

void HandleOpenConfig(HWND owner) {
    std::error_code ec;
    const std::wstring targetStr = GetSelectedPath();
    std::filesystem::path iniPath;

    if (!targetStr.empty()) {
        const auto installDir = ResolveInstallSubdir(std::filesystem::path(targetStr));
        if (std::filesystem::exists(installDir / L"BetterScooterBros.ini", ec)) {
            iniPath = installDir / L"BetterScooterBros.ini";
        }
    }

    if (iniPath.empty()) {
        const auto localIni = GetInstallerDirectory() / L"BetterScooterBros.ini";
        if (std::filesystem::exists(localIni, ec)) {
            iniPath = localIni;
        }
    }

    if (iniPath.empty()) {
        MessageBoxW(owner, L"BetterScooterBros.ini was not found yet. Install the mod first.", L"Better Scooter Bros", MB_OK | MB_ICONWARNING);
        return;
    }

    ShellExecuteW(owner, L"open", iniPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        HFONT uiFont = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));

        HWND header = CreateWindowExW(
            0, L"STATIC",
            L"Select your sixth title game directory, customize options, and click Install:",
            WS_CHILD | WS_VISIBLE,
            16, 14, 480, 22,
            hwnd, nullptr, nullptr, nullptr);
        SendMessageW(header, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        g_pathEdit = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            16, 40, 384, 26,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPathEdit)), nullptr, nullptr);
        SendMessageW(g_pathEdit, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        HWND browseBtn = CreateWindowExW(
            0, L"BUTTON", L"Browse...",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            408, 39, 88, 28,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBrowseBtn)), nullptr, nullptr);
        SendMessageW(browseBtn, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        g_onlyInVehicleChk = CreateWindowExW(
            0, L"BUTTON", L"Only apply when already inside a vehicle (OnlyWhenInsideVehicle)",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            16, 78, 480, 22,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOnlyInVehicleChk)), nullptr, nullptr);
        SendMessageW(g_onlyInVehicleChk, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);
        SetChecked(g_onlyInVehicleChk, true);

        g_autoEnterChk = CreateWindowExW(
            0, L"BUTTON", L"Auto-enter vehicle when calling Scooter Bros (AutoEnterVehicleOnCall)",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            16, 102, 480, 22,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdAutoEnterChk)), nullptr, nullptr);
        SendMessageW(g_autoEnterChk, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);
        SetChecked(g_autoEnterChk, false);

        g_stayInCarChk = CreateWindowExW(
            0, L"BUTTON", L"Stay in vehicle during repair (StayInVehicleDuringRepair)",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            16, 126, 480, 22,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdStayInCarChk)), nullptr, nullptr);
        SendMessageW(g_stayInCarChk, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);
        SetChecked(g_stayInCarChk, true);

        g_debugLogChk = CreateWindowExW(
            0, L"BUTTON", L"Enable debug logging (DebugLog)",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            16, 150, 480, 22,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdDebugLogChk)), nullptr, nullptr);
        SendMessageW(g_debugLogChk, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);
        SetChecked(g_debugLogChk, false);

        HWND installBtn = CreateWindowExW(
            0, L"BUTTON", L"Install",
            WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
            16, 186, 114, 34,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdInstallBtn)), nullptr, nullptr);
        SendMessageW(installBtn, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        HWND uninstallBtn = CreateWindowExW(
            0, L"BUTTON", L"Uninstall",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            138, 186, 114, 34,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdUninstallBtn)), nullptr, nullptr);
        SendMessageW(uninstallBtn, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        g_buildAsiBtn = CreateWindowExW(
            0, L"BUTTON", L"Build ASI",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            260, 186, 114, 34,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBuildAsiBtn)), nullptr, nullptr);
        SendMessageW(g_buildAsiBtn, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        HWND configBtn = CreateWindowExW(
            0, L"BUTTON", L"Open Config",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            382, 186, 114, 34,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdConfigBtn)), nullptr, nullptr);
        SendMessageW(configBtn, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        g_statusLabel = CreateWindowExW(
            0, L"STATIC", L"Ready.",
            WS_CHILD | WS_VISIBLE,
            16, 232, 480, 22,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdStatusLabel)), nullptr, nullptr);
        SendMessageW(g_statusLabel, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        LoadIniIntoCheckboxes(GetInstallerDirectory() / L"BetterScooterBros.ini");
        return 0;
    }

    case WM_COMMAND: {
        const int controlId = LOWORD(wParam);
        if (controlId == kIdBrowseBtn) {
            BrowseForGameFolder(hwnd);
            return 0;
        }
        if (controlId == kIdInstallBtn) {
            HandleInstall(hwnd);
            return 0;
        }
        if (controlId == kIdUninstallBtn) {
            HandleUninstall(hwnd);
            return 0;
        }
        if (controlId == kIdBuildAsiBtn) {
            HandleBuildAsi(hwnd);
            return 0;
        }
        if (controlId == kIdConfigBtn) {
            HandleOpenConfig(hwnd);
            return 0;
        }
        break;
    }

    case kMsgBuildFinished: {
        g_buildInProgress.store(false);
        EnableWindow(g_buildAsiBtn, TRUE);

        if (wParam != 0) {
            SetStatus(L"Build succeeded! BetterScooterBros.asi is ready to install.");
            MessageBoxW(
                hwnd,
                L"Successfully compiled BetterScooterBros.asi.\nYou can now click Install to deploy it to your sixth title directory.",
                L"Build ASI",
                MB_OK | MB_ICONINFORMATION);
        } else {
            SetStatus(L"Build failed. Ensure CMake and a C++20 compiler are installed.");
            const std::wstring errMsg =
                L"Failed to build BetterScooterBros.asi (exit code " +
                std::to_wstring(static_cast<unsigned long>(lParam)) +
                L").\nMake sure CMake and Visual Studio C++ Build Tools are installed and on PATH.";
            MessageBoxW(hwnd, errMsg.c_str(), L"Build ASI", MB_OK | MB_ICONERROR);
        }
        return 0;
    }

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, LPSTR /*lpCmdLine*/, int nCmdShow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    constexpr wchar_t kClassName[] = L"BetterScooterBrosInstallerWindow";

    WNDCLASSW wc{};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kClassName;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);

    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(
        0,
        kClassName,
        L"Better Scooter Bros - Installer",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT,
        528, 304,
        nullptr, nullptr, hInstance, nullptr);

    if (!hwnd) {
        CoUninitialize();
        return 1;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return 0;
}
