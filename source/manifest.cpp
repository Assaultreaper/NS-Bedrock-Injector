#include "manifest.hpp"
#include "json_util.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace {

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string trimSpaces(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string formatVersion(const json::Value* v) {
    if (!v) return "";
    if (v->isString()) return v->str_val;
    if (v->isArray()) {
        std::string out;
        for (size_t i = 0; i < v->arr_val.size(); ++i) {
            if (i > 0) out.push_back('.');
            if (v->arr_val[i].isNumber()) {
                out += std::to_string(static_cast<int64_t>(v->arr_val[i].num_val));
            } else if (v->arr_val[i].isString()) {
                out += v->arr_val[i].str_val;
            }
        }
        return out;
    }
    return "";
}

}  // namespace

const char* packTypeToCategory(PackType type, bool dev_mode) {
    switch (type) {
        case PackType::ResourcePack:
            return dev_mode ? "development_resource_packs" : "resource_packs";
        case PackType::BehaviorPack:
            return dev_mode ? "development_behavior_packs" : "behavior_packs";
        case PackType::SkinPack:
            return dev_mode ? "development_skin_packs" : "skin_packs";
        case PackType::WorldTemplate:
            return "world_templates";
        default:
            return "";
    }
}

const char* packTypeToLabel(PackType type) {
    switch (type) {
        case PackType::ResourcePack: return "Resource Pack";
        case PackType::BehaviorPack: return "Behavior Pack";
        case PackType::SkinPack: return "Skin Pack";
        case PackType::WorldTemplate: return "World Template";
        default: return "Unknown";
    }
}

PackType categoryToPackType(const std::string& category) {
    if (category == "resource_packs" || category == "development_resource_packs")
        return PackType::ResourcePack;
    if (category == "behavior_packs" || category == "development_behavior_packs")
        return PackType::BehaviorPack;
    if (category == "skin_packs" || category == "development_skin_packs")
        return PackType::SkinPack;
    if (category == "world_templates")
        return PackType::WorldTemplate;
    return PackType::Unknown;
}

std::string stripMinecraftFormatCodes(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        // UTF-8 '§' is 0xC2 0xA7
        if (c == 0xC2 && i + 1 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0xA7) {
            i += 2;
            if (i < s.size()) ++i;  // skip format specifier char
            continue;
        }
        out.push_back(s[i++]);
    }
    return out;
}

std::string sanitizeFolderName(const std::string& raw, const std::string& fallback_uuid) {
    std::string cleaned = stripMinecraftFormatCodes(raw);
    std::string out;
    out.reserve(cleaned.size());

    for (unsigned char c : cleaned) {
        if (c < 0x20 || c == 0x7F) {
            continue;
        }
        if (c == '<' || c == '>' || c == ':' || c == '"' || c == '/' ||
            c == '\\' || c == '|' || c == '?' || c == '*') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }

    // Trim leading/trailing spaces and dots (unsafe on FAT/Horizon)
    while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();

    // Limit length safely (preserving UTF-8 char boundaries)
    if (out.size() > 72) {
        size_t cut = 72;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
        out.resize(cut);
        while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    }

    if (out.empty() || out == "." || out == "..") {
        std::string fb = fallback_uuid;
        if (fb.size() > 16) fb.resize(16);
        if (fb.empty()) fb = "unnamed";
        out = "pack_" + fb;
    }
    return out;
}

std::string normalizeArchivePath(const std::string& raw_path) {
    if (raw_path.empty()) return "";

    std::string p = raw_path;
    for (char& c : p) {
        if (c == '\\') c = '/';
    }

    // Strip leading "./"
    while (p.size() >= 2 && p[0] == '.' && p[1] == '/') {
        p.erase(0, 2);
    }

    // Reject absolute paths or drive letters
    if (p.empty() || p[0] == '/' || p.find(':') != std::string::npos) {
        return "";
    }

    // Split and validate segments
    std::string result;
    size_t i = 0;
    while (i < p.size()) {
        size_t next = p.find('/', i);
        std::string seg = (next == std::string::npos) ? p.substr(i) : p.substr(i, next - i);
        i = (next == std::string::npos) ? p.size() : next + 1;

        if (seg.empty() || seg == ".") continue;
        if (seg == "..") return "";  // Zip Slip blocked!
        if (seg == "__MACOSX") return "";
        if (seg.size() >= 2 && seg[0] == '.' && seg[1] == '_') return "";
        if (seg == ".DS_Store" || seg == "Thumbs.db") return "";

        // Filter invalid characters in path segment
        for (unsigned char c : seg) {
            if (c < 0x20 || c == 0x7F || c == '<' || c == '>' || c == ':' ||
                c == '"' || c == '|' || c == '?' || c == '*') {
                return "";
            }
        }

        if (!result.empty()) result.push_back('/');
        result += seg;
    }

    if (result.size() > 512) return "";
    return result;
}

PackManifest parseManifestJson(const std::string& content) {
    PackManifest m;
    json::Value root;
    std::string parse_err;
    if (!json::parse(content, root, &parse_err) || !root.isObject()) {
        m.error = parse_err.empty() ? "manifest.json is not a JSON object" : parse_err;
        return m;
    }

    const json::Value* header = root.get("header");
    if (!header || !header->isObject()) {
        m.error = "Missing 'header' object in manifest.json";
        return m;
    }

    m.name = trimSpaces(header->getString("name"));
    m.description = trimSpaces(header->getString("description"));
    m.uuid = toLowerAscii(trimSpaces(header->getString("uuid")));
    m.version = formatVersion(header->get("version"));

    const json::Value* modules = root.get("modules");
    bool has_behavior = false;
    bool has_resource = false;
    bool has_skin = false;
    bool has_template = false;

    if (modules && modules->isArray()) {
        for (const auto& mod : modules->arr_val) {
            if (!mod.isObject()) continue;
            std::string t = toLowerAscii(trimSpaces(mod.getString("type")));
            if (t.empty()) continue;
            m.module_types.push_back(t);
            if (t == "data" || t == "script" || t == "javascript" || t == "client_data") {
                has_behavior = true;
            } else if (t == "resources") {
                has_resource = true;
            } else if (t == "skin_pack") {
                has_skin = true;
            } else if (t == "world_template") {
                has_template = true;
            }
        }
    }

    if (has_behavior) {
        m.type = PackType::BehaviorPack;
    } else if (has_resource) {
        m.type = PackType::ResourcePack;
    } else if (has_skin) {
        m.type = PackType::SkinPack;
    } else if (has_template) {
        m.type = PackType::WorldTemplate;
    } else {
        m.type = PackType::Unknown;
    }

    if (m.uuid.empty()) {
        m.error = "Missing header.uuid in manifest.json";
        return m;
    }
    if (m.type == PackType::Unknown) {
        m.error = "Unsupported or missing modules[].type in manifest.json";
        return m;
    }

    m.valid = true;
    return m;
}

void applyLangLocalization(PackManifest& manifest, const std::string& lang_content) {
    if (lang_content.empty()) return;

    size_t start = 0;
    if (lang_content.size() >= 3 &&
        static_cast<unsigned char>(lang_content[0]) == 0xEF &&
        static_cast<unsigned char>(lang_content[1]) == 0xBB &&
        static_cast<unsigned char>(lang_content[2]) == 0xBF) {
        start = 3;
    }

    std::istringstream iss(lang_content.substr(start));
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // Strip inline Bedrock ## comments
        size_t comment = line.find("##");
        if (comment != std::string::npos) line.resize(comment);
        std::string trimmed = trimSpaces(line);
        if (trimmed.empty() || trimmed[0] == '#') continue;

        size_t eq = trimmed.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trimSpaces(trimmed.substr(0, eq));
        std::string v = trimSpaces(trimmed.substr(eq + 1));
        if (k.empty() || v.empty()) continue;

        if (manifest.name == k) {
            manifest.name = v;
        }
        if (manifest.description == k) {
            manifest.description = v;
        }
    }
}

std::string utf8ToCp866(const std::string& utf8) {
    std::string out;
    out.reserve(utf8.size());

    size_t i = 0;
    while (i < utf8.size()) {
        unsigned char c = static_cast<unsigned char>(utf8[i]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
            ++i;
            continue;
        }

        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
            cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(utf8[i + 1]) & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
            cp = ((c & 0x0F) << 12) |
                 ((static_cast<unsigned char>(utf8[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(utf8[i + 2]) & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
            cp = ((c & 0x07) << 18) |
                 ((static_cast<unsigned char>(utf8[i + 1]) & 0x3F) << 12) |
                 ((static_cast<unsigned char>(utf8[i + 2]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(utf8[i + 3]) & 0x3F);
            i += 4;
        } else {
            ++i;
            out.push_back('?');
            continue;
        }

        if (cp >= 0x0410 && cp <= 0x042F) {
            out.push_back(static_cast<char>(0x80 + (cp - 0x0410)));
        } else if (cp >= 0x0430 && cp <= 0x043F) {
            out.push_back(static_cast<char>(0xA0 + (cp - 0x0430)));
        } else if (cp >= 0x0440 && cp <= 0x044F) {
            out.push_back(static_cast<char>(0xE0 + (cp - 0x0440)));
        } else if (cp == 0x0401) {
            out.push_back(static_cast<char>(0xF0));  // Ё
        } else if (cp == 0x0451) {
            out.push_back(static_cast<char>(0xF1));  // ё
        } else if (cp == 0x2500) {
            out.push_back(static_cast<char>(0xC4));  // ─
        } else if (cp == 0x2550) {
            out.push_back(static_cast<char>(0xCD));  // ═
        } else if (cp == 0x2502) {
            out.push_back(static_cast<char>(0xB3));  // │
        } else if (cp == 0x250C) {
            out.push_back(static_cast<char>(0xDA));  // ┌
        } else if (cp == 0x2510) {
            out.push_back(static_cast<char>(0xBF));  // ┐
        } else if (cp == 0x2514) {
            out.push_back(static_cast<char>(0xC0));  // └
        } else if (cp == 0x2518) {
            out.push_back(static_cast<char>(0xD9));  // ┘
        } else if (cp == 0x251C) {
            out.push_back(static_cast<char>(0xC3));  // ├
        } else if (cp == 0x2524) {
            out.push_back(static_cast<char>(0xB4));  // ┤
        } else if (cp == 0x2588) {
            out.push_back(static_cast<char>(0xDB));  // █
        } else if (cp == 0x2591) {
            out.push_back(static_cast<char>(0xB0));  // ░
        } else if (cp == 0x2592) {
            out.push_back(static_cast<char>(0xB1));  // ▒
        } else if (cp == 0x2013 || cp == 0x2014) {
            out.push_back('-');
        } else if (cp == 0x00AB || cp == 0x00BB) {
            out.push_back('"');
        } else {
            out.push_back('?');
        }
    }
    return out;
}
