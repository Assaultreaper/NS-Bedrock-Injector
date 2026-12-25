#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#ifdef __SWITCH__
#include <switch.h>
#else
#include <mutex>
#endif

enum class AppLang {
    RU = 0,
    EN = 1
};

enum class JobPhase {
    Idle = 0,
    Uploading,
    Analyzing,
    Extracting,
    Committing,
    Done,
    Error
};

struct InstalledPackResult {
    std::string name;
    std::string folder;
    std::string category;
    std::string uuid;
    std::string version;
    bool replaced = false;
    bool skipped = false;
};

struct JobSnapshot {
    uint32_t job_id = 0;
    JobPhase phase = JobPhase::Idle;
    std::string filename;
    std::string current_pack;
    uint32_t files_done = 0;
    uint32_t files_total = 0;
    uint64_t bytes_done = 0;
    uint64_t bytes_total = 0;
    uint32_t commits_done = 0;
    std::vector<InstalledPackResult> results;
    std::vector<std::string> warnings;
    std::string error;
};

struct LogEntry {
    uint32_t id = 0;
    std::string timestamp;
    std::string level;  // "info", "ok", "warn", "err"
    std::string message;
};

class ScopedLock {
public:
#ifdef __SWITCH__
    explicit ScopedLock(Mutex& m) : m_(m) { mutexLock(&m_); }
    ~ScopedLock() { mutexUnlock(&m_); }
#else
    explicit ScopedLock(std::mutex& m) : lock_(m) {}
#endif
private:
#ifdef __SWITCH__
    Mutex& m_;
#else
    std::unique_lock<std::mutex> lock_;
#endif
};

class AppState {
public:
    AppState();

    void setLang(AppLang lang);
    AppLang getLang() const;
    void loadSettings();
    void saveSettings();

    void log(const std::string& level, const std::string& msg);
    std::vector<LogEntry> getRecentLogs(size_t max_count = 40) const;

    // Job lifecycle
    uint32_t beginJob(const std::string& filename, JobPhase initial_phase);
    void updateJobPhase(JobPhase phase, const std::string& current_pack = "");
    void updateJobProgress(uint32_t files_done, uint32_t files_total,
                           uint64_t bytes_done, uint64_t bytes_total,
                           uint32_t commits_done);
    void addJobResult(const InstalledPackResult& r);
    void addJobWarning(const std::string& w);
    void finishJobSuccess();
    void finishJobError(const std::string& err);
    JobSnapshot getJobSnapshot() const;

    bool tryBeginBusy();
    void endBusy();
    bool isBusy() const;

    std::atomic<bool> quit_requested{false};
    std::string server_ip;
    uint16_t server_port = 8080;
    bool is_applet_mode = false;
    bool has_network = false;

private:
#ifdef __SWITCH__
    mutable Mutex mutex_;
#else
    mutable std::mutex mutex_;
#endif
    AppLang lang_ = AppLang::RU;
    std::vector<LogEntry> logs_;
    uint32_t next_log_id_ = 1;
    uint32_t next_job_id_ = 1;
    JobSnapshot job_;
    std::atomic<bool> busy_{false};
};

const char* jobPhaseToString(JobPhase p);
