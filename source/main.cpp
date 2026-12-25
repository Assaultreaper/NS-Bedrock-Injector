#include "addon_installer.hpp"
#include "app_state.hpp"
#include "http_server.hpp"
#include "save_manager.hpp"
#include "ui_renderer.hpp"

#include <arpa/inet.h>
#include <cstdio>
#include <cstring>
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

    u64 tick = 0;
    u64 frame = 0;
    bool dirty = true;

    while (appletMainLoop() && !state.quit_requested.load()) {
        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);

        if ((kDown & HidNpadButton_Plus) && !state.isBusy()) {
            break;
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
