#include "addon_installer.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <map>
#include <minizip/unzip.h>
#include <sys/stat.h>
#include <unordered_set>

#ifdef _WIN32
#include <direct.h>
#endif

namespace {

constexpr uint32_t kCommitFileInterval = 150;
constexpr uint64_t kCommitByteInterval = 8ULL * 1024 * 1024;  // 8 MB
constexpr size_t kCopyBufSize = 64 * 1024;                    // 64 KB
constexpr uint64_t kSafetyReserveBytes = 6ULL * 1024 * 1024;  // 6 MB safety headroom

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool endsWithIgnoreCase(const std::string& s, const std::string& suffix) {
    if (s.size() < suffix.size()) return false;
    return toLowerAscii(s.substr(s.size() - suffix.size())) == toLowerAscii(suffix);
}

std::string stripExtension(const std::string& filename) {
    size_t slash = filename.find_last_of("/\\");
    std::string base = (slash == std::string::npos) ? filename : filename.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        return base.substr(0, dot);
    }
    return base;
}

bool dirExists(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool ensureDirCached(const std::string& path, std::unordered_set<std::string>& created_cache) {
    if (path.empty()) return false;
    if (created_cache.find(path) != created_cache.end()) return true;
    if (dirExists(path)) {
        created_cache.insert(path);
        return true;
    }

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
        if (!sub.empty() && created_cache.find(sub) == created_cache.end()) {
            if (!dirExists(sub)) {
#ifdef _WIN32
                if (_mkdir(sub.c_str()) != 0 && errno != EEXIST) return false;
#else
                if (mkdir(sub.c_str(), 0777) != 0 && errno != EEXIST) return false;
#endif
            }
            created_cache.insert(sub);
        }
        if (slash == std::string::npos) break;
        pos = slash + 1;
    }
    return dirExists(path);
}

bool readCurrentZipEntryText(unzFile uf, std::string& out, size_t max_bytes = 512 * 1024) {
    if (unzOpenCurrentFile(uf) != UNZ_OK) return false;
    out.clear();
    char buf[4096];
    int n = 0;
    bool ok = true;
    while ((n = unzReadCurrentFile(uf, buf, sizeof(buf))) > 0) {
        if (out.size() + static_cast<size_t>(n) > max_bytes) {
            out.append(buf, max_bytes - out.size());
            break;
        }
        out.append(buf, static_cast<size_t>(n));
    }
    if (n < 0) ok = false;
    unzCloseCurrentFile(uf);
    return ok;
}

bool extractCurrentZipEntryToFile(unzFile uf, const std::string& dst_path,
                                  std::vector<char>& copy_buf,
                                  uint64_t* bytes_written_out = nullptr) {
    if (unzOpenCurrentFile(uf) != UNZ_OK) return false;

    FILE* fp = std::fopen(dst_path.c_str(), "wb");
    if (!fp) {
        unzCloseCurrentFile(uf);
        return false;
    }
    std::setvbuf(fp, nullptr, _IOFBF, 64 * 1024);

    bool ok = true;
    uint64_t written = 0;
    int n = 0;
    while ((n = unzReadCurrentFile(uf, copy_buf.data(), static_cast<unsigned>(copy_buf.size()))) > 0) {
        if (std::fwrite(copy_buf.data(), 1, static_cast<size_t>(n), fp) != static_cast<size_t>(n)) {
            ok = false;
            break;
        }
        written += static_cast<uint64_t>(n);
    }
    if (n < 0) ok = false;

    if (std::fclose(fp) != 0) ok = false;
    if (unzCloseCurrentFile(uf) != UNZ_OK) ok = false;

    if (bytes_written_out) *bytes_written_out = written;
    return ok;
}

bool isGenericPackDirName(const std::string& name) {
    std::string l = toLowerAscii(name);
    return l.empty() || l == "resource_packs" || l == "behavior_packs" ||
           l == "skin_packs" || l == "world_templates" ||
           l == "development_resource_packs" || l == "development_behavior_packs" ||
           l == "rp" || l == "bp" || l == "pack" || l == "addon";
}

}  // namespace

AddonInstaller::AddonInstaller(AppState& state, SaveManager& save_mgr)
    : state_(state), save_mgr_(save_mgr) {}

bool AddonInstaller::analyzeZipRecursive(const std::string& zip_path,
                                         const std::string& fallback_name,
                                         const InstallOptions& opts,
                                         int depth,
                                         std::vector<DiscoveredPack>& out_packs,
                                         std::vector<std::string>& temp_files_to_clean,
                                         std::string& err) {
    if (depth > 2) {
        state_.addJobWarning("Skipped nested archive deeper than 2 levels: " + fallback_name);
        return true;
    }

    unzFile uf = unzOpen64(zip_path.c_str());
    if (!uf) {
        err = "Cannot open archive as ZIP: " + fallback_name;
        return false;
    }

    struct RawEntry {
        std::string norm_path;
        bool is_dir = false;
        uint64_t uncomp_size = 0;
    };

    std::vector<RawEntry> entries;
    std::vector<std::string> manifest_prefixes;
    std::vector<std::pair<std::string, std::string>> nested_archives;  // (temp_path, orig_name)
    std::map<std::string, std::string> manifest_texts;  // prefix -> manifest.json content
    std::map<std::string, std::string> lang_en_texts;   // prefix -> texts/en_US.lang
    std::map<std::string, std::string> lang_ru_texts;   // prefix -> texts/ru_RU.lang

    std::vector<char> copy_buf(kCopyBufSize);
    std::unordered_set<std::string> temp_dir_cache;

    if (unzGoToFirstFile(uf) == UNZ_OK) {
        do {
            unz_file_info64 fi{};
            char raw_name[1024];
            if (unzGetCurrentFileInfo64(uf, &fi, raw_name, sizeof(raw_name) - 1,
                                        nullptr, 0, nullptr, 0) != UNZ_OK) {
                continue;
            }
            raw_name[sizeof(raw_name) - 1] = '\0';

            std::string raw_str(raw_name);
            bool is_dir = !raw_str.empty() && (raw_str.back() == '/' || raw_str.back() == '\\');
            std::string norm = normalizeArchivePath(raw_str);
            if (norm.empty()) continue;

            entries.push_back(RawEntry{norm, is_dir, static_cast<uint64_t>(fi.uncompressed_size)});
            if (is_dir) continue;

            // Check for nested .mcpack / .mcaddon / .zip inside an archive
            if (endsWithIgnoreCase(norm, ".mcpack") ||
                endsWithIgnoreCase(norm, ".mcaddon") ||
                endsWithIgnoreCase(norm, ".zip")) {
                if (depth < 2 && !opts.temp_dir.empty()) {
                    ensureDirCached(opts.temp_dir, temp_dir_cache);
                    std::string nested_path = opts.temp_dir + "/nested_" +
                                              std::to_string(depth) + "_" +
                                              std::to_string(temp_files_to_clean.size()) + ".zip";
                    if (extractCurrentZipEntryToFile(uf, nested_path, copy_buf)) {
                        temp_files_to_clean.push_back(nested_path);
                        nested_archives.push_back({nested_path, stripExtension(norm)});
                    } else {
                        state_.addJobWarning("Failed to extract nested archive: " + norm);
                    }
                }
                continue;
            }

            // Detect manifest.json (case-insensitive filename)
            std::string lower = toLowerAscii(norm);
            if (lower == "manifest.json" || endsWithIgnoreCase(lower, "/manifest.json")) {
                std::string prefix;
                size_t slash = norm.find_last_of('/');
                if (slash != std::string::npos) {
                    prefix = norm.substr(0, slash + 1);
                }
                std::string content;
                if (readCurrentZipEntryText(uf, content)) {
                    manifest_prefixes.push_back(prefix);
                    manifest_texts[prefix] = std::move(content);
                }
                continue;
            }

            // Collect localization files for pack.name / pack.description resolution
            if (endsWithIgnoreCase(lower, "texts/en_us.lang")) {
                std::string prefix = norm.substr(0, norm.size() - std::strlen("texts/en_us.lang"));
                std::string content;
                if (readCurrentZipEntryText(uf, content, 128 * 1024)) {
                    lang_en_texts[prefix] = std::move(content);
                }
            } else if (endsWithIgnoreCase(lower, "texts/ru_ru.lang")) {
                std::string prefix = norm.substr(0, norm.size() - std::strlen("texts/ru_ru.lang"));
                std::string content;
                if (readCurrentZipEntryText(uf, content, 128 * 1024)) {
                    lang_ru_texts[prefix] = std::move(content);
                }
            }
        } while (unzGoToNextFile(uf) == UNZ_OK);
    }

    unzClose(uf);

    // Sort manifest prefixes shortest-first and filter out any manifest nested inside another pack's prefix
    std::sort(manifest_prefixes.begin(), manifest_prefixes.end(),
              [](const std::string& a, const std::string& b) { return a.size() < b.size(); });

    std::vector<std::string> top_prefixes;
    for (const auto& p : manifest_prefixes) {
        bool nested_under_existing = false;
        for (const auto& existing : top_prefixes) {
            if (existing.empty() || p.compare(0, existing.size(), existing) == 0) {
                nested_under_existing = true;
                break;
            }
        }
        if (!nested_under_existing) {
            top_prefixes.push_back(p);
        }
    }

    for (const auto& prefix : top_prefixes) {
        PackManifest m = parseManifestJson(manifest_texts[prefix]);
        if (!m.valid) {
            state_.addJobWarning("Skipped invalid manifest at '" +
                                 (prefix.empty() ? "manifest.json" : prefix + "manifest.json") +
                                 "': " + m.error);
            continue;
        }

        // Apply localization (prefer active app language, fallback to en_US)
        if (state_.getLang() == AppLang::RU) {
            auto it_ru = lang_ru_texts.find(prefix);
            if (it_ru != lang_ru_texts.end()) applyLangLocalization(m, it_ru->second);
        }
        auto it_en = lang_en_texts.find(prefix);
        if (it_en != lang_en_texts.end()) applyLangLocalization(m, it_en->second);

        std::string category = packTypeToCategory(m.type, opts.use_dev_folders);
        if (category.empty()) {
            state_.addJobWarning("Unsupported pack type in " + m.name);
            continue;
        }

        // Choose clean folder name:
        // 1. If pack sits inside a named subdirectory in archive, prefer that dir name (unless generic)
        // 2. Otherwise use manifest header.name (if not still a raw "pack.name" key)
        // 3. Otherwise use archive filename
        std::string raw_folder;
        if (!prefix.empty()) {
            std::string trimmed = prefix.substr(0, prefix.size() - 1);
            size_t slash = trimmed.find_last_of('/');
            std::string dir_name = (slash == std::string::npos) ? trimmed : trimmed.substr(slash + 1);
            if (!isGenericPackDirName(dir_name)) {
                raw_folder = dir_name;
            }
        }
        if (raw_folder.empty() && !m.name.empty() && m.name != "pack.name") {
            raw_folder = m.name;
        }
        if (raw_folder.empty()) {
            raw_folder = fallback_name;
        }

        DiscoveredPack dp;
        dp.zip_path = zip_path;
        dp.root_prefix = prefix;
        dp.folder_name = sanitizeFolderName(raw_folder, m.uuid);
        dp.category = category;
        dp.manifest = std::move(m);

        for (const auto& e : entries) {
            if (e.is_dir) continue;
            if (!prefix.empty() && e.norm_path.compare(0, prefix.size(), prefix) != 0) continue;
            std::string rel = e.norm_path.substr(prefix.size());
            if (rel.empty()) continue;
            ++dp.file_count;
            dp.uncompressed_bytes += e.uncomp_size;
        }

        out_packs.push_back(std::move(dp));
    }

    // Recursively inspect any nested .mcpack / .zip found inside this .mcaddon
    for (const auto& nested : nested_archives) {
        std::string nested_err;
        if (!analyzeZipRecursive(nested.first, nested.second, opts, depth + 1,
                                 out_packs, temp_files_to_clean, nested_err)) {
            state_.addJobWarning("Nested archive error (" + nested.second + "): " + nested_err);
        }
    }

    return true;
}

bool AddonInstaller::extractPackToSave(const DiscoveredPack& pack,
                                       const InstallOptions& opts,
                                       uint32_t& files_done,
                                       uint32_t files_total,
                                       uint64_t& bytes_done,
                                       uint64_t bytes_total,
                                       uint32_t& commits_done,
                                       std::string& err) {
    std::string display_name = stripMinecraftFormatCodes(
        pack.manifest.name.empty() ? pack.folder_name : pack.manifest.name);
    state_.updateJobPhase(JobPhase::Extracting, display_name);

    std::string cat_dir;
    if (!save_mgr_.ensureCategoryDir(pack.category, cat_dir, &err)) {
        return false;
    }

    // Check if pack already exists (by UUID or folder name)
    InstalledPack existing;
    bool replaced = false;
    if (save_mgr_.findExistingPack(pack.category, pack.manifest.uuid, pack.folder_name, existing)) {
        if (!opts.overwrite_existing) {
            state_.log("warn", "Skipped existing pack: " + display_name + " (" + existing.folder + ")");
            InstalledPackResult res;
            res.name = display_name;
            res.folder = existing.folder;
            res.category = pack.category;
            res.uuid = pack.manifest.uuid;
            res.version = pack.manifest.version;
            res.skipped = true;
            state_.addJobResult(res);
            files_done += pack.file_count;
            bytes_done += pack.uncompressed_bytes;
            state_.updateJobProgress(files_done, files_total, bytes_done, bytes_total, commits_done);
            return true;
        }

        if (opts.backup_replaced) {
            std::string bpath;
            if (save_mgr_.backupPackToSd(pack.category, existing.folder, &bpath)) {
                state_.log("info", "Backup saved: " + bpath);
            } else {
                state_.addJobWarning("Could not backup existing pack: " + existing.folder);
            }
        }

        std::string old_path = cat_dir + "/" + existing.folder;
        state_.log("info", "Replacing existing pack: " + pack.category + "/" + existing.folder);
        if (!save_mgr_.removeDirectoryInSave(old_path, &err)) {
            return false;
        }
        // Commit deletion immediately to reclaim save space & clear journal
        if (!save_mgr_.commitSave(&err)) {
            return false;
        }
        ++commits_done;
        replaced = true;
    }

    std::string pack_dest = cat_dir + "/" + pack.folder_name;
    std::unordered_set<std::string> dir_cache;
    if (!ensureDirCached(pack_dest, dir_cache)) {
        err = "Failed to create pack directory: " + pack_dest;
        return false;
    }

    unzFile uf = unzOpen64(pack.zip_path.c_str());
    if (!uf) {
        err = "Failed to reopen archive for extraction: " + pack.zip_path;
        return false;
    }

    std::vector<char> copy_buf(kCopyBufSize);
    uint32_t files_since_commit = 0;
    uint64_t bytes_since_commit = 0;
    bool ok = true;

    if (unzGoToFirstFile(uf) == UNZ_OK) {
        do {
            unz_file_info64 fi{};
            char raw_name[1024];
            if (unzGetCurrentFileInfo64(uf, &fi, raw_name, sizeof(raw_name) - 1,
                                        nullptr, 0, nullptr, 0) != UNZ_OK) {
                continue;
            }
            raw_name[sizeof(raw_name) - 1] = '\0';

            std::string raw_str(raw_name);
            bool is_dir = !raw_str.empty() && (raw_str.back() == '/' || raw_str.back() == '\\');
            std::string norm = normalizeArchivePath(raw_str);
            if (norm.empty()) continue;

            if (!pack.root_prefix.empty() &&
                norm.compare(0, pack.root_prefix.size(), pack.root_prefix) != 0) {
                continue;
            }

            std::string rel = norm.substr(pack.root_prefix.size());
            if (rel.empty()) continue;

            std::string dst = pack_dest + "/" + rel;
            if (dst.size() >= 740) {
                state_.addJobWarning("Skipped path exceeding Switch limit: " + rel);
                continue;
            }

            if (is_dir) {
                ensureDirCached(dst, dir_cache);
                continue;
            }

            // Ensure parent directory exists
            size_t slash = dst.find_last_of('/');
            if (slash != std::string::npos) {
                if (!ensureDirCached(dst.substr(0, slash), dir_cache)) {
                    err = "Failed to create subdirectory for: " + rel;
                    ok = false;
                    break;
                }
            }

            uint64_t written = 0;
            if (!extractCurrentZipEntryToFile(uf, dst, copy_buf, &written)) {
                err = "Write failed for: " + rel + " (save full or I/O error)";
                ok = false;
                break;
            }

            ++files_done;
            bytes_done += written;
            ++files_since_commit;
            bytes_since_commit += written;

            // Periodic journal commit to avoid Horizon OS save journal overflow!
            if (files_since_commit >= kCommitFileInterval ||
                bytes_since_commit >= kCommitByteInterval) {
                state_.updateJobPhase(JobPhase::Committing, display_name);
                if (!save_mgr_.commitSave(&err)) {
                    ok = false;
                    break;
                }
                ++commits_done;
                files_since_commit = 0;
                bytes_since_commit = 0;
                state_.updateJobPhase(JobPhase::Extracting, display_name);
            }

            if ((files_done & 7) == 0 || files_done == files_total) {
                state_.updateJobProgress(files_done, files_total, bytes_done, bytes_total, commits_done);
            }
        } while (unzGoToNextFile(uf) == UNZ_OK);
    }

    unzClose(uf);

    if (!ok) {
        // Attempt clean rollback of partially written folder
        state_.log("warn", "Rolling back incomplete pack: " + pack_dest);
        save_mgr_.removeDirectoryInSave(pack_dest);
        save_mgr_.commitSave();
        return false;
    }

    // Final commit for this pack
    state_.updateJobPhase(JobPhase::Committing, display_name);
    if (!save_mgr_.commitSave(&err)) {
        return false;
    }
    ++commits_done;
    state_.updateJobProgress(files_done, files_total, bytes_done, bytes_total, commits_done);

    InstalledPackResult res;
    res.name = display_name;
    res.folder = pack.folder_name;
    res.category = pack.category;
    res.uuid = pack.manifest.uuid;
    res.version = pack.manifest.version;
    res.replaced = replaced;
    state_.addJobResult(res);

    state_.log("ok", std::string(replaced ? "Updated " : "Installed ") +
                     pack.category + "/" + pack.folder_name +
                     " (" + std::to_string(pack.file_count) + " files)");
    return true;
}

bool AddonInstaller::installArchive(const std::string& archive_path, const InstallOptions& opts) {
    std::vector<std::string> temp_files_to_clean;
    auto cleanupTemp = [&]() {
        for (const auto& tf : temp_files_to_clean) {
            std::remove(tf.c_str());
        }
        std::remove(archive_path.c_str());
    };

    state_.updateJobPhase(JobPhase::Analyzing, opts.original_filename);
    state_.log("info", "Analyzing archive: " + opts.original_filename);

    SaveInfoSnapshot snap = save_mgr_.getSnapshot();
    if (!snap.mounted || !snap.structure_valid) {
        std::string err = "Minecraft save is not mounted or valid structure was not detected.";
        state_.log("err", err);
        state_.finishJobError(err);
        cleanupTemp();
        return false;
    }

    std::vector<DiscoveredPack> packs;
    std::string err;
    std::string fallback = stripExtension(opts.original_filename);

    if (!analyzeZipRecursive(archive_path, fallback, opts, 0, packs, temp_files_to_clean, err)) {
        state_.log("err", err);
        state_.finishJobError(err);
        cleanupTemp();
        return false;
    }

    if (packs.empty()) {
        err = "No valid Bedrock packs (manifest.json) found inside archive.";
        state_.log("err", err);
        state_.finishJobError(err);
        cleanupTemp();
        return false;
    }

    // Deduplicate target folder names if two packs in the same archive collided
    std::unordered_set<std::string> used_targets;
    for (auto& p : packs) {
        std::string key = p.category + "/" + p.folder_name;
        int suffix = 2;
        while (used_targets.count(key)) {
            p.folder_name = sanitizeFolderName(p.folder_name + "_" + std::to_string(suffix++), p.manifest.uuid);
            key = p.category + "/" + p.folder_name;
        }
        used_targets.insert(key);
    }

    if (!save_mgr_.backupWholeSave(&err)) {
        state_.log("err", err);
        state_.finishJobError(err);
        cleanupTemp();
        return false;
    }

    uint32_t files_total = 0;
    uint64_t bytes_total = 0;
    for (const auto& p : packs) {
        files_total += p.file_count;
        bytes_total += p.uncompressed_bytes;
    }

    state_.log("info", "Found " + std::to_string(packs.size()) + " pack(s), " +
                       std::to_string(files_total) + " files, " +
                       std::to_string(bytes_total / (1024 * 1024)) + " MB uncompressed.");

    // Pre-flight free space check with filesystem metadata + safety margin
    save_mgr_.refreshSpaceAndStructure();
    snap = save_mgr_.getSnapshot();
    if (snap.free_bytes > 0) {
        uint64_t estimated_needed = bytes_total + static_cast<uint64_t>(files_total) * 4096ULL + kSafetyReserveBytes;
        if (estimated_needed > static_cast<uint64_t>(snap.free_bytes)) {
            char msg[192];
            std::snprintf(msg, sizeof(msg),
                          "Not enough free space in Minecraft save! Need ~%llu MB, free %lld MB.",
                          static_cast<unsigned long long>(estimated_needed / (1024 * 1024)),
                          static_cast<long long>(snap.free_bytes / (1024 * 1024)));
            state_.log("err", msg);
            state_.finishJobError(msg);
            cleanupTemp();
            return false;
        }
    }

    uint32_t files_done = 0;
    uint64_t bytes_done = 0;
    uint32_t commits_done = 0;
    state_.updateJobProgress(0, files_total, 0, bytes_total, 0);

    save_mgr_.beginCriticalWrite();
    bool all_ok = true;
    for (const auto& p : packs) {
        if (!extractPackToSave(p, opts, files_done, files_total, bytes_done, bytes_total, commits_done, err)) {
            all_ok = false;
            break;
        }
    }
    save_mgr_.endCriticalWrite();
    save_mgr_.refreshSpaceAndStructure();

    cleanupTemp();

    if (!all_ok) {
        state_.log("err", err);
        state_.finishJobError(err);
        return false;
    }

    state_.finishJobSuccess();
    state_.log("ok", "Installation complete (" + std::to_string(commits_done) + " save commits).");
    return true;
}
