#pragma once

#include "app_state.hpp"
#include "manifest.hpp"

#include <cstdint>
#include <string>
#include <vector>

#ifdef __SWITCH__
#include <switch.h>
#endif

constexpr uint64_t MINECRAFT_BEDROCK_TITLE_ID = 0x0100D71004694000ULL;

struct ProfileInfo {
    int index = 0;
    std::string uid_hex;
    std::string nickname;
    uint64_t save_size = 0;
#ifdef __SWITCH__
    AccountUid uid{};
#endif
};

struct InstalledPack {
    std::string category;     // e.g. "resource_packs", "behavior_packs", ...
    std::string folder;       // folder name inside category
    std::string name;         // display name from manifest / .lang
    std::string description;
    std::string uuid;
    std::string version;
    PackType type = PackType::Unknown;
    bool manifest_valid = false;
};

struct SaveInfoSnapshot {
    bool mounted = false;
    bool structure_valid = false;
    int active_profile_index = -1;
    std::string active_profile_name;
    std::string active_profile_uid;
    std::string base_path;          // e.g. "mcsave:/games/com.mojang"
    std::string display_base_path;  // e.g. "games/com.mojang"
    std::vector<std::string> detected_dirs;
    int64_t free_bytes = 0;
    int64_t total_bytes = 0;
    std::string mount_error;
};

class SaveManager {
public:
    explicit SaveManager(AppState& state);
    ~SaveManager();

    // Discovers all Account saves for Minecraft Bedrock (0100D71004694000).
    bool discoverProfiles();

    // Mounts profile by index (0..profiles.size()-1). Unmounts previous save cleanly.
    bool mountProfile(int index);
    void unmount();

    // Refreshes free/total space and detected directories.
    void refreshSpaceAndStructure();

    // Lists installed packs across all pack categories in the mounted save.
    std::vector<InstalledPack> listInstalledPacks();

    // Finds an installed pack in `category` matching either UUID or folder name.
    bool findExistingPack(const std::string& category, const std::string& uuid,
                          const std::string& folder, InstalledPack& out);

    // Copies the whole mounted save to sdmc:/JKSV/Minecraft/.
    bool backupWholeSave(std::string* err_out = nullptr);

    // Commits pending writes to Horizon OS save journal.
    bool commitSave(std::string* err_out = nullptr);

    // Deletes a pack folder safely (with optional SD backup) and commits.
    bool deletePack(const std::string& category, const std::string& folder,
                    bool backup_to_sd, std::string* err_out = nullptr);

    // Deletes an existing directory inside save without committing yet (used before overwrite).
    bool removeDirectoryInSave(const std::string& full_path, std::string* err_out = nullptr);

    // Copies a directory from save to SD backup location.
    bool backupPackToSd(const std::string& category, const std::string& folder,
                        std::string* backup_path_out = nullptr);

    // Ensures a category directory (e.g. "resource_packs") exists inside base_path.
    bool ensureCategoryDir(const std::string& category, std::string& out_full_path,
                           std::string* err_out = nullptr);

    // HOME button protection during critical writes (Application mode only).
    void beginCriticalWrite();
    void endCriticalWrite();

    std::vector<ProfileInfo> getProfiles() const;
    SaveInfoSnapshot getSnapshot() const;

    static bool isAllowedCategory(const std::string& category);
    static bool isSafeSingleName(const std::string& name);

#ifdef HOST_TEST
    // Mounts a local host directory as a mock Switch save root for automated testing.
    bool mountHostMockDir(const std::string& root_dir, const std::string& profile_name = "TestProfile",
                          int64_t mock_free_bytes = 512LL * 1024 * 1024,
                          int64_t mock_total_bytes = 2048LL * 1024 * 1024);
    uint32_t getMockCommitCount() const { return mock_commit_count_; }
#endif

private:
    bool detectStructureLocked();
    void updateSpaceLocked();
    InstalledPack readPackInfo(const std::string& category, const std::string& cat_path,
                               const std::string& folder);

    AppState& state_;
#ifdef __SWITCH__
    mutable Mutex mutex_;
#else
    mutable std::mutex mutex_;
#endif
    std::vector<ProfileInfo> profiles_;
    SaveInfoSnapshot snap_;
#ifdef __SWITCH__
    bool home_blocked_ = false;
#endif
#ifdef HOST_TEST
    std::string mock_root_;
    int64_t mock_free_bytes_ = 0;
    int64_t mock_total_bytes_ = 0;
    uint32_t mock_commit_count_ = 0;
#endif
};
