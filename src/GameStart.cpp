/*
 Copyright (C) 2024 BeamMP Ltd., BeamMP team and contributors.
 Licensed under AGPL-3.0 (or later), see <https://www.gnu.org/licenses/>.
 SPDX-License-Identifier: AGPL-3.0-or-later
*/

#include <cstring>
#include "Utils.h"
#if defined(_WIN32)
#include <shlobj.h>
#elif defined(__linux__) || defined(__APPLE__)
#include "vdf_parser.hpp"
#include <pwd.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "Logger.h"
#include "Options.h"
#include "Startup.h"
#include <Security/Init.h>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include "Network/network.hpp"

unsigned long GamePID = 0;
#if defined(_WIN32)
std::wstring QueryKey(HKEY hKey, int ID);
std::filesystem::path GetGamePath() {
    static std::filesystem::path Path;
    if (!Path.empty())
        return Path.wstring();

    if (options.user_path) {
        if (std::filesystem::exists(options.user_path)) {
            Path = options.user_path;
            debug(L"Using custom user folder path: " + Path.wstring());
        } else
            warn(L"Invalid or non-existent path (" + Utils::ToWString(options.user_path) + L") specified using --user-path, skipping");
    }

    if (const auto startupIniPath = std::filesystem::path(GetGameDir()) / "startup.ini"; exists(startupIniPath)) {

        if (std::ifstream startupIni(startupIniPath); startupIni.is_open()) {
            std::string contents((std::istreambuf_iterator(startupIni)), std::istreambuf_iterator<char>());
            startupIni.close();

            auto ini = Utils::ParseINI(contents);
            if (ini.empty()) 
                warn("Failed to parse startup.ini");
            else
                debug("Successfully parsed startup.ini");

            std::wstring userPath;
            if (ini.contains("filesystem") && std::get<std::map<std::string, std::string>>(ini["filesystem"]).contains("UserPath"))
                userPath = Utils::ToWString(std::get<std::map<std::string, std::string>>(ini["filesystem"])["UserPath"]);

            if (userPath = Utils::ExpandEnvVars(userPath); std::filesystem::exists(userPath)) {
                Path = userPath;
                debug(L"Using custom user folder path from startup.ini: " + Path.wstring());
            } else
                warn(L"Found custom user folder path (" + userPath + L") in startup.ini but it doesn't exist, skipping");
        }

        if (Path.empty()) {
            wchar_t* appDataPath = new wchar_t[MAX_PATH];
            HRESULT result = SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, appDataPath);

            if (!SUCCEEDED(result)) {
                fatal("Cannot get Local Appdata directory");
            }

            auto BeamNGAppdataPath = std::filesystem::path(appDataPath) / "BeamNG";

            if (const auto beamngIniPath = BeamNGAppdataPath / "BeamNG.Drive.ini"; exists(beamngIniPath)) {
                if (std::ifstream beamngIni(beamngIniPath); beamngIni.is_open()) {
                    std::string contents((std::istreambuf_iterator(beamngIni)), std::istreambuf_iterator<char>());
                    beamngIni.close();

                    auto ini = Utils::ParseINI(contents);
                    if (ini.empty())
                        warn("Failed to parse BeamNG.Drive.ini");
                    else
                        debug("Successfully parsed BeamNG.Drive.ini");

                    std::wstring userPath;

                    if (ini.contains("userFolder")) {
                        userPath = Utils::ToWString(std::get<std::string>(ini["userFolder"]));
                        userPath.erase(0, userPath.find_first_not_of(L" \t"));

                    }

                    if (userPath = std::filesystem::path(Utils::ExpandEnvVars(userPath)); std::filesystem::exists(userPath)) {
                        Path = userPath;
                        debug(L"Using custom user folder path from BeamNG.Drive.ini: " + Path.wstring());
                    } else
                        warn(L"Found custom user folder path (" + userPath + L") in BeamNG.Drive.ini but it doesn't exist, skipping");
                }
            }

            if (Path.empty()) {
                Path = BeamNGAppdataPath / "BeamNG.drive";
            }

            delete[] appDataPath;
        }
    }

    std::string Ver = CheckVer(GetGameDir());
    Ver = Ver.substr(0, Ver.find('.', Ver.find('.') + 1));
    Path /= Utils::ToWString("current");
    return Path;
}
#elif defined(__linux__)
std::filesystem::path GetGamePath() {
    static std::filesystem::path Path;
    if (!Path.empty())
        return Path;

    if (options.user_path) {
        if (std::filesystem::exists(options.user_path)) {
            Path = options.user_path;
            debug("Using custom user folder path: " + Path.string());
        } else
            warn("Invalid or non-existent path (" + std::string(options.user_path) + ") specified using --user-path, skipping");
    }

    if (Path.empty()) {
        // Right now only steam is supported
        struct passwd* pw = getpwuid(getuid());
        std::string homeDir = pw->pw_dir;

        Path = homeDir + "/.local/share/BeamNG/BeamNG.drive/";
    }

    std::string Ver = CheckVer(GetGameDir());
    Ver = Ver.substr(0, Ver.find('.', Ver.find('.') + 1));
    Path /= "current/";
    return Path;
}
#elif defined(__APPLE__)
std::filesystem::path GetGamePath() {
    const std::string bottle = GetBottlePath();
    if (!bottle.empty()) {
        return std::filesystem::path(bottle) / "drive_c/users/crossover/AppData/Local/BeamNG/BeamNG.drive/current";
    }
    struct passwd* pw = getpwuid(getuid());
    return std::filesystem::path(pw->pw_dir) / "drive_c/users/crossover/AppData/Local/BeamNG/BeamNG.drive/current";
}
#endif

#if defined(_WIN32)
void StartGame(std::wstring Dir) {
    BOOL bSuccess = FALSE;
    PROCESS_INFORMATION pi;
    STARTUPINFOW si = { 0 };
    si.cb = sizeof(si);
    std::wstring BaseDir = Dir; //+"\\Bin64";
    // Dir += R"(\Bin64\BeamNG.drive.x64.exe)";
    Dir += L"\\BeamNG.drive.exe";
    std::wstring gameArgs = L"";

    for (int i = 0; i < options.game_arguments_length; i++) {
        gameArgs += L" ";
        gameArgs += Utils::ToWString(options.game_arguments[i]);
    }

    debug(L"BeamNG executable path: " + Dir);

    bSuccess = CreateProcessW(nullptr, (wchar_t*)(Dir + gameArgs).c_str(), nullptr, nullptr, TRUE, 0, nullptr, BaseDir.c_str(), &si, &pi);
    if (bSuccess) {
        info("Game Launched!");
        GamePID = pi.dwProcessId;
        WaitForSingleObject(pi.hProcess, INFINITE);
        error("Game Closed! launcher closing soon");
    } else {
        std::string err = "";

        DWORD dw = GetLastError();
        LPVOID lpErrorMsgBuffer;

        if (FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, dw,
                MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPTSTR)&lpErrorMsgBuffer, 0, nullptr)
            == 0) {
            err = "Unknown error code: " + std::to_string(dw);
        } else {
            err = "Error " + std::to_string(dw) + ": " + (char*)lpErrorMsgBuffer;
        }

        error("Failed to Launch the game! launcher closing soon. " + err);
    }
    std::this_thread::sleep_for(std::chrono::seconds(5));
    exit(2);
}
#elif defined(__linux__)
void StartGame(std::string Dir) {
    std::string filename = (Dir + "/BinLinux/BeamNG.drive.x64");
    std::vector<const char*> argv;
    argv.push_back(filename.data());
    for (int i = 0; i < options.game_arguments_length; i++) {
        argv.push_back(options.game_arguments[i]);
    }

    argv.push_back(nullptr);
    pid_t pid;

    posix_spawn_file_actions_t file_actions;
    auto status = posix_spawn_file_actions_init(&file_actions);
    // disable stdout
    if (status != 0) {
        error(std::string("posix_spawn_file_actions_init failed: ") + std::strerror(errno));
    }
    status = posix_spawn_file_actions_addclose(&file_actions, STDOUT_FILENO);
    if (status != 0) {
        error(std::string("posix_spawn_file_actions_addclose for STDOUT failed: ") + std::strerror(errno));
    }
    status = posix_spawn_file_actions_addclose(&file_actions, STDERR_FILENO);
    if (status != 0) {
        error(std::string("posix_spawn_file_actions_addclose for STDERR failed: ") + std::strerror(errno));
    }

    // launch the game
    int result = posix_spawn(&pid, filename.c_str(), &file_actions, NULL, const_cast<char**>(argv.data()), environ);

    if (result != 0) {
        error("Failed to Launch the game! launcher closing soon");
        return;
    } else {
        waitpid(pid, &status, 0);
        error("Game Closed! launcher closing soon");
    }

    std::this_thread::sleep_for(std::chrono::seconds(5));
    exit(2);
}

#elif defined(__APPLE__)
namespace {
bool IsMacOSBeamNgWineProcessRunning() {
    const char* patterns[] = {
        "BeamNG.drive.x64.exe",
        "BeamNG.drive.exe",
        "steamapps/common/BeamNG.drive",
        "BeamNG.drive/Bin64",
    };
    for (const char* pattern : patterns) {
        std::string cmd = "pgrep -f '";
        cmd += pattern;
        cmd += "' 2>/dev/null";
        auto [out, rawStatus] = Utils::runCommand(cmd.c_str());
        (void)rawStatus;
        if (!Utils::Trim(out).empty()) {
            return true;
        }
    }
    return false;
}

bool IsGameSessionActive() {
    return GameCoreConnected.load() || IsMacOSBeamNgWineProcessRunning();
}
} // namespace

void StartGame(std::string Dir) {
    extern char **environ;
    int status;

    // Steam/CrossOver installs use the root launcher (same as Windows), which spawns Bin64 with --launch.
    std::filesystem::path executable = std::filesystem::path(Dir) / "BeamNG.drive.exe";
    bool steamStyleLaunch = std::filesystem::exists(executable);
    if (!steamStyleLaunch) {
        executable = std::filesystem::path(Dir) / "Bin64" / "BeamNG.drive.x64.exe";
        if (!std::filesystem::exists(executable)) {
            error("Neither BeamNG.drive.exe nor Bin64/BeamNG.drive.x64.exe exists in: " + Dir);
            std::this_thread::sleep_for(std::chrono::seconds(5));
            exit(1);
        }
    }

    std::filesystem::path crossoverLauncher;
    const std::string bottlePrefix = GetBottlePath();
    const std::string bottleName = GetBottleName();

    if (options.wine_executable.empty()) {
        auto mdfindCmd = Utils::runCommand("mdfind kMDItemCFBundleIdentifier = 'com.codeweavers.CrossOver'");
        std::string mdfindPaths = mdfindCmd.first;
        if (mdfindCmd.second != 0) {
            error("Failed to detect CrossOver directory. Please ensure CrossOver is installed on your Mac.");
            std::this_thread::sleep_for(std::chrono::seconds(5));
            exit(1);
        }
        std::istringstream stream(mdfindPaths);
        std::string line;
        std::filesystem::path crossoverPath;
        int crossOverCount = 0;
        while (std::getline(stream, line)) {
            if (line.find("CrossOver.app") != std::string::npos) {
                crossoverPath = std::filesystem::path(line);
                crossOverCount++;
                if (crossOverCount > 1) {
                    error("Multiple CrossOver.app found. Please pass --wine with the path to cxstart or wine.");
                    std::this_thread::sleep_for(std::chrono::seconds(5));
                    exit(1);
                }
            }
        }
        if (crossoverPath.empty()) {
            error("No valid CrossOver.app found.");
            std::this_thread::sleep_for(std::chrono::seconds(5));
            exit(1);
        }
        crossoverLauncher = crossoverPath / "Contents" / "SharedSupport" / "CrossOver" / "bin" / "cxstart";
    } else {
        crossoverLauncher = options.wine_executable;
    }

    if (bottleName.empty()) {
        error("Could not determine CrossOver bottle name. Use --bottle or --bottle-path.");
        std::this_thread::sleep_for(std::chrono::seconds(5));
        exit(1);
    }

    const bool usesCxstart = crossoverLauncher.filename() == "cxstart";
    if (!usesCxstart && !bottlePrefix.empty()) {
        setenv("WINEPREFIX", bottlePrefix.c_str(), 1);
    }

    // CoreNetwork starts on the main thread right after InitGame(); give it a moment to bind.
    std::this_thread::sleep_for(std::chrono::seconds(2));

    std::vector<std::string> argStorage;
    argStorage.push_back(crossoverLauncher.string());
    argStorage.push_back("--bottle");
    argStorage.push_back(bottleName);
    argStorage.push_back(executable.string());
    if (steamStyleLaunch && options.game_arguments_length == 0) {
        argStorage.emplace_back("--");
        argStorage.emplace_back("--launch");
    }
    bool gpuDrivenChosen = false;
    for (int i = 0; i < options.game_arguments_length; i++) {
        argStorage.emplace_back(options.game_arguments[i]);
        if (std::string(options.game_arguments[i]).find("gfxgpudriven") != std::string::npos)
            gpuDrivenChosen = true;
    }
    // Under CrossOver's D3D12 (0.40.6) GPU-driven multi-draw fails ("failed to create draw-indexed command
    // signature" thousands of times a second) and the game can die; turn it off unless the user chose.
    if (!gpuDrivenChosen)
        argStorage.emplace_back("-nogfxgpudriven");

    std::vector<const char*> argv;
    for (const auto& arg : argStorage) {
        argv.push_back(arg.c_str());
    }
    argv.push_back(nullptr);

    std::string launchLog = "Launching:";
    for (const auto& arg : argStorage)
        launchLog += " " + arg;
    info(launchLog);

    pid_t pid;
    posix_spawn_file_actions_t spawn_actions;
    posix_spawnattr_t spawnattr;
    posix_spawn_file_actions_init(&spawn_actions);
    posix_spawnattr_init(&spawnattr);
    posix_spawn_file_actions_addchdir_np(&spawn_actions, Dir.c_str());
    posix_spawnattr_setflags(&spawnattr, POSIX_SPAWN_CLOEXEC_DEFAULT);

    int result = posix_spawn(&pid, crossoverLauncher.c_str(), &spawn_actions, &spawnattr,
                             const_cast<char**>(argv.data()), environ);
    posix_spawnattr_destroy(&spawnattr);
    posix_spawn_file_actions_destroy(&spawn_actions);
    if (result != 0) {
        error(std::string("Failed to launch the game (posix_spawn): ") + std::strerror(result));
        std::this_thread::sleep_for(std::chrono::seconds(5));
        exit(1);
    }

    info("CrossOver started (pid " + std::to_string(pid) + "). Waiting for BeamNG to connect…");
    waitpid(pid, &status, 0);

    const auto startupDeadline = std::chrono::steady_clock::now() + std::chrono::minutes(3);
    bool sawGameActivity = false;
    while (std::chrono::steady_clock::now() < startupDeadline) {
        if (IsGameSessionActive()) {
            sawGameActivity = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    if (!sawGameActivity) {
        warn("BeamNG did not connect to the launcher within 3 minutes. "
             "If the game window is open, keep this launcher window open. "
             "Wine/CrossOver errors should appear above in this terminal.");
        return;
    }

    while (IsGameSessionActive()) {
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }

    info("Game closed! Launcher will now exit.");
    std::this_thread::sleep_for(std::chrono::seconds(5));
    exit(2);
}
#endif

void InitGame(const beammp_fs_string& Dir) {
    if (!options.no_launch) {
        std::thread Game(StartGame, Dir);
        Game.detach();
    }
}
