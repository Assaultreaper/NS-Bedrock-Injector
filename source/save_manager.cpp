#include "save_manager.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#endif

#ifdef HOST_TEST
#include <filesystem>
#endif

namespace {

#ifdef __SWITCH__
constexpr const char* kSaveMountName = "mcsave";
constexpr const char* kSaveMountPrefix = "mcsave:";
#endif

const std::vector<std::string>& knownCategories() {
    static const std::vector<std::string> kCats = {
        "resource_packs",
        "behavior_packs",
        "skin_packs",
        "world_templates",
        "development_resource_packs",
        "development_behavior_packs",
        "development_skin_packs",
    };
    return kCats;
}

bool dirExists(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool readSmallFile(const std::string& path, std::string& out, size_t max_bytes = 256 * 1024) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        if (out.size() + n > max_bytes) {
            out.append(buf, max_bytes - out.size());
            break;
        }
        out.append(buf, n);
    }
    std::fclose(f);
    return true;
}

bool mkdirRecursive(const std::string& path) {
    if (path.empty()) return false;
    if (dirExists(path)) return true;

    // Preserve device prefix like "mcsave:/" or "sdmc:/" or "C:/"
    size_t start = 0;
    size_t colon = path.find(':');
    if (colon != std::string::npos) {
        start = colon + 1;
        while (start < path.size() && path[start] == '/') ++start;
    } else if (path[0] == '/') {
        start = 1;
    }

    size_t pos = start;
    while (pos < path.size()) {
        size_t slash = path.find('/', pos);
        std::string sub = (slash == std::string::npos) ? path : path.substr(0, slash);
        if (!sub.empty() && !dirExists(sub)) {
#ifdef _WIN32
            if (_mkdir(sub.c_str()) != 0 && errno != EEXIST) return false;
#else
            if (mkdir(sub.c_str(), 0777) != 0 && errno != EEXIST) return false;
#endif
        }
        if (slash == std::string::npos) break;
        pos = slash + 1;
    }
    return dirExists(path);
}

bool copyFileStream(const std::string& src, const std::string& dst) {
    FILE* in = std::fopen(src.c_str(), "rb");
    if (!in) return false;
    FILE* out = std::fopen(dst.c_str(), "wb");
    if (!out) {
        std::fclose(in);
        return false;
    }
    std::vector<char> buf(65536);
    bool ok = true;
    size_t n = 0;
    while ((n = std::fread(buf.data(), 1, buf.size(), in)) > 0) {
        if (std::fwrite(buf.data(), 1, n, out) != n) {
            ok = false;
            break;
        }
    }
    if (std::ferror(in)) ok = false;
    if (std::fclose(out) != 0) ok = false;
    std::fclose(in);
    return ok;
}

bool copyDirRecursive(const std::string& src, const std::string& dst) {
    if (!mkdirRecursive(dst)) return false;
    DIR* dir = opendir(src.c_str());
    if (!dir) return false;

    bool ok = true;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        std::string sp = (src.back() == '/' ? src : src + "/") + name;
        std::string dp = dst + "/" + name;
        struct stat st{};
        if (stat(sp.c_str(), &st) != 0) { ok = false; continue; }
        if (S_ISDIR(st.st_mode)) {
            if (!copyDirRecursive(sp, dp)) ok = false;
        } else {
            if (!copyFileStream(sp, dp)) ok = false;
        }
    }
    closedir(dir);
    return ok;
}

}  // namespace

SaveManager::SaveManager(AppState& state) : state_(state) {
#ifdef __SWITCH__
    mutexInit(&mutex_);
#endif
}

SaveManager::~SaveManager() {
    unmount();
}

bool SaveManager::backupWholeSave(std::string* err_out) {
#ifdef __SWITCH__
    ScopedLock lock(mutex_);
    char name[64];
    std::time_t now = std::time(nullptr);
    std::strftime(name, sizeof(name), "%Y%m%d-%H%M%S", std::localtime(&now));
    const std::string dst = "sdmc:/JKSV/Minecraft/AutoBackup_" +
                            snap_.active_profile_uid.substr(0, 8) + "_" + name;
    state_.log("info", "Backing up save...");
    if (!snap_.mounted || !copyDirRecursive(std::string(kSaveMountPrefix) + "/", dst)) {
        if (err_out) *err_out = "Save backup failed; nothing was installed. Check SD free space.";
        return false;
    }
    state_.log("ok", "Backup: " + dst);
#else
    (void)err_out;
#endif
    return true;
}

bool SaveManager::isAllowedCategory(const std::string& category) {
    for (const auto& c : knownCategories()) {
        if (c == category) return true;
    }
    return false;
}

bool SaveManager::isSafeSingleName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (unsigned char c : name) {
        if (c == '/' || c == '\\' || c == ':' || c < 0x20) return false;
    }
    return true;
}

bool SaveManager::discoverProfiles() {
    ScopedLock lock(mutex_);
    profiles_.clear();

#ifdef __SWITCH__
    auto scanSpace = [&](FsSaveDataSpaceId space_id) {
        FsSaveDataInfoReader reader{};
        Result rc = fsOpenSaveDataInfoReader(&reader, space_id);
        if (R_FAILED(rc)) return;

        FsSaveDataInfo infos[32];
        s64 total = 0;
        while (R_SUCCEEDED(fsSaveDataInfoReaderRead(&reader, infos, 32, &total)) && total > 0) {
            for (s64 i = 0; i < total; ++i) {
                const FsSaveDataInfo& info = infos[i];
                if (info.application_id != MINECRAFT_BEDROCK_TITLE_ID) continue;
                if (info.save_data_type != FsSaveDataType_Account) continue;
                if (!accountUidIsValid(&info.uid)) continue;

                char hexbuf[40];
                std::snprintf(hexbuf, sizeof(hexbuf), "%016llx%016llx",
                              static_cast<unsigned long long>(info.uid.uid[1]),
                              static_cast<unsigned long long>(info.uid.uid[0]));
                std::string uid_hex = hexbuf;

                bool dup = false;
                for (const auto& p : profiles_) {
                    if (p.uid_hex == uid_hex) {
                        dup = true;
                        break;
                    }
                }
                if (dup) continue;

                ProfileInfo p;
                p.index = static_cast<int>(profiles_.size());
                p.uid = info.uid;
                p.uid_hex = uid_hex;
                p.save_size = info.size;
                p.nickname = uid_hex.substr(0, 12);

                AccountProfile acc_prof{};
                if (R_SUCCEEDED(accountGetProfile(&acc_prof, info.uid))) {
                    AccountProfileBase base{};
                    if (R_SUCCEEDED(accountProfileGet(&acc_prof, nullptr, &base))) {
                        base.nickname[sizeof(base.nickname) - 1] = '\0';
                        if (base.nickname[0] != '\0') {
                            p.nickname = base.nickname;
                        }
                    }
                    accountProfileClose(&acc_prof);
                }

                profiles_.push_back(std::move(p));
            }
        }
        fsSaveDataInfoReaderClose(&reader);
    };

    scanSpace(FsSaveDataSpaceId_User);
    if (profiles_.empty()) {
        scanSpace(FsSaveDataSpaceId_All);
    }

    if (profiles_.empty()) {
        state_.log("warn", "No Minecraft Bedrock (0100D71004694000) Account saves found.");
        return false;
    }

    state_.log("ok", "Found " + std::to_string(profiles_.size()) + " Minecraft profile save(s).");
    return true;
#else
    return !profiles_.empty();
#endif
}

bool SaveManager::mountProfile(int index) {
    ScopedLock lock(mutex_);
    if (index < 0 || index >= static_cast<int>(profiles_.size())) {
        snap_.mount_error = "Invalid profile index";
        return false;
    }

#ifdef __SWITCH__
    if (snap_.mounted) {
        fsdevUnmountDevice(kSaveMountName);
        snap_.mounted = false;
    }

    const ProfileInfo& prof = profiles_[index];
    Result rc = fsdevMountSaveData(kSaveMountName, MINECRAFT_BEDROCK_TITLE_ID, prof.uid);
    if (R_FAILED(rc)) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "fsdevMountSaveData failed: 0x%08X", rc);
        snap_.mounted = false;
        snap_.structure_valid = false;
        snap_.mount_error = buf;
        state_.log("err", buf);
        return false;
    }

    snap_ = SaveInfoSnapshot{};
    snap_.mounted = true;
    snap_.active_profile_index = index;
    snap_.active_profile_name = prof.nickname;
    snap_.active_profile_uid = prof.uid_hex;

    detectStructureLocked();
    updateSpaceLocked();

    if (snap_.structure_valid) {
        state_.log("ok", "Mounted save for '" + prof.nickname + "' (" + snap_.display_base_path + ")");
    } else {
        state_.log("warn", "Mounted save for '" + prof.nickname + "', but com.mojang layout not detected!");
    }
    return true;
#else
    (void)index;
    return snap_.mounted;
#endif
}

void SaveManager::unmount() {
    ScopedLock lock(mutex_);
#ifdef __SWITCH__
    if (snap_.mounted) {
        fsdevUnmountDevice(kSaveMountName);
        snap_.mounted = false;
        snap_.structure_valid = false;
    }
#else
    snap_.mounted = false;
    snap_.structure_valid = false;
#endif
}

bool SaveManager::detectStructureLocked() {
    snap_.detected_dirs.clear();
    snap_.structure_valid = false;

#ifdef __SWITCH__
    const std::string root = kSaveMountPrefix;
#elif defined(HOST_TEST)
    const std::string root = mock_root_;
#else
    const std::string root = "";
#endif

    // Prefer verified Switch Bedrock path: games/com.mojang
    std::string com_mojang = root + "/games/com.mojang";
    if (dirExists(com_mojang)) {
        snap_.base_path = com_mojang;
        snap_.display_base_path = "games/com.mojang";
    } else if (dirExists(root + "/resource_packs") ||
               dirExists(root + "/behavior_packs") ||
               dirExists(root + "/minecraftWorlds")) {
        snap_.base_path = root;
        snap_.display_base_path = "/";
    } else {
        snap_.base_path = com_mojang;
        snap_.display_base_path = "(not found)";
        snap_.mount_error = "Could not locate games/com.mojang or pack folders in save.";
        return false;
    }

    bool found_any = false;
    for (const auto& cat : knownCategories()) {
        if (dirExists(snap_.base_path + "/" + cat)) {
            snap_.detected_dirs.push_back(cat);
            found_any = true;
        }
    }
    if (dirExists(snap_.base_path + "/minecraftWorlds")) {
        snap_.detected_dirs.push_back("minecraftWorlds");
        found_any = true;
    }

    snap_.structure_valid = found_any;
    if (!found_any) {
        snap_.mount_error = "games/com.mojang exists but contains no expected Minecraft folders.";
    }
    return snap_.structure_valid;
}

void SaveManager::updateSpaceLocked() {
#ifdef __SWITCH__
    if (!snap_.mounted) return;
    FsFileSystem* fs = fsdevGetDeviceFileSystem(kSaveMountName);
    if (!fs) return;
    s64 free_sz = 0;
    s64 total_sz = 0;
    if (R_SUCCEEDED(fsFsGetFreeSpace(fs, "/", &free_sz))) {
        snap_.free_bytes = free_sz;
    }
    if (R_SUCCEEDED(fsFsGetTotalSpace(fs, "/", &total_sz))) {
        snap_.total_bytes = total_sz;
    }
#elif defined(HOST_TEST)
    snap_.free_bytes = mock_free_bytes_;
    snap_.total_bytes = mock_total_bytes_;
#endif
}

void SaveManager::refreshSpaceAndStructure() {
    ScopedLock lock(mutex_);
    if (!snap_.mounted) return;
    detectStructureLocked();
    updateSpaceLocked();
}

InstalledPack SaveManager::readPackInfo(const std::string& category, const std::string& cat_path,
                                        const std::string& folder) {
    InstalledPack p;
    p.category = category;
    p.folder = folder;
    p.name = folder;
    p.type = categoryToPackType(category);

    std::string pack_dir = cat_path + "/" + folder;
    std::string manifest_raw;
    if (readSmallFile(pack_dir + "/manifest.json", manifest_raw)) {
        PackManifest m = parseManifestJson(manifest_raw);
        if (m.valid || !m.name.empty()) {
            // Try resolving localized pack.name / pack.description from texts/ru_RU.lang or en_US.lang
            std::string lang_raw;
            if (state_.getLang() == AppLang::RU && readSmallFile(pack_dir + "/texts/ru_RU.lang", lang_raw)) {
                applyLangLocalization(m, lang_raw);
            }
            if (readSmallFile(pack_dir + "/texts/en_US.lang", lang_raw)) {
                applyLangLocalization(m, lang_raw);
            }
            if (!m.name.empty()) p.name = stripMinecraftFormatCodes(m.name);
            p.description = stripMinecraftFormatCodes(m.description);
            p.uuid = m.uuid;
            p.version = m.version;
            if (m.type != PackType::Unknown) p.type = m.type;
            p.manifest_valid = m.valid;
        }
    }
    return p;
}

std::vector<InstalledPack> SaveManager::listInstalledPacks() {
    ScopedLock lock(mutex_);
    std::vector<InstalledPack> list;
    if (!snap_.mounted || !snap_.structure_valid) return list;

    for (const auto& cat : knownCategories()) {
        std::string cat_path = snap_.base_path + "/" + cat;
        DIR* dir = opendir(cat_path.c_str());
        if (!dir) continue;

        struct dirent* ent = nullptr;
        while ((ent = readdir(dir)) != nullptr) {
            std::string name = ent->d_name;
            if (name == "." || name == "..") continue;
            if (!dirExists(cat_path + "/" + name)) continue;
            list.push_back(readPackInfo(cat, cat_path, name));
        }
        closedir(dir);
    }

    std::sort(list.begin(), list.end(), [](const InstalledPack& a, const InstalledPack& b) {
        if (a.category != b.category) return a.category < b.category;
        return a.name < b.name;
    });
    return list;
}

bool SaveManager::findExistingPack(const std::string& category, const std::string& uuid,
                                   const std::string& folder, InstalledPack& out) {
    ScopedLock lock(mutex_);
    if (!snap_.mounted || !snap_.structure_valid) return false;
    if (!isAllowedCategory(category)) return false;

    std::string cat_path = snap_.base_path + "/" + category;
    DIR* dir = opendir(cat_path.c_str());
    if (!dir) return false;

    bool found = false;
    InstalledPack name_match;
    bool has_name_match = false;

    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        std::string fname = ent->d_name;
        if (fname == "." || fname == "..") continue;
        if (!dirExists(cat_path + "/" + fname)) continue;

        InstalledPack info = readPackInfo(category, cat_path, fname);
        if (!uuid.empty() && !info.uuid.empty() && info.uuid == uuid) {
            out = std::move(info);
            found = true;
            break;
        }
        if (fname == folder) {
            name_match = std::move(info);
            has_name_match = true;
        }
    }
    closedir(dir);

    if (!found && has_name_match) {
        out = std::move(name_match);
        found = true;
    }
    return found;
}

bool SaveManager::commitSave(std::string* err_out) {
    ScopedLock lock(mutex_);
    if (!snap_.mounted) {
        if (err_out) *err_out = "Save is not mounted";
        return false;
    }
#ifdef __SWITCH__
    Result rc = fsdevCommitDevice(kSaveMountName);
    if (R_FAILED(rc)) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "fsdevCommitDevice failed: 0x%08X", rc);
        if (err_out) *err_out = buf;
        state_.log("err", buf);
        return false;
    }
    updateSpaceLocked();
    return true;
#elif defined(HOST_TEST)
    ++mock_commit_count_;
    return true;
#else
    return true;
#endif
}

bool SaveManager::removeDirectoryInSave(const std::string& full_path, std::string* err_out) {
    if (full_path.empty()) return false;
#ifdef __SWITCH__
    Result rc = fsdevDeleteDirectoryRecursively(full_path.c_str());
    if (R_FAILED(rc)) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Delete dir failed (0x%08X): %s", rc, full_path.c_str());
        if (err_out) *err_out = buf;
        return false;
    }
    return true;
#elif defined(HOST_TEST)
    std::error_code ec;
    std::filesystem::remove_all(full_path, ec);
    if (ec) {
        if (err_out) *err_out = ec.message();
        return false;
    }
    return true;
#else
    (void)err_out;
    return false;
#endif
}

bool SaveManager::backupPackToSd(const std::string& category, const std::string& folder,
                                 std::string* backup_path_out) {
    if (!isAllowedCategory(category) || !isSafeSingleName(folder)) return false;

    std::string src_path;
    {
        ScopedLock lock(mutex_);
        if (!snap_.mounted || !snap_.structure_valid) return false;
        src_path = snap_.base_path + "/" + category + "/" + folder;
    }
    if (!dirExists(src_path)) return false;

    std::time_t now = std::time(nullptr);
    char ts[32];
    std::snprintf(ts, sizeof(ts), "%lld", static_cast<long long>(now));

#ifdef __SWITCH__
    std::string dst = std::string("sdmc:/switch/NS-Bedrock-Injector/backups/") +
                      ts + "_" + category + "_" + folder;
#elif defined(HOST_TEST)
    std::string dst = mock_root_ + "/_test_backups/" + ts + "_" + category + "_" + folder;
#else
    std::string dst = "./backups/" + std::string(ts) + "_" + category + "_" + folder;
#endif

    if (!copyDirRecursive(src_path, dst)) {
        return false;
    }
    if (backup_path_out) *backup_path_out = dst;
    return true;
}

bool SaveManager::deletePack(const std::string& category, const std::string& folder,
                             bool backup_to_sd, std::string* err_out) {
    if (!isAllowedCategory(category)) {
        if (err_out) *err_out = "Invalid category";
        return false;
    }
    if (!isSafeSingleName(folder)) {
        if (err_out) *err_out = "Invalid folder name";
        return false;
    }

    std::string target;
    {
        ScopedLock lock(mutex_);
        if (!snap_.mounted || !snap_.structure_valid) {
            if (err_out) *err_out = "Save not mounted or invalid layout";
            return false;
        }
        target = snap_.base_path + "/" + category + "/" + folder;
    }

    if (!dirExists(target)) {
        if (err_out) *err_out = "Pack folder not found";
        return false;
    }

    if (backup_to_sd) {
        std::string bpath;
        if (backupPackToSd(category, folder, &bpath)) {
            state_.log("info", "Backed up pack to " + bpath);
        } else {
            state_.log("warn", "Backup failed before deleting " + folder);
        }
    }

    beginCriticalWrite();
    bool ok = removeDirectoryInSave(target, err_out);
    if (ok) {
        ok = commitSave(err_out);
    }
    endCriticalWrite();

    if (ok) {
        state_.log("ok", "Deleted pack: " + category + "/" + folder);
    }
    return ok;
}

bool SaveManager::ensureCategoryDir(const std::string& category, std::string& out_full_path,
                                    std::string* err_out) {
    if (!isAllowedCategory(category)) {
        if (err_out) *err_out = "Disallowed category: " + category;
        return false;
    }
    ScopedLock lock(mutex_);
    if (!snap_.mounted || !snap_.structure_valid) {
        if (err_out) *err_out = "Save is not mounted or structure invalid";
        return false;
    }
    out_full_path = snap_.base_path + "/" + category;
    if (!mkdirRecursive(out_full_path)) {
        if (err_out) *err_out = "Failed to create category dir: " + out_full_path;
        return false;
    }
    return true;
}

void SaveManager::beginCriticalWrite() {
#ifdef __SWITCH__
    AppletType at = appletGetAppletType();
    if (!home_blocked_ && (at == AppletType_Application || at == AppletType_SystemApplication)) {
        appletBeginBlockingHomeButton(0);
        home_blocked_ = true;
    }
#endif
}

void SaveManager::endCriticalWrite() {
#ifdef __SWITCH__
    if (home_blocked_) {
        appletEndBlockingHomeButton();
        home_blocked_ = false;
    }
#endif
}

std::vector<ProfileInfo> SaveManager::getProfiles() const {
    ScopedLock lock(mutex_);
    return profiles_;
}

SaveInfoSnapshot SaveManager::getSnapshot() const {
    ScopedLock lock(mutex_);
    return snap_;
}

#ifdef HOST_TEST
bool SaveManager::mountHostMockDir(const std::string& root_dir, const std::string& profile_name,
                                   int64_t mock_free_bytes, int64_t mock_total_bytes) {
    ScopedLock lock(mutex_);
    mock_root_ = root_dir;
    mock_free_bytes_ = mock_free_bytes;
    mock_total_bytes_ = mock_total_bytes;
    mock_commit_count_ = 0;

    profiles_.clear();
    ProfileInfo p;
    p.index = 0;
    p.uid_hex = "0000000000000001";
    p.nickname = profile_name;
    p.save_size = static_cast<uint64_t>(mock_total_bytes);
    profiles_.push_back(p);

    snap_ = SaveInfoSnapshot{};
    snap_.mounted = true;
    snap_.active_profile_index = 0;
    snap_.active_profile_name = profile_name;
    snap_.active_profile_uid = p.uid_hex;
    detectStructureLocked();
    updateSpaceLocked();
    return snap_.structure_valid;
}
#endif
