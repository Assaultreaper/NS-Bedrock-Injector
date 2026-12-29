#include "http_server.hpp"
#include "json_util.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <sys/stat.h>
#include <vector>

#ifdef __SWITCH__
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

constexpr const char* kTmpDir = "sdmc:/switch/NS-Bedrock-Injector/tmp";
constexpr const char* kIndexPath = "romfs:/web/index.html";

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string urlDecode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') {
            out.push_back(' ');
        } else if (s[i] == '%' && i + 2 < s.size()) {
            auto hexVal = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = hexVal(s[i + 1]);
            int lo = hexVal(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
            } else {
                out.push_back(s[i]);
            }
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string getQueryParam(const std::string& query, const std::string& key,
                          const std::string& def = "") {
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        std::string pair = (amp == std::string::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
        size_t eq = pair.find('=');
        std::string k = (eq == std::string::npos) ? pair : pair.substr(0, eq);
        if (k == key) {
            return (eq == std::string::npos) ? "" : urlDecode(pair.substr(eq + 1));
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return def;
}

bool sendAll(int fd, const char* data, size_t len) {
#ifdef __SWITCH__
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
#else
    (void)fd;
    (void)data;
    (void)len;
    return false;
#endif
}

std::string readWholeFile(const char* path) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return "";
    std::string out;
    char buf[8192];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
    }
    std::fclose(f);
    return out;
}

}  // namespace

HttpServer::HttpServer(AppState& state, SaveManager& save_mgr, AddonInstaller& installer)
    : state_(state), save_mgr_(save_mgr), installer_(installer) {
#ifdef __SWITCH__
    mutexInit(&job_mutex_);
    condvarInit(&job_cv_);
#endif
}

HttpServer::~HttpServer() {
    stop();
}

bool HttpServer::start(uint16_t preferred_port) {
#ifdef __SWITCH__
    if (running_.load()) return true;

    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/NS-Bedrock-Injector", 0777);
    mkdir(kTmpDir, 0777);

    listen_fd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        state_.log("err", "Failed to create HTTP socket");
        return false;
    }

    int opt = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    bool bound = false;
    for (uint16_t p = preferred_port; p < preferred_port + 10; ++p) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(p);
        if (bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            port_ = p;
            bound = true;
            break;
        }
    }

    if (!bound) {
        close(listen_fd_);
        listen_fd_ = -1;
        state_.log("err", "Failed to bind HTTP port 8080..8089");
        return false;
    }

    if (listen(listen_fd_, 8) != 0) {
        close(listen_fd_);
        listen_fd_ = -1;
        state_.log("err", "Failed to listen on HTTP socket");
        return false;
    }

    state_.server_port = port_;
    running_.store(true);

    // Worker thread for async ZIP extraction (256 KB stack)
    if (R_SUCCEEDED(threadCreate(&worker_thread_, workerThreadEntry, this, nullptr, 0x40000, 0x2C, -2))) {
        if (R_SUCCEEDED(threadStart(&worker_thread_))) {
            worker_thread_started_ = true;
        }
    }

    // HTTP accept/request thread (256 KB stack)
    if (R_SUCCEEDED(threadCreate(&server_thread_, serverThreadEntry, this, nullptr, 0x40000, 0x2B, -2))) {
        if (R_SUCCEEDED(threadStart(&server_thread_))) {
            server_thread_started_ = true;
        }
    }

    if (!server_thread_started_ || !worker_thread_started_) {
        stop();
        state_.log("err", "Failed to start server/worker threads");
        return false;
    }

    state_.log("ok", "HTTP server listening on port " + std::to_string(port_));
    return true;
#else
    (void)preferred_port;
    return false;
#endif
}

void HttpServer::stop() {
#ifdef __SWITCH__
    if (!running_.exchange(false)) return;

    if (listen_fd_ >= 0) {
        close(listen_fd_);
        listen_fd_ = -1;
    }

    mutexLock(&job_mutex_);
    condvarWakeAll(&job_cv_);
    mutexUnlock(&job_mutex_);

    if (server_thread_started_) {
        threadWaitForExit(&server_thread_);
        threadClose(&server_thread_);
        server_thread_started_ = false;
    }
    if (worker_thread_started_) {
        threadWaitForExit(&worker_thread_);
        threadClose(&worker_thread_);
        worker_thread_started_ = false;
    }
#endif
}

void HttpServer::serverThreadEntry(void* arg) {
    static_cast<HttpServer*>(arg)->serverLoop();
}

void HttpServer::workerThreadEntry(void* arg) {
    static_cast<HttpServer*>(arg)->workerLoop();
}

void HttpServer::workerLoop() {
#ifdef __SWITCH__
    while (running_.load()) {
        PendingJob job;
        bool got_job = false;

        mutexLock(&job_mutex_);
        while (running_.load() && !has_pending_job_) {
            condvarWaitTimeout(&job_cv_, &job_mutex_, 250000000ULL);  // 250 ms
        }
        if (has_pending_job_) {
            job = std::move(pending_job_);
            has_pending_job_ = false;
            got_job = true;
        }
        mutexUnlock(&job_mutex_);

        if (got_job) {
            installer_.installArchive(job.archive_path, job.opts);
            state_.endBusy();
        }
    }
#endif
}

void HttpServer::serverLoop() {
#ifdef __SWITCH__
    while (running_.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(listen_fd_, &rfds);
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 200000;  // 200 ms

        int sel = select(listen_fd_ + 1, &rfds, nullptr, nullptr, &tv);
        if (sel <= 0) continue;

        sockaddr_in client_addr{};
        socklen_t client_len = sizeof(client_addr);
        int cfd = accept(listen_fd_, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
        if (cfd < 0) continue;

        int one = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        timeval rtv{};
        rtv.tv_sec = 30;
        rtv.tv_usec = 0;
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
        timeval stv{};
        stv.tv_sec = 15;
        stv.tv_usec = 0;
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));

        handleClient(cfd);
        close(cfd);
    }
#endif
}

void HttpServer::sendResponse(int fd, int status, const char* status_text,
                              const char* content_type, const std::string& body) {
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << status << " " << status_text << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-store\r\n"
        << "Connection: close\r\n\r\n";
    std::string h = hdr.str();
    if (sendAll(fd, h.data(), h.size()) && !body.empty()) {
        sendAll(fd, body.data(), body.size());
    }
}

void HttpServer::sendJson(int fd, int status, const char* status_text, const std::string& json_body) {
    sendResponse(fd, status, status_text, "application/json; charset=utf-8", json_body);
}

void HttpServer::handleClient(int client_fd) {
#ifdef __SWITCH__
    std::string req_buf;
    req_buf.reserve(4096);
    char chunk[4096];
    size_t header_end = std::string::npos;

    while (req_buf.size() < 32768) {
        ssize_t n = recv(client_fd, chunk, sizeof(chunk), 0);
        if (n <= 0) return;
        req_buf.append(chunk, static_cast<size_t>(n));
        header_end = req_buf.find("\r\n\r\n");
        if (header_end != std::string::npos) break;
    }

    if (header_end == std::string::npos) {
        sendJson(client_fd, 400, "Bad Request", "{\"ok\":false,\"error\":\"Malformed HTTP headers\"}");
        return;
    }

    std::string header_block = req_buf.substr(0, header_end);
    std::string initial_body = req_buf.substr(header_end + 4);

    size_t first_eol = header_block.find("\r\n");
    std::string req_line = (first_eol == std::string::npos) ? header_block : header_block.substr(0, first_eol);

    std::istringstream rls(req_line);
    std::string method, target;
    rls >> method >> target;
    if (method.empty() || target.empty()) {
        sendJson(client_fd, 400, "Bad Request", "{\"ok\":false,\"error\":\"Invalid request line\"}");
        return;
    }

    // Parse relevant headers
    int64_t content_length = -1;
    bool expect_continue = false;
    if (first_eol != std::string::npos) {
        size_t pos = first_eol + 2;
        while (pos < header_block.size()) {
            size_t eol = header_block.find("\r\n", pos);
            std::string line = (eol == std::string::npos)
                                   ? header_block.substr(pos)
                                   : header_block.substr(pos, eol - pos);
            size_t colon = line.find(':');
            if (colon != std::string::npos) {
                std::string k = toLowerAscii(line.substr(0, colon));
                std::string v = line.substr(colon + 1);
                size_t vs = 0;
                while (vs < v.size() && (v[vs] == ' ' || v[vs] == '\t')) ++vs;
                v = v.substr(vs);
                if (k == "content-length") {
                    content_length = std::strtoll(v.c_str(), nullptr, 10);
                } else if (k == "expect" && toLowerAscii(v).find("100-continue") != std::string::npos) {
                    expect_continue = true;
                }
            }
            if (eol == std::string::npos) break;
            pos = eol + 2;
        }
    }

    std::string path = target;
    std::string query;
    size_t qpos = target.find('?');
    if (qpos != std::string::npos) {
        path = target.substr(0, qpos);
        query = target.substr(qpos + 1);
    }

    if (method == "GET" && (path == "/" || path == "/index.html")) {
        handleGetIndex(client_fd);
    } else if (method == "GET" && path == "/api/info") {
        handleGetInfo(client_fd);
    } else if (method == "GET" && path == "/api/packs") {
        handleGetPacks(client_fd);
    } else if (method == "GET" && path == "/api/status") {
        handleGetStatus(client_fd);
    } else if (method == "POST" && path == "/api/profile") {
        handlePostProfile(client_fd, query);
    } else if (method == "POST" && path == "/api/language") {
        handlePostLanguage(client_fd, query);
    } else if (method == "POST" && path == "/api/refresh") {
        handlePostRefresh(client_fd);
    } else if (method == "POST" && path == "/api/delete") {
        handlePostDelete(client_fd, query);
    } else if (method == "POST" && path == "/api/upload") {
        handlePostUpload(client_fd, query, content_length, initial_body, expect_continue);
    } else {
        sendJson(client_fd, 404, "Not Found", "{\"ok\":false,\"error\":\"Not found\"}");
    }
#else
    (void)client_fd;
#endif
}

void HttpServer::handleGetIndex(int fd) {
    std::string html = readWholeFile(kIndexPath);
    if (html.empty()) {
        sendResponse(fd, 500, "Internal Server Error", "text/plain",
                     "Missing romfs:/web/index.html");
        return;
    }
    sendResponse(fd, 200, "OK", "text/html; charset=utf-8", html);
}

void HttpServer::handleGetInfo(int fd) {
    SaveInfoSnapshot s = save_mgr_.getSnapshot();
    auto profiles = save_mgr_.getProfiles();

    std::ostringstream j;
    j << "{\"ok\":true"
      << ",\"version\":\"1.0.0\""
      << ",\"ip\":" << json::quote(state_.server_ip)
      << ",\"port\":" << state_.server_port
      << ",\"lang\":" << json::quote(state_.getLang() == AppLang::EN ? "en" : "ru")
      << ",\"applet_mode\":" << (state_.is_applet_mode ? "true" : "false")
      << ",\"busy\":" << (state_.isBusy() ? "true" : "false")
      << ",\"mounted\":" << (s.mounted ? "true" : "false")
      << ",\"structure_valid\":" << (s.structure_valid ? "true" : "false")
      << ",\"active_profile\":" << s.active_profile_index
      << ",\"active_profile_name\":" << json::quote(s.active_profile_name)
      << ",\"base_path\":" << json::quote(s.display_base_path)
      << ",\"free_bytes\":" << s.free_bytes
      << ",\"total_bytes\":" << s.total_bytes
      << ",\"mount_error\":" << json::quote(s.mount_error)
      << ",\"detected_dirs\":[";
    for (size_t i = 0; i < s.detected_dirs.size(); ++i) {
        if (i > 0) j << ",";
        j << json::quote(s.detected_dirs[i]);
    }
    j << "],\"profiles\":[";
    for (size_t i = 0; i < profiles.size(); ++i) {
        if (i > 0) j << ",";
        j << "{\"index\":" << profiles[i].index
          << ",\"name\":" << json::quote(profiles[i].nickname)
          << ",\"uid\":" << json::quote(profiles[i].uid_hex)
          << ",\"save_size\":" << profiles[i].save_size << "}";
    }
    j << "]}";
    sendJson(fd, 200, "OK", j.str());
}

void HttpServer::handleGetPacks(int fd) {
    auto packs = save_mgr_.listInstalledPacks();
    std::ostringstream j;
    j << "{\"ok\":true,\"packs\":[";
    for (size_t i = 0; i < packs.size(); ++i) {
        if (i > 0) j << ",";
        const auto& p = packs[i];
        j << "{\"category\":" << json::quote(p.category)
          << ",\"folder\":" << json::quote(p.folder)
          << ",\"name\":" << json::quote(p.name)
          << ",\"description\":" << json::quote(p.description)
          << ",\"uuid\":" << json::quote(p.uuid)
          << ",\"version\":" << json::quote(p.version)
          << ",\"type\":" << json::quote(packTypeToLabel(p.type))
          << ",\"manifest_valid\":" << (p.manifest_valid ? "true" : "false")
          << "}";
    }
    j << "]}";
    sendJson(fd, 200, "OK", j.str());
}

void HttpServer::handleGetStatus(int fd) {
    JobSnapshot job = state_.getJobSnapshot();
    auto logs = state_.getRecentLogs(50);

    std::ostringstream j;
    j << "{\"ok\":true"
      << ",\"busy\":" << (state_.isBusy() ? "true" : "false")
      << ",\"job\":{\"id\":" << job.job_id
      << ",\"phase\":" << json::quote(jobPhaseToString(job.phase))
      << ",\"filename\":" << json::quote(job.filename)
      << ",\"current_pack\":" << json::quote(job.current_pack)
      << ",\"files_done\":" << job.files_done
      << ",\"files_total\":" << job.files_total
      << ",\"bytes_done\":" << job.bytes_done
      << ",\"bytes_total\":" << job.bytes_total
      << ",\"commits_done\":" << job.commits_done
      << ",\"error\":" << json::quote(job.error)
      << ",\"results\":[";
    for (size_t i = 0; i < job.results.size(); ++i) {
        if (i > 0) j << ",";
        const auto& r = job.results[i];
        j << "{\"name\":" << json::quote(r.name)
          << ",\"folder\":" << json::quote(r.folder)
          << ",\"category\":" << json::quote(r.category)
          << ",\"uuid\":" << json::quote(r.uuid)
          << ",\"version\":" << json::quote(r.version)
          << ",\"replaced\":" << (r.replaced ? "true" : "false")
          << ",\"skipped\":" << (r.skipped ? "true" : "false") << "}";
    }
    j << "],\"warnings\":[";
    for (size_t i = 0; i < job.warnings.size(); ++i) {
        if (i > 0) j << ",";
        j << json::quote(job.warnings[i]);
    }
    j << "]},\"logs\":[";
    for (size_t i = 0; i < logs.size(); ++i) {
        if (i > 0) j << ",";
        j << "{\"id\":" << logs[i].id
          << ",\"ts\":" << json::quote(logs[i].timestamp)
          << ",\"lvl\":" << json::quote(logs[i].level)
          << ",\"msg\":" << json::quote(logs[i].message) << "}";
    }
    j << "]}";
    sendJson(fd, 200, "OK", j.str());
}

void HttpServer::handlePostProfile(int fd, const std::string& query) {
    if (!state_.tryBeginBusy()) {
        sendJson(fd, 409, "Conflict", "{\"ok\":false,\"error\":\"Operation already in progress\"}");
        return;
    }
    std::string idx_s = getQueryParam(query, "index", "-1");
    int idx = std::atoi(idx_s.c_str());
    bool ok = save_mgr_.mountProfile(idx);
    state_.endBusy();

    if (!ok) {
        SaveInfoSnapshot s = save_mgr_.getSnapshot();
        sendJson(fd, 400, "Bad Request",
                 "{\"ok\":false,\"error\":" + json::quote(s.mount_error) + "}");
        return;
    }
    sendJson(fd, 200, "OK", "{\"ok\":true}");
}

void HttpServer::handlePostLanguage(int fd, const std::string& query) {
    std::string lang = getQueryParam(query, "lang", "ru");
    state_.setLang(lang == "en" ? AppLang::EN : AppLang::RU);
    sendJson(fd, 200, "OK", "{\"ok\":true}");
}

void HttpServer::handlePostRefresh(int fd) {
    if (state_.isBusy()) {
        sendJson(fd, 409, "Conflict", "{\"ok\":false,\"error\":\"Busy\"}");
        return;
    }
    save_mgr_.refreshSpaceAndStructure();
    sendJson(fd, 200, "OK", "{\"ok\":true}");
}

void HttpServer::handlePostDelete(int fd, const std::string& query) {
    if (!state_.tryBeginBusy()) {
        sendJson(fd, 409, "Conflict", "{\"ok\":false,\"error\":\"Operation already in progress\"}");
        return;
    }

    std::string category = getQueryParam(query, "category");
    std::string folder = getQueryParam(query, "folder");
    bool backup = getQueryParam(query, "backup", "0") == "1";

    std::string err;
    bool ok = save_mgr_.deletePack(category, folder, backup, &err);
    save_mgr_.refreshSpaceAndStructure();
    state_.endBusy();

    if (!ok) {
        sendJson(fd, 400, "Bad Request",
                 "{\"ok\":false,\"error\":" + json::quote(err) + "}");
        return;
    }
    sendJson(fd, 200, "OK", "{\"ok\":true}");
}

void HttpServer::handlePostUpload(int fd, const std::string& query, int64_t content_length,
                                  const std::string& initial_body, bool expect_continue) {
#ifdef __SWITCH__
    if (content_length <= 0) {
        sendJson(fd, 400, "Bad Request",
                 "{\"ok\":false,\"error\":\"Missing or zero Content-Length\"}");
        return;
    }
    if (!state_.tryBeginBusy()) {
        sendJson(fd, 409, "Conflict",
                 "{\"ok\":false,\"error\":\"Another operation is currently in progress\"}");
        return;
    }

    SaveInfoSnapshot s = save_mgr_.getSnapshot();
    if (!s.mounted || !s.structure_valid) {
        state_.endBusy();
        sendJson(fd, 400, "Bad Request",
                 "{\"ok\":false,\"error\":\"Minecraft save is not mounted or structure invalid\"}");
        return;
    }

    if (expect_continue) {
        const char* cont = "HTTP/1.1 100 Continue\r\n\r\n";
        sendAll(fd, cont, std::strlen(cont));
    }

    std::string filename = getQueryParam(query, "filename", "addon.mcaddon");
    bool overwrite = getQueryParam(query, "overwrite", "1") != "0";
    bool dev_mode = getQueryParam(query, "target", "standard") == "development";
    bool backup = getQueryParam(query, "backup", "0") == "1";

    uint32_t job_id = state_.beginJob(filename, JobPhase::Uploading);
    state_.log("info", "Receiving " + filename + " (" +
                       std::to_string(content_length / 1024) + " KB)...");

    std::string tmp_path = std::string(kTmpDir) + "/upload_" + std::to_string(job_id) + ".bin";
    FILE* out = std::fopen(tmp_path.c_str(), "wb");
    if (!out) {
        state_.finishJobError("Failed to create temp file on SD card");
        state_.endBusy();
        sendJson(fd, 500, "Internal Server Error",
                 "{\"ok\":false,\"error\":\"Failed to create temp file on SD card\"}");
        return;
    }
    std::setvbuf(out, nullptr, _IOFBF, 256 * 1024);

    int64_t received = 0;
    bool write_ok = true;

    if (!initial_body.empty()) {
        size_t to_write = std::min<size_t>(initial_body.size(), static_cast<size_t>(content_length));
        if (std::fwrite(initial_body.data(), 1, to_write, out) != to_write) {
            write_ok = false;
        } else {
            received += static_cast<int64_t>(to_write);
        }
    }

    std::vector<char> rx_buf(64 * 1024);
    while (write_ok && received < content_length && running_.load()) {
        int64_t rem = content_length - received;
        size_t want = static_cast<size_t>(std::min<int64_t>(rem, static_cast<int64_t>(rx_buf.size())));
        ssize_t n = recv(fd, rx_buf.data(), want, 0);
        if (n <= 0) {
            write_ok = false;
            break;
        }
        if (std::fwrite(rx_buf.data(), 1, static_cast<size_t>(n), out) != static_cast<size_t>(n)) {
            write_ok = false;
            break;
        }
        received += n;
        state_.updateJobProgress(0, 0, static_cast<uint64_t>(received),
                                 static_cast<uint64_t>(content_length), 0);
    }

    if (std::fclose(out) != 0) write_ok = false;

    if (!write_ok || received != content_length) {
        std::remove(tmp_path.c_str());
        state_.finishJobError("Upload interrupted or SD write failed");
        state_.log("err", "Upload failed for " + filename);
        state_.endBusy();
        sendJson(fd, 500, "Internal Server Error",
                 "{\"ok\":false,\"error\":\"Upload incomplete or SD write failed\"}");
        return;
    }

    // Queue asynchronous extraction on worker thread
    PendingJob job;
    job.archive_path = tmp_path;
    job.opts.overwrite_existing = overwrite;
    job.opts.use_dev_folders = dev_mode;
    job.opts.backup_replaced = backup;
    job.opts.original_filename = filename;
    job.opts.temp_dir = kTmpDir;

    mutexLock(&job_mutex_);
    pending_job_ = std::move(job);
    has_pending_job_ = true;
    condvarWakeOne(&job_cv_);
    mutexUnlock(&job_mutex_);

    sendJson(fd, 202, "Accepted",
             "{\"ok\":true,\"job_id\":" + std::to_string(job_id) + "}");
#else
    (void)fd;
    (void)query;
    (void)content_length;
    (void)initial_body;
    (void)expect_continue;
#endif
}
