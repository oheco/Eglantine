// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdio>
#include <filesystem>
#include <fstream>
#include "common/fs/path_util.h"

int main() {
    namespace fs = std::filesystem;
    using namespace Common::FS;
    const auto work = fs::current_path();
    const auto files = work / "app files";
    const auto cache = work / "app cache";
    if (!fs::create_directory(files) || !fs::create_directory(cache)) {
        return 1;
    }
    const auto original = GetEdenPath(EdenPath::EdenDir);
    if (original != work / "data/eglantine" || GetEdenPath(EdenPath::CacheDir) != work / "cache/eglantine") {
        return 2;
    }
    if (!SetAppDirectories(files, cache)) {
        return 3;
    }
    CreateEdenPaths();
    if (GetEdenPath(EdenPath::EdenDir) != files / "eglantine" ||
        GetEdenPath(EdenPath::ConfigDir) != files / "eglantine/config" ||
        GetEdenPath(EdenPath::ShaderDir) != cache / "eglantine/shader" ||
        !fs::is_directory(cache / "eglantine/shader") || !fs::is_directory(files / "eglantine/nand")) {
        return 4;
    }
    std::ofstream(work / "not a directory") << "test";
    if (SetAppDirectories("app files", cache) || SetAppDirectories(files, work / "not a directory") ||
        SetAppDirectories(files, files) || SetAppDirectories(files, files / "eglantine/config") ||
        SetAppDirectories(cache / "eglantine", cache) || SetAppDirectories(files, work / "missing") ||
        GetEdenPath(EdenPath::CacheDir) != cache / "eglantine") {
        return 5;
    }
    SetAppDirectory({});
    if (GetEdenPath(EdenPath::EdenDir) != original || fs::exists(original)) {
        return 6;
    }
    std::puts("OHOS paths: PASS private storage, cache separation, errors, XDG reset");
}
