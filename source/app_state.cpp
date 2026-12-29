#include "app_state.hpp"
#include "json_util.hpp"

#include <cstdio>
#include <ctime>
#include <sys/stat.h>

namespace {

#ifdef __SWITCH__
constexpr const char* kSettingsDir = "sdmc:/switch/NS-Bedrock-Injector";
constexpr const char* kSettingsPath = "sdmc:/switch/NS-Bedrock-Injector/settings.json";
#endif

std::string currentTimeString() {
    std::time_t now = std::time(nullptr);
    std::tm tm_buf{};
#ifdef _WIN32
    localtime_s(&tm_buf, &now);
#else
    localtime_r(&now, &tm_buf);
#endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d",
                  tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
    return buf;
}

}  // namespace

const char* jobPhaseToString(JobPhase p) {
    switch (p) {
        case JobPhase::Idle: return "idle";
        case JobPhase::Uploading: return "uploading";
        case JobPhase::Analyzing: return "analyzing";
        case JobPhase::Extracting: return "extracting";
        case JobPhase::Committing: return "committing";
        case JobPhase::Done: return "done";
        case JobPhase::Error: return "error";
    }
    return "idle";
}

AppState::AppState() {
#ifdef __SWITCH__
    mutexInit(&mutex_);
#endif
}

void AppState::setLang(AppLang lang) {
    {
        ScopedLock lock(mutex_);
        lang_ = lang;
    }
    saveSettings();
}

AppLang AppState::getLang() const {
    ScopedLock lock(mutex_);
    return lang_;
}

void AppState::loadSettings() {
#ifdef __SWITCH__
    FILE* f = std::fopen(kSettingsPath, "rb");
    if (!f) return;
    std::string data;
    char buf[256];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        data.append(buf, n);
        if (data.size() > 8192) break;
    }
    std::fclose(f);

    json::Value v;
    if (json::parse(data, v) && v.isObject()) {
        std::string l = v.getString("lang", "ru");
        ScopedLock lock(mutex_);
        lang_ = (l == "en") ? AppLang::EN : AppLang::RU;
    }
#endif
}

void AppState::saveSettings() {
#ifdef __SWITCH__
    mkdir("sdmc:/switch", 0777);
    mkdir(kSettingsDir, 0777);
    AppLang cur = getLang();
    FILE* f = std::fopen(kSettingsPath, "wb");
    if (!f) return;
    std::string content = std::string("{\"lang\":\"") + (cur == AppLang::EN ? "en" : "ru") + "\"}\n";
    std::fwrite(content.data(), 1, content.size(), f);
    std::fclose(f);
#endif
}

void AppState::log(const std::string& level, const std::string& msg) {
    ScopedLock lock(mutex_);
    LogEntry entry;
    entry.id = next_log_id_++;
    entry.timestamp = currentTimeString();
    entry.level = level;
    entry.message = msg;
    logs_.push_back(std::move(entry));
    if (logs_.size() > 150) {
        logs_.erase(logs_.begin(), logs_.begin() + (logs_.size() - 150));
    }
}

std::vector<LogEntry> AppState::getRecentLogs(size_t max_count) const {
    ScopedLock lock(mutex_);
    if (logs_.size() <= max_count) return logs_;
    return std::vector<LogEntry>(logs_.end() - max_count, logs_.end());
}

uint32_t AppState::beginJob(const std::string& filename, JobPhase initial_phase) {
    ScopedLock lock(mutex_);
    job_ = JobSnapshot{};
    job_.job_id = next_job_id_++;
    job_.phase = initial_phase;
    job_.filename = filename;
    return job_.job_id;
}

void AppState::updateJobPhase(JobPhase phase, const std::string& current_pack) {
    ScopedLock lock(mutex_);
    job_.phase = phase;
    if (!current_pack.empty()) {
        job_.current_pack = current_pack;
    }
}

void AppState::updateJobProgress(uint32_t files_done, uint32_t files_total,
                                 uint64_t bytes_done, uint64_t bytes_total,
                                 uint32_t commits_done) {
    ScopedLock lock(mutex_);
    job_.files_done = files_done;
    job_.files_total = files_total;
    job_.bytes_done = bytes_done;
    job_.bytes_total = bytes_total;
    job_.commits_done = commits_done;
}

void AppState::addJobResult(const InstalledPackResult& r) {
    ScopedLock lock(mutex_);
    job_.results.push_back(r);
}

void AppState::addJobWarning(const std::string& w) {
    ScopedLock lock(mutex_);
    job_.warnings.push_back(w);
}

void AppState::finishJobSuccess() {
    ScopedLock lock(mutex_);
    job_.phase = JobPhase::Done;
}

void AppState::finishJobError(const std::string& err) {
    ScopedLock lock(mutex_);
    job_.phase = JobPhase::Error;
    job_.error = err;
}

JobSnapshot AppState::getJobSnapshot() const {
    ScopedLock lock(mutex_);
    return job_;
}

bool AppState::tryBeginBusy() {
    bool expected = false;
    return busy_.compare_exchange_strong(expected, true);
}

void AppState::endBusy() {
    busy_.store(false);
}

bool AppState::isBusy() const {
    return busy_.load();
}
