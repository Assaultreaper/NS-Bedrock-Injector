#pragma once

#include <string>
#include <vector>

enum class PackType {
    Unknown = 0,
    ResourcePack,
    BehaviorPack,
    SkinPack,
    WorldTemplate
};

struct PackManifest {
    bool valid = false;
    std::string name;
    std::string description;
    std::string uuid;
    std::string version;
    PackType type = PackType::Unknown;
    std::vector<std::string> module_types;
    std::string error;
};

const char* packTypeToCategory(PackType type, bool dev_mode = false);
const char* packTypeToLabel(PackType type);
PackType categoryToPackType(const std::string& category);

// Strips Minecraft §x formatting codes (UTF-8 sequence 0xC2 0xA7 + next char).
std::string stripMinecraftFormatCodes(const std::string& s);

// Sanitizes a pack folder name for Horizon OS / FAT32 safety.
std::string sanitizeFolderName(const std::string& raw, const std::string& fallback_uuid);

// Validates and normalizes an archive-relative path. Returns empty string if unsafe (Zip Slip, __MACOSX, etc.).
std::string normalizeArchivePath(const std::string& raw_path);

// Parses Bedrock manifest.json text (supports comments, BOM, trailing commas).
PackManifest parseManifestJson(const std::string& content);

// Resolves localization keys (e.g. "pack.name") from Bedrock .lang file content (key=value lines).
void applyLangLocalization(PackManifest& manifest, const std::string& lang_content);

// Converts UTF-8 string to CP866 bytes for Switch console output.
std::string utf8ToCp866(const std::string& utf8);
