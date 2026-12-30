#include <Windows.h>
#include <ShlObj.h>
#include <shellapi.h>

#include <filesystem>
#include <string>
#include <vector>

namespace {

constexpr int kIdPathEdit = 101;
constexpr int kIdBrowseBtn = 102;
constexpr int kIdInstallBtn = 103;
constexpr int kIdUninstallBtn = 104;
constexpr int kIdConfigBtn = 105;
constexpr int kIdStatusLabel = 106;

HWND g_pathEdit = nullptr;
HWND g_statusLabel = nullptr;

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
        SetStatus(L"Directory selected. Click Install or Uninstall.");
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
            L"BetterScooterBros.asi was not found next to the installer.\nPlease extract the entire zip archive before running the installer.",
            L"Better Scooter Bros",
            MB_OK | MB_ICONERROR);
        return;
    }

    const std::filesystem::path installDir = ResolveInstallSubdir(targetDir);

    const std::vector<std::wstring> requiredFiles = {
        L"BetterScooterBros.asi",
        L"signatures.ini"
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

    // Preserve user's existing BetterScooterBros.ini if already customized.
    const auto iniSrc = sourceDir / L"BetterScooterBros.ini";
    const auto iniDst = installDir / L"BetterScooterBros.ini";
    if (std::filesystem::exists(iniSrc, ec) && !std::filesystem::exists(iniDst, ec)) {
        std::filesystem::copy_file(iniSrc, iniDst, std::filesystem::copy_options::none, ec);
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
            L"Select your sixth title game directory, then click Install or Uninstall:",
            WS_CHILD | WS_VISIBLE,
            16, 16, 468, 22,
            hwnd, nullptr, nullptr, nullptr);
        SendMessageW(header, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        g_pathEdit = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            16, 44, 372, 26,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPathEdit)), nullptr, nullptr);
        SendMessageW(g_pathEdit, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        HWND browseBtn = CreateWindowExW(
            0, L"BUTTON", L"Browse...",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            396, 43, 88, 28,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBrowseBtn)), nullptr, nullptr);
        SendMessageW(browseBtn, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        HWND installBtn = CreateWindowExW(
            0, L"BUTTON", L"Install",
            WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
            16, 86, 150, 34,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdInstallBtn)), nullptr, nullptr);
        SendMessageW(installBtn, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        HWND uninstallBtn = CreateWindowExW(
            0, L"BUTTON", L"Uninstall",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            175, 86, 150, 34,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdUninstallBtn)), nullptr, nullptr);
        SendMessageW(uninstallBtn, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        HWND configBtn = CreateWindowExW(
            0, L"BUTTON", L"Open Config",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            334, 86, 150, 34,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdConfigBtn)), nullptr, nullptr);
        SendMessageW(configBtn, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);

        g_statusLabel = CreateWindowExW(
            0, L"STATIC", L"Ready.",
            WS_CHILD | WS_VISIBLE,
            16, 134, 468, 22,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdStatusLabel)), nullptr, nullptr);
        SendMessageW(g_statusLabel, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);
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
        if (controlId == kIdConfigBtn) {
            HandleOpenConfig(hwnd);
            return 0;
        }
        break;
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
        516, 206,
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
