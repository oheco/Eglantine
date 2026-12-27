// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string_view>
#include <thread>
#include "common/fs/path_util.h"
#include "common/scope_exit.h"
#include "ohos/clock_runner.h"
#include "ohos/homebrew.h"
#include "ohos/library.h"

extern "C" __attribute__((visibility("default"))) int eglantine_boot_clock_v1(
    const Eglantine::ClockHost* host);
extern "C" __attribute__((visibility("default"))) int eglantine_run_homebrew_v1(
    const Eglantine::ClockHost* host, int program_fd, int metadata_fd);
extern "C" __attribute__((visibility("default"))) int eglantine_run_game_v3(
    const Eglantine::ClockHost* host, const Eglantine::GameSession* game);
extern "C" __attribute__((visibility("default"))) int eglantine_library_v1(
    const char* files, const char* action, const char* id, const char* const* names,
    const int* descriptors, std::size_t count, Eglantine::LibraryReply reply, void* context);

namespace {

std::mutex session;

bool MakeDirectory(const std::filesystem::path& path) {
    return std::filesystem::create_directory(path) ||
           std::filesystem::is_directory(std::filesystem::symlink_status(path));
}

int Play(const Eglantine::ClockHost& host, const Eglantine::GameSession& game,
         const std::filesystem::path& work) {
    const std::string_view id{game.id};
    std::optional<Eglantine::Homebrew> program;
    if (id == "demo") {
        if (!game.demo || game.demo_size < 0x80 || game.demo_size > 64 * 1024 * 1024) {
            return 15;
        }
        const auto image = work / "StarTide.nro";
        std::ofstream out{image, std::ios::binary};
        out.write(reinterpret_cast<const char*>(game.demo), static_cast<std::streamsize>(game.demo_size));
        out.close();
        if (!out) {
            return 18;
        }
        program = Eglantine::Homebrew{image, false};
    } else {
        if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != id.npos) {
            return 15;
        }
        program = Eglantine::OpenGame(host.files, id, [&] { return host.cancelled(host.input); });
        if (!program) {
            return host.cancelled(host.input) ? 7 : 15;
        }
    }
    if (host.cancelled(host.input)) {
        return 7;
    }
    const auto files = std::filesystem::canonical(host.files) / "profiles";
    const auto cache = std::filesystem::canonical(host.cache) / "profiles";
    for (const auto& root : {files, cache}) {
        if (!MakeDirectory(root) || !MakeDirectory(root / id)) {
            return 18;
        }
    }
    if (!Common::FS::SetAppDirectories(files / id, cache / id)) {
        return 1;
    }
    return Eglantine::RunGame(*program, host, game);
}

int RunSession(const Eglantine::ClockHost* host, int program_fd, int metadata_fd,
               const Eglantine::GameSession* game) {
    try {
        if (host->cancelled(host->input)) {
            return 7;
        }
        if (!Common::FS::SetAppDirectories(host->files, host->cache)) {
            return 1;
        }
        const auto root = std::filesystem::canonical(host->cache);
        const bool diagnostic = program_fd < 0 && !game;
        const auto prefix = diagnostic ? "eglantine-clock-" : "eglantine-guest-";
        auto pattern = (root / (std::string{prefix} + "XXXXXX")).string();
        if (!mkdtemp(pattern.data())) {
            return 2;
        }
        const std::filesystem::path work{pattern};
        SCOPE_EXIT {
            std::error_code ec;
            if (work.parent_path() == root && work.filename().native().starts_with(prefix) &&
                std::filesystem::canonical(work, ec) == work && !ec) {
                std::filesystem::remove_all(work, ec);
            }
        };
        if (diagnostic) {
            return Eglantine::BootClock(work, true, host);
        }
        if (game) {
            return Play(*host, *game, work);
        }
        const auto program = Eglantine::PrepareHomebrew(work, program_fd, metadata_fd);
        if (!program) {
            return 14;
        }
        if (host->cancelled(host->input)) {
            return 7;
        }
        const auto files = work / "data";
        const auto cache = work / "cache";
        std::filesystem::create_directory(files);
        std::filesystem::create_directory(cache);
        if (!Common::FS::SetAppDirectories(files, cache)) {
            return 1;
        }
        return Eglantine::RunHomebrew(*program, 300, host);
    } catch (...) {
        return 9;
    }
}

int Start(const Eglantine::ClockHost* host, int program_fd, int metadata_fd,
          const Eglantine::GameSession* game = nullptr) {
    std::unique_lock lock{session, std::try_to_lock};
    if (!lock.owns_lock()) {
        return 8;
    }
    if (!host || !host->window || !host->width || !host->height || !host->files || !host->cache ||
        !host->input || !host->read_button || !host->cancelled) {
        return 1;
    }
    try {
        int result = 9;
        std::jthread emulation{[&] { result = RunSession(host, program_fd, metadata_fd, game); }};
        emulation.join();
        return result;
    } catch (...) {
        return 9;
    }
}

}

int eglantine_boot_clock_v1(const Eglantine::ClockHost* host) {
    return Start(host, -1, -1);
}

int eglantine_run_homebrew_v1(const Eglantine::ClockHost* host, int program_fd, int metadata_fd) {
    return program_fd < 0 || metadata_fd < -1 ? 14 : Start(host, program_fd, metadata_fd);
}

int eglantine_run_game_v3(const Eglantine::ClockHost* host, const Eglantine::GameSession* game) {
    if (!game || !game->id || !game->frame || !game->set_state || !game->paused || !game->extent ||
        !game->progress || !game->execution || !Eglantine::ValidOptions(game->options) || game->volume > 100) {
        return 14;
    }
    return Start(host, -1, -1, game);
}

int eglantine_library_v1(const char* files, const char* action, const char* id,
                         const char* const* names, const int* descriptors, std::size_t count,
                         Eglantine::LibraryReply reply, void* context) {
    if (!files || !action || !id || !reply || count > 32 || (count && (!names || !descriptors))) {
        return 14;
    }
    std::unique_lock lock{session, std::try_to_lock};
    if (!lock.owns_lock()) {
        return 8;
    }
    try {
        std::vector<std::string> paths;
        std::vector<int> handles;
        for (std::size_t i = 0; i < count; ++i) {
            if (!names[i] || descriptors[i] < 0) {
                return 14;
            }
            paths.emplace_back(names[i]);
            handles.push_back(descriptors[i]);
        }
        const auto result = Eglantine::LibraryRequest(files, action, id, paths, handles);
        reply(context, result.data(), result.size());
        return 0;
    } catch (...) {
        return 18;
    }
}
