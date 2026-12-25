#include "app_state.hpp"
#include "json_util.hpp"
#include "manifest.hpp"
#include "save_manager.hpp"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;

static void testJsoncAndManifest() {
    // Manifest with UTF-8 BOM, // comments, /* */ comments, trailing commas, and § codes
    std::string raw =
        "\xEF\xBB\xBF"
        "{\n"
        "  // Bedrock addon manifest with comments\n"
        "  \"format_version\": 2,\n"
        "  \"header\": {\n"
        "    \"name\": \"pack.name\",\n"
        "    \"description\": \"pack.description\",\n"
        "    \"uuid\": \"11111111-2222-3333-4444-555555555555\",\n"
        "    \"version\": [1, 2, 3,],\n"
        "  },\n"
        "  /* Script + Data behavior pack */\n"
        "  \"modules\": [\n"
        "    { \"type\": \"data\", \"uuid\": \"aaaa\", \"version\": [1, 0, 0] },\n"
        "    { \"type\": \"script\", \"language\": \"javascript\", \"uuid\": \"bbbb\", \"version\": [1, 0, 0] },\n"
        "  ],\n"
        "}\n";

    PackManifest m = parseManifestJson(raw);
    assert(m.valid);
    assert(m.uuid == "11111111-2222-3333-4444-555555555555");
    assert(m.version == "1.2.3");
    assert(m.type == PackType::BehaviorPack);
    assert(std::string(packTypeToCategory(m.type, false)) == "behavior_packs");
    assert(std::string(packTypeToCategory(m.type, true)) == "development_behavior_packs");

    // Localization resolution from .lang
    std::string lang =
        "# comment\n"
        "pack.name=§aСупер §lАддон ## inline comment\n"
        "pack.description=Описание аддона\n";
    applyLangLocalization(m, lang);
    assert(stripMinecraftFormatCodes(m.name) == "Супер Аддон");
    assert(m.description == "Описание аддона");

    // Resource pack manifest
    std::string rp_raw =
        R"JSON({"format_version":2,"header":{"name":"ConsoleAspects(6.5.0)","uuid":"ABCDEF00-1111-2222-3333-444444444444","version":[6,5,0]},"modules":[{"type":"resources","uuid":"1","version":[6,5,0]}]})JSON";
    PackManifest rp = parseManifestJson(rp_raw);
    assert(rp.valid);
    assert(rp.type == PackType::ResourcePack);
    assert(rp.uuid == "abcdef00-1111-2222-3333-444444444444");
    assert(std::string(packTypeToCategory(rp.type, false)) == "resource_packs");

    std::cout << "[PASS] testJsoncAndManifest\n";
}

static void testPathSecurityAndSanitization() {
    // Zip Slip and unsafe paths MUST be rejected (return empty)
    assert(normalizeArchivePath("../evil.txt").empty());
    assert(normalizeArchivePath("a/../../evil.txt").empty());
    assert(normalizeArchivePath("/etc/passwd").empty());
    assert(normalizeArchivePath("C:\\Windows\\system.ini").empty());
    assert(normalizeArchivePath("__MACOSX/pack/manifest.json").empty());
    assert(normalizeArchivePath("pack/._manifest.json").empty());
    assert(normalizeArchivePath("pack/.DS_Store").empty());

    // Valid paths normalized
    assert(normalizeArchivePath("MyPack\\textures\\blocks\\stone.png") ==
           "MyPack/textures/blocks/stone.png");
    assert(normalizeArchivePath("./manifest.json") == "manifest.json");

    // Folder sanitization
    assert(sanitizeFolderName("§aMy:Pack*Name?...", "deadbeef") == "My_Pack_Name_");
    assert(sanitizeFolderName("...", "deadbeef-1234") == "pack_deadbeef-1234");
    assert(sanitizeFolderName("ConsoleAspects(6.5.0)", "abc") == "ConsoleAspects(6.5.0)");

    // CP866 Russian conversion
    std::string cp = utf8ToCp866("Игрок!");
    assert(cp.size() == 6);  // 5 Cyrillic letters + '!'
    assert(static_cast<unsigned char>(cp[0]) == 0x88);  // 'И' in CP866
    assert(static_cast<unsigned char>(cp[5]) == '!');

    std::cout << "[PASS] testPathSecurityAndSanitization\n";
}

static void testSaveManagerMockLayout() {
    fs::path tmp = fs::temp_directory_path() / "mc_addon_injector_test_save";
    std::error_code ec;
    fs::remove_all(tmp, ec);

    // Build real Switch layout matching live console inspection:
    // save:/games/com.mojang/{resource_packs,behavior_packs,minecraftWorlds}
    fs::create_directories(tmp / "games/com.mojang/resource_packs/ConsoleAspects(6.5.0)/texts");
    fs::create_directories(tmp / "games/com.mojang/behavior_packs");
    fs::create_directories(tmp / "games/com.mojang/minecraftWorlds");

    {
        std::ofstream mf(tmp / "games/com.mojang/resource_packs/ConsoleAspects(6.5.0)/manifest.json");
        mf << R"({"format_version":2,"header":{"name":"pack.name","description":"pack.description","uuid":"12345678-aaaa-bbbb-cccc-000000000001","version":[6,5,0]},"modules":[{"type":"resources","uuid":"1","version":[6,5,0]}]})";
    }
    {
        std::ofstream lf(tmp / "games/com.mojang/resource_packs/ConsoleAspects(6.5.0)/texts/en_US.lang");
        lf << "pack.name=Console Aspects\npack.description=Legacy UI\n";
    }

    AppState state;
    SaveManager mgr(state);
    assert(mgr.mountHostMockDir(tmp.string(), "Игрок!"));

    SaveInfoSnapshot snap = mgr.getSnapshot();
    assert(snap.mounted);
    assert(snap.structure_valid);
    assert(snap.display_base_path == "games/com.mojang");

    auto packs = mgr.listInstalledPacks();
    assert(packs.size() == 1);
    assert(packs[0].name == "Console Aspects");
    assert(packs[0].folder == "ConsoleAspects(6.5.0)");
    assert(packs[0].uuid == "12345678-aaaa-bbbb-cccc-000000000001");

    // Duplicate lookup by UUID
    InstalledPack found;
    assert(mgr.findExistingPack("resource_packs", "12345678-aaaa-bbbb-cccc-000000000001", "OtherName", found));
    assert(found.folder == "ConsoleAspects(6.5.0)");

    // Reject path traversal on delete
    std::string err;
    assert(!mgr.deletePack("resource_packs", "../minecraftWorlds", false, &err));
    assert(!mgr.deletePack("minecraftWorlds", "anything", false, &err));

    // Safe delete with backup
    assert(mgr.deletePack("resource_packs", "ConsoleAspects(6.5.0)", true, &err));
    assert(mgr.getMockCommitCount() == 1);
    assert(mgr.listInstalledPacks().empty());

    // Verify invalid save root is rejected (never writes blindly!)
    fs::path empty_save = fs::temp_directory_path() / "mc_addon_injector_empty_save";
    fs::remove_all(empty_save, ec);
    fs::create_directories(empty_save);
    SaveManager bad_mgr(state);
    assert(!bad_mgr.mountHostMockDir(empty_save.string(), "Empty"));
    assert(!bad_mgr.getSnapshot().structure_valid);

    fs::remove_all(tmp, ec);
    fs::remove_all(empty_save, ec);
    std::cout << "[PASS] testSaveManagerMockLayout\n";
}

int main() {
    testJsoncAndManifest();
    testPathSecurityAndSanitization();
    testSaveManagerMockLayout();
    std::cout << "ALL HOST CORE TESTS PASSED!\n";
    return 0;
}
