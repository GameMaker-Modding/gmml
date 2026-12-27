#pragma once

#include "core/runtime.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gmml {

// On-demand Unicode glyph atlas renderer backed by Windows GDI rasterization and native
// GameMaker sprites (`sprite_add` / `sprite_replace` / `draw_sprite_part_ext`).
// Works uniformly across GM8.0, GM8.1/8.2, GMS1 (VM/YYC), and GMS2 (VM/YYC) in both
// world-space (`hook_draw_world`) and GUI-space (`hook_draw_gui`) draw hooks.
class FontAtlasManager {
public:
    FontAtlasManager() = default;
    ~FontAtlasManager();

    FontAtlasManager(const FontAtlasManager&) = delete;
    FontAtlasManager& operator=(const FontAtlasManager&) = delete;

    void initialize(IGMRuntime* runtime);
    void shutdown();

    // Creates a font from a Windows system font family name (e.g. "Microsoft YaHei")
    // or a local `.ttf`/`.otf`/`.ttc` file path (`font_file_path` non-empty when loading from file).
    // `size_px` is pixel height (DPI-independent). Returns a handle >= 1, or -1 on failure.
    int32_t font_add(std::string_view family_name,
                     int32_t size_px,
                     bool bold = false,
                     bool italic = false,
                     const std::filesystem::path& font_file_path = {});

    void font_delete(int32_t font_handle);
    bool font_exists(int32_t font_handle) const;

    // Active GMML font state (-1 selects the built-in default Unicode font).
    void set_current_font(int32_t font_handle);
    int32_t get_current_font() const { return current_font_; }

    // Draws UTF-8 text (supporting `\n`, current GML color/alpha/halign/valign, and active GMML font).
    void draw_text(double x, double y, std::string_view utf8_text);

    // Measures UTF-8 text using the active GMML font.
    double string_width(std::string_view utf8_text);
    double string_height(std::string_view utf8_text);

private:
    struct GlyphInfo {
        int32_t page_index = -1; // -1 for empty/whitespace glyphs
        int32_t u = 0;           // X inside atlas page (pixels)
        int32_t v = 0;           // Y inside atlas page (pixels)
        int32_t w = 0;           // Tight rasterized glyph width (pixels)
        int32_t h = 0;           // Tight rasterized glyph height (pixels)
        int32_t offset_x = 0;    // X offset from pen X to glyph left
        int32_t offset_y = 0;    // Y offset from line top to glyph top
        int32_t advance = 0;     // Horizontal pen advance (pixels)
    };

    struct AtlasPage {
        int32_t              width = 0;
        int32_t              height = 0;
        int32_t              cursor_x = 0;
        int32_t              cursor_y = 0;
        int32_t              shelf_h = 0;
        int32_t              sprite_id = -1;
        bool                 dirty = false;
        std::filesystem::path png_path;
        std::vector<uint8_t> pixels; // RGBA, background initialized to (255, 255, 255, 0)
    };

    struct FontEntry {
        int32_t                                  handle = -1;
        std::wstring                             family;
        std::wstring                             private_font_key; // canonical path if loaded from file
        int32_t                                  size_px = 14;
        bool                                     bold = false;
        bool                                     italic = false;
        int32_t                                  ascent = 12;
        int32_t                                  descent = 3;
        int32_t                                  line_height = 16;
        void*                                    primary_hfont = nullptr;   // HFONT
        std::vector<void*>                       fallback_hfonts;           // lazily created HFONTs
        bool                                     fallbacks_created = false;
        std::vector<AtlasPage>                   pages;
        std::unordered_map<uint32_t, GlyphInfo>  glyphs;
    };

    struct PrivateFontRef {
        std::wstring path;
        int32_t      ref_count = 0;
    };

    FontEntry* resolve_active_font();
    FontEntry* ensure_default_font();
    int32_t create_font_internal(const std::wstring& family,
                                 int32_t size_px,
                                 bool bold,
                                 bool italic,
                                 const std::wstring& private_font_key,
                                 bool is_default);

    void destroy_font_entry(FontEntry& entry, bool delete_engine_sprites);
    void ensure_fallback_fonts(FontEntry& font);
    bool ensure_scratch_surface(int32_t min_dim);
    bool ensure_cache_dir();

    const GlyphInfo* get_or_rasterize_glyph(FontEntry& font, uint32_t cp);
    bool pack_glyph_into_atlas(FontEntry& font, int32_t gw, int32_t gh,
                               const uint8_t* alpha_buf, int32_t& out_page, int32_t& out_u, int32_t& out_v);
    bool flush_dirty_pages(FontEntry& font);

    IGMRuntime*                                        runtime_ = nullptr;
    int32_t                                            next_handle_ = 1;
    int32_t                                            current_font_ = -1;
    std::unique_ptr<FontEntry>                         default_font_;
    std::unordered_map<int32_t, std::unique_ptr<FontEntry>> fonts_;
    std::unordered_map<std::wstring, PrivateFontRef>   private_fonts_;

    std::filesystem::path                              cache_dir_;
    bool                                               cache_dir_ready_ = false;

    // Reusable GDI scratch surface for glyph rasterization.
    void*                                              mem_dc_ = nullptr;       // HDC
    void*                                              scratch_bmp_ = nullptr;  // HBITMAP
    void*                                              old_bmp_ = nullptr;      // HGDIOBJ
    uint32_t*                                          scratch_bits_ = nullptr;
    int32_t                                            scratch_dim_ = 0;
};

} // namespace gmml
