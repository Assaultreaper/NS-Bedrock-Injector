#include "app_state.hpp"
#include "save_manager.hpp"
#include "ui_renderer.hpp"

#include <cstdio>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: preview_ui <fonts_dir> <out_raw_rgba_ru> [out_raw_rgba_en]\n");
        return 1;
    }

    SwitchGui gui;
    if (!gui.init(argv[1])) {
        std::fprintf(stderr, "Failed to load fonts from %s\n", argv[1]);
        return 1;
    }

    fs::path tmp = fs::temp_directory_path() / "mc_ui_preview_save";
    std::error_code ec;
    fs::create_directories(tmp / "games/com.mojang/resource_packs", ec);
    fs::create_directories(tmp / "games/com.mojang/behavior_packs", ec);

    AppState state;
    state.has_network = true;
    state.server_ip = "192.168.1.42";
    state.server_port = 8080;
    state.is_applet_mode = false;
    state.log("ok", "Found 1 Minecraft profile save(s).");
    state.log("ok", "Mounted save for 'Player' (games/com.mojang)");
    state.log("ok", "HTTP server listening on port 8080");

    SaveManager mgr(state);
    mgr.mountHostMockDir(tmp.string(), "Player", 412LL * 1024 * 1024, 1024LL * 1024 * 1024);

    std::vector<uint32_t> fb(SwitchGui::kWidth * SwitchGui::kHeight);

    // Render RU idle
    state.setLang(AppLang::RU);
    gui.render(fb.data(), SwitchGui::kWidth, state, mgr, 5);
    FILE* f = std::fopen(argv[2], "wb");
    std::fwrite(fb.data(), 4, fb.size(), f);
    std::fclose(f);

    // Render EN active extraction state if 3rd arg provided
    if (argc >= 4) {
        state.setLang(AppLang::EN);
        state.beginJob("Bedrock Developer Art.mcpack", JobPhase::Extracting);
        state.updateJobPhase(JobPhase::Extracting, "Bedrock Developer Art v2.6.8");
        state.updateJobProgress(2840, 4610, 20LL * 1024 * 1024, 32LL * 1024 * 1024, 18);
        state.tryBeginBusy();
        gui.render(fb.data(), SwitchGui::kWidth, state, mgr, 12);
        FILE* f2 = std::fopen(argv[3], "wb");
        std::fwrite(fb.data(), 4, fb.size(), f2);
        std::fclose(f2);
    }

    fs::remove_all(tmp, ec);
    return 0;
}
