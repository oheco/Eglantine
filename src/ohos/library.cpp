// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <utility>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <zlib.h>

#include "common/common_types.h"
#include "common/scope_exit.h"
#include "common/stb.h"
#include "core/file_sys/control_metadata.h"
#include "ohos/library.h"
#include "ohos/nup_game.h"

namespace Eglantine {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using Bytes = std::span<const u8>;
using Selection = std::map<std::string, int>;
using FileState = std::map<std::string, struct stat>;
using Cancel = std::function<bool()>;
constexpr u64 MiB = 1024 * 1024;
constexpr u64 MaxResource = 8192 * MiB;
constexpr u64 MaxIcon = MiB;
constexpr size_t MaxGames = 512;
constexpr char Directory[] = "eglantine-library";
constexpr int ReadFlags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
constexpr int CreateFlags = O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_EXCL | O_CREAT;

struct File {
    explicit File(int fd_) : fd{fd_} {}
    ~File() {
        if (fd >= 0) {
            close(fd);
        }
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    explicit operator bool() const {
        return fd >= 0;
    }
    int fd;
};

File Folder(int parent, const char* name, bool create = false) {
    if (create && mkdirat(parent, name, 0700) != 0 && errno != EEXIST) {
        return File{-1};
    }
    return File{openat(parent, name, ReadFlags | O_DIRECTORY)};
}

template <typename Callback>
bool Visit(int fd, size_t limit, Callback callback) {
    const int copy = openat(fd, ".", ReadFlags | O_DIRECTORY);
    if (copy < 0) {
        return false;
    }
    DIR* dir = fdopendir(copy);
    if (!dir) {
        close(copy);
        return false;
    }
    SCOPE_EXIT { closedir(dir); };
    for (;;) {
        errno = 0;
        const auto* entry = readdir(dir);
        if (!entry) {
            return errno == 0;
        }
        const std::string name{entry->d_name};
        if (name != "." && name != ".." && (limit-- == 0 || !callback(name))) {
            return false;
        }
    }
}

bool Cleanup(int parent, const char* name, unsigned depth = 2) {
    const auto dir = Folder(parent, name);
    if (!dir || !Visit(dir.fd, 32, [&](const std::string& child) {
            struct stat info{};
            if (fstatat(dir.fd, child.c_str(), &info, AT_SYMLINK_NOFOLLOW)) {
                return false;
            }
            if (S_ISDIR(info.st_mode)) {
                return depth && Cleanup(dir.fd, child.c_str(), depth - 1);
            }
            return unlinkat(dir.fd, child.c_str(), 0) == 0;
        })) {
        return false;
    }
    return unlinkat(parent, name, AT_REMOVEDIR) == 0;
}

bool Regular(int fd, u64 maximum, struct stat& info) {
    return fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_nlink == 1 &&
           info.st_size > 0 && static_cast<u64>(info.st_size) <= maximum;
}

bool SameFile(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
           a.st_mode == b.st_mode && a.st_uid == b.st_uid && a.st_nlink == b.st_nlink &&
           a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
           a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

bool Matches(int parent, const char* name, const struct stat& expected) {
    struct stat actual{};
    return !fstatat(parent, name, &actual, AT_SYMLINK_NOFOLLOW) && SameFile(actual, expected);
}

bool LinkedDirectory(int parent, const char* name, int folder) {
    struct stat current{};
    return !fstat(folder, &current) && S_ISDIR(current.st_mode) && Matches(parent, name, current);
}

bool Read(int fd, u64 offset, std::span<u8> output) {
    while (!output.empty()) {
        const auto count = pread(fd, output.data(), output.size(), static_cast<off_t>(offset));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        offset += count;
        output = output.subspan(count);
    }
    return true;
}

bool Write(int fd, Bytes input) {
    while (!input.empty()) {
        const auto count = write(fd, input.data(), input.size());
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        input = input.subspan(count);
    }
    return true;
}

bool Save(int parent, const char* name, Bytes data) {
    File file{openat(parent, name, CreateFlags, 0400)};
    return file && Write(file.fd, data) && fsync(file.fd) == 0;
}

std::string Hex(Bytes bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    for (const auto byte : bytes) {
        result += digits[byte >> 4];
        result += digits[byte & 15];
    }
    return result;
}

bool ValidId(std::string_view id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == id.npos;
}

std::string TemporaryName() {
    std::array<u8, 16> nonce{};
    return getentropy(nonce.data(), nonce.size()) == 0 ? ".pending-" + Hex(nonce) : "";
}

bool Transfer(int source, int destination, std::string_view name, const struct stat& before,
              EVP_MD_CTX* digest, const Cancel& cancelled) {
    const u64 length = before.st_size;
    if (!EVP_DigestUpdate(digest, name.data(), name.size() + 1) ||
        !EVP_DigestUpdate(digest, &length, sizeof(length))) {
        return false;
    }
    std::vector<u8> buffer(std::min(length, MiB));
    for (u64 pos = 0; pos < length;) {
        auto chunk = std::span{buffer}.first(std::min(length - pos, MiB));
        if ((cancelled && cancelled()) || !Read(source, pos, chunk) ||
            !EVP_DigestUpdate(digest, chunk.data(), chunk.size()) ||
            (destination >= 0 && !Write(destination, chunk))) {
            return false;
        }
        pos += chunk.size();
    }
    struct stat after{};
    return Regular(source, length, after) && SameFile(before, after) &&
           (destination < 0 || fsync(destination) == 0);
}

template <typename T = u32>
T Number(Bytes data, size_t offset) {
    static_assert(std::endian::native == std::endian::little);
    T value{};
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
}

bool ValidRomFS(int fd, u64 start, u64 length) {
    std::array<u8, 0x50> header{};
    if (length < header.size() || !Read(fd, start, header) || Number<u64>(header, 0) != header.size()) {
        return false;
    }
    const u64 base = Number<u64>(header, 0x48);
    if (base < header.size() || base > length) {
        return false;
    }
    std::vector<u8> dirs, files;
    u64 end = header.size();
    for (const size_t index : {0x08, 0x18, 0x28, 0x38}) {
        const u64 offset = Number<u64>(header, index);
        const u64 size = Number<u64>(header, index + 8);
        if (offset < end || offset > length || size > length - offset || size > 16 * MiB || size % 4) {
            return false;
        }
        end = offset + size;
        if (index == 0x18 || index == 0x38) {
            auto& target = index == 0x18 ? dirs : files;
            target.resize(size);
            if (!Read(fd, start + offset, target)) {
                return false;
            }
        }
    }
    constexpr u32 none = 0xffffffff;
    std::vector<bool> used_dirs(dirs.size() / 4), used_files(files.size() / 4);
    size_t entries{};
    const auto visit = [&](auto&& self, bool directory, u32 offset, u32 parent, unsigned depth) -> bool {
        const Bytes table = directory ? dirs : files;
        auto& used = directory ? used_dirs : used_files;
        const size_t size = directory ? 0x18 : 0x20;
        while (offset != none) {
            if (++entries > 262144 || depth > 64 || offset % 4 || offset > table.size() ||
                size > table.size() - offset || used[offset / 4] || Number(table, offset) != parent) {
                return false;
            }
            used[offset / 4] = true;
            const u32 sibling = Number(table, offset + 4);
            const u32 count = Number(table, offset + size - 4);
            if (count > table.size() - offset - size || count > 0x300 ||
                (depth == 0 && (count || sibling != none))) {
                return false;
            }
            if (depth != 0) {
                const std::string_view name{reinterpret_cast<const char*>(table.data() + offset + size), count};
                if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\\0", 0, 3) != name.npos) {
                    return false;
                }
            }
            if (directory) {
                if (!self(self, true, Number(table, offset + 8), offset, depth + 1) ||
                    !self(self, false, Number(table, offset + 12), offset, depth + 1)) {
                    return false;
                }
            } else {
                const u64 pos = Number<u64>(table, offset + 8);
                if (pos > length - base || Number<u64>(table, offset + 16) > length - base - pos) {
                    return false;
                }
            }
            offset = sibling;
        }
        return true;
    };
    return visit(visit, true, 0, 0, 0);
}

std::string Title(Bytes data) {
    const auto end = std::find(data.begin(), data.end(), 0);
    std::string text(data.begin(), end);
    for (char& ch : text) {
        if (static_cast<unsigned char>(ch) < 32 || ch == 127) {
            ch = ' ';
        }
    }
    const auto first = text.find_first_not_of(' ');
    if (first == text.npos) {
        return {};
    }
    text = text.substr(first, text.find_last_not_of(' ') + 1 - first);
    return Json::parse(Json(text).dump(-1, ' ', false, Json::error_handler_t::replace)).get<std::string>();
}

bool Control(Bytes data, std::string& title) {
    if (data.size() != sizeof(FileSys::RawNACP) || data[offsetof(FileSys::RawNACP, titles_data_format)] != 0) {
        return false;
    }
    for (const size_t i : {14, 13, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 15}) {
        const auto name = Title(data.subspan(i * sizeof(FileSys::LanguageEntry), 0x200));
        if (!name.empty()) {
            title = name;
            break;
        }
    }
    return true;
}

u32 BigEndian(Bytes data, size_t offset) {
    return __builtin_bswap32(Number(data, offset));
}

bool ValidPng(Bytes data) {
    constexpr std::array<u8, 8> signature{137, 80, 78, 71, 13, 10, 26, 10};
    if (data.size() < 45 || !std::equal(signature.begin(), signature.end(), data.begin()) ||
        BigEndian(data, 8) != 13 || std::memcmp(data.data() + 12, "IHDR", 4) != 0) {
        return false;
    }
    const auto width = BigEndian(data, 16);
    const auto height = BigEndian(data, 20);
    if (width == 0 || height == 0 || width > 1024 || height > 1024 || data[24] != 8 ||
        (data[25] != 2 && data[25] != 6) || data[26] || data[27] || data[28]) {
        return false;
    }
    std::vector<u8> compressed;
    for (size_t pos = 8; data.size() - pos >= 12;) {
        const u32 size = BigEndian(data, pos);
        if (size > data.size() - pos - 12 ||
            crc32(0, data.data() + pos + 4, size + 4) != BigEndian(data, pos + size + 8)) {
            return false;
        }
        const std::string_view type{reinterpret_cast<const char*>(data.data() + pos + 4), 4};
        if (type == "IDAT") {
            compressed.insert(compressed.end(), data.data() + pos + 8, data.data() + pos + 8 + size);
        } else if (type == "IEND") {
            const u32 stride = width * (data[25] == 2 ? 3 : 4) + 1;
            std::vector<u8> raw(stride * height);
            uLongf bytes = raw.size();
            if (size != 0 || pos + 12 != data.size() || compressed.empty() ||
                uncompress(raw.data(), &bytes, compressed.data(), compressed.size()) != Z_OK || bytes != raw.size()) {
                return false;
            }
            for (size_t row = 0; row < raw.size(); row += stride) {
                if (raw[row] > 4) {
                    return false;
                }
            }
            return true;
        } else if (pos != 8 && (type == "IHDR" || type == "acTL")) {
            return false;
        }
        pos += 12 + size;
    }
    return false;
}

std::string IconName(Bytes data) {
    if (ValidPng(data)) {
        return "icon.png";
    }
    int width{}, height{}, channels{};
    if (data.size() < 4 || data[0] != 0xff || data[1] != 0xd8 ||
        !stbi_info_from_memory(data.data(), data.size(), &width, &height, &channels) ||
        width <= 0 || height <= 0 || width > 1024 || height > 1024) {
        return {};
    }
    auto* decoded = stbi_load_from_memory(data.data(), data.size(), &width, &height, &channels, STBI_rgb);
    if (!decoded) {
        return {};
    }
    stbi_image_free(decoded);
    return "icon.jpg";
}

struct Game {
    std::string id;
    std::string title;
    std::string icon;
    bool nro{};
    bool nup{};
    bool nx2{};
    u64 size{};

    const char* FolderName() const {
        return nup ? "nup" : nro ? "nro" : "exefs";
    }

    Json Info(const fs::path& files) const {
        const auto path = icon.empty() ? std::string{} : (files / Directory / id / icon).string();
        return {{"id", id}, {"title", title}, {"format", nup ? "NUP" : nro ? "NRO" : "ExeFS"},
                {"nx2", nx2}, {"size", size}, {"icon", path}};
    }

    Json Record() const {
        return {{"title", title}, {"size", size}, {"icon", icon}, {"nro", nro}, {"nup", nup}, {"nx2", nx2}};
    }
};

Json PrivateTree(int library, int root, int input, int folder) {
    Json tree = Json::array();
    const auto owner = geteuid();
    dev_t device{};
    for (const int dir : {library, root, input, folder}) {
        struct stat info{};
        if (fstat(dir, &info) || !S_ISDIR(info.st_mode) || (info.st_mode & 0777) != 0700 ||
            info.st_uid != owner || (dir != library && info.st_dev != device)) {
            return {};
        }
        device = info.st_dev;
        tree.push_back({info.st_dev, info.st_ino});
    }
    return tree;
}

std::string Snapshot(const Game& game, const FileState& files, const Json& tree) {
    if (tree.empty()) {
        return {};
    }
    Json state = Json::array({"private-input-v1", game.id, game.Record(), tree});
    for (const auto& [name, info] : files) {
        if (info.st_dev != tree[0][0] || info.st_uid != geteuid() || (info.st_mode & 0777) != 0400 ||
            info.st_nlink != 1 || !S_ISREG(info.st_mode) || info.st_ctim.tv_nsec == 0) {
            return {};
        }
        state.push_back({name, info.st_ino, info.st_size, info.st_mtim.tv_sec, info.st_mtim.tv_nsec,
                         info.st_ctim.tv_sec, info.st_ctim.tv_nsec});
    }
    const auto data = state.dump();
    std::array<u8, 32> digest{};
    if (!EVP_Digest(data.data(), data.size(), digest.data(), nullptr, EVP_sha256(), nullptr)) {
        return {};
    }
    return Hex(digest);
}

bool SaveRecord(int parent, const char* name, const Game& game, const std::string& snapshot) {
    auto record = game.Record();
    if (!snapshot.empty()) {
        record["snapshot"] = snapshot;
    }
    const auto data = record.dump();
    return data.size() <= 4096 && Save(parent, name, {reinterpret_cast<const u8*>(data.data()), data.size()});
}

bool BoundFiles(int folder, const FileState& files) {
    size_t count{};
    return Visit(folder, files.size(), [&](const std::string& name) {
        const auto it = files.find(name);
        ++count;
        return it != files.end() && Matches(folder, name.c_str(), it->second);
    }) && count == files.size();
}

void RefreshRecord(int library, int root, const struct stat& meta, const Game& game,
                   const std::string& snapshot) {
    const auto temp = TemporaryName();
    if (temp.empty()) {
        return;
    }
    File file{openat(library, temp.c_str(), CreateFlags, 0400)};
    if (!file) {
        return;
    }
    auto cleanup = SCOPE_GUARD { unlinkat(library, temp.c_str(), 0); };
    auto record = game.Record();
    record["snapshot"] = snapshot;
    const auto data = record.dump();
    if (data.size() > 4096 || !Write(file.fd, {reinterpret_cast<const u8*>(data.data()), data.size()}) ||
        fsync(file.fd) || !Matches(root, "game.json", meta) ||
        renameat(library, temp.c_str(), root, "game.json")) {
        return;
    }
    cleanup.Cancel();
    fsync(root);
    fsync(library);
}

bool Nro(int fd, u64 size, Game& game, std::vector<u8>& icon) {
    std::array<u8, 0x20> header{};
    if (!Read(fd, 0, header)) {
        return false;
    }
    const u64 length = Number(header, 0x18);
    if (length > size || length > 64 * MiB) {
        return false;
    }
    std::vector<u8> program(length);
    if (!Read(fd, 0, program) || !HomebrewInput::ValidNroImage(program)) {
        return false;
    }
    if (length == size) {
        return true;
    }
    std::array<u8, 0x38> assets{};
    if (!Read(fd, length, assets) || std::memcmp(assets.data(), "ASET", 4) || Number(assets, 4)) {
        return false;
    }
    u64 end = assets.size();
    for (size_t field : {0x08, 0x18, 0x28}) {
        const u64 offset = Number<u64>(assets, field);
        const u64 bytes = Number<u64>(assets, field + 8);
        if (bytes == 0) {
            continue;
        }
        if (offset < end || offset > size - length || bytes > size - length - offset) {
            return false;
        }
        end = offset + bytes;
        if (field == 0x28) {
            if (!ValidRomFS(fd, length + offset, bytes)) {
                return false;
            }
        } else if (field == 0x18) {
            std::array<u8, sizeof(FileSys::RawNACP)> control{};
            if (bytes != control.size() || !Read(fd, length + offset, control) || !Control(control, game.title)) {
                return false;
            }
        } else {
            if (bytes > MaxIcon) {
                return false;
            }
            icon.resize(bytes);
            if (!Read(fd, length + offset, icon)) {
                return false;
            }
        }
    }
    return true;
}

bool ModuleName(std::string_view name) {
    return name == "main" || name == "rtld" || name == "sdk" ||
           (name.size() == 7 && name.starts_with("subsdk") && name[6] >= '0' && name[6] <= '9');
}

u64 Maximum(std::string_view name) {
    if (name == "program.nro" || name == "program.nup" || name == "game.romfs") {
        return MaxResource;
    }
    if (name == "main.npdm") {
        return 64 * 1024;
    }
    if (name == "control.nacp") {
        return sizeof(FileSys::RawNACP);
    }
    if (name == "icon.jpg" || name == "icon.png") {
        return MaxIcon;
    }
    return ModuleName(name) ? 128 * MiB : 0;
}

bool Select(const std::vector<std::string>& names, const std::vector<int>& descriptors,
            Selection& selected, Game& game) {
    if (names.empty() || names.size() > 32 || names.size() != descriptors.size()) {
        return false;
    }
    for (size_t i = 0; i < names.size(); ++i) {
        std::string name = names[i];
        if (name.empty() || name.size() > 255 || name == "." || name == ".." ||
            name.find_first_of("/\\\0", 0, 3) != name.npos) {
            return false;
        }
        for (char& ch : name) {
            if (ch >= 'A' && ch <= 'Z') {
                ch += 'a' - 'A';
            }
        }
        if (name.ends_with(".nro") || name.ends_with(".nup")) {
            if (names.size() != 1 || name.size() == 4) {
                return false;
            }
            game.nup = name.ends_with(".nup");
            game.nro = !game.nup;
            game.title = Title({reinterpret_cast<const u8*>(names[i].data()), name.size() - 4});
            name = game.nup ? "program.nup" : "program.nro";
        } else if (name.ends_with(".romfs")) {
            name = "game.romfs";
        } else if (name == "icon.jpeg" || (name.starts_with("icon_") && name.ends_with(".dat"))) {
            name = "icon.jpg";
        }
        if (!Maximum(name) || !selected.emplace(name, descriptors[i]).second) {
            return false;
        }
    }
    return game.nup || game.nro || (selected.contains("main") && selected.contains("main.npdm") &&
                        !(selected.contains("icon.jpg") && selected.contains("icon.png")));
}

bool Validate(int fd, std::string_view name, u64 size, Game& game, u64& memory, std::vector<u8>& icon,
              const Cancel& cancelled) {
    if (game.nup) {
        auto package = InspectNup(fd, false, cancelled);
        if (!package) {
            return false;
        }
        game.nx2 = package->nx2;
        auto title = Title({reinterpret_cast<const u8*>(package->title.data()), package->title.size()});
        if (!title.empty()) {
            game.title = std::move(title);
        }
        if (package->icon.size() <= MaxIcon && !IconName(package->icon).empty()) {
            icon = std::move(package->icon);
        }
        return true;
    }
    if (game.nro) {
        return Nro(fd, size, game, icon);
    }
    if (name == "game.romfs") {
        return ValidRomFS(fd, 0, size);
    }
    std::vector<u8> bytes(size);
    if (!Read(fd, 0, bytes)) {
        return false;
    }
    if (name == "main.npdm") {
        if (!HomebrewInput::ValidMetadata(bytes, game.nx2)) {
            return false;
        }
        if (game.title.empty()) {
            game.title = Title(Bytes{bytes}.subspan(0x20, 16));
        }
        return true;
    }
    if (name == "control.nacp") {
        return Control(bytes, game.title);
    }
    if (name == "icon.jpg" || name == "icon.png") {
        icon = std::move(bytes);
        return true;
    }
    return HomebrewInput::ValidModule(bytes, memory);
}

int Process(int root, int folder, const Selection& selected, Game& game, bool importing,
            FileState& state, bool cached, const Cancel& cancelled) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash{EVP_MD_CTX_new(), EVP_MD_CTX_free};
    if (!hash || !EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr)) {
        return 18;
    }
    u64 memory{};
    std::vector<u8> icon;
    for (const auto& [name, descriptor] : selected) {
        if (cancelled && cancelled()) {
            return 7;
        }
        File existing{importing ? -1 : openat(folder, name.c_str(), ReadFlags)};
        const int source = importing ? descriptor : existing.fd;
        struct stat info{};
        if (!Regular(source, Maximum(name), info) || (fcntl(source, F_GETFL) & O_ACCMODE) != O_RDONLY ||
            info.st_size > static_cast<off_t>(MaxResource - game.size)) {
            return 14;
        }
        if (importing && game.nup && !InspectNup(source, false)) {
            return 14;
        }
        if (!importing && !SameFile(info, state.at(name))) {
            return 14;
        }
        File file{importing ? openat(folder, name.c_str(), CreateFlags, 0400) : -1};
        if ((importing && !file) || (!cached && !Transfer(source, file.fd, name, info, hash.get(), cancelled))) {
            return 18;
        }
        const int checked = importing ? file.fd : source;
        struct stat before{};
        if (!Regular(checked, info.st_size, before) || before.st_size != info.st_size ||
            (!importing && !SameFile(before, info)) || (cancelled && cancelled()) ||
            !Validate(checked, name, info.st_size, game, memory, icon, cancelled) ||
            !Matches(folder, name.c_str(), before)) {
            return 14;
        }
        state[name] = before;
        game.size += info.st_size;
    }
    if (!cached) {
        std::array<u8, 32> digest{};
        if (!EVP_DigestFinal_ex(hash.get(), digest.data(), nullptr)) {
            return 18;
        }
        game.id = Hex(Bytes{digest}.first(16));
    }
    if (game.title.empty()) {
        game.title = (game.nup ? "NUP " : game.nro ? "NRO " : "ExeFS ") + game.id.substr(0, 8);
    }
    if (!icon.empty()) {
        game.icon = IconName(icon);
        if (game.icon.empty()) {
            return 14;
        }
        if (importing && !Save(root, game.icon.c_str(), icon)) {
            return 18;
        }
    }
    return 0;
}

std::optional<Game> Inspect(int library, const std::string& id, bool verify,
                            const Cancel& cancelled = {}) {
    const auto root = Folder(library, id.c_str());
    const auto input = Folder(root.fd, "input");
    if (!root || !input) {
        return std::nullopt;
    }
    Game game{.id = id};
    const File meta{openat(root.fd, "game.json", ReadFlags)};
    struct stat info{};
    if (!Regular(meta.fd, 4096, info)) {
        return std::nullopt;
    }
    const auto meta_info = info;
    std::vector<u8> bytes(info.st_size);
    if (!Read(meta.fd, 0, bytes)) {
        return std::nullopt;
    }
    const auto record = Json::parse(bytes, nullptr, false);
    if (!record.is_object() || !record.contains("title") || !record["title"].is_string() ||
        !record.contains("nx2") || !record["nx2"].is_boolean() || !record.contains("nro") ||
        !record["nro"].is_boolean() || !record.contains("icon") || !record["icon"].is_string()) {
        return std::nullopt;
    }
    game.title = record["title"].get<std::string>();
    game.icon = record["icon"].get<std::string>();
    game.nro = record["nro"].get<bool>();
    if (record.contains("nup") && !record["nup"].is_boolean()) {
        return std::nullopt;
    }
    game.nup = record.value("nup", false);
    game.nx2 = record["nx2"].get<bool>();
    if (game.title.empty() || (game.nro && (game.nx2 || game.nup)) ||
        (!game.icon.empty() && game.icon != "icon.jpg" && game.icon != "icon.png")) {
        return std::nullopt;
    }
    if (!game.icon.empty()) {
        const File image{openat(root.fd, game.icon.c_str(), ReadFlags)};
        if (!Regular(image.fd, MaxIcon, info)) {
            return std::nullopt;
        }
        bytes.resize(info.st_size);
        if (!Read(image.fd, 0, bytes) || IconName(bytes) != game.icon) {
            return std::nullopt;
        }
    }
    const char* kind = game.FolderName();
    const auto folder = Folder(input.fd, kind);
    Selection selected;
    FileState files;
    if (!folder || !Visit(root.fd, 3, [&](const auto& name) {
            return name == "input" || name == "game.json" || name == game.icon;
        }) || !Visit(input.fd, 1, [&](const auto& name) { return name == kind; }) ||
        !Visit(folder.fd, 32, [&](const auto& name) {
            const auto limit = Maximum(name);
            if (!limit || (name == "program.nro") != game.nro || (name == "program.nup") != game.nup ||
                fstatat(folder.fd, name.c_str(), &info, AT_SYMLINK_NOFOLLOW) ||
                !S_ISREG(info.st_mode) || info.st_nlink != 1 || info.st_size <= 0 ||
                static_cast<u64>(info.st_size) > std::min(limit, MaxResource - game.size)) {
                return false;
            }
            game.size += info.st_size;
            if (verify) {
                files.emplace(name, info);
            }
            return selected.emplace(name, -1).second;
        }) || (game.nup ? !selected.contains("program.nup") : game.nro ? !selected.contains("program.nro") :
                           (!selected.contains("main") || !selected.contains("main.npdm"))) ||
        !record.contains("size") || record["size"] != game.size) {
        return std::nullopt;
    }
    if (verify) {
        const auto tree = PrivateTree(library, root.fd, input.fd, folder.fd);
        const auto stamp = Snapshot(game, files, tree);
        const bool cached = !stamp.empty() && (meta_info.st_mode & 0777) == 0400 &&
                            meta_info.st_uid == geteuid() && record.contains("snapshot") &&
                            record["snapshot"] == stamp;
        if (!tree.empty() && !cached) {
            for (auto& [name, prior] : files) {
                if (prior.st_uid != geteuid() || prior.st_dev != tree[0][0] || (prior.st_mode & 0777) != 0600) {
                    continue;
                }
                const File old{openat(folder.fd, name.c_str(), ReadFlags)};
                if (!Regular(old.fd, Maximum(name), info) || !SameFile(prior, info)) {
                    return std::nullopt;
                }
                if (!fchmod(old.fd, 0400) && !Regular(old.fd, Maximum(name), prior)) {
                    return std::nullopt;
                }
            }
        }
        Game checked{.id = id, .nro = game.nro, .nup = game.nup};
        if (Process(root.fd, folder.fd, selected, checked, false, files, cached, cancelled) != 0 ||
            checked.id != id || checked.size != game.size || checked.nx2 != game.nx2 ||
            checked.icon != game.icon || (cancelled && cancelled()) || !Matches(root.fd, "game.json", meta_info) ||
            !LinkedDirectory(library, id.c_str(), root.fd) || !LinkedDirectory(root.fd, "input", input.fd) ||
            !LinkedDirectory(input.fd, kind, folder.fd) || !BoundFiles(folder.fd, files) ||
            PrivateTree(library, root.fd, input.fd, folder.fd) != tree) {
            return std::nullopt;
        }
        if (!cached) {
            const auto refreshed = Snapshot(game, files, tree);
            if (!refreshed.empty()) {
                RefreshRecord(library, root.fd, meta_info, game, refreshed);
            }
        }
        std::printf("library_verify=%s files=%zu bytes=%llu\n", cached ? "cached" : "full", files.size(),
                    static_cast<unsigned long long>(cached ? 0 : game.size));
    }
    return game;
}

int Import(int library, const Selection& selected, Game& game) {
    const auto pending = TemporaryName();
    if (pending.empty() || mkdirat(library, pending.c_str(), 0700)) {
        return 18;
    }
    auto cleanup = SCOPE_GUARD { Cleanup(library, pending.c_str()); };
    const auto root = Folder(library, pending.c_str());
    const auto input = Folder(root.fd, "input", true);
    const auto folder = Folder(input.fd, game.FolderName(), true);
    if (!root || !input || !folder) {
        return 18;
    }
    FileState files;
    if (const int code = Process(root.fd, folder.fd, selected, game, true, files, false, {})) {
        return code;
    }
    const auto snapshot = Snapshot(game, files, PrivateTree(library, root.fd, input.fd, folder.fd));
    if (!BoundFiles(folder.fd, files) || !SaveRecord(root.fd, "game.json", game, snapshot) ||
        fsync(folder.fd) || fsync(input.fd) || fsync(root.fd)) {
        return 18;
    }
    if (renameat2(library, pending.c_str(), library, game.id.c_str(), RENAME_NOREPLACE)) {
        return errno == EEXIST && Inspect(library, game.id, false) ? 17 : 18;
    }
    cleanup.Cancel();
    return fsync(library) == 0 ? 0 : 18;
}

std::string Reply(int code, std::string_view id = {}, const Json& games = Json::array()) {
    const char* message = code == 0 ? "" : code == 17 ? "该程序已在游戏库中" :
                          code == 18 ? "无法访问游戏库，请检查存储空间" : "文件无效或格式不受支持";
    return Json{{"code", code}, {"id", id}, {"message", message}, {"games", games}}.dump();
}

}

std::string LibraryRequest(const fs::path& files, std::string_view action, std::string_view id,
                           const std::vector<std::string>& names, const std::vector<int>& descriptors) {
    try {
        if ((action != "list" && action != "add" && action != "remove") ||
            (action == "remove" ? !ValidId(id) : !id.empty()) || names.size() != descriptors.size() ||
            (action == "add") == names.empty()) {
            return Reply(14);
        }
        const File parent{HomebrewInput::OpenDirectory(files)};
        const auto library = Folder(parent.fd, Directory, true);
        if (!parent || !library) {
            return Reply(18);
        }
        std::vector<Game> entries;
        if (!Visit(library.fd, MaxGames * 2, [&](const auto& name) {
                if (ValidId(name)) {
                    if (auto entry = Inspect(library.fd, name, false)) {
                        entries.push_back(std::move(*entry));
                    }
                }
                return entries.size() <= MaxGames;
            })) {
            return Reply(18);
        }
        std::string result{id};
        int code{};
        if (action == "add") {
            Selection selected;
            Game game{};
            if (!Select(names, descriptors, selected, game)) {
                return Reply(14);
            }
            if (entries.size() >= MaxGames) {
                return Reply(18);
            }
            code = Import(library.fd, selected, game);
            if (code != 0 && code != 17) {
                return Reply(code);
            }
            result = game.id;
            if (!code) {
                entries.push_back(std::move(game));
            }
        } else if (action == "remove") {
            const auto pending = TemporaryName();
            if (!std::erase_if(entries, [&](const Game& game) { return game.id == id; })) {
                return Reply(14);
            }
            if (pending.empty() || renameat2(library.fd, result.c_str(), library.fd, pending.c_str(), RENAME_NOREPLACE) ||
                !Cleanup(library.fd, pending.c_str()) || fsync(library.fd)) {
                return Reply(18);
            }
        }
        std::ranges::sort(entries, [](const Game& a, const Game& b) {
            return std::tie(a.title, a.id) < std::tie(b.title, b.id);
        });
        Json games = Json::array();
        for (const auto& game : entries) {
            games.push_back(game.Info(files));
        }
        return Reply(code, result, games);
    } catch (...) {
        return Reply(18);
    }
}

std::optional<Homebrew> OpenGame(const fs::path& files, std::string_view id, const Cancel& cancelled) {
    if (!ValidId(id) || (cancelled && cancelled())) {
        return std::nullopt;
    }
    try {
        const File parent{HomebrewInput::OpenDirectory(files)};
        const auto library = Folder(parent.fd, Directory);
        if (library) {
            if (const auto game = Inspect(library.fd, std::string{id}, true, cancelled)) {
                const File current{HomebrewInput::OpenDirectory(files)};
                if (!LinkedDirectory(current.fd, Directory, library.fd) || (cancelled && cancelled())) {
                    return std::nullopt;
                }
                const auto image = game->nup ? "program.nup" : game->nro ? "program.nro" : "main";
                return Homebrew{files / Directory / id / "input" / game->FolderName() / image, game->nx2};
            }
        }
    } catch (...) {
        return std::nullopt;
    }
    return std::nullopt;
}

}
