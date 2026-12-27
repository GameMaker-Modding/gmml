#include "common/updater.h"

#include "common/http_client.h"
#include "common/registry.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>

namespace gmml {

namespace {

std::string strip_leading_v(std::string s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    if (!s.empty() && (s.front() == 'v' || s.front() == 'V')) {
        s.erase(s.begin());
    }
    return s;
}

std::string ascii_lower(std::string s) {
    for (char& c : s) {
        if (static_cast<unsigned char>(c) < 128) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return s;
}

bool ends_with_ci(const std::string& s, const std::string& suffix) {
    if (s.size() < suffix.size()) return false;
    return ascii_lower(s.substr(s.size() - suffix.size())) == ascii_lower(suffix);
}

} // namespace

bool parse_github_release_json(const std::string& raw_json,
                               const std::string& current_version,
                               LauncherUpdateInfo& out) {
    out = LauncherUpdateInfo{};
    out.current_version = strip_leading_v(current_version);

    nlohmann::json j;
    try {
        j = nlohmann::json::parse(raw_json);
    } catch (const std::exception& ex) {
        out.error = std::string("Invalid GitHub release JSON: ") + ex.what();
        return false;
    }

    if (!j.is_object()) {
        out.error = "Invalid GitHub release payload";
        return false;
    }

    out.release_tag  = j.value("tag_name", "");
    out.latest_version = strip_leading_v(out.release_tag);
    if (out.latest_version.empty()) {
        out.error = "Release metadata missing tag_name";
        return false;
    }

    out.release_name  = j.value("name", out.release_tag);
    out.release_url   = j.value("html_url", std::string(kGmmlReleasesUrl));
    out.published_at  = j.value("published_at", "");
    out.release_notes = j.value("body", "");

    // Prefer the portable Windows ZIP asset (gmml-*-win.zip), falling back to any .zip asset.
    if (j.contains("assets") && j["assets"].is_array()) {
        std::string fallback_url;
        uint64_t    fallback_size = 0;
        for (const auto& asset : j["assets"]) {
            if (!asset.is_object()) continue;
            const std::string name = asset.value("name", "");
            const std::string dl   = asset.value("browser_download_url", "");
            const uint64_t    sz   = asset.value("size", uint64_t{0});
            if (dl.empty()) continue;

            if (ends_with_ci(name, "-windows.zip") || ends_with_ci(name, "-win.zip")) {
                out.download_url        = dl;
                out.download_size_bytes = sz;
                break;
            }
            if (fallback_url.empty() && ends_with_ci(name, ".zip")) {
                fallback_url  = dl;
                fallback_size = sz;
            }
        }
        if (out.download_url.empty() && !fallback_url.empty()) {
            out.download_url        = std::move(fallback_url);
            out.download_size_bytes = fallback_size;
        }
    }

    out.ok               = true;
    out.has_release      = true;
    out.update_available = compare_semver(out.latest_version, out.current_version) > 0;
    return true;
}

LauncherUpdateInfo check_for_launcher_update(const std::string& current_version,
                                             const std::string& api_url,
                                             const std::atomic<bool>* cancel_flag) {
    LauncherUpdateInfo info;
    info.current_version = strip_leading_v(current_version);
    info.release_url     = kGmmlReleasesUrl;

    const std::string url = api_url.empty() ? std::string(kGmmlReleasesApiUrl) : api_url;
    auto http = http_get_bytes(
        url,
        2ULL * 1024 * 1024,
        nullptr,
        cancel_flag,
        "application/vnd.github+json",
        6000);

    if (!http.ok) {
        // GitHub returns 404 when no formal Release has been published yet.
        if (http.status_code == 404) {
            info.ok               = true;
            info.has_release      = false;
            info.update_available = false;
            info.latest_version   = info.current_version;
            return info;
        }
        if (http.status_code == 403 || http.status_code == 429) {
            info.error = "GitHub API rate limit reached; please try again later.";
            return info;
        }
        info.error = http.error;
        return info;
    }

    const std::string raw(reinterpret_cast<const char*>(http.body.data()), http.body.size());
    parse_github_release_json(raw, current_version, info);
    return info;
}

} // namespace gmml
