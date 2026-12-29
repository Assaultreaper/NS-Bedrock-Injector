#pragma once

#include "app_state.hpp"
#include "manifest.hpp"
#include "save_manager.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct InstallOptions {
    bool overwrite_existing = true;
    bool use_dev_folders = false;
    bool backup_replaced = false;
    std::string original_filename;
    std::string temp_dir;  // e.g. "sdmc:/switch/NS-Bedrock-Injector/tmp"
};

class AddonInstaller {
public:
    AddonInstaller(AppState& state, SaveManager& save_mgr);

    // Analyzes and installs an uploaded .mcaddon / .mcpack / .zip archive into the mounted save.
    // Updates AppState job progress live and cleans up temporary files on completion.
    bool installArchive(const std::string& archive_path, const InstallOptions& opts);

private:
    struct DiscoveredPack {
        std::string zip_path;         // Path to the ZIP containing this pack (may be nested temp zip)
        std::string root_prefix;      // Prefix inside zip ("" or "SubDir/")
        std::string folder_name;      // Sanitized destination folder name
        std::string category;         // Destination category ("resource_packs", "behavior_packs", etc.)
        PackManifest manifest;
        uint32_t file_count = 0;
        uint64_t uncompressed_bytes = 0;
    };

    bool analyzeZipRecursive(const std::string& zip_path,
                             const std::string& fallback_name,
                             const InstallOptions& opts,
                             int depth,
                             std::vector<DiscoveredPack>& out_packs,
                             std::vector<std::string>& temp_files_to_clean,
                             std::string& err);

    bool extractPackToSave(const DiscoveredPack& pack,
                           const InstallOptions& opts,
                           uint32_t& files_done,
                           uint32_t files_total,
                           uint64_t& bytes_done,
                           uint64_t bytes_total,
                           uint32_t& commits_done,
                           std::string& err);

    AppState& state_;
    SaveManager& save_mgr_;
};
