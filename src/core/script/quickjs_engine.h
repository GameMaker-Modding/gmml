#pragma once

#include "core/script/script_engine.h"

#include <quickjs.h>

#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace gmml {

class QuickJsEngine final : public IScriptEngine {
public:
    QuickJsEngine() = default;
    ~QuickJsEngine() override;

    bool initialize(IGMRuntime* runtime, HookBus* hook_bus) override;
    void shutdown() override;

    bool load_mod(ModDescriptor& mod) override;
    void unload_all_mods() override;
    bool eval_repl(const std::string& code, std::string& out_result) override;
    void tick() override;

private:
    struct CallbackRecord {
        uint64_t    hook_id = 0;
        std::string owner;
        JSValue     fn = JS_UNDEFINED;
    };

    void install_globals();
    std::string format_js_error_value(JSContext* ctx, JSValueConst exc);
    std::string format_js_exception(JSContext* ctx);
    void invoke_void_callback(uint64_t hook_id);
    void invoke_room_callback(uint64_t hook_id, const RoomHookContext& room_ctx);
    void invoke_event_callback(uint64_t hook_id, EventHookContext& ev_ctx);
    void invoke_call_callback(uint64_t hook_id, BuiltinCallContext& call_ctx);

    static QuickJsEngine* from_ctx(JSContext* ctx);
    static GMValue js_to_gm(JSContext* ctx, JSValueConst v, int depth = 0);
    static JSValue gm_to_js(JSContext* ctx, const GMValue& v);

    // ES Module loader callbacks (sandboxed per mod directory)
    static char* js_module_normalize(JSContext* ctx, const char* module_base_name,
                                     const char* module_name, void* opaque);
    static JSModuleDef* js_module_loader(JSContext* ctx, const char* module_name,
                                         void* opaque, JSValueConst attributes);
    static int js_module_check_attrs(JSContext* ctx, void* opaque, JSValueConst attributes);

    // JS native callbacks
    static JSValue js_console_log(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic);
    static JSValue js_gm_runtime_prop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic);
    static JSValue js_gm_frame(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_call(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_has_builtin(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_get_global(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_set_global(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_get_builtin(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_set_builtin(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_get_var(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_set_var(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_get_var_names(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_find_asset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_instances(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_instance_create(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_instance_destroy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_with(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_font_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_font_delete(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_font_exists(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_draw_set_font(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_draw_get_font(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_draw_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_string_width(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_string_height(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_register_hook(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic);
    static JSValue js_gm_register_event_hook(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic);
    static JSValue js_gm_register_call_hook(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic);
    static JSValue js_gm_yyc_list(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_gm_off_hook(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_call_original_trampoline(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic);

    static JSValue js_fs_read_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_fs_write_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_fs_exists(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_fs_is_dir(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_fs_list_dir(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_fs_asset_path(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
    static JSValue js_fs_data_asset_path(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

    struct SandboxBridge {
        bool         junction_attempted = false;
        std::wstring junction_dir;
        std::wstring cache_dir;
    };

    std::string resolve_asset_for_engine(const std::filesystem::path& src_path,
                                         const std::filesystem::path& rel_from_root,
                                         const std::wstring& host_root_dir,
                                         const wchar_t* junction_name,
                                         const wchar_t* cache_name,
                                         SandboxBridge& bridge);
    void cleanup_asset_bridge();

    IGMRuntime*                               runtime_ = nullptr;
    HookBus*                                  hook_bus_ = nullptr;
    JSRuntime*                                js_rt_ = nullptr;
    JSContext*                                js_ctx_ = nullptr;
    std::string                               active_mod_id_ = "repl";
    std::wstring                              active_mod_dir_;
    std::wstring                              active_data_dir_;
    std::unordered_map<std::string, std::wstring> mod_dirs_;
    std::unordered_map<std::string, std::wstring> mod_data_dirs_;
    std::unordered_map<uint64_t, CallbackRecord>  callbacks_;

    SandboxBridge                             mods_bridge_;
    SandboxBridge                             data_bridge_;
};

} // namespace gmml
