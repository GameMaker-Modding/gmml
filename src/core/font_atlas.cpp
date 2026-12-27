#include "core/font_atlas.h"

#include "common/log.h"

#include <miniz.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <span>

namespace gmml {

namespace {

constexpr int32_t kMinFontSizePx   = 4;
constexpr int32_t kMaxFontSizePx   = 256;
constexpr int32_t kDefaultFontPx   = 14;
constexpr int32_t kBaseAtlasSize   = 512;
constexpr int32_t kMaxAtlasSize    = 2048;
constexpr int32_t kGlyphPaddingPx  = 1; // 1px transparent white border on each side

constexpr const wchar_t* kFallbackFamilies[] = {
    L"Microsoft YaHei UI",
    L"Microsoft YaHei",
    L"SimSun",
    L"Yu Gothic UI",
    L"Meiryo UI",
    L"Malgun Gothic",
    L"Segoe UI Symbol",
    L"Segoe UI",
};

uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

// Extracts the GDI-compatible font family name (nameID == 1) from an OpenType/TrueType
// `.ttf`, `.otf`, or `.ttc` file's SFNT `'name'` table.
std::wstring extract_sfnt_family_name(const std::filesystem::path& file_path) {
    std::ifstream fin(file_path, std::ios::binary | std::ios::ate);
    if (!fin) return {};

    const auto file_size = fin.tellg();
    if (file_size < 12 || file_size > 64 * 1024 * 1024) return {};

    std::vector<uint8_t> data(static_cast<size_t>(file_size));
    fin.seekg(0, std::ios::beg);
    if (!fin.read(reinterpret_cast<char*>(data.data()), file_size)) return {};

    size_t sfnt_offset = 0;
    if (std::memcmp(data.data(), "ttcf", 4) == 0) {
        if (data.size() < 16) return {};
        const uint32_t num_fonts = read_be32(data.data() + 8);
        if (num_fonts == 0) return {};
        sfnt_offset = read_be32(data.data() + 12);
    }

    if (sfnt_offset + 12 > data.size()) return {};
    const uint16_t num_tables = read_be16(data.data() + sfnt_offset + 4);
    if (sfnt_offset + 12 + static_cast<size_t>(num_tables) * 16 > data.size()) return {};

    uint32_t name_off = 0;
    uint32_t name_len = 0;
    for (uint16_t i = 0; i < num_tables; ++i) {
        const uint8_t* rec = data.data() + sfnt_offset + 12 + static_cast<size_t>(i) * 16;
        if (std::memcmp(rec, "name", 4) == 0) {
            name_off = read_be32(rec + 8);
            name_len = read_be32(rec + 12);
            break;
        }
    }

    if (name_off == 0 || name_len < 6 || static_cast<size_t>(name_off) + name_len > data.size()) {
        return {};
    }

    const uint8_t* tbl = data.data() + name_off;
    const uint16_t count = read_be16(tbl + 2);
    const uint16_t str_off = read_be16(tbl + 4);
    if (6 + static_cast<size_t>(count) * 12 > name_len || str_off > name_len) return {};

    const uint16_t user_lang = GetUserDefaultUILanguage();
    std::wstring best_name;
    int best_score = -1;

    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t* rec = tbl + 6 + static_cast<size_t>(i) * 12;
        const uint16_t platform_id = read_be16(rec + 0);
        const uint16_t encoding_id = read_be16(rec + 2);
        const uint16_t lang_id     = read_be16(rec + 4);
        const uint16_t name_id     = read_be16(rec + 6);
        const uint16_t length      = read_be16(rec + 8);
        const uint16_t offset      = read_be16(rec + 10);

        if (name_id != 1 || length == 0) continue; // nameID 1 = Font Family Name (used by GDI)
        if (static_cast<size_t>(str_off) + offset + length > name_len) continue;

        const uint8_t* raw = tbl + str_off + offset;
        std::wstring decoded;
        int score = 0;

        if (platform_id == 3 && (encoding_id == 1 || encoding_id == 10 || encoding_id == 0)) {
            const size_t wchar_cnt = length / 2;
            decoded.resize(wchar_cnt);
            for (size_t j = 0; j < wchar_cnt; ++j) {
                decoded[j] = static_cast<wchar_t>(read_be16(raw + j * 2));
            }
            if (lang_id == 0x0409)      score = 100; // Windows en-US
            else if (lang_id == user_lang) score = 90;
            else                        score = 60;
        } else if (platform_id == 1 && encoding_id == 0) {
            decoded.reserve(length);
            for (size_t j = 0; j < length; ++j) {
                decoded.push_back(static_cast<wchar_t>(raw[j]));
            }
            score = (lang_id == 0) ? 30 : 20;
        } else {
            continue;
        }

        // Strip any trailing NULs.
        while (!decoded.empty() && decoded.back() == L'\0') {
            decoded.pop_back();
        }
        if (!decoded.empty() && score > best_score) {
            best_score = score;
            best_name = std::move(decoded);
        }
    }

    return best_name;
}

HFONT create_gdi_font(const std::wstring& family, int32_t size_px, bool bold, bool italic) {
    LOGFONTW lf{};
    lf.lfHeight         = -size_px; // Negative height = exact character em-height in pixels (DPI-independent)
    lf.lfWeight         = bold ? FW_BOLD : FW_NORMAL;
    lf.lfItalic         = italic ? TRUE : FALSE;
    lf.lfCharSet        = DEFAULT_CHARSET;
    lf.lfOutPrecision   = OUT_TT_PRECIS;
    lf.lfClipPrecision  = CLIP_DEFAULT_PRECIS;
    lf.lfQuality        = ANTIALIASED_QUALITY; // Pure grayscale AA (no RGB ClearType fringing)
    lf.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
    wcsncpy_s(lf.lfFaceName, LF_FACESIZE, family.c_str(), _TRUNCATE);
    return CreateFontIndirectW(&lf);
}

// Decodes a UTF-8 string into Unicode codepoints (replacing invalid bytes with U+FFFD).
std::vector<uint32_t> decode_utf8(std::string_view s) {
    std::vector<uint32_t> cps;
    cps.reserve(s.size());

    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        const uint8_t b0 = static_cast<uint8_t>(s[i]);
        if (b0 < 0x80) {
            cps.push_back(b0);
            ++i;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < n) {
            const uint8_t b1 = static_cast<uint8_t>(s[i + 1]);
            if ((b1 & 0xC0) == 0x80) {
                uint32_t cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
                cps.push_back(cp >= 0x80 ? cp : 0xFFFDu);
                i += 2;
            } else {
                cps.push_back(0xFFFDu);
                ++i;
            }
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < n) {
            const uint8_t b1 = static_cast<uint8_t>(s[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(s[i + 2]);
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
                uint32_t cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
                if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFDu;
                cps.push_back(cp);
                i += 3;
            } else {
                cps.push_back(0xFFFDu);
                ++i;
            }
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < n) {
            const uint8_t b1 = static_cast<uint8_t>(s[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(s[i + 2]);
            const uint8_t b3 = static_cast<uint8_t>(s[i + 3]);
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
                uint32_t cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) |
                              ((b2 & 0x3Fu) << 6)  | (b3 & 0x3Fu);
                if (cp < 0x10000 || cp > 0x10FFFF) cp = 0xFFFDu;
                cps.push_back(cp);
                i += 4;
            } else {
                cps.push_back(0xFFFDu);
                ++i;
            }
        } else {
            cps.push_back(0xFFFDu);
            ++i;
        }
    }

    return cps;
}

int encode_utf16_cp(uint32_t cp, wchar_t out[2]) {
    if (cp <= 0xFFFF) {
        out[0] = static_cast<wchar_t>(cp);
        return 1;
    }
    cp -= 0x10000;
    out[0] = static_cast<wchar_t>(0xD800 + (cp >> 10));
    out[1] = static_cast<wchar_t>(0xDC00 + (cp & 0x3FF));
    return 2;
}

int32_t next_pow2(int32_t v) {
    int32_t p = 1;
    while (p < v && p < kMaxAtlasSize) p <<= 1;
    return p;
}

bool path_has_non_ascii(const std::wstring& s) {
    for (wchar_t ch : s) {
        if (ch > 0x7F) return true;
    }
    return false;
}

bool font_has_bmp_glyph(HDC dc, wchar_t ch) {
    WORD gi = 0xFFFF;
    const DWORD res = GetGlyphIndicesW(dc, &ch, 1, &gi, GGI_MARK_NONEXISTING_GLYPHS);
    return res != GDI_ERROR && gi != 0xFFFF;
}

} // namespace

FontAtlasManager::~FontAtlasManager() {
    shutdown();
}

void FontAtlasManager::initialize(IGMRuntime* runtime) {
    runtime_ = runtime;
}

void FontAtlasManager::shutdown() {
    // During process teardown, avoid calling back into the game's sprite_delete because D3D
    // may already be torn down. Always release GDI handles, private font resources, and temp files.
    for (auto& [_, entry] : fonts_) {
        if (entry) destroy_font_entry(*entry, false);
    }
    fonts_.clear();

    if (default_font_) {
        destroy_font_entry(*default_font_, false);
        default_font_.reset();
    }

    for (const auto& [_, ref] : private_fonts_) {
        if (!ref.path.empty()) {
            RemoveFontResourceExW(ref.path.c_str(), FR_PRIVATE, nullptr);
        }
    }
    private_fonts_.clear();

    if (mem_dc_) {
        HDC dc = static_cast<HDC>(mem_dc_);
        if (old_bmp_) {
            SelectObject(dc, static_cast<HGDIOBJ>(old_bmp_));
            old_bmp_ = nullptr;
        }
        if (scratch_bmp_) {
            DeleteObject(static_cast<HBITMAP>(scratch_bmp_));
            scratch_bmp_ = nullptr;
        }
        DeleteDC(dc);
        mem_dc_ = nullptr;
    }
    scratch_bits_ = nullptr;
    scratch_dim_  = 0;

    if (!cache_dir_.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(cache_dir_, ec);
        cache_dir_.clear();
    }
    cache_dir_ready_ = false;
    current_font_    = -1;
    runtime_         = nullptr;
}

int32_t FontAtlasManager::font_add(std::string_view family_name,
                                   int32_t size_px,
                                   bool bold,
                                   bool italic,
                                   const std::filesystem::path& font_file_path) {
    size_px = std::clamp(size_px, kMinFontSizePx, kMaxFontSizePx);

    std::wstring resolved_family;
    std::wstring private_key;

    if (!font_file_path.empty()) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(font_file_path, ec) || ec) {
            log_warn("FontAtlas", "Font file not found: " + wide_to_utf8(font_file_path.wstring()));
            return -1;
        }
        auto canon = std::filesystem::weakly_canonical(font_file_path, ec);
        if (ec) canon = font_file_path;

        resolved_family = extract_sfnt_family_name(canon);
        if (resolved_family.empty()) {
            log_warn("FontAtlas", "Failed to read SFNT family name from font file: " + wide_to_utf8(canon.wstring()));
            return -1;
        }

        private_key = canon.wstring();
        auto it = private_fonts_.find(private_key);
        if (it == private_fonts_.end()) {
            const int added = AddFontResourceExW(canon.c_str(), FR_PRIVATE, nullptr);
            if (added <= 0) {
                log_warn("FontAtlas", "AddFontResourceExW failed for: " + wide_to_utf8(canon.wstring()));
                return -1;
            }
            private_fonts_.emplace(private_key, PrivateFontRef{canon.wstring(), 1});
        } else {
            ++it->second.ref_count;
        }
    } else {
        if (family_name.empty()) {
            resolved_family = L"Microsoft YaHei UI";
        } else {
            resolved_family = utf8_to_wide(std::string(family_name));
        }
    }

    const int32_t handle = create_font_internal(resolved_family, size_px, bold, italic, private_key, false);
    if (handle < 0 && !private_key.empty()) {
        if (auto it = private_fonts_.find(private_key); it != private_fonts_.end()) {
            if (--it->second.ref_count <= 0) {
                RemoveFontResourceExW(it->second.path.c_str(), FR_PRIVATE, nullptr);
                private_fonts_.erase(it);
            }
        }
    }
    return handle;
}

void FontAtlasManager::font_delete(int32_t font_handle) {
    auto it = fonts_.find(font_handle);
    if (it == fonts_.end()) return;

    if (current_font_ == font_handle) {
        current_font_ = -1;
    }

    if (it->second) {
        destroy_font_entry(*it->second, true);
    }
    fonts_.erase(it);
}

bool FontAtlasManager::font_exists(int32_t font_handle) const {
    return fonts_.contains(font_handle);
}

void FontAtlasManager::set_current_font(int32_t font_handle) {
    if (font_handle < 0 || fonts_.contains(font_handle)) {
        current_font_ = font_handle;
    } else {
        current_font_ = -1;
    }
}

int32_t FontAtlasManager::create_font_internal(const std::wstring& family,
                                               int32_t size_px,
                                               bool bold,
                                               bool italic,
                                               const std::wstring& private_font_key,
                                               bool is_default) {
    HFONT hf = create_gdi_font(family, size_px, bold, italic);
    if (!hf) {
        log_warn("FontAtlas", "CreateFontIndirectW failed for family: " + wide_to_utf8(family));
        return -1;
    }

    if (!ensure_scratch_surface(std::max(128, size_px * 4))) {
        DeleteObject(hf);
        return -1;
    }

    HDC dc = static_cast<HDC>(mem_dc_);
    HGDIOBJ prev_font = SelectObject(dc, hf);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, prev_font);

    auto entry = std::make_unique<FontEntry>();
    entry->handle           = is_default ? -1 : next_handle_++;
    entry->family           = family;
    entry->private_font_key = private_font_key;
    entry->size_px          = size_px;
    entry->bold             = bold;
    entry->italic           = italic;
    entry->ascent           = tm.tmAscent > 0 ? tm.tmAscent : size_px;
    entry->descent          = tm.tmDescent >= 0 ? tm.tmDescent : 0;
    entry->line_height      = (tm.tmHeight > 0) ? tm.tmHeight : (size_px + 2);
    entry->primary_hfont    = hf;

    const int32_t handle = entry->handle;
    if (is_default) {
        default_font_ = std::move(entry);
    } else {
        fonts_.emplace(handle, std::move(entry));
    }
    return handle;
}

void FontAtlasManager::destroy_font_entry(FontEntry& entry, bool delete_engine_sprites) {
    for (auto& page : entry.pages) {
        if (delete_engine_sprites && runtime_ && page.sprite_id >= 0) {
            GMValue arg = GMValue::make_real(static_cast<double>(page.sprite_id));
            runtime_->call_builtin("sprite_delete", std::span(&arg, 1));
        }
        page.sprite_id = -1;
        if (!page.png_path.empty()) {
            std::error_code ec;
            std::filesystem::remove(page.png_path, ec);
        }
    }
    entry.pages.clear();
    entry.glyphs.clear();

    if (entry.primary_hfont) {
        DeleteObject(static_cast<HFONT>(entry.primary_hfont));
        entry.primary_hfont = nullptr;
    }
    for (void* fh : entry.fallback_hfonts) {
        if (fh) DeleteObject(static_cast<HFONT>(fh));
    }
    entry.fallback_hfonts.clear();
    entry.fallbacks_created = false;

    if (!entry.private_font_key.empty()) {
        if (auto it = private_fonts_.find(entry.private_font_key); it != private_fonts_.end()) {
            if (--it->second.ref_count <= 0) {
                RemoveFontResourceExW(it->second.path.c_str(), FR_PRIVATE, nullptr);
                private_fonts_.erase(it);
            }
        }
        entry.private_font_key.clear();
    }
}

FontAtlasManager::FontEntry* FontAtlasManager::ensure_default_font() {
    if (!default_font_) {
        create_font_internal(L"Microsoft YaHei UI", kDefaultFontPx, false, false, {}, true);
    }
    return default_font_.get();
}

FontAtlasManager::FontEntry* FontAtlasManager::resolve_active_font() {
    if (current_font_ >= 0) {
        if (auto it = fonts_.find(current_font_); it != fonts_.end()) {
            return it->second.get();
        }
    }
    return ensure_default_font();
}

void FontAtlasManager::ensure_fallback_fonts(FontEntry& font) {
    if (font.fallbacks_created) return;
    font.fallbacks_created = true;
    for (const wchar_t* fam : kFallbackFamilies) {
        if (_wcsicmp(font.family.c_str(), fam) == 0) continue;
        if (HFONT hf = create_gdi_font(fam, font.size_px, font.bold, font.italic)) {
            font.fallback_hfonts.push_back(hf);
        }
    }
}

bool FontAtlasManager::ensure_scratch_surface(int32_t min_dim) {
    if (!mem_dc_) {
        mem_dc_ = CreateCompatibleDC(nullptr);
        if (!mem_dc_) return false;
    }

    const int32_t target = std::clamp(next_pow2(std::max(128, min_dim)), 128, 1024);
    if (scratch_bmp_ && scratch_dim_ >= target) {
        return true;
    }

    HDC dc = static_cast<HDC>(mem_dc_);
    if (old_bmp_) {
        SelectObject(dc, static_cast<HGDIOBJ>(old_bmp_));
        old_bmp_ = nullptr;
    }
    if (scratch_bmp_) {
        DeleteObject(static_cast<HBITMAP>(scratch_bmp_));
        scratch_bmp_ = nullptr;
        scratch_bits_ = nullptr;
        scratch_dim_ = 0;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = target;
    bmi.bmiHeader.biHeight      = -target; // top-down DIB
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        return false;
    }

    old_bmp_      = SelectObject(dc, bmp);
    scratch_bmp_  = bmp;
    scratch_bits_ = static_cast<uint32_t*>(bits);
    scratch_dim_  = target;
    return true;
}

bool FontAtlasManager::ensure_cache_dir() {
    if (cache_dir_ready_) return true;

    const std::wstring folder_name = L"_gmml_fonts_" + std::to_wstring(GetCurrentProcessId());
    std::filesystem::path root;

    const auto kind = runtime_ ? runtime_->get_info().kind : GMRuntimeKind::Unknown;
    const bool is_gm8 = (kind == GMRuntimeKind::GM80 || kind == GMRuntimeKind::GM81_82);

    if (!is_gm8 && runtime_) {
        // GMS1 / GMS2 enforce a filesystem sandbox allowing `game_save_id` / `temp_directory`.
        if (auto v = runtime_->get_builtin_var("game_save_id"); v && v->is_string() && !v->str_val.empty()) {
            root = std::filesystem::path(utf8_to_wide(v->str_val));
        } else if (auto tv = runtime_->get_builtin_var("temp_directory"); tv && tv->is_string() && !tv->str_val.empty()) {
            root = std::filesystem::path(utf8_to_wide(tv->str_val));
        }
    }

    if (root.empty()) {
        wchar_t tmp[MAX_PATH] = {};
        if (GetTempPathW(MAX_PATH, tmp) > 0) {
            root = std::filesystem::path(tmp);
        }
    }

    if (root.empty()) return false;

    std::filesystem::path dir = root / folder_name;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        log_warn("FontAtlas", "Failed to create font cache directory: " + wide_to_utf8(dir.wstring()));
        return false;
    }

    // GM8.0 passes ANSI strings (CP_ACP) into sprite_add; prefer an 8.3 ASCII short path if available.
    if (kind == GMRuntimeKind::GM80 && path_has_non_ascii(dir.wstring())) {
        wchar_t short_buf[MAX_PATH] = {};
        const DWORD len = GetShortPathNameW(dir.c_str(), short_buf, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            dir = std::filesystem::path(short_buf);
        }
    }

    cache_dir_       = std::move(dir);
    cache_dir_ready_ = true;
    return true;
}

bool FontAtlasManager::pack_glyph_into_atlas(FontEntry& font,
                                             int32_t gw, int32_t gh,
                                             const uint8_t* alpha_buf,
                                             int32_t& out_page, int32_t& out_u, int32_t& out_v) {
    const int32_t padded_w = gw + kGlyphPaddingPx * 2;
    const int32_t padded_h = gh + kGlyphPaddingPx * 2;

    auto try_pack = [&](AtlasPage& page, int32_t& px, int32_t& py) -> bool {
        if (padded_w > page.width || padded_h > page.height) return false;
        if (page.cursor_x + padded_w <= page.width && page.cursor_y + padded_h <= page.height) {
            px = page.cursor_x;
            py = page.cursor_y;
            page.cursor_x += padded_w;
            page.shelf_h   = std::max(page.shelf_h, padded_h);
            return true;
        }
        const int32_t next_y = page.cursor_y + page.shelf_h;
        if (next_y + padded_h <= page.height) {
            page.cursor_x = padded_w;
            page.cursor_y = next_y;
            page.shelf_h  = padded_h;
            px = 0;
            py = next_y;
            return true;
        }
        return false;
    };

    int32_t page_idx = -1;
    int32_t pack_x = 0;
    int32_t pack_y = 0;

    for (size_t i = 0; i < font.pages.size(); ++i) {
        if (try_pack(font.pages[i], pack_x, pack_y)) {
            page_idx = static_cast<int32_t>(i);
            break;
        }
    }

    if (page_idx < 0) {
        const int32_t dim = std::clamp(next_pow2(std::max({kBaseAtlasSize, padded_w, padded_h})),
                                       kBaseAtlasSize, kMaxAtlasSize);
        if (padded_w > dim || padded_h > dim) return false;

        AtlasPage page;
        page.width  = dim;
        page.height = dim;
        // Initialize every pixel to opaque-white RGB with 0 alpha: (255, 255, 255, 0)
        // so GPU bilinear filtering never introduces dark halos around glyph edges.
        page.pixels.resize(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u, 0xFFu);
        for (size_t i = 3; i < page.pixels.size(); i += 4) {
            page.pixels[i] = 0x00u;
        }

        if (!try_pack(page, pack_x, pack_y)) return false;
        page_idx = static_cast<int32_t>(font.pages.size());
        font.pages.push_back(std::move(page));
    }

    AtlasPage& page = font.pages[static_cast<size_t>(page_idx)];
    const int32_t u = pack_x + kGlyphPaddingPx;
    const int32_t v = pack_y + kGlyphPaddingPx;

    for (int32_t gy = 0; gy < gh; ++gy) {
        const uint8_t* src_row = alpha_buf + static_cast<size_t>(gy) * static_cast<size_t>(gw);
        uint8_t* dst_row = page.pixels.data() +
                           (static_cast<size_t>(v + gy) * static_cast<size_t>(page.width) + static_cast<size_t>(u)) * 4u;
        for (int32_t gx = 0; gx < gw; ++gx) {
            dst_row[static_cast<size_t>(gx) * 4u + 3u] = src_row[gx];
        }
    }

    page.dirty = true;
    out_page = page_idx;
    out_u    = u;
    out_v    = v;
    return true;
}

const FontAtlasManager::GlyphInfo* FontAtlasManager::get_or_rasterize_glyph(FontEntry& font, uint32_t cp) {
    if (auto it = font.glyphs.find(cp); it != font.glyphs.end()) {
        return &it->second;
    }

    if (!ensure_scratch_surface(std::max(128, font.size_px * 4))) {
        return nullptr;
    }

    HDC dc = static_cast<HDC>(mem_dc_);
    wchar_t wbuf[2] = {};
    const int wlen = encode_utf16_cp(cp, wbuf);

    // Choose primary font if it supports the glyph; otherwise walk fallback families.
    HFONT chosen_font = static_cast<HFONT>(font.primary_hfont);
    HGDIOBJ prev_font = SelectObject(dc, chosen_font);

    if (wlen == 1 && cp > 0x20 && !font_has_bmp_glyph(dc, wbuf[0])) {
        ensure_fallback_fonts(font);
        for (void* fh : font.fallback_hfonts) {
            HFONT cand = static_cast<HFONT>(fh);
            SelectObject(dc, cand);
            if (font_has_bmp_glyph(dc, wbuf[0])) {
                chosen_font = cand;
                break;
            }
        }
        SelectObject(dc, chosen_font);
    }

    // Measure horizontal advance width.
    int32_t advance = 0;
    ABC abc{};
    if (wlen == 1 && GetCharABCWidthsW(dc, cp, cp, &abc)) {
        advance = abc.abcA + static_cast<int32_t>(abc.abcB) + abc.abcC;
    } else {
        SIZE sz{};
        if (GetTextExtentPoint32W(dc, wbuf, wlen, &sz)) {
            advance = sz.cx;
        }
    }

    // Clear working sub-region of scratch DIB to black.
    const int32_t work_dim = std::min(scratch_dim_, std::max(64, font.size_px * 4));
    for (int32_t y = 0; y < work_dim; ++y) {
        std::memset(scratch_bits_ + static_cast<size_t>(y) * static_cast<size_t>(scratch_dim_),
                    0, static_cast<size_t>(work_dim) * sizeof(uint32_t));
    }

    const int32_t pad      = std::max(16, font.size_px);
    const int32_t origin_x = std::min(pad, work_dim / 3);
    const int32_t line_top = std::min(pad, work_dim / 4);
    const int32_t origin_y = line_top + font.ascent;

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    SetTextAlign(dc, TA_BASELINE | TA_LEFT);
    ExtTextOutW(dc, origin_x, origin_y, 0, nullptr, wbuf, static_cast<UINT>(wlen), nullptr);
    GdiFlush();

    SelectObject(dc, prev_font);

    // Find tight non-zero bounding box in the rendered scratch surface.
    int32_t min_x = work_dim;
    int32_t min_y = work_dim;
    int32_t max_x = -1;
    int32_t max_y = -1;

    for (int32_t y = 0; y < work_dim; ++y) {
        const uint32_t* row = scratch_bits_ + static_cast<size_t>(y) * static_cast<size_t>(scratch_dim_);
        for (int32_t x = 0; x < work_dim; ++x) {
            if ((row[x] & 0x00FFFFFFu) != 0) {
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
                if (y < min_y) min_y = y;
                if (y > max_y) max_y = y;
            }
        }
    }

    GlyphInfo info;
    info.advance = std::max<int32_t>(0, advance);

    if (max_x >= min_x && max_y >= min_y) {
        const int32_t gw = max_x - min_x + 1;
        const int32_t gh = max_y - min_y + 1;
        std::vector<uint8_t> alpha(static_cast<size_t>(gw) * static_cast<size_t>(gh));

        for (int32_t gy = 0; gy < gh; ++gy) {
            const uint32_t* src_row = scratch_bits_ +
                                      static_cast<size_t>(min_y + gy) * static_cast<size_t>(scratch_dim_);
            uint8_t* dst_row = alpha.data() + static_cast<size_t>(gy) * static_cast<size_t>(gw);
            for (int32_t gx = 0; gx < gw; ++gx) {
                const uint32_t px = src_row[min_x + gx];
                const uint8_t r = static_cast<uint8_t>((px >> 16) & 0xFFu);
                const uint8_t g = static_cast<uint8_t>((px >> 8) & 0xFFu);
                const uint8_t b = static_cast<uint8_t>(px & 0xFFu);
                dst_row[gx] = std::max({r, g, b});
            }
        }

        int32_t page_idx = -1;
        int32_t u = 0;
        int32_t v = 0;
        if (pack_glyph_into_atlas(font, gw, gh, alpha.data(), page_idx, u, v)) {
            info.page_index = page_idx;
            info.u          = u;
            info.v          = v;
            info.w          = gw;
            info.h          = gh;
            info.offset_x   = min_x - origin_x;
            info.offset_y   = min_y - line_top;
            if (info.advance <= 0) {
                info.advance = std::max(gw, (max_x - origin_x) + 1);
            }
        }
    }

    auto [it, _] = font.glyphs.emplace(cp, info);
    return &it->second;
}

bool FontAtlasManager::flush_dirty_pages(FontEntry& font) {
    if (!runtime_) return false;
    bool has_dirty = false;
    for (const auto& p : font.pages) {
        if (p.dirty) { has_dirty = true; break; }
    }
    if (!has_dirty) return true;

    if (!ensure_cache_dir()) return false;

    const std::string font_tag = (font.handle < 0) ? "def" : std::to_string(font.handle);

    for (size_t i = 0; i < font.pages.size(); ++i) {
        AtlasPage& page = font.pages[i];
        if (!page.dirty) continue;

        if (page.png_path.empty()) {
            page.png_path = cache_dir_ / utf8_to_wide("f" + font_tag + "_p" + std::to_string(i) + ".png");
        }

        size_t png_len = 0;
        void* png_mem = tdefl_write_image_to_png_file_in_memory_ex(
            page.pixels.data(), page.width, page.height, 4, &png_len, MZ_BEST_SPEED, MZ_FALSE);
        if (!png_mem || png_len == 0) {
            if (png_mem) mz_free(png_mem);
            log_warn("FontAtlas", "PNG encoding failed for atlas page");
            return false;
        }

        bool wrote = false;
        {
            std::ofstream fout(page.png_path, std::ios::binary | std::ios::trunc);
            if (fout) {
                fout.write(static_cast<const char*>(png_mem), static_cast<std::streamsize>(png_len));
                wrote = fout.good();
            }
        }
        mz_free(png_mem);
        if (!wrote) {
            log_warn("FontAtlas", "Failed to write atlas PNG: " + wide_to_utf8(page.png_path.wstring()));
            return false;
        }

        const std::string path_utf8 = wide_to_utf8(page.png_path.wstring());
        if (page.sprite_id < 0) {
            // sprite_add(fname, imgnumb, removeback, smooth, xorig, yorig)
            GMValue args[6] = {
                GMValue::make_string(path_utf8),
                GMValue::make_real(1.0),
                GMValue::make_real(0.0),
                GMValue::make_real(0.0),
                GMValue::make_real(0.0),
                GMValue::make_real(0.0),
            };
            auto res = runtime_->call_builtin("sprite_add", args);
            if (!res || res->as_int32(-1) < 0) {
                log_warn("FontAtlas", "sprite_add failed for atlas PNG: " + path_utf8);
                return false;
            }
            page.sprite_id = res->as_int32(-1);
        } else if (runtime_->has_builtin("sprite_replace")) {
            // sprite_replace(ind, fname, imgnumb, removeback, smooth, xorig, yorig)
            GMValue args[7] = {
                GMValue::make_real(static_cast<double>(page.sprite_id)),
                GMValue::make_string(path_utf8),
                GMValue::make_real(1.0),
                GMValue::make_real(0.0),
                GMValue::make_real(0.0),
                GMValue::make_real(0.0),
                GMValue::make_real(0.0),
            };
            runtime_->call_builtin("sprite_replace", args);
        } else {
            // Fallback when sprite_replace is unavailable: recreate sprite.
            GMValue del_arg = GMValue::make_real(static_cast<double>(page.sprite_id));
            runtime_->call_builtin("sprite_delete", std::span(&del_arg, 1));
            page.sprite_id = -1;

            GMValue args[6] = {
                GMValue::make_string(path_utf8),
                GMValue::make_real(1.0),
                GMValue::make_real(0.0),
                GMValue::make_real(0.0),
                GMValue::make_real(0.0),
                GMValue::make_real(0.0),
            };
            auto res = runtime_->call_builtin("sprite_add", args);
            if (!res || res->as_int32(-1) < 0) return false;
            page.sprite_id = res->as_int32(-1);
        }

        page.dirty = false;
    }

    return true;
}

void FontAtlasManager::draw_text(double x, double y, std::string_view utf8_text) {
    if (!runtime_ || utf8_text.empty()) return;

    FontEntry* font = resolve_active_font();
    if (!font) return;

    const auto cps = decode_utf8(utf8_text);
    if (cps.empty()) return;

    // Split into lines and pre-rasterize all unique glyphs before flushing dirty atlas pages once.
    struct LineSpan {
        size_t start = 0;
        size_t count = 0;
        double width = 0.0;
    };

    const GlyphInfo* space_glyph = get_or_rasterize_glyph(*font, ' ');
    const int32_t tab_advance    = std::max(1, (space_glyph ? space_glyph->advance : font->size_px / 2) * 4);

    std::vector<LineSpan> lines;
    LineSpan cur{0, 0, 0.0};

    for (size_t i = 0; i < cps.size(); ++i) {
        const uint32_t cp = cps[i];
        if (cp == '\r') {
            continue;
        }
        if (cp == '\n') {
            lines.push_back(cur);
            cur = LineSpan{i + 1, 0, 0.0};
            continue;
        }
        if (cur.count == 0) {
            cur.start = i;
        }
        cur.count = (i - cur.start) + 1;
        if (cp == '\t') {
            cur.width += tab_advance;
        } else if (cp >= 0x20) {
            if (const GlyphInfo* g = get_or_rasterize_glyph(*font, cp)) {
                cur.width += g->advance;
            }
        }
    }
    lines.push_back(cur);

    if (!flush_dirty_pages(*font)) return;

    // Inherit current GML draw state (color, alpha, halign, valign).
    double color = 16777215.0; // c_white fallback
    if (auto v = runtime_->call_builtin("draw_get_color", {})) {
        color = v->as_real(16777215.0);
    }
    double alpha = 1.0;
    if (auto v = runtime_->call_builtin("draw_get_alpha", {})) {
        alpha = v->as_real(1.0);
    }
    if (alpha <= 0.0) return;

    int32_t halign = 0; // fa_left
    if (auto v = runtime_->get_draw_halign()) {
        halign = static_cast<int32_t>(std::lround(*v));
    }
    int32_t valign = 0; // fa_top
    if (auto v = runtime_->get_draw_valign()) {
        valign = static_cast<int32_t>(std::lround(*v));
    }

    const double line_h  = static_cast<double>(font->line_height);
    const double total_h = static_cast<double>(lines.size()) * line_h;

    double start_y = y;
    if (valign == 1)      start_y = y - total_h * 0.5; // fa_middle
    else if (valign == 2) start_y = y - total_h;       // fa_bottom

    GMValue draw_args[12];
    draw_args[1]  = GMValue::make_real(0.0);  // subimg
    draw_args[8]  = GMValue::make_real(1.0);  // xscale
    draw_args[9]  = GMValue::make_real(1.0);  // yscale
    draw_args[10] = GMValue::make_real(color);
    draw_args[11] = GMValue::make_real(alpha);

    // Resolve one active instance once per draw_text() when outside an event / gm.with() context
    // so GMS2 2024+ draw_sprite_part_ext does not repeat instance lookup on every glyph.
    void* scoped_self = IGMRuntime::current_self_ptr();
    int32_t scoped_self_id = IGMRuntime::current_self_id();
    if (!scoped_self) {
        GMValue find_args[2] = {GMValue::make_real(-3.0), GMValue::make_real(0.0)};
        if (auto found = runtime_->call_builtin("instance_find", find_args)) {
            const int32_t inst_id = found->as_int32(-4);
            if (inst_id >= 100000) {
                if (void* ptr = runtime_->find_instance_ptr(inst_id)) {
                    scoped_self    = ptr;
                    scoped_self_id = inst_id;
                }
            }
        }
    }
    IGMRuntime::ScopedInstanceContext draw_inst_guard(
        scoped_self, IGMRuntime::current_other_ptr(), scoped_self_id, IGMRuntime::current_other_id());

    for (size_t li = 0; li < lines.size(); ++li) {
        const LineSpan& ln = lines[li];
        double pen_x = x;
        if (halign == 1)      pen_x = x - ln.width * 0.5; // fa_center
        else if (halign == 2) pen_x = x - ln.width;       // fa_right

        const double line_y = std::floor(start_y + static_cast<double>(li) * line_h + 0.5);
        pen_x = std::floor(pen_x + 0.5);

        const size_t end = ln.start + ln.count;
        for (size_t i = ln.start; i < end; ++i) {
            const uint32_t cp = cps[i];
            if (cp == '\r') continue;
            if (cp == '\t') {
                pen_x += tab_advance;
                continue;
            }
            if (cp < 0x20) continue;

            const auto git = font->glyphs.find(cp);
            if (git == font->glyphs.end()) continue;
            const GlyphInfo& g = git->second;

            if (g.page_index >= 0 && g.w > 0 && g.h > 0 &&
                static_cast<size_t>(g.page_index) < font->pages.size()) {
                const int32_t spr_id = font->pages[static_cast<size_t>(g.page_index)].sprite_id;
                if (spr_id >= 0) {
                    draw_args[0] = GMValue::make_real(static_cast<double>(spr_id));
                    draw_args[2] = GMValue::make_real(static_cast<double>(g.u));
                    draw_args[3] = GMValue::make_real(static_cast<double>(g.v));
                    draw_args[4] = GMValue::make_real(static_cast<double>(g.w));
                    draw_args[5] = GMValue::make_real(static_cast<double>(g.h));
                    draw_args[6] = GMValue::make_real(pen_x + static_cast<double>(g.offset_x));
                    draw_args[7] = GMValue::make_real(line_y + static_cast<double>(g.offset_y));
                    runtime_->call_builtin("draw_sprite_part_ext", draw_args);
                }
            }
            pen_x += static_cast<double>(g.advance);
        }
    }
}

double FontAtlasManager::string_width(std::string_view utf8_text) {
    if (utf8_text.empty()) return 0.0;
    FontEntry* font = resolve_active_font();
    if (!font) return 0.0;

    const auto cps = decode_utf8(utf8_text);
    const GlyphInfo* space_glyph = get_or_rasterize_glyph(*font, ' ');
    const int32_t tab_advance    = std::max(1, (space_glyph ? space_glyph->advance : font->size_px / 2) * 4);

    double max_w = 0.0;
    double cur_w = 0.0;
    for (uint32_t cp : cps) {
        if (cp == '\r') continue;
        if (cp == '\n') {
            if (cur_w > max_w) max_w = cur_w;
            cur_w = 0.0;
            continue;
        }
        if (cp == '\t') {
            cur_w += tab_advance;
        } else if (cp >= 0x20) {
            if (const GlyphInfo* g = get_or_rasterize_glyph(*font, cp)) {
                cur_w += g->advance;
            }
        }
    }
    return std::max(max_w, cur_w);
}

double FontAtlasManager::string_height(std::string_view utf8_text) {
    if (utf8_text.empty()) return 0.0;
    FontEntry* font = resolve_active_font();
    if (!font) return 0.0;

    int32_t lines = 1;
    for (char ch : utf8_text) {
        if (ch == '\n') ++lines;
    }
    return static_cast<double>(lines) * static_cast<double>(font->line_height);
}

} // namespace gmml
