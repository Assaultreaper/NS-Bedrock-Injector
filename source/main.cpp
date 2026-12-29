#include "addon_installer.hpp"
#include "app_state.hpp"
#include "http_server.hpp"
#include "save_manager.hpp"
#include "ui_renderer.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <vector>
#include <switch.h>

namespace {

std::string getSwitchIp(bool& connected) {
    u32 ip_addr = 0;
    Result rc = nifmGetCurrentIpAddress(&ip_addr);
    if (R_SUCCEEDED(rc) && ip_addr != 0) {
        in_addr in{};
        in.s_addr = ip_addr;
        const char* s = inet_ntoa(in);
        if (s && s[0] != '\0') {
            connected = true;
            return s;
        }
    }
    connected = false;
    return "";
}

const char* const kBase = "sdmc:/switch/NS-Bedrock-Injector";

std::vector<std::string> listSdPacks() {
    std::vector<std::string> out;
    DIR* dir = opendir((std::string(kBase) + "/packs").c_str());
    if (!dir) return out;
    while (dirent* ent = readdir(dir)) {
        std::string n = ent->d_name;
        std::string low = n;
        for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        auto ends = [&](const char* e) {
            size_t l = std::strlen(e);
            return low.size() > l && low.compare(low.size() - l, l, e) == 0;
        };
        if (n[0] != '.' && (ends(".mcpack") || ends(".mcaddon") || ends(".zip"))) out.push_back(n);
    }
    closedir(dir);
    std::sort(out.begin(), out.end());
    return out;
}

struct SdJob {
    AppState* state;
    AddonInstaller* installer;
    std::string name;
};

// installArchive deletes its input, so it gets a temporary copy of the user's file.
void sdInstallThread(void* arg) {
    SdJob* job = static_cast<SdJob*>(arg);
    const std::string src = std::string(kBase) + "/packs/" + job->name;
    InstallOptions opts;
    opts.original_filename = job->name;
    opts.temp_dir = std::string(kBase) + "/tmp";
    mkdir(opts.temp_dir.c_str(), 0777);
    const std::string tmp = opts.temp_dir + "/sd_install.zip";

    job->state->beginJob(job->name, JobPhase::Analyzing);
    bool ok = false;
    FILE* in = std::fopen(src.c_str(), "rb");
    FILE* out = in ? std::fopen(tmp.c_str(), "wb") : nullptr;
    if (out) {
        static char buf[65536];
        size_t n;
        ok = true;
        while (ok && (n = std::fread(buf, 1, sizeof(buf), in)) > 0) ok = std::fwrite(buf, 1, n, out) == n;
        if (std::ferror(in)) ok = false;
        if (std::fclose(out) != 0) ok = false;
    }
    if (in) std::fclose(in);

    if (ok) {
        job->installer->installArchive(tmp, opts);
    } else {
        std::remove(tmp.c_str());
        job->state->log("err", "Could not read " + job->name);
        job->state->finishJobError("Could not read " + job->name);
    }
    job->state->endBusy();
}

}  // namespace

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

    // Tuned high-throughput TCP buffers for fast single-file LAN uploads
    SocketInitConfig sock_cfg = *socketGetDefaultInitConfig();
    sock_cfg.tcp_tx_buf_size = 0x10000;
    sock_cfg.tcp_rx_buf_size = 0x20000;
    sock_cfg.tcp_tx_buf_max_size = 0x40000;
    sock_cfg.tcp_rx_buf_max_size = 0x40000;
    sock_cfg.sb_efficiency = 4;

    romfsInit();
    nifmInitialize(NifmServiceType_User);
    socketInitialize(&sock_cfg);
    accountInitialize(AccountServiceType_Administrator);

    // Disable auto-sleep while the LAN injector server is running
    appletSetAutoSleepDisabled(true);

    // Initialize native 1280x720 linear RGBA8 framebuffer
    NWindow* win = nwindowGetDefault();
    Framebuffer fb{};
    framebufferCreate(&fb, win, SwitchGui::kWidth, SwitchGui::kHeight, PIXEL_FORMAT_RGBA_8888, 2);
    framebufferMakeLinear(&fb);

    SwitchGui gui;
    gui.init("romfs:/fonts");

    AppState state;
    state.loadSettings();

    AppletType at = appletGetAppletType();
    state.is_applet_mode = (at != AppletType_Application && at != AppletType_SystemApplication);
    state.server_ip = getSwitchIp(state.has_network);

    SaveManager save_mgr(state);
    if (save_mgr.discoverProfiles()) {
        save_mgr.mountProfile(0);
    }

    AddonInstaller installer(state, save_mgr);
    HttpServer server(state, save_mgr, installer);
    if (state.has_network) {
        server.start(8080);
    } else {
        state.log("warn", "Wi-Fi/LAN offline on startup; press Y after connecting.");
    }

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    mkdir("sdmc:/switch", 0777);
    mkdir(kBase, 0777);
    mkdir((std::string(kBase) + "/packs").c_str(), 0777);
    std::vector<std::string> sd_packs = listSdPacks();
    size_t sd_index = 0;
    auto showSdPack = [&]() {
        if (sd_packs.empty()) {
            state.log("info", "SD: put .mcpack files in switch/NS-Bedrock-Injector/packs, then press X");
        } else {
            state.log("info", "SD " + std::to_string(sd_index + 1) + "/" + std::to_string(sd_packs.size()) +
                                  " (Up/Down, A=install): " + sd_packs[sd_index]);
        }
    };
    showSdPack();
    Thread sd_thread{};
    bool sd_thread_open = false;
    SdJob sd_job{&state, &installer, ""};

    u64 tick = 0;
    u64 frame = 0;
    bool dirty = true;

    while (appletMainLoop() && !state.quit_requested.load()) {
        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);

        if ((kDown & HidNpadButton_Plus) && !state.isBusy()) {
            break;
        }

        if ((kDown & HidNpadButton_X) && !state.isBusy()) {
            sd_packs = listSdPacks();
            sd_index = 0;
            showSdPack();
            dirty = true;
        }

        if ((kDown & (HidNpadButton_Up | HidNpadButton_Down)) && !sd_packs.empty() && !state.isBusy()) {
            size_t n = sd_packs.size();
            sd_index = (sd_index + ((kDown & HidNpadButton_Down) ? 1 : n - 1)) % n;
            showSdPack();
            dirty = true;
        }

        if ((kDown & HidNpadButton_A) && !sd_packs.empty() && state.tryBeginBusy()) {
            if (sd_thread_open) {
                threadWaitForExit(&sd_thread);
                threadClose(&sd_thread);
                sd_thread_open = false;
            }
            sd_job.name = sd_packs[sd_index];
            if (R_SUCCEEDED(threadCreate(&sd_thread, sdInstallThread, &sd_job, nullptr, 0x40000, 0x2C, -2))) {
                sd_thread_open = R_SUCCEEDED(threadStart(&sd_thread));
                if (!sd_thread_open) threadClose(&sd_thread);
            }
            if (!sd_thread_open) {
                state.log("err", "Could not start install thread.");
                state.endBusy();
            }
            dirty = true;
        }

        if (kDown & HidNpadButton_L) {
            state.setLang(state.getLang() == AppLang::RU ? AppLang::EN : AppLang::RU);
            dirty = true;
        }

        if ((kDown & HidNpadButton_Y) && !state.isBusy()) {
            bool was_net = state.has_network;
            state.server_ip = getSwitchIp(state.has_network);
            if (!was_net && state.has_network) {
                server.start(8080);
            }
            if (save_mgr.getProfiles().empty()) {
                if (save_mgr.discoverProfiles()) {
                    save_mgr.mountProfile(0);
                }
            } else {
                save_mgr.refreshSpaceAndStructure();
            }
            state.log("info", "Refreshed network & save state.");
            dirty = true;
        }

        if (((kDown & HidNpadButton_Left) || (kDown & HidNpadButton_Right)) && !state.isBusy()) {
            auto profiles = save_mgr.getProfiles();
            if (profiles.size() > 1) {
                int cur = save_mgr.getSnapshot().active_profile_index;
                int next = (kDown & HidNpadButton_Right)
                               ? (cur + 1) % static_cast<int>(profiles.size())
                               : (cur - 1 + static_cast<int>(profiles.size())) % static_cast<int>(profiles.size());
                save_mgr.mountProfile(next);
                dirty = true;
            }
        }

        // Render at ~15 FPS when idle/busy (smooth progress + pulse, minimal CPU) or immediately on input
        if (dirty || (frame % 4 == 0)) {
            u32 stride_bytes = 0;
            u32* pixels = reinterpret_cast<u32*>(framebufferBegin(&fb, &stride_bytes));
            if (pixels) {
                gui.render(pixels, static_cast<int>(stride_bytes / 4), state, save_mgr, tick);
                framebufferEnd(&fb);
            }
            dirty = false;
            ++tick;
        } else {
            svcSleepThread(16666666ULL);
        }
        ++frame;
    }

    // Clean shutdown
    if (sd_thread_open) {
        threadWaitForExit(&sd_thread);
        threadClose(&sd_thread);
    }
    server.stop();
    save_mgr.unmount();

    framebufferClose(&fb);
    appletSetAutoSleepDisabled(false);
    accountExit();
    socketExit();
    nifmExit();
    romfsExit();
    return 0;
}
