#include "common/log.h"
#include "common/mod_package.h"
#include "common/pe_utils.h"
#include "common/process_launcher.h"
#include "common/registry.h"

#include <nlohmann/json.hpp>

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace {

#ifndef GMML_VERSION
#define GMML_VERSION "0.1.0"
#endif

constexpr const char* kCliVersion  = GMML_VERSION;
constexpr int         kDtsResId    = 201;

struct GlobalConfig {
    std::wstring bin_dir;
    std::wstring mods_dir;
    std::wstring data_dir;
    std::wstring registry_cache_path;
    std::string  registry_url = gmml::kDefaultRegistryUrl;
    std::string  download_mirror;
};

struct ResolvedProject {
    fs::path    repo_dir;
    fs::path    mod_dir;
    fs::path    presets_dir;
    std::string mod_id;
    std::string mod_name;
    std::string version;
};

void print_usage() {
    std::printf(
        "GMML CLI v%s - GameMaker Mod Loader developer tool\n\n"
        "Usage:\n"
        "  gmml <command> [arguments] [options]\n\n"
        "Commands:\n"
        "  new <id> [dir]         Create a new mod project using the standard layout\n"
        "                           --name <name>       Display name (default: <id>)\n"
        "                           --author <author>   Author name\n"
        "  deploy [path]          Copy mod/ cleanly into <gmml>/mods/<id>/\n"
        "                           --presets           Also copy presets/* into data/<id>/ (no overwrite)\n"
        "                           --force-presets     Overwrite existing files when copying presets\n"
        "  pack [path]            Package mod/ into a .gmmod archive\n"
        "                           -o, --out <file>    Output archive path (default: <repo>/dist/<id>-<ver>.gmmod)\n"
        "  install <file|id>      Install or upgrade a local .gmmod/.zip OR a Marketplace mod by ID\n"
        "  remove <id>            Remove an installed mod from <gmml>/mods/\n"
        "                           --purge-data        Also delete user data in data/<id>/\n"
        "  search [keyword]       Search available mods in the GMML Marketplace registry\n"
        "  update [id]            Update installed mods from the GMML Marketplace registry\n"
        "  update-types [path]    Sync embedded gmml.d.ts into <repo>/types/gmml.d.ts\n"
        "  list                   List mods installed in <gmml>/mods/\n"
        "  run <game.exe>         Launch a GameMaker executable with GMML injected\n"
        "                           --mods <id1,id2>    Comma-separated mod IDs to enable (default: all)\n"
        "                           --no-mods           Launch with GMML attached and no mods\n"
        "                           -- <args...>        Forward remaining arguments to the game\n\n"
        "Global Options:\n"
        "  --mods-dir <dir>       Override target GMML mods directory\n"
        "  --data-dir <dir>       Override target GMML data directory\n"
        "  --registry <url>       Override Marketplace registry index.json URL\n"
        "  --mirror <prefix>      Optional GitHub download mirror prefix\n"
        "  -h, --help             Show this help message\n"
        "  -v, --version          Show CLI version\n",
        kCliVersion);
}

std::string format_bytes(uint64_t bytes) {
    char buf[64];
    if (bytes >= 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

std::string load_embedded_dts() {
    HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(kDtsResId), MAKEINTRESOURCEW(10)); // RT_RCDATA
    if (!res) return {};
    HGLOBAL loaded = LoadResource(mod, res);
    if (!loaded) return {};
    const DWORD size = SizeofResource(mod, res);
    const void* ptr  = LockResource(loaded);
    if (!ptr || size == 0) return {};
    return std::string(static_cast<const char*>(ptr), size);
}

bool write_text_file(const fs::path& path, std::string_view content, std::string& err) {
    std::error_code ec;
    if (!path.parent_path().empty()) {
        fs::create_directories(path.parent_path(), ec);
        if (ec) {
            err = "Failed to create directory: " + gmml::wide_to_utf8(path.parent_path().wstring());
            return false;
        }
    }
    std::ofstream fout(path, std::ios::binary | std::ios::trunc);
    if (!fout) {
        err = "Failed to open file for writing: " + gmml::wide_to_utf8(path.wstring());
        return false;
    }
    if (!content.empty()) {
        fout.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
    if (!fout) {
        err = "Failed writing file: " + gmml::wide_to_utf8(path.wstring());
        return false;
    }
    return true;
}

void strip_utf8_bom(std::string& s) {
    if (s.size() >= 3 &&
        static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF) {
        s.erase(0, 3);
    }
}

GlobalConfig resolve_global_config(const std::wstring& mods_override,
                                   const std::wstring& data_override,
                                   const std::string& registry_override,
                                   const std::string& mirror_override) {
    GlobalConfig cfg;
    cfg.bin_dir = gmml::get_module_directory(nullptr);
    const fs::path bin(cfg.bin_dir);
    cfg.mods_dir            = (bin / L"mods").wstring();
    cfg.registry_cache_path = (bin / L"registry_cache.json").wstring();

    // Respect gmml_launcher.json settings if configured next to gmml.exe.
    const fs::path launcher_cfg = bin / L"gmml_launcher.json";
    std::error_code ec;
    if (fs::is_regular_file(launcher_cfg, ec) && !ec) {
        try {
            std::ifstream fin(launcher_cfg);
            auto j = nlohmann::json::parse(fin);
            if (j.contains("mods_dir") && j["mods_dir"].is_string()) {
                std::wstring cand = gmml::utf8_to_wide(j["mods_dir"].get<std::string>());
                if (!cand.empty() && fs::exists(cand, ec) && !ec) {
                    cfg.mods_dir = cand;
                }
            }
            if (j.contains("registry_url") && j["registry_url"].is_string()) {
                const std::string r = j["registry_url"].get<std::string>();
                if (!r.empty()) cfg.registry_url = r;
            }
            if (j.contains("download_mirror") && j["download_mirror"].is_string()) {
                cfg.download_mirror = j["download_mirror"].get<std::string>();
            }
        } catch (...) {
        }
    }

    if (!mods_override.empty()) {
        cfg.mods_dir = fs::absolute(fs::path(mods_override), ec).wstring();
    }
    cfg.data_dir = (fs::path(cfg.mods_dir).parent_path() / L"data").wstring();
    if (!data_override.empty()) {
        cfg.data_dir = fs::absolute(fs::path(data_override), ec).wstring();
    }
    if (!registry_override.empty()) {
        cfg.registry_url = registry_override;
        // Avoid overwriting the default Launcher registry cache on one-off --registry queries.
        cfg.registry_cache_path.clear();
    }
    if (!mirror_override.empty()) {
        cfg.download_mirror = mirror_override;
    }
    return cfg;
}

bool resolve_project(const fs::path& input_path, ResolvedProject& out, std::string& err) {
    std::error_code ec;
    fs::path abs = fs::absolute(input_path, ec);
    if (ec || !fs::exists(abs, ec)) {
        err = "Path does not exist: " + gmml::wide_to_utf8(input_path.wstring());
        return false;
    }

    if (fs::is_regular_file(abs, ec) && abs.filename() == L"manifest.json") {
        abs = abs.parent_path();
    }

    if (fs::is_regular_file(abs / L"mod" / L"manifest.json", ec)) {
        out.repo_dir    = abs;
        out.mod_dir     = abs / L"mod";
        out.presets_dir = abs / L"presets";
    } else if (fs::is_regular_file(abs / L"manifest.json", ec)) {
        out.mod_dir = abs;
        // If directly inside `<repo>/mod`, treat parent as repo_dir when convenient.
        if (abs.filename() == L"mod" && fs::exists(abs.parent_path() / L"jsconfig.json", ec)) {
            out.repo_dir    = abs.parent_path();
            out.presets_dir = out.repo_dir / L"presets";
        } else {
            out.repo_dir    = abs;
            out.presets_dir = abs / L"presets";
        }
    } else {
        err = "No manifest.json found in '" + gmml::wide_to_utf8(abs.wstring()) + "' or its 'mod/' subdirectory";
        return false;
    }

    std::ifstream fin(out.mod_dir / L"manifest.json", std::ios::binary);
    if (!fin) {
        err = "Failed to read manifest.json";
        return false;
    }
    std::string raw((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
    strip_utf8_bom(raw);

    try {
        auto j = nlohmann::json::parse(raw);
        if (!j.is_object()) {
            err = "manifest.json root must be a JSON object";
            return false;
        }
        out.mod_id   = j.value("id", gmml::wide_to_utf8(out.mod_dir.filename().wstring()));
        out.mod_name = j.value("name", out.mod_id);
        out.version  = j.value("version", "0.1.0");
    } catch (const std::exception& ex) {
        err = std::string("Invalid manifest.json: ") + ex.what();
        return false;
    }

    if (!gmml::is_safe_mod_id(out.mod_id)) {
        err = "Invalid mod id in manifest.json: " + out.mod_id;
        return false;
    }
    return true;
}

std::string sanitize_version_for_filename(const std::string& ver) {
    std::string out;
    out.reserve(ver.size());
    for (char c : ver) {
        const unsigned char u = static_cast<unsigned char>(c);
        out.push_back((std::isalnum(u) || c == '.' || c == '_' || c == '-') ? c : '_');
    }
    return out;
}

std::string make_default_display_name(const std::string& id) {
    std::string out;
    bool cap = true;
    for (char c : id) {
        if (c == '_' || c == '-') {
            out.push_back(' ');
            cap = true;
        } else if (cap) {
            out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
            cap = false;
        } else {
            out.push_back(c);
        }
    }
    return out.empty() ? id : out;
}

int cmd_new(const std::vector<std::wstring>& args) {
    std::string mod_id;
    std::wstring target_dir_arg;
    std::string mod_name;
    std::string author;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if ((a == L"--name" || a == L"-n") && i + 1 < args.size()) {
            mod_name = gmml::wide_to_utf8(args[++i]);
        } else if ((a == L"--author" || a == L"-a") && i + 1 < args.size()) {
            author = gmml::wide_to_utf8(args[++i]);
        } else if (!a.empty() && a[0] == L'-') {
            std::fprintf(stderr, "Error: unknown option '%s' for 'new'\n", gmml::wide_to_utf8(a).c_str());
            return 1;
        } else if (mod_id.empty()) {
            mod_id = gmml::wide_to_utf8(a);
        } else if (target_dir_arg.empty()) {
            target_dir_arg = a;
        } else {
            std::fprintf(stderr, "Error: unexpected argument '%s'\n", gmml::wide_to_utf8(a).c_str());
            return 1;
        }
    }

    if (mod_id.empty()) {
        std::fprintf(stderr, "Usage: gmml new <mod_id> [dir] [--name <name>] [--author <author>]\n");
        return 1;
    }
    if (!gmml::is_safe_mod_id(mod_id)) {
        std::fprintf(stderr, "Error: invalid mod id '%s' (use 1-64 chars of A-Z, a-z, 0-9, _, -)\n", mod_id.c_str());
        return 1;
    }
    if (mod_name.empty()) {
        mod_name = make_default_display_name(mod_id);
    }

    std::error_code ec;
    const fs::path repo_dir = fs::absolute(
        target_dir_arg.empty() ? fs::path(gmml::utf8_to_wide(mod_id)) : fs::path(target_dir_arg), ec);
    if (fs::exists(repo_dir, ec) && !fs::is_empty(repo_dir, ec)) {
        std::fprintf(stderr, "Error: target directory already exists and is not empty: %s\n",
                     gmml::wide_to_utf8(repo_dir.wstring()).c_str());
        return 1;
    }

    const std::string dts = load_embedded_dts();
    if (dts.empty()) {
        std::fprintf(stderr, "Warning: embedded gmml.d.ts resource not found\n");
    }

    nlohmann::json manifest = {
        {"id", mod_id},
        {"name", mod_name},
        {"version", "0.1.0"},
        {"author", author.empty() ? "YourName" : author},
        {"description", "A GMML mod for GameMaker games."},
        {"entry", "main.js"},
    };

    const std::string main_js =
        "// " + mod_name + " (" + mod_id + ") — GMML ES Module Mod\n\n"
        "const font = gm.font_add(\"Microsoft YaHei UI\", 14);\n"
        "let currentRoom = \"\";\n\n"
        "function updateRoomName(roomId) {\n"
        "    currentRoom = (typeof roomId === \"number\" && roomId >= 0)\n"
        "        ? (gml.room_get_name(roomId) || `room_${roomId}`)\n"
        "        : \"\";\n"
        "}\n\n"
        "updateRoomName(gm.variable_builtin_get(\"room\"));\n\n"
        "gm.hook_room_start((roomId) => {\n"
        "    updateRoomName(roomId);\n"
        "});\n\n"
        "gm.hook_draw_gui(() => {\n"
        "    gm.draw_set_font(font);\n"
        "    gml.draw_set_halign(fa_left);\n"
        "    gml.draw_set_valign(fa_top);\n"
        "    gml.draw_set_alpha(0.75);\n"
        "    gml.draw_set_color(c_black);\n"
        "    gml.draw_rectangle(8, 8, 240, 32, false);\n"
        "    gml.draw_set_alpha(1.0);\n"
        "    gml.draw_set_color(c_white);\n"
        "    gm.draw_text(14, 12, `" + mod_name + " | ${currentRoom}`);\n"
        "});\n\n"
        "console.log(\"[" + mod_id + "] Loaded on\", gm.runtime_kind(), gm.exe_name());\n";

    const std::string jsconfig =
        "{\n"
        "  \"compilerOptions\": {\n"
        "    \"target\": \"ES2022\",\n"
        "    \"module\": \"ESNext\",\n"
        "    \"checkJs\": false\n"
        "  },\n"
        "  \"include\": [\n"
        "    \"mod/**/*.js\",\n"
        "    \"types/**/*.d.ts\"\n"
        "  ]\n"
        "}\n";

    const std::string gitignore =
        "analysis/\n"
        "dist/\n"
        "*.gmmod\n"
        "*.log\n";

    const std::string readme =
        "# " + mod_name + "\n\n"
        "A GameMaker mod powered by **GMML (GameMaker Mod Loader)**.\n\n"
        "## Development\n\n"
        "```powershell\n"
        "# Deploy mod/ into GMML's mods/ folder\n"
        "gmml deploy\n\n"
        "# Package mod/ into dist/" + mod_id + "-0.1.0.gmmod\n"
        "gmml pack\n\n"
        "# Refresh types/gmml.d.ts after upgrading GMML\n"
        "gmml update-types\n"
        "```\n";

    std::string err;
    if (!write_text_file(repo_dir / L"mod" / L"manifest.json", manifest.dump(2) + "\n", err) ||
        !write_text_file(repo_dir / L"mod" / L"main.js", main_js, err) ||
        !write_text_file(repo_dir / L"jsconfig.json", jsconfig, err) ||
        !write_text_file(repo_dir / L".gitignore", gitignore, err) ||
        !write_text_file(repo_dir / L"README.md", readme, err) ||
        (!dts.empty() && !write_text_file(repo_dir / L"types" / L"gmml.d.ts", dts, err))) {
        std::fprintf(stderr, "Error: %s\n", err.c_str());
        return 1;
    }

    std::printf("Created GMML mod project '%s' at %s\n",
                mod_id.c_str(), gmml::wide_to_utf8(repo_dir.wstring()).c_str());
    std::printf("\nNext steps:\n");
    std::printf("  cd \"%s\"\n", gmml::wide_to_utf8(repo_dir.wstring()).c_str());
    std::printf("  gmml deploy\n");
    std::printf("  gmml pack\n");
    return 0;
}

int cmd_deploy(const GlobalConfig& cfg, const std::vector<std::wstring>& args) {
    fs::path input_path = L".";
    bool copy_presets   = false;
    bool force_presets  = false;
    bool has_path       = false;

    for (const auto& a : args) {
        if (a == L"--presets") {
            copy_presets = true;
        } else if (a == L"--force-presets") {
            copy_presets  = true;
            force_presets = true;
        } else if (!a.empty() && a[0] == L'-') {
            std::fprintf(stderr, "Error: unknown option '%s' for 'deploy'\n", gmml::wide_to_utf8(a).c_str());
            return 1;
        } else if (!has_path) {
            input_path = a;
            has_path   = true;
        } else {
            std::fprintf(stderr, "Error: unexpected argument '%s'\n", gmml::wide_to_utf8(a).c_str());
            return 1;
        }
    }

    ResolvedProject proj;
    std::string err;
    if (!resolve_project(input_path, proj, err)) {
        std::fprintf(stderr, "Error: %s\n", err.c_str());
        return 1;
    }

    auto res = gmml::deploy_mod_directory(proj.mod_dir.wstring(), cfg.mods_dir);
    if (!res.ok) {
        std::fprintf(stderr, "Error: %s\n", res.error.c_str());
        return 1;
    }

    const fs::path dst = fs::path(cfg.mods_dir) / gmml::utf8_to_wide(res.mod_id);
    if (res.upgraded && !res.previous_version.empty() && res.previous_version != res.version) {
        std::printf("Deployed %s (%s -> %s, %zu files) -> %s\n",
                    res.mod_id.c_str(), res.previous_version.c_str(), res.version.c_str(),
                    res.files_installed, gmml::wide_to_utf8(dst.wstring()).c_str());
    } else {
        std::printf("Deployed %s v%s (%zu files) -> %s\n",
                    res.mod_id.c_str(), res.version.c_str(),
                    res.files_installed, gmml::wide_to_utf8(dst.wstring()).c_str());
    }

    if (copy_presets) {
        std::error_code ec;
        if (!fs::is_directory(proj.presets_dir, ec) || ec) {
            std::printf("No presets/ folder found at %s (skipped)\n",
                        gmml::wide_to_utf8(proj.presets_dir.wstring()).c_str());
        } else {
            const fs::path dst_data = fs::path(cfg.data_dir) / gmml::utf8_to_wide(res.mod_id);
            fs::create_directories(dst_data, ec);
            size_t copied_p = 0;
            size_t skipped_p = 0;
            for (const auto& entry : fs::recursive_directory_iterator(
                     proj.presets_dir, fs::directory_options::skip_permission_denied, ec)) {
                if (ec) break;
                if (!entry.is_regular_file(ec) || ec) continue;
                const auto rel = fs::relative(entry.path(), proj.presets_dir, ec);
                if (ec || rel.empty()) continue;
                const fs::path out_file = dst_data / rel;
                if (!force_presets && fs::exists(out_file, ec)) {
                    ++skipped_p;
                    continue;
                }
                fs::create_directories(out_file.parent_path(), ec);
                fs::copy_file(entry.path(), out_file, fs::copy_options::overwrite_existing, ec);
                if (!ec) ++copied_p;
            }
            std::printf("Presets: %zu copied, %zu preserved -> %s\n",
                        copied_p, skipped_p, gmml::wide_to_utf8(dst_data.wstring()).c_str());
        }
    }

    return 0;
}

int cmd_pack(const std::vector<std::wstring>& args) {
    fs::path input_path = L".";
    std::wstring out_arg;
    bool has_path = false;

    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if ((a == L"-o" || a == L"--out") && i + 1 < args.size()) {
            out_arg = args[++i];
        } else if (!a.empty() && a[0] == L'-') {
            std::fprintf(stderr, "Error: unknown option '%s' for 'pack'\n", gmml::wide_to_utf8(a).c_str());
            return 1;
        } else if (!has_path) {
            input_path = a;
            has_path   = true;
        } else {
            std::fprintf(stderr, "Error: unexpected argument '%s'\n", gmml::wide_to_utf8(a).c_str());
            return 1;
        }
    }

    ResolvedProject proj;
    std::string err;
    if (!resolve_project(input_path, proj, err)) {
        std::fprintf(stderr, "Error: %s\n", err.c_str());
        return 1;
    }

    fs::path out_path;
    if (!out_arg.empty()) {
        std::error_code ec;
        out_path = fs::absolute(fs::path(out_arg), ec);
    } else {
        std::string filename = proj.mod_id;
        if (!proj.version.empty()) {
            filename += "-" + sanitize_version_for_filename(proj.version);
        }
        filename += ".gmmod";
        out_path = proj.repo_dir / L"dist" / gmml::utf8_to_wide(filename);
    }

    auto res = gmml::pack_mod_directory(proj.mod_dir.wstring(), out_path.wstring());
    if (!res.ok) {
        std::fprintf(stderr, "Error: %s\n", res.error.c_str());
        return 1;
    }

    std::printf("Packed %s v%s (%zu files, %s) -> %s\n",
                res.mod_id.c_str(), res.version.c_str(), res.files_packed,
                format_bytes(res.archive_bytes).c_str(),
                gmml::wide_to_utf8(out_path.wstring()).c_str());
    return 0;
}

int cmd_install(const GlobalConfig& cfg, const std::vector<std::wstring>& args) {
    if (args.size() != 1) {
        std::fprintf(stderr, "Usage: gmml install <package.gmmod|.zip | mod_id>\n");
        return 1;
    }

    std::error_code ec;
    const fs::path raw_arg(args[0]);
    const bool is_local = fs::is_regular_file(raw_arg, ec) || gmml::is_mod_package_extension(args[0]);

    gmml::ModInstallResult res;
    if (is_local) {
        const fs::path pkg = fs::absolute(raw_arg, ec);
        res = gmml::install_mod_package(pkg.wstring(), cfg.mods_dir);
    } else {
        const std::string target_id = gmml::wide_to_utf8(args[0]);
        if (!gmml::is_safe_mod_id(target_id)) {
            std::fprintf(stderr, "Error: '%s' is neither an existing file nor a valid mod ID\n", target_id.c_str());
            return 1;
        }
        std::printf("Fetching marketplace registry...\n");
        auto fetched = gmml::fetch_registry_index(cfg.registry_url, cfg.download_mirror, cfg.registry_cache_path);
        if (!fetched.ok) {
            std::fprintf(stderr, "Error: failed to fetch registry: %s\n", fetched.error.c_str());
            return 1;
        }
        const gmml::RegistryModEntry* found = nullptr;
        for (const auto& m : fetched.index.mods) {
            if (m.id == target_id) {
                found = &m;
                break;
            }
        }
        if (!found) {
            std::fprintf(stderr, "Error: mod '%s' not found in marketplace registry (%zu mod(s) indexed)\n",
                         target_id.c_str(), fetched.index.mods.size());
            return 1;
        }
        std::printf("Downloading %s v%s (%s)...\n",
                    found->id.c_str(), found->version.c_str(), format_bytes(found->size_bytes).c_str());
        res = gmml::install_registry_mod(*found, cfg.mods_dir, cfg.download_mirror);
    }

    if (!res.ok) {
        std::fprintf(stderr, "Error: %s\n", res.error.c_str());
        return 1;
    }

    const fs::path dst = fs::path(cfg.mods_dir) / gmml::utf8_to_wide(res.mod_id);
    if (res.upgraded && !res.previous_version.empty() && res.previous_version != res.version) {
        std::printf("Upgraded %s (%s -> %s, %zu files) -> %s\n",
                    res.mod_id.c_str(), res.previous_version.c_str(), res.version.c_str(),
                    res.files_installed, gmml::wide_to_utf8(dst.wstring()).c_str());
    } else {
        std::printf("Installed %s v%s (%zu files) -> %s\n",
                    res.mod_id.c_str(), res.version.c_str(),
                    res.files_installed, gmml::wide_to_utf8(dst.wstring()).c_str());
    }
    return 0;
}

int cmd_update_types(const std::vector<std::wstring>& args) {
    fs::path input_path = L".";
    if (args.size() > 1) {
        std::fprintf(stderr, "Usage: gmml update-types [repo_dir]\n");
        return 1;
    }
    if (args.size() == 1) {
        input_path = args[0];
    }

    std::error_code ec;
    fs::path repo_dir = fs::absolute(input_path, ec);
    if (ec || !fs::is_directory(repo_dir, ec)) {
        std::fprintf(stderr, "Error: directory does not exist: %s\n", gmml::wide_to_utf8(input_path.wstring()).c_str());
        return 1;
    }
    // If invoked from inside `<repo>/mod`, target `<repo>/types/gmml.d.ts`.
    if (repo_dir.filename() == L"mod" && fs::exists(repo_dir.parent_path() / L"jsconfig.json", ec)) {
        repo_dir = repo_dir.parent_path();
    }

    const std::string dts = load_embedded_dts();
    if (dts.empty()) {
        std::fprintf(stderr, "Error: embedded gmml.d.ts resource is unavailable\n");
        return 1;
    }

    const fs::path dst = repo_dir / L"types" / L"gmml.d.ts";
    std::string err;
    if (!write_text_file(dst, dts, err)) {
        std::fprintf(stderr, "Error: %s\n", err.c_str());
        return 1;
    }

    std::printf("Updated %s (%s)\n", gmml::wide_to_utf8(dst.wstring()).c_str(), format_bytes(dts.size()).c_str());
    return 0;
}

struct ModSummary {
    std::string  id;
    std::string  name;
    std::string  version;
    std::wstring mod_dir;
    bool         has_data = false;
    std::string  error;
};

std::vector<ModSummary> scan_installed_mods(const GlobalConfig& cfg) {
    std::vector<ModSummary> list;
    std::error_code ec;
    if (!fs::is_directory(cfg.mods_dir, ec) || ec) return list;

    for (const auto& entry : fs::directory_iterator(cfg.mods_dir, ec)) {
        if (ec) break;
        if (!entry.is_directory(ec) || ec) continue;
        const std::string folder = gmml::wide_to_utf8(entry.path().filename().wstring());
        if (!folder.empty() && folder[0] == '.') continue;

        ModSummary m;
        m.id      = folder;
        m.mod_dir = entry.path().wstring();
        const fs::path mp = entry.path() / L"manifest.json";
        if (!fs::is_regular_file(mp, ec)) {
            m.error = "missing manifest.json";
        } else {
            try {
                std::ifstream fin(mp, std::ios::binary);
                std::string raw((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
                strip_utf8_bom(raw);
                auto j = nlohmann::json::parse(raw);
                m.id      = j.value("id", folder);
                m.name    = j.value("name", m.id);
                m.version = j.value("version", "0.1.0");
            } catch (const std::exception& ex) {
                m.error = ex.what();
            }
        }
        m.has_data = fs::is_directory(fs::path(cfg.data_dir) / gmml::utf8_to_wide(m.id), ec);
        list.push_back(std::move(m));
    }

    std::sort(list.begin(), list.end(), [](const ModSummary& a, const ModSummary& b) {
        return a.id < b.id;
    });
    return list;
}

int cmd_list(const GlobalConfig& cfg) {
    auto mods = scan_installed_mods(cfg);
    std::printf("Mods dir: %s\n", gmml::wide_to_utf8(cfg.mods_dir).c_str());
    std::printf("Data dir: %s\n\n", gmml::wide_to_utf8(cfg.data_dir).c_str());

    if (mods.empty()) {
        std::printf("(no mods installed)\n");
        return 0;
    }

    std::printf("%-20s %-10s %-24s %s\n", "ID", "VERSION", "NAME", "DATA");
    std::printf("%-20s %-10s %-24s %s\n", "--------------------", "----------", "------------------------", "----");
    for (const auto& m : mods) {
        if (!m.error.empty()) {
            std::printf("%-20s %-10s [ERROR: %s]\n", m.id.c_str(), "-", m.error.c_str());
        } else {
            std::printf("%-20s %-10s %-24s %s\n",
                        m.id.c_str(), m.version.c_str(), m.name.c_str(),
                        m.has_data ? "yes" : "-");
        }
    }
    return 0;
}

std::vector<std::string> split_csv(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= s.size()) {
        const size_t comma = s.find(',', start);
        std::string part = (comma == std::string::npos) ? s.substr(start) : s.substr(start, comma - start);
        while (!part.empty() && (part.front() == ' ' || part.front() == '\t')) part.erase(part.begin());
        while (!part.empty() && (part.back() == ' ' || part.back() == '\t')) part.pop_back();
        if (!part.empty()) out.push_back(std::move(part));
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return out;
}

int cmd_run(const GlobalConfig& cfg, const std::vector<std::wstring>& args) {
    std::wstring game_exe;
    bool no_mods      = false;
    bool custom_mods  = false;
    std::vector<std::string> enabled_mods;
    std::wstring extra_args;

    bool forwarding = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if (forwarding) {
            if (!extra_args.empty()) extra_args.push_back(L' ');
            if (a.find(L' ') != std::wstring::npos) {
                extra_args += L"\"" + a + L"\"";
            } else {
                extra_args += a;
            }
            continue;
        }
        if (a == L"--") {
            forwarding = true;
        } else if (a == L"--no-mods") {
            no_mods = true;
        } else if ((a == L"--mods" || a == L"-m") && i + 1 < args.size()) {
            custom_mods  = true;
            enabled_mods = split_csv(gmml::wide_to_utf8(args[++i]));
        } else if (!a.empty() && a[0] == L'-') {
            std::fprintf(stderr, "Error: unknown option '%s' for 'run'\n", gmml::wide_to_utf8(a).c_str());
            return 1;
        } else if (game_exe.empty()) {
            game_exe = a;
        } else {
            if (!extra_args.empty()) extra_args.push_back(L' ');
            extra_args += a;
        }
    }

    if (game_exe.empty()) {
        std::fprintf(stderr, "Usage: gmml run <game.exe> [--mods id1,id2] [--no-mods] [-- <game_args...>]\n");
        return 1;
    }

    std::error_code ec;
    const fs::path exe_abs = fs::absolute(fs::path(game_exe), ec);
    if (ec || !fs::is_regular_file(exe_abs, ec)) {
        std::fprintf(stderr, "Error: executable not found: %s\n", gmml::wide_to_utf8(game_exe).c_str());
        return 1;
    }

    if (no_mods) {
        enabled_mods.clear();
    } else if (!custom_mods) {
        for (const auto& m : scan_installed_mods(cfg)) {
            if (m.error.empty()) enabled_mods.push_back(m.id);
        }
    }

    auto res = gmml::launch_and_inject_game(
        exe_abs.wstring(), cfg.bin_dir, cfg.mods_dir, cfg.data_dir, enabled_mods, extra_args);
    if (!res.ok) {
        std::fprintf(stderr, "Error: %s\n", res.error.c_str());
        return 1;
    }

    std::string mods_str;
    for (size_t i = 0; i < enabled_mods.size(); ++i) {
        if (i > 0) mods_str += ", ";
        mods_str += enabled_mods[i];
    }
    if (mods_str.empty()) mods_str = "(none)";

    std::printf("Launched %s [%s] (PID=%u)\n",
                gmml::wide_to_utf8(exe_abs.filename().wstring()).c_str(),
                gmml::pe_arch_name(res.arch), res.pid);
    std::printf("Mods: %s\n", mods_str.c_str());
    return 0;
}

std::string to_lower_ascii_str(std::string s) {
    for (char& c : s) {
        if (static_cast<unsigned char>(c) < 128) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return s;
}

int cmd_search(const GlobalConfig& cfg, const std::vector<std::wstring>& args) {
    std::string query;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) query.push_back(' ');
        query += gmml::wide_to_utf8(args[i]);
    }
    const std::string q = to_lower_ascii_str(query);

    auto fetched = gmml::fetch_registry_index(cfg.registry_url, cfg.download_mirror, cfg.registry_cache_path);
    if (!fetched.ok) {
        std::fprintf(stderr, "Error: failed to fetch registry: %s\n", fetched.error.c_str());
        return 1;
    }

    std::unordered_map<std::string, std::string> installed;
    for (const auto& m : scan_installed_mods(cfg)) {
        if (m.error.empty()) installed[m.id] = m.version;
    }

    std::vector<const gmml::RegistryModEntry*> matches;
    for (const auto& m : fetched.index.mods) {
        if (!q.empty()) {
            bool ok = to_lower_ascii_str(m.id).find(q) != std::string::npos ||
                      to_lower_ascii_str(m.name).find(q) != std::string::npos ||
                      to_lower_ascii_str(m.author).find(q) != std::string::npos ||
                      to_lower_ascii_str(m.description).find(q) != std::string::npos;
            if (!ok) {
                for (const auto& t : m.tags) {
                    if (to_lower_ascii_str(t).find(q) != std::string::npos) {
                        ok = true;
                        break;
                    }
                }
            }
            if (!ok) continue;
        }
        matches.push_back(&m);
    }

    if (matches.empty()) {
        std::printf("No matching mods found in registry.\n");
        return 0;
    }

    std::printf("%-18s %-10s %-12s %-22s %s\n", "ID", "VERSION", "STATUS", "NAME", "DESCRIPTION");
    std::printf("%-18s %-10s %-12s %-22s %s\n", "------------------", "----------", "------------", "----------------------", "-----------");
    for (const auto* m : matches) {
        std::string status = "-";
        if (auto it = installed.find(m->id); it != installed.end()) {
            status = (gmml::compare_semver(m->version, it->second) > 0) ? "update" : "installed";
        }
        std::string desc = m->description;
        if (desc.size() > 54) desc = desc.substr(0, 51) + "...";
        std::printf("%-18s %-10s %-12s %-22s %s\n",
                    m->id.c_str(), m->version.c_str(), status.c_str(), m->name.c_str(), desc.c_str());
    }
    return 0;
}

int cmd_update(const GlobalConfig& cfg, const std::vector<std::wstring>& args) {
    if (args.size() > 1) {
        std::fprintf(stderr, "Usage: gmml update [mod_id]\n");
        return 1;
    }
    const std::string only_id = args.empty() ? std::string() : gmml::wide_to_utf8(args[0]);

    auto fetched = gmml::fetch_registry_index(cfg.registry_url, cfg.download_mirror, cfg.registry_cache_path);
    if (!fetched.ok) {
        std::fprintf(stderr, "Error: failed to fetch registry: %s\n", fetched.error.c_str());
        return 1;
    }

    std::unordered_map<std::string, const gmml::RegistryModEntry*> by_id;
    for (const auto& m : fetched.index.mods) {
        by_id[m.id] = &m;
    }

    auto installed = scan_installed_mods(cfg);
    size_t updated = 0;
    size_t checked = 0;
    for (const auto& loc : installed) {
        if (!loc.error.empty()) continue;
        if (!only_id.empty() && loc.id != only_id) continue;
        auto it = by_id.find(loc.id);
        if (it == by_id.end()) continue;
        ++checked;

        const auto* rem = it->second;
        if (gmml::compare_semver(rem->version, loc.version) <= 0) {
            if (!only_id.empty()) {
                std::printf("%s is already up to date (v%s).\n", loc.id.c_str(), loc.version.c_str());
            }
            continue;
        }

        std::printf("Updating %s (v%s -> v%s)...\n", loc.id.c_str(), loc.version.c_str(), rem->version.c_str());
        auto res = gmml::install_registry_mod(*rem, cfg.mods_dir, cfg.download_mirror);
        if (!res.ok) {
            std::fprintf(stderr, "Error updating %s: %s\n", loc.id.c_str(), res.error.c_str());
            return 1;
        }
        std::printf("Updated %s v%s (%zu files)\n", res.mod_id.c_str(), res.version.c_str(), res.files_installed);
        ++updated;
    }

    if (!only_id.empty() && checked == 0) {
        std::fprintf(stderr, "Error: mod '%s' is not installed or not present in registry\n", only_id.c_str());
        return 1;
    }
    if (updated == 0 && only_id.empty()) {
        std::printf("All installed marketplace mods are up to date.\n");
    }
    return 0;
}

int cmd_remove(const GlobalConfig& cfg, const std::vector<std::wstring>& args) {
    std::string target_id;
    bool purge_data = false;

    for (const auto& a : args) {
        if (a == L"--purge-data") {
            purge_data = true;
        } else if (!a.empty() && a[0] == L'-') {
            std::fprintf(stderr, "Error: unknown option '%s' for 'remove'\n", gmml::wide_to_utf8(a).c_str());
            return 1;
        } else if (target_id.empty()) {
            target_id = gmml::wide_to_utf8(a);
        } else {
            std::fprintf(stderr, "Usage: gmml remove <mod_id> [--purge-data]\n");
            return 1;
        }
    }

    if (target_id.empty()) {
        std::fprintf(stderr, "Usage: gmml remove <mod_id> [--purge-data]\n");
        return 1;
    }

    const auto mods = scan_installed_mods(cfg);
    const ModSummary* found = nullptr;
    for (const auto& m : mods) {
        if (m.id == target_id || gmml::wide_to_utf8(fs::path(m.mod_dir).filename().wstring()) == target_id) {
            found = &m;
            break;
        }
    }
    if (!found) {
        std::fprintf(stderr, "Error: mod '%s' is not installed in %s\n",
                     target_id.c_str(), gmml::wide_to_utf8(cfg.mods_dir).c_str());
        return 1;
    }

    auto res = gmml::remove_installed_mod(found->mod_dir, cfg.mods_dir, cfg.data_dir, found->id, purge_data);
    if (!res.ok) {
        std::fprintf(stderr, "Error: %s\n", res.error.c_str());
        return 1;
    }

    std::printf("Removed %s (%s)\n", found->id.c_str(), gmml::wide_to_utf8(found->mod_dir).c_str());
    if (res.data_removed) {
        std::printf("Deleted user data: %s\n",
                    gmml::wide_to_utf8((fs::path(cfg.data_dir) / gmml::utf8_to_wide(found->id)).wstring()).c_str());
    } else if (found->has_data) {
        std::printf("Preserved user data in data/%s/ (pass --purge-data to delete it)\n", found->id.c_str());
    }
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    std::wstring mods_override;
    std::wstring data_override;
    std::string  registry_override;
    std::string  mirror_override;
    std::wstring command;
    std::vector<std::wstring> cmd_args;

    bool pass_through = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring a(argv[i]);
        if (pass_through) {
            cmd_args.push_back(std::move(a));
            continue;
        }
        if (a == L"--") {
            pass_through = true;
            cmd_args.push_back(std::move(a));
            continue;
        }
        if (a == L"--mods-dir" && i + 1 < argc) {
            mods_override = argv[++i];
            continue;
        }
        if (a == L"--data-dir" && i + 1 < argc) {
            data_override = argv[++i];
            continue;
        }
        if (a == L"--registry" && i + 1 < argc) {
            registry_override = gmml::wide_to_utf8(argv[++i]);
            continue;
        }
        if (a == L"--mirror" && i + 1 < argc) {
            mirror_override = gmml::wide_to_utf8(argv[++i]);
            continue;
        }
        if (command.empty()) {
            if (a == L"-h" || a == L"--help") {
                print_usage();
                return 0;
            }
            if (a == L"-v" || a == L"--version") {
                std::printf("gmml %s\n", kCliVersion);
                return 0;
            }
            command = std::move(a);
        } else {
            cmd_args.push_back(std::move(a));
        }
    }

    if (command.empty()) {
        print_usage();
        return 0;
    }

    const GlobalConfig cfg = resolve_global_config(mods_override, data_override, registry_override, mirror_override);

    if (command == L"new")          return cmd_new(cmd_args);
    if (command == L"deploy")       return cmd_deploy(cfg, cmd_args);
    if (command == L"pack")         return cmd_pack(cmd_args);
    if (command == L"install")      return cmd_install(cfg, cmd_args);
    if (command == L"remove")       return cmd_remove(cfg, cmd_args);
    if (command == L"search")       return cmd_search(cfg, cmd_args);
    if (command == L"update")       return cmd_update(cfg, cmd_args);
    if (command == L"update-types") return cmd_update_types(cmd_args);
    if (command == L"list")         return cmd_list(cfg);
    if (command == L"run")          return cmd_run(cfg, cmd_args);

    std::fprintf(stderr, "Error: unknown command '%s'. Run 'gmml --help' for usage.\n",
                 gmml::wide_to_utf8(command).c_str());
    return 1;
}
