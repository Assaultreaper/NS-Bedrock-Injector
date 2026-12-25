#pragma once

#include "addon_installer.hpp"
#include "app_state.hpp"
#include "save_manager.hpp"

#include <atomic>
#include <cstdint>
#include <string>

#ifdef __SWITCH__
#include <switch.h>
#endif

class HttpServer {
public:
    HttpServer(AppState& state, SaveManager& save_mgr, AddonInstaller& installer);
    ~HttpServer();

    bool start(uint16_t preferred_port = 8080);
    void stop();
    uint16_t getPort() const { return port_; }

private:
    struct PendingJob {
        std::string archive_path;
        InstallOptions opts;
    };

    static void serverThreadEntry(void* arg);
    static void workerThreadEntry(void* arg);

    void serverLoop();
    void workerLoop();
    void handleClient(int client_fd);

    void handleGetIndex(int fd);
    void handleGetInfo(int fd);
    void handleGetPacks(int fd);
    void handleGetStatus(int fd);
    void handlePostProfile(int fd, const std::string& query);
    void handlePostLanguage(int fd, const std::string& query);
    void handlePostRefresh(int fd);
    void handlePostDelete(int fd, const std::string& query);
    void handlePostUpload(int fd, const std::string& query, int64_t content_length,
                          const std::string& initial_body, bool expect_continue);

    void sendResponse(int fd, int status, const char* status_text,
                      const char* content_type, const std::string& body);
    void sendJson(int fd, int status, const char* status_text, const std::string& json_body);

    AppState& state_;
    SaveManager& save_mgr_;
    AddonInstaller& installer_;

    int listen_fd_ = -1;
    uint16_t port_ = 8080;
    std::atomic<bool> running_{false};

#ifdef __SWITCH__
    Thread server_thread_{};
    bool server_thread_started_ = false;
    Thread worker_thread_{};
    bool worker_thread_started_ = false;
    Mutex job_mutex_{};
    CondVar job_cv_{};
#endif
    bool has_pending_job_ = false;
    PendingJob pending_job_;
};
