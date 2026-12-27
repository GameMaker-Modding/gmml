#include "common/mod_package.h"

#include "common/log.h"

#include <miniz.h>
#include <nlohmann/json.hpp>

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <vector>

namespace gmml {

namespace {

constexpr uint64_t kMaxArchiveFileBytes  = 128ULL * 1024 * 1024;
constexpr uint64_t kMaxUncompressedBytes = 256ULL * 1024 * 1024;
constexpr size_t   kMaxArchiveFiles      = 10000;

std::string ascii_lower(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        if (static_cast<unsigned char>(c) < 128) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return out;
}

bool equals_ascii_ci(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

bool is_path_within_dir(const std::filesystem::path& candidate_canon,
                        const std::filesystem::path& root_canon) {
    auto c = candidate_canon.wstring();
    auto r = root_canon.wstring();
    while (r.size() > 1 && (r.back() == L'\\' || r.back() == L'/')) {
        if (r.size() == 3 && r[1] == L':') break;
        r.pop_back();
    }
    if (c.size() < r.size()) return false;
    for (size_t i = 0; i < r.size(); ++i) {
        if (std::towlower(c[i]) != std::towlower(r[i])) return false;
    }
    if (c.size() == r.size()) return true;
    return r.back() == L'\\' || r.back() == L'/' || c[r.size()] == L'\\' || c[r.size()] == L'/';
}

// Normalize a ZIP entry path to forward slashes and validate against Zip Slip / traversal.
bool normalize_zip_rel_path(std::string_view raw, std::string& out_norm) {
    out_norm.clear();
    if (raw.empty()) return false;
    for (char c : raw) {
        if (c == '\0') return false;
    }

    std::string s(raw);
    std::replace(s.begin(), s.end(), '\\', '/');

    // Reject absolute Unix paths or Windows drive prefixes (e.g. "C:/...").
    if (!s.empty() && s.front() == '/') return false;
    if (s.size() >= 2 && s[1] == ':') return false;

    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= s.size()) {
        const size_t slash = s.find('/', start);
        const std::string_view seg = (slash == std::string::npos)
                                         ? std::string_view(s).substr(start)
                                         : std::string_view(s).substr(start, slash - start);
        if (seg == "..") {
            return false;
        }
        if (!seg.empty() && seg != ".") {
            parts.emplace_back(seg);
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }

    if (parts.empty()) return false;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out_norm.push_back('/');
        out_norm += parts[i];
    }
    return true;
}

std::string_view first_path_component(std::string_view norm_path) {
    const size_t slash = norm_path.find('/');
    return (slash == std::string_view::npos) ? norm_path : norm_path.substr(0, slash);
}

std::string_view last_path_component(std::string_view norm_path) {
    const size_t slash = norm_path.rfind('/');
    return (slash == std::string_view::npos) ? norm_path : norm_path.substr(slash + 1);
}

bool is_junk_archive_entry(std::string_view norm_path) {
    const std::string_view first = first_path_component(norm_path);
    const std::string_view last  = last_path_component(norm_path);
    if (equals_ascii_ci(first, "__macosx") || equals_ascii_ci(first, ".git")) return true;
    if (equals_ascii_ci(last, ".ds_store") || equals_ascii_ci(last, "thumbs.db")) return true;
    return false;
}

bool read_file_bytes(const std::filesystem::path& path, uint64_t max_bytes, std::vector<uint8_t>& out, std::string& err) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) {
        err = "Cannot read file: " + wide_to_utf8(path.wstring());
        return false;
    }
    if (sz > max_bytes) {
        err = "File exceeds maximum supported size (" + std::to_string(max_bytes / (1024 * 1024)) + " MB)";
        return false;
    }
    std::ifstream fin(path, std::ios::binary);
    if (!fin) {
        err = "Failed to open file: " + wide_to_utf8(path.wstring());
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        fin.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(sz));
        if (!fin) {
            err = "Failed while reading file: " + wide_to_utf8(path.wstring());
            return false;
        }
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

struct ZipReaderGuard {
    mz_zip_archive zip{};
    bool           active = false;
    ~ZipReaderGuard() {
        if (active) mz_zip_reader_end(&zip);
    }
};

struct ZipWriterGuard {
    mz_zip_archive zip{};
    bool           active = false;
    ~ZipWriterGuard() {
        if (active) mz_zip_writer_end(&zip);
    }
};

struct TempDirGuard {
    std::filesystem::path dir;
    bool                  armed = false;
    ~TempDirGuard() {
        if (armed && !dir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    }
};

} // namespace

bool is_safe_mod_id(std::string_view id) {
    if (id.empty() || id.size() > 64) return false;
    const unsigned char first = static_cast<unsigned char>(id.front());
    if (!(std::isalnum(first) || first == '_')) return false;
    for (char c : id) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!(std::isalnum(u) || u == '_' || u == '-')) return false;
    }

    const std::string low = ascii_lower(id);
    static constexpr const char* kReserved[] = {
        "con", "prn", "aux", "nul",
        "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9",
    };
    for (const char* r : kReserved) {
        if (low == r) return false;
    }
    return true;
}

bool is_mod_package_extension(const std::wstring& path) {
    std::wstring ext = std::filesystem::path(path).extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    return ext == L".gmmod" || ext == L".zip";
}

ModInstallResult install_mod_package(const std::wstring& archive_path,
                                     const std::wstring& mods_dir) {
    ModInstallResult res;

    if (mods_dir.empty()) {
        res.error = "Mods directory is not configured";
        return res;
    }

    std::vector<uint8_t> archive_bytes;
    if (!read_file_bytes(std::filesystem::path(archive_path), kMaxArchiveFileBytes, archive_bytes, res.error)) {
        return res;
    }
    if (archive_bytes.empty()) {
        res.error = "Mod package file is empty";
        return res;
    }

    ZipReaderGuard reader;
    if (!mz_zip_reader_init_mem(&reader.zip, archive_bytes.data(), archive_bytes.size(), 0)) {
        res.error = "Not a valid .gmmod / ZIP archive";
        return res;
    }
    reader.active = true;

    struct ArchiveEntry {
        mz_uint     index = 0;
        std::string norm_path;
        uint64_t    uncomp_size = 0;
    };

    const mz_uint num_entries = mz_zip_reader_get_num_files(&reader.zip);
    if (num_entries == 0) {
        res.error = "Mod package archive is empty";
        return res;
    }
    if (num_entries > kMaxArchiveFiles) {
        res.error = "Mod package contains too many entries";
        return res;
    }

    std::vector<ArchiveEntry> raw_files;
    raw_files.reserve(num_entries);
    uint64_t total_uncomp = 0;

    for (mz_uint i = 0; i < num_entries; ++i) {
        if (mz_zip_reader_is_file_a_directory(&reader.zip, i)) continue;

        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&reader.zip, i, &st)) {
            res.error = "Failed to inspect archive entry #" + std::to_string(i);
            return res;
        }
        if (st.m_is_encrypted) {
            res.error = "Encrypted archives are not supported";
            return res;
        }

        std::string norm;
        if (!normalize_zip_rel_path(st.m_filename, norm)) {
            res.error = "Unsafe path in archive: " + std::string(st.m_filename);
            return res;
        }
        if (is_junk_archive_entry(norm)) continue;

        total_uncomp += st.m_uncomp_size;
        if (total_uncomp > kMaxUncompressedBytes) {
            res.error = "Mod package uncompressed size exceeds 256 MB limit";
            return res;
        }

        raw_files.push_back(ArchiveEntry{i, std::move(norm), st.m_uncomp_size});
    }

    if (raw_files.empty()) {
        res.error = "Mod package contains no files";
        return res;
    }

    // Locate manifest.json either at archive root or inside a single top-level wrapper folder.
    std::string strip_prefix;
    std::string wrapper_folder;
    int manifest_entry_idx = -1;

    for (size_t i = 0; i < raw_files.size(); ++i) {
        if (equals_ascii_ci(raw_files[i].norm_path, "manifest.json")) {
            manifest_entry_idx = static_cast<int>(i);
            break;
        }
    }

    if (manifest_entry_idx < 0) {
        // Check for single top-level directory containing manifest.json.
        std::vector<size_t> depth1_manifests;
        for (size_t i = 0; i < raw_files.size(); ++i) {
            const auto& p = raw_files[i].norm_path;
            const size_t slash = p.find('/');
            if (slash != std::string::npos && p.find('/', slash + 1) == std::string::npos &&
                equals_ascii_ci(std::string_view(p).substr(slash + 1), "manifest.json")) {
                depth1_manifests.push_back(i);
            }
        }
        if (depth1_manifests.size() == 1) {
            const auto& mp = raw_files[depth1_manifests[0]].norm_path;
            const size_t slash = mp.find('/');
            wrapper_folder = mp.substr(0, slash);
            strip_prefix   = wrapper_folder + "/";

            bool all_under_prefix = true;
            for (const auto& e : raw_files) {
                if (e.norm_path.size() <= strip_prefix.size() ||
                    !equals_ascii_ci(std::string_view(e.norm_path).substr(0, strip_prefix.size()), strip_prefix)) {
                    all_under_prefix = false;
                    break;
                }
            }
            if (all_under_prefix) {
                manifest_entry_idx = static_cast<int>(depth1_manifests[0]);
            }
        }
    }

    if (manifest_entry_idx < 0) {
        res.error = "Invalid .gmmod package: missing manifest.json at archive root";
        return res;
    }

    // Extract and parse manifest.json.
    size_t manifest_sz = 0;
    void* manifest_mem = mz_zip_reader_extract_to_heap(&reader.zip, raw_files[static_cast<size_t>(manifest_entry_idx)].index,
                                                       &manifest_sz, 0);
    if (!manifest_mem) {
        res.error = "Failed to extract manifest.json from package";
        return res;
    }
    std::string manifest_str(static_cast<const char*>(manifest_mem), manifest_sz);
    mz_free(manifest_mem);
    strip_utf8_bom(manifest_str);

    nlohmann::json manifest_json;
    try {
        manifest_json = nlohmann::json::parse(manifest_str);
    } catch (const std::exception& ex) {
        res.error = std::string("Invalid manifest.json: ") + ex.what();
        return res;
    }
    if (!manifest_json.is_object()) {
        res.error = "Invalid manifest.json: root must be a JSON object";
        return res;
    }

    std::string mod_id = manifest_json.value("id", wrapper_folder);
    if (!is_safe_mod_id(mod_id)) {
        res.error = "Invalid or missing mod id in manifest.json (use 1-64 chars of A-Z, a-z, 0-9, _, -)";
        return res;
    }
    const std::string mod_name   = manifest_json.value("name", mod_id);
    const std::string version    = manifest_json.value("version", "0.1.0");
    std::string entry_file       = manifest_json.value("entry", "main.js");
    std::string entry_norm;
    if (!normalize_zip_rel_path(entry_file, entry_norm)) {
        res.error = "Invalid entry path in manifest.json: " + entry_file;
        return res;
    }

    // Build final relative entry list (stripping any top-level wrapper folder).
    struct StagedEntry {
        mz_uint     zip_index = 0;
        std::string rel_path;
    };
    std::vector<StagedEntry> to_extract;
    to_extract.reserve(raw_files.size());
    bool found_entry_file = false;

    for (const auto& f : raw_files) {
        std::string rel = strip_prefix.empty() ? f.norm_path : f.norm_path.substr(strip_prefix.size());
        if (rel.empty()) continue;
        if (equals_ascii_ci(rel, entry_norm)) {
            found_entry_file = true;
        }
        to_extract.push_back(StagedEntry{f.index, std::move(rel)});
    }

    if (!found_entry_file) {
        res.error = "Invalid .gmmod package: entry script '" + entry_norm + "' not found in archive";
        return res;
    }

    std::error_code ec;
    const std::filesystem::path mods_root_path(mods_dir);
    std::filesystem::create_directories(mods_root_path, ec);
    const std::filesystem::path mods_root_canon = std::filesystem::weakly_canonical(mods_root_path, ec);
    if (ec) {
        res.error = "Cannot access mods directory";
        return res;
    }

    const std::filesystem::path target_dir = mods_root_canon / utf8_to_wide(mod_id);
    if (!is_path_within_dir(target_dir.lexically_normal(), mods_root_canon)) {
        res.error = "Resolved mod directory escapes mods root";
        return res;
    }

    // Extract transactionally into a temporary staging directory first.
    TempDirGuard staging;
    staging.dir = mods_root_canon / (L".gmml_stage_" + utf8_to_wide(mod_id) + L"_" + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(staging.dir, ec);
    if (ec) {
        res.error = "Failed to create staging directory";
        return res;
    }
    staging.armed = true;

    const std::filesystem::path staging_canon = std::filesystem::weakly_canonical(staging.dir, ec);
    for (const auto& item : to_extract) {
        const std::filesystem::path dest_file = staging_canon / utf8_to_wide(item.rel_path);
        const std::filesystem::path dest_canon = std::filesystem::weakly_canonical(dest_file, ec);
        if (ec || !is_path_within_dir(dest_canon, staging_canon)) {
            res.error = "Unsafe extraction path: " + item.rel_path;
            return res;
        }

        std::filesystem::create_directories(dest_file.parent_path(), ec);
        if (ec) {
            res.error = "Failed to create directory for: " + item.rel_path;
            return res;
        }

        size_t fsz = 0;
        void* fmem = mz_zip_reader_extract_to_heap(&reader.zip, item.zip_index, &fsz, 0);
        if (!fmem) {
            res.error = "Failed to extract file: " + item.rel_path;
            return res;
        }

        std::ofstream fout(dest_file, std::ios::binary | std::ios::trunc);
        const bool write_ok = fout && (fsz == 0 || static_cast<bool>(fout.write(
            static_cast<const char*>(fmem), static_cast<std::streamsize>(fsz))));
        mz_free(fmem);
        if (!write_ok) {
            res.error = "Failed to write extracted file: " + item.rel_path;
            return res;
        }
    }

    // Commit staged files into target_dir (atomic swap on upgrade; user data lives separately in data/<id>/).
    const DWORD target_attrs = GetFileAttributesW(target_dir.c_str());
    const bool target_is_reparse =
        (target_attrs != INVALID_FILE_ATTRIBUTES) && ((target_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0);

    if (target_is_reparse) {
        res.upgraded = true;
        if (!RemoveDirectoryW(target_dir.c_str())) {
            res.error = "Failed to remove existing directory junction at target mod folder";
            return res;
        }
        std::filesystem::rename(staging.dir, target_dir, ec);
        if (ec) {
            res.error = "Failed to finalize mod installation: " + ec.message();
            return res;
        }
        staging.armed = false;
    } else if (std::filesystem::exists(target_dir, ec) && !ec) {
        res.upgraded = true;
        // Read previous version for friendly logging (best-effort).
        const auto old_manifest = target_dir / L"manifest.json";
        if (std::filesystem::is_regular_file(old_manifest, ec)) {
            try {
                std::ifstream fin(old_manifest);
                auto old_j = nlohmann::json::parse(fin);
                res.previous_version = old_j.value("version", "");
            } catch (...) {
            }
        }

        TempDirGuard backup;
        backup.dir = mods_root_canon / (L".gmml_old_" + utf8_to_wide(mod_id) + L"_" + std::to_wstring(GetTickCount64()));
        std::filesystem::rename(target_dir, backup.dir, ec);
        if (ec) {
            res.error = "Failed to replace existing mod folder (is a file locked?): " + ec.message();
            return res;
        }
        backup.armed = true;

        std::filesystem::rename(staging.dir, target_dir, ec);
        if (ec) {
            std::error_code restore_ec;
            std::filesystem::rename(backup.dir, target_dir, restore_ec);
            if (!restore_ec) backup.armed = false;
            res.error = "Failed to finalize mod upgrade: " + ec.message();
            return res;
        }
        staging.armed = false;
    } else {
        std::filesystem::rename(staging.dir, target_dir, ec);
        if (ec) {
            res.error = "Failed to finalize mod installation: " + ec.message();
            return res;
        }
        staging.armed = false;
    }

    res.ok              = true;
    res.mod_id          = std::move(mod_id);
    res.mod_name        = mod_name;
    res.version         = version;
    res.files_installed = to_extract.size();
    return res;
}

ModPackResult pack_mod_directory(const std::wstring& mod_dir,
                                 const std::wstring& output_path) {
    ModPackResult res;

    std::error_code ec;
    const std::filesystem::path root(mod_dir);
    if (!std::filesystem::is_directory(root, ec) || ec) {
        res.error = "Mod directory does not exist: " + wide_to_utf8(mod_dir);
        return res;
    }

    const auto manifest_path = root / L"manifest.json";
    if (!std::filesystem::is_regular_file(manifest_path, ec) || ec) {
        res.error = "Mod directory is missing manifest.json";
        return res;
    }

    std::string manifest_raw;
    {
        std::vector<uint8_t> mbytes;
        if (!read_file_bytes(manifest_path, 4 * 1024 * 1024, mbytes, res.error)) {
            return res;
        }
        manifest_raw.assign(reinterpret_cast<const char*>(mbytes.data()), mbytes.size());
        strip_utf8_bom(manifest_raw);
    }

    nlohmann::json manifest_json;
    try {
        manifest_json = nlohmann::json::parse(manifest_raw);
    } catch (const std::exception& ex) {
        res.error = std::string("Invalid manifest.json: ") + ex.what();
        return res;
    }

    const std::string fallback_id = wide_to_utf8(root.filename().wstring());
    const std::string mod_id      = manifest_json.value("id", fallback_id);
    if (!is_safe_mod_id(mod_id)) {
        res.error = "Invalid mod id in manifest.json: " + mod_id;
        return res;
    }
    const std::string version    = manifest_json.value("version", "0.1.0");
    const std::string entry_file = manifest_json.value("entry", "main.js");
    std::string entry_norm;
    if (!normalize_zip_rel_path(entry_file, entry_norm) ||
        !std::filesystem::is_regular_file(root / utf8_to_wide(entry_norm), ec)) {
        res.error = "Entry script '" + entry_file + "' does not exist in mod directory";
        return res;
    }

    ZipWriterGuard writer;
    if (!mz_zip_writer_init_heap(&writer.zip, 0, 0)) {
        res.error = "Failed to initialize ZIP writer";
        return res;
    }
    writer.active = true;

    const std::filesystem::path out_canon = std::filesystem::weakly_canonical(std::filesystem::path(output_path), ec);

    size_t packed = 0;
    std::filesystem::recursive_directory_iterator it(
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::recursive_directory_iterator end;

    while (!ec && it != end) {
        std::error_code eec;
        const auto rel_p = std::filesystem::relative(it->path(), root, eec);
        if (eec || rel_p.empty()) {
            it.increment(ec);
            continue;
        }
        const std::string rel_utf8 = wide_to_utf8(rel_p.generic_wstring());
        const std::string_view first = first_path_component(rel_utf8);

        if (it->is_directory(eec) && !eec) {
            if (equals_ascii_ci(first, ".git") || equals_ascii_ci(first, "__macosx")) {
                it.disable_recursion_pending();
            }
            it.increment(ec);
            continue;
        }

        if (it->is_regular_file(eec) && !eec) {
            if (is_junk_archive_entry(rel_utf8)) {
                it.increment(ec);
                continue;
            }
            // Avoid accidentally packing the output archive into itself if saving inside the mod folder.
            const auto item_canon = std::filesystem::weakly_canonical(it->path(), eec);
            if (!eec && item_canon == out_canon) {
                it.increment(ec);
                continue;
            }

            std::vector<uint8_t> fbytes;
            if (!read_file_bytes(it->path(), kMaxUncompressedBytes, fbytes, res.error)) {
                return res;
            }
            if (!mz_zip_writer_add_mem(&writer.zip, rel_utf8.c_str(),
                                       fbytes.empty() ? nullptr : fbytes.data(),
                                       fbytes.size(), MZ_BEST_COMPRESSION)) {
                res.error = "Failed to add file to archive: " + rel_utf8;
                return res;
            }
            ++packed;
        }

        it.increment(ec);
    }

    if (packed == 0) {
        res.error = "No files found to pack";
        return res;
    }

    void* out_buf = nullptr;
    size_t out_size = 0;
    if (!mz_zip_writer_finalize_heap_archive(&writer.zip, &out_buf, &out_size)) {
        res.error = "Failed to finalize .gmmod archive";
        return res;
    }
    mz_zip_writer_end(&writer.zip);
    writer.active = false;

    const std::filesystem::path out_p(output_path);
    if (!out_p.parent_path().empty()) {
        std::filesystem::create_directories(out_p.parent_path(), ec);
    }
    std::ofstream fout(out_p, std::ios::binary | std::ios::trunc);
    const bool wrote = fout && (out_size == 0 || static_cast<bool>(fout.write(
        static_cast<const char*>(out_buf), static_cast<std::streamsize>(out_size))));
    mz_free(out_buf);
    if (!wrote) {
        res.error = "Failed to write output .gmmod file: " + wide_to_utf8(output_path);
        return res;
    }

    res.ok            = true;
    res.mod_id        = mod_id;
    res.version       = version;
    res.files_packed  = packed;
    res.archive_bytes = static_cast<uint64_t>(out_size);
    return res;
}

ModInstallResult deploy_mod_directory(const std::wstring& mod_dir,
                                      const std::wstring& mods_dir) {
    ModInstallResult res;

    if (mods_dir.empty()) {
        res.error = "Mods directory is not configured";
        return res;
    }

    std::error_code ec;
    const std::filesystem::path src_root(mod_dir);
    if (!std::filesystem::is_directory(src_root, ec) || ec) {
        res.error = "Mod directory does not exist: " + wide_to_utf8(mod_dir);
        return res;
    }

    const auto manifest_path = src_root / L"manifest.json";
    if (!std::filesystem::is_regular_file(manifest_path, ec) || ec) {
        res.error = "Mod directory is missing manifest.json";
        return res;
    }

    std::string manifest_raw;
    {
        std::vector<uint8_t> mbytes;
        if (!read_file_bytes(manifest_path, 4 * 1024 * 1024, mbytes, res.error)) {
            return res;
        }
        manifest_raw.assign(reinterpret_cast<const char*>(mbytes.data()), mbytes.size());
        strip_utf8_bom(manifest_raw);
    }

    nlohmann::json manifest_json;
    try {
        manifest_json = nlohmann::json::parse(manifest_raw);
    } catch (const std::exception& ex) {
        res.error = std::string("Invalid manifest.json: ") + ex.what();
        return res;
    }
    if (!manifest_json.is_object()) {
        res.error = "Invalid manifest.json: root must be a JSON object";
        return res;
    }

    const std::string fallback_id = wide_to_utf8(src_root.filename().wstring());
    const std::string mod_id      = manifest_json.value("id", fallback_id);
    if (!is_safe_mod_id(mod_id)) {
        res.error = "Invalid mod id in manifest.json: " + mod_id;
        return res;
    }
    const std::string mod_name   = manifest_json.value("name", mod_id);
    const std::string version    = manifest_json.value("version", "0.1.0");
    const std::string entry_file = manifest_json.value("entry", "main.js");
    std::string entry_norm;
    if (!normalize_zip_rel_path(entry_file, entry_norm) ||
        !std::filesystem::is_regular_file(src_root / utf8_to_wide(entry_norm), ec)) {
        res.error = "Entry script '" + entry_file + "' does not exist in mod directory";
        return res;
    }

    const std::filesystem::path mods_root_path(mods_dir);
    std::filesystem::create_directories(mods_root_path, ec);
    const std::filesystem::path mods_root_canon = std::filesystem::weakly_canonical(mods_root_path, ec);
    if (ec) {
        res.error = "Cannot access mods directory";
        return res;
    }

    const std::filesystem::path target_dir = mods_root_canon / utf8_to_wide(mod_id);
    if (!is_path_within_dir(target_dir.lexically_normal(), mods_root_canon)) {
        res.error = "Resolved mod directory escapes mods root";
        return res;
    }

    const DWORD target_attrs = GetFileAttributesW(target_dir.c_str());
    const bool target_is_reparse =
        (target_attrs != INVALID_FILE_ATTRIBUTES) && ((target_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0);

    // Guard against deploying a non-reparse directory onto itself.
    if (!target_is_reparse && std::filesystem::exists(target_dir, ec)) {
        const auto src_canon = std::filesystem::weakly_canonical(src_root, ec);
        const auto dst_canon = std::filesystem::weakly_canonical(target_dir, ec);
        if (!ec && src_canon == dst_canon) {
            res.error = "Source directory is already the target mods/" + mod_id + " directory";
            return res;
        }
    }

    // Stage clean copy first so interrupted deploys never corrupt an installed mod.
    TempDirGuard staging;
    staging.dir = mods_root_canon / (L".gmml_stage_" + utf8_to_wide(mod_id) + L"_" + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(staging.dir, ec);
    if (ec) {
        res.error = "Failed to create staging directory";
        return res;
    }
    staging.armed = true;

    size_t copied = 0;
    std::filesystem::recursive_directory_iterator it(
        src_root, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::recursive_directory_iterator end;

    while (!ec && it != end) {
        std::error_code eec;
        const auto rel_p = std::filesystem::relative(it->path(), src_root, eec);
        if (eec || rel_p.empty()) {
            it.increment(ec);
            continue;
        }
        const std::string rel_utf8 = wide_to_utf8(rel_p.generic_wstring());
        const std::string_view first = first_path_component(rel_utf8);

        if (it->is_directory(eec) && !eec) {
            if (equals_ascii_ci(first, ".git") || equals_ascii_ci(first, "__macosx")) {
                it.disable_recursion_pending();
            }
            it.increment(ec);
            continue;
        }

        if (it->is_regular_file(eec) && !eec) {
            if (is_junk_archive_entry(rel_utf8)) {
                it.increment(ec);
                continue;
            }
            const auto dst_file = staging.dir / rel_p;
            std::filesystem::create_directories(dst_file.parent_path(), eec);
            if (eec) {
                res.error = "Failed to create directory for: " + rel_utf8;
                return res;
            }
            std::filesystem::copy_file(it->path(), dst_file,
                                       std::filesystem::copy_options::overwrite_existing, eec);
            if (eec) {
                res.error = "Failed to copy file: " + rel_utf8 + " (" + eec.message() + ")";
                return res;
            }
            ++copied;
        }

        it.increment(ec);
    }

    if (copied == 0) {
        res.error = "No files found to deploy";
        return res;
    }

    if (target_is_reparse) {
        // Safely unlink an old directory junction without touching its target folder.
        res.upgraded = true;
        if (!RemoveDirectoryW(target_dir.c_str())) {
            res.error = "Failed to remove existing directory junction at target mod folder";
            return res;
        }
        std::filesystem::rename(staging.dir, target_dir, ec);
        if (ec) {
            res.error = "Failed to finalize mod deploy: " + ec.message();
            return res;
        }
        staging.armed = false;
    } else if (std::filesystem::exists(target_dir, ec) && !ec) {
        res.upgraded = true;
        const auto old_manifest = target_dir / L"manifest.json";
        if (std::filesystem::is_regular_file(old_manifest, ec)) {
            try {
                std::ifstream fin(old_manifest);
                auto old_j = nlohmann::json::parse(fin);
                res.previous_version = old_j.value("version", "");
            } catch (...) {
            }
        }

        TempDirGuard backup;
        backup.dir = mods_root_canon / (L".gmml_old_" + utf8_to_wide(mod_id) + L"_" + std::to_wstring(GetTickCount64()));
        std::filesystem::rename(target_dir, backup.dir, ec);
        if (ec) {
            res.error = "Failed to replace existing mod folder (is a file locked?): " + ec.message();
            return res;
        }
        backup.armed = true;

        std::filesystem::rename(staging.dir, target_dir, ec);
        if (ec) {
            std::error_code restore_ec;
            std::filesystem::rename(backup.dir, target_dir, restore_ec);
            if (!restore_ec) backup.armed = false;
            res.error = "Failed to finalize mod deploy: " + ec.message();
            return res;
        }
        staging.armed = false;
    } else {
        std::filesystem::rename(staging.dir, target_dir, ec);
        if (ec) {
            res.error = "Failed to finalize mod deploy: " + ec.message();
            return res;
        }
        staging.armed = false;
    }

    res.ok              = true;
    res.mod_id          = mod_id;
    res.mod_name        = mod_name;
    res.version         = version;
    res.files_installed = copied;
    return res;
}

namespace {

bool equals_wide_path_ci(std::wstring a, std::wstring b) {
    auto trim_sep = [](std::wstring& s) {
        while (s.size() > 1 && (s.back() == L'\\' || s.back() == L'/')) {
            if (s.size() == 3 && s[1] == L':') break;
            s.pop_back();
        }
    };
    trim_sep(a);
    trim_sep(b);
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t ca = (a[i] == L'/') ? L'\\' : static_cast<wchar_t>(std::towlower(a[i]));
        wchar_t cb = (b[i] == L'/') ? L'\\' : static_cast<wchar_t>(std::towlower(b[i]));
        if (ca != cb) return false;
    }
    return true;
}

bool remove_dir_or_junction(const std::filesystem::path& path, std::string& err) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        err = "Directory does not exist";
        return false;
    }
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        if (!RemoveDirectoryW(path.c_str())) {
            err = "Failed to unlink directory junction (Win32 error " + std::to_string(GetLastError()) + ")";
            return false;
        }
        return true;
    }

    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    if (ec) {
        err = ec.message();
        return false;
    }
    return true;
}

} // namespace

ModRemoveResult remove_installed_mod(const std::wstring& mod_dir,
                                     const std::wstring& mods_dir,
                                     const std::wstring& data_dir,
                                     const std::string& mod_id,
                                     bool remove_data) {
    ModRemoveResult res;
    if (mod_dir.empty() || mods_dir.empty()) {
        res.error = "Invalid mod directory path";
        return res;
    }

    std::error_code ec;
    const std::filesystem::path mods_root_canon = std::filesystem::weakly_canonical(std::filesystem::path(mods_dir), ec);
    if (ec || mods_root_canon.empty()) {
        res.error = "Cannot resolve mods directory";
        return res;
    }

    std::filesystem::path target_norm = std::filesystem::path(mod_dir).lexically_normal();
    while (!target_norm.empty() && target_norm.filename().empty() && target_norm.has_parent_path()) {
        target_norm = target_norm.parent_path();
    }
    const std::filesystem::path leaf = target_norm.filename();
    if (leaf.empty() || leaf == L"." || leaf == L"..") {
        res.error = "Refusing to remove invalid mod folder path";
        return res;
    }

    const std::filesystem::path parent_canon = std::filesystem::weakly_canonical(target_norm.parent_path(), ec);
    if (ec || !equals_wide_path_ci(parent_canon.wstring(), mods_root_canon.wstring())) {
        res.error = "Target folder is not a direct child of mods/";
        return res;
    }

    const std::filesystem::path safe_target = mods_root_canon / leaf;
    std::string rm_err;
    if (!remove_dir_or_junction(safe_target, rm_err)) {
        res.error = "Failed to remove mod folder (is a file open?): " + rm_err;
        return res;
    }

    if (remove_data && !data_dir.empty() && is_safe_mod_id(mod_id)) {
        const std::filesystem::path data_root_canon = std::filesystem::weakly_canonical(std::filesystem::path(data_dir), ec);
        if (!ec && !data_root_canon.empty()) {
            const std::filesystem::path data_target = data_root_canon / utf8_to_wide(mod_id);
            if (is_path_within_dir(data_target.lexically_normal(), data_root_canon) &&
                GetFileAttributesW(data_target.c_str()) != INVALID_FILE_ATTRIBUTES) {
                std::string data_err;
                if (!remove_dir_or_junction(data_target, data_err)) {
                    res.error = "Mod removed, but failed to delete user data folder: " + data_err;
                    return res;
                }
                res.data_removed = true;
            }
        }
    }

    res.ok = true;
    return res;
}

} // namespace gmml
