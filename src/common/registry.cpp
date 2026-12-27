#include "common/registry.h"

#include "common/log.h"

#include <nlohmann/json.hpp>

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <fstream>

namespace gmml {

namespace {

struct SemVer {
    int         major = 0;
    int         minor = 0;
    int         patch = 0;
    std::string prerelease;
};

SemVer parse_semver(const std::string& raw) {
    SemVer sv;
    size_t i = 0;
    while (i < raw.size() && (raw[i] == ' ' || raw[i] == 'v' || raw[i] == 'V')) ++i;

    auto read_num = [&]() -> int {
        int val = 0;
        while (i < raw.size() && std::isdigit(static_cast<unsigned char>(raw[i]))) {
            val = val * 10 + (raw[i] - '0');
            ++i;
        }
        return val;
    };

    sv.major = read_num();
    if (i < raw.size() && raw[i] == '.') { ++i; sv.minor = read_num(); }
    if (i < raw.size() && raw[i] == '.') { ++i; sv.patch = read_num(); }
    if (i < raw.size() && raw[i] == '-') {
        ++i;
        const size_t plus = raw.find('+', i);
        sv.prerelease = (plus == std::string::npos) ? raw.substr(i) : raw.substr(i, plus - i);
    }
    return sv;
}

std::string ascii_lower(std::string s) {
    for (char& c : s) {
        if (static_cast<unsigned char>(c) < 128) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return s;
}

void strip_utf8_bom(std::string& s) {
    if (s.size() >= 3 &&
        static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF) {
        s.erase(0, 3);
    }
}

struct TempFileGuard {
    std::filesystem::path path;
    ~TempFileGuard() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    }
};

} // namespace

int compare_semver(const std::string& a, const std::string& b) {
    const SemVer va = parse_semver(a);
    const SemVer vb = parse_semver(b);
    if (va.major != vb.major) return (va.major < vb.major) ? -1 : 1;
    if (va.minor != vb.minor) return (va.minor < vb.minor) ? -1 : 1;
    if (va.patch != vb.patch) return (va.patch < vb.patch) ? -1 : 1;

    // Release > prerelease (e.g. 0.2.0 > 0.2.0-beta.1)
    if (va.prerelease.empty() && !vb.prerelease.empty()) return 1;
    if (!va.prerelease.empty() && vb.prerelease.empty()) return -1;
    if (va.prerelease != vb.prerelease) return (va.prerelease < vb.prerelease) ? -1 : 1;
    return 0;
}

bool parse_registry_index_json(const std::string& raw_json,
                               const std::string& source_url,
                               RegistryIndex& out_index,
                               std::string& out_error) {
    std::string cleaned = raw_json;
    strip_utf8_bom(cleaned);

    nlohmann::json j;
    try {
        j = nlohmann::json::parse(cleaned);
    } catch (const std::exception& ex) {
        out_error = std::string("Invalid registry JSON: ") + ex.what();
        return false;
    }

    if (!j.is_object() || !j.contains("mods") || !j["mods"].is_array()) {
        out_error = "Invalid registry index: missing 'mods' array";
        return false;
    }

    RegistryIndex idx;
    idx.schema_version = j.value("schema_version", 1);
    idx.generated_at   = j.value("generated_at", "");
    idx.source_url     = source_url;

    for (const auto& item : j["mods"]) {
        if (!item.is_object()) continue;
        RegistryModEntry m;
        m.id           = item.value("id", "");
        m.download_url = item.value("download_url", "");
        if (!is_safe_mod_id(m.id) || m.download_url.empty()) continue;

        m.name             = item.value("name", m.id);
        m.version          = item.value("version", "0.1.0");
        m.author           = item.value("author", "");
        m.description      = item.value("description", "");
        m.repo             = item.value("repo", "");
        m.homepage         = item.value("homepage", m.repo.empty() ? "" : ("https://github.com/" + m.repo));
        m.release_url      = item.value("release_url", "");
        m.sha256           = ascii_lower(item.value("sha256", ""));
        m.size_bytes       = item.value("size_bytes", uint64_t{0});
        m.published_at     = item.value("published_at", "");
        m.min_gmml_version = item.value("min_gmml_version", "");

        if (item.contains("tags") && item["tags"].is_array()) {
            for (const auto& t : item["tags"]) {
                if (t.is_string()) {
                    const std::string ts = t.get<std::string>();
                    if (!ts.empty()) m.tags.push_back(ts);
                }
            }
        }
        idx.mods.push_back(std::move(m));
    }

    std::sort(idx.mods.begin(), idx.mods.end(), [](const RegistryModEntry& a, const RegistryModEntry& b) {
        return ascii_lower(a.name) < ascii_lower(b.name);
    });

    out_index = std::move(idx);
    return true;
}

RegistryFetchResult fetch_registry_index(const std::string& registry_url,
                                         const std::string& mirror_prefix,
                                         const std::filesystem::path& cache_path) {
    RegistryFetchResult res;
    const std::string effective_url = apply_download_mirror(
        registry_url.empty() ? std::string(kDefaultRegistryUrl) : registry_url,
        mirror_prefix);

    auto http = http_get_bytes(effective_url, 8ULL * 1024 * 1024);
    if (!http.ok) {
        res.error = http.error;
        return res;
    }

    std::string raw(reinterpret_cast<const char*>(http.body.data()), http.body.size());
    if (!parse_registry_index_json(raw, effective_url, res.index, res.error)) {
        return res;
    }

    if (!cache_path.empty()) {
        std::error_code ec;
        if (!cache_path.parent_path().empty()) {
            std::filesystem::create_directories(cache_path.parent_path(), ec);
        }
        std::ofstream fout(cache_path, std::ios::binary | std::ios::trunc);
        if (fout) {
            fout.write(raw.data(), static_cast<std::streamsize>(raw.size()));
        }
    }

    res.ok = true;
    return res;
}

RegistryFetchResult load_cached_registry_index(const std::filesystem::path& cache_path) {
    RegistryFetchResult res;
    std::error_code ec;
    if (cache_path.empty() || !std::filesystem::is_regular_file(cache_path, ec) || ec) {
        res.error = "No cached registry index found";
        return res;
    }
    std::ifstream fin(cache_path, std::ios::binary);
    if (!fin) {
        res.error = "Failed to open cached registry index";
        return res;
    }
    std::string raw((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
    res.ok = parse_registry_index_json(raw, "cache", res.index, res.error);
    return res;
}

ModInstallResult install_registry_mod(const RegistryModEntry& entry,
                                      const std::wstring& mods_dir,
                                      const std::string& mirror_prefix,
                                      HttpProgressCallback on_progress,
                                      const std::atomic<bool>* cancel_flag) {
    ModInstallResult res;
    if (!is_safe_mod_id(entry.id)) {
        res.error = "Invalid registry mod id: " + entry.id;
        return res;
    }
    if (entry.download_url.empty()) {
        res.error = "Registry entry has no download URL";
        return res;
    }

    std::error_code ec;
    std::filesystem::create_directories(mods_dir, ec);
    TempFileGuard tmp;
    tmp.path = std::filesystem::path(mods_dir) /
               (L".gmml_dl_" + utf8_to_wide(entry.id) + L"_" + std::to_wstring(GetTickCount64()) + L".gmmod");

    const std::string dl_url = apply_download_mirror(entry.download_url, mirror_prefix);
    auto dl = http_download_file(dl_url, tmp.path, 128ULL * 1024 * 1024, std::move(on_progress), cancel_flag);
    if (!dl.ok) {
        res.error = dl.error;
        return res;
    }

    if (!entry.sha256.empty()) {
        std::string hash_err;
        const std::string actual = sha256_file_hex(tmp.path, &hash_err);
        if (actual.empty()) {
            res.error = hash_err.empty() ? "Failed to compute SHA-256 of downloaded package" : hash_err;
            return res;
        }
        if (actual != ascii_lower(entry.sha256)) {
            res.error = "SHA-256 verification failed (expected " + entry.sha256.substr(0, 12) +
                        "..., got " + actual.substr(0, 12) + "...)";
            return res;
        }
    }

    return install_mod_package(tmp.path.wstring(), mods_dir);
}

} // namespace gmml
