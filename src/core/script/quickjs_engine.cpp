#include "core/script/quickjs_engine.h"

#include "common/log.h"
#include "core/core_app.h"
#include "core/script/gml_constants.h"

#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>

namespace gmml {

namespace {

struct ActiveCallBridge {
    BuiltinCallContext* ctx = nullptr;
    JSValue             ctx_obj = JS_UNDEFINED;
    bool                has_orig_result = false;
    GMValue             last_orig_result;
};

thread_local std::vector<ActiveCallBridge*> t_active_call_bridges;

bool is_path_within_dir(const std::filesystem::path& candidate_canon,
                        const std::filesystem::path& root_canon) {
    auto c = candidate_canon.wstring();
    auto r = root_canon.wstring();
    while (r.size() > 1 && (r.back() == L'\\' || r.back() == L'/')) {
        if (r.size() == 3 && r[1] == L':') break; // keep drive root "C:\"
        r.pop_back();
    }
    if (c.size() < r.size()) return false;
    for (size_t i = 0; i < r.size(); ++i) {
        if (towlower(c[i]) != towlower(r[i])) return false;
    }
    if (c.size() == r.size()) return true;
    return r.back() == L'\\' || r.back() == L'/' || c[r.size()] == L'\\' || c[r.size()] == L'/';
}

bool resolve_sandbox_path(const std::wstring& base_dir, const std::string& rel_utf8,
                          std::filesystem::path& out_path, bool allow_root = false) {
    if (base_dir.empty()) return false;
    std::error_code ec;
    std::filesystem::path base = std::filesystem::weakly_canonical(std::filesystem::path(base_dir), ec);
    if (ec) return false;
    if (rel_utf8.empty()) {
        if (!allow_root) return false;
        out_path = base;
        return true;
    }
    std::filesystem::path rel_p(utf8_to_wide(rel_utf8));
    if (rel_p.is_absolute() || rel_p.has_root_name() || rel_p.has_root_directory()) {
        return false;
    }
    std::filesystem::path candidate = std::filesystem::weakly_canonical(base / rel_p, ec);
    if (ec || !is_path_within_dir(candidate, base)) {
        return false; // Prevent directory traversal outside sandbox root
    }
    out_path = candidate;
    return true;
}

bool read_utf8_file(const std::filesystem::path& path, std::string& out) {
    std::ifstream fin(path, std::ios::binary);
    if (!fin) return false;
    std::ostringstream ss;
    ss << fin.rdbuf();
    out = ss.str();
    // Strip optional UTF-8 BOM.
    if (out.size() >= 3 &&
        static_cast<unsigned char>(out[0]) == 0xEF &&
        static_cast<unsigned char>(out[1]) == 0xBB &&
        static_cast<unsigned char>(out[2]) == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

bool ends_with_ci(std::string_view str, std::string_view suffix) {
    if (str.size() < suffix.size()) return false;
    const size_t off = str.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        unsigned char a = static_cast<unsigned char>(str[off + i]);
        unsigned char b = static_cast<unsigned char>(suffix[i]);
        if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

int json_module_init(JSContext* ctx, JSModuleDef* m) {
    JSValue val = JS_GetModulePrivateValue(ctx, m);
    return JS_SetModuleExport(ctx, m, "default", val);
}

bool set_module_import_meta(JSContext* ctx, JSModuleDef* m, const char* module_name, bool is_main) {
    JSValue meta = JS_GetImportMeta(ctx, m);
    if (JS_IsException(meta)) return false;
    std::string url;
    const std::string_view sv(module_name ? module_name : "");
    if (sv.rfind("data:", 0) == 0) {
        url = std::string("gmml-data://") + std::string(sv.substr(5));
    } else {
        url = std::string("gmml://") + std::string(sv);
    }
    JS_DefinePropertyValueStr(ctx, meta, "url", JS_NewString(ctx, url.c_str()), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, meta, "main", JS_NewBool(ctx, is_main ? 1 : 0), JS_PROP_C_W_E);
    JS_FreeValue(ctx, meta);
    return true;
}

} // namespace

QuickJsEngine::~QuickJsEngine() {
    shutdown();
}

QuickJsEngine* QuickJsEngine::from_ctx(JSContext* ctx) {
    return static_cast<QuickJsEngine*>(JS_GetContextOpaque(ctx));
}

bool QuickJsEngine::initialize(IGMRuntime* runtime, HookBus* hook_bus) {
    shutdown();
    runtime_  = runtime;
    hook_bus_ = hook_bus;

    js_rt_ = JS_NewRuntime();
    if (!js_rt_) return false;
    JS_SetMemoryLimit(js_rt_, 64 * 1024 * 1024);
    JS_SetMaxStackSize(js_rt_, 1024 * 1024);

    js_ctx_ = JS_NewContext(js_rt_);
    if (!js_ctx_) {
        JS_FreeRuntime(js_rt_);
        js_rt_ = nullptr;
        return false;
    }

    JS_SetContextOpaque(js_ctx_, this);
    JS_SetModuleLoaderFunc2(js_rt_, js_module_normalize, js_module_loader, js_module_check_attrs, this);
    install_globals();
    return true;
}

void QuickJsEngine::shutdown() {
    unload_all_mods();
    cleanup_asset_bridge();
    if (js_ctx_) {
        JS_FreeContext(js_ctx_);
        js_ctx_ = nullptr;
    }
    if (js_rt_) {
        JS_FreeRuntime(js_rt_);
        js_rt_ = nullptr;
    }
    mod_dirs_.clear();
    mod_data_dirs_.clear();
}

void QuickJsEngine::unload_all_mods() {
    if (hook_bus_) {
        for (const auto& [id, _] : callbacks_) {
            hook_bus_->remove_by_id(id);
        }
    }
    if (js_ctx_) {
        for (auto& [_, rec] : callbacks_) {
            JS_FreeValue(js_ctx_, rec.fn);
        }
    }
    callbacks_.clear();
}

std::string QuickJsEngine::format_js_error_value(JSContext* ctx, JSValueConst exc) {
    std::string out;
    const char* msg = JS_ToCString(ctx, exc);
    if (msg) {
        out = msg;
        JS_FreeCString(ctx, msg);
    }
    if (JS_IsError(exc)) {
        JSValue stack = JS_GetPropertyStr(ctx, exc, "stack");
        if (!JS_IsUndefined(stack)) {
            const char* s = JS_ToCString(ctx, stack);
            if (s) {
                out += "\n";
                out += s;
                JS_FreeCString(ctx, s);
            }
        }
        JS_FreeValue(ctx, stack);
    }
    return out;
}

std::string QuickJsEngine::format_js_exception(JSContext* ctx) {
    JSValue exc = JS_GetException(ctx);
    std::string out = format_js_error_value(ctx, exc);
    JS_FreeValue(ctx, exc);
    return out;
}

int QuickJsEngine::js_module_check_attrs(JSContext* ctx, void*, JSValueConst attributes) {
    JSPropertyEnum* tab = nullptr;
    uint32_t len = 0;
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, attributes, JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK) < 0) {
        return -1;
    }
    int ret = 0;
    for (uint32_t i = 0; i < len; ++i) {
        size_t slen = 0;
        const char* key = JS_AtomToCStringLen(ctx, &slen, tab[i].atom);
        if (!key) {
            ret = -1;
            break;
        }
        if (!(slen == 4 && std::memcmp(key, "type", 4) == 0)) {
            JS_ThrowTypeError(ctx, "Unsupported import attribute '%s'", key);
            ret = -1;
        }
        JS_FreeCString(ctx, key);
        if (ret < 0) break;
    }
    JS_FreePropertyEnum(ctx, tab, len);
    return ret;
}

char* QuickJsEngine::js_module_normalize(JSContext* ctx, const char* module_base_name,
                                         const char* module_name, void* opaque) {
    auto* self = static_cast<QuickJsEngine*>(opaque);
    if (!self || !module_base_name || !module_name || module_name[0] == '\0') {
        JS_ThrowReferenceError(ctx, "Invalid module specifier");
        return nullptr;
    }

    std::string_view base_sv(module_base_name);
    const bool base_is_data = (base_sv.rfind("data:", 0) == 0);
    if (base_is_data) {
        base_sv.remove_prefix(5);
    }

    const size_t slash = base_sv.find('/');
    if (slash == std::string_view::npos) {
        JS_ThrowReferenceError(ctx, "Cannot import '%s' outside a mod module", module_name);
        return nullptr;
    }

    const std::string mod_id(base_sv.substr(0, slash));
    const std::string_view spec(module_name);
    const bool spec_is_data = (spec.rfind("data:", 0) == 0);
    const bool is_relative =
        !spec_is_data && (
            spec == "." || spec == ".." ||
            spec.rfind("./", 0) == 0 || spec.rfind("../", 0) == 0 ||
            spec.rfind(".\\", 0) == 0 || spec.rfind("..\\", 0) == 0);

    if (!spec_is_data && !is_relative) {
        JS_ThrowReferenceError(
            ctx,
            "Cannot import '%s': only relative imports ('./...' or '../...') or 'data:...' imports within the same mod are supported",
            module_name);
        return nullptr;
    }

    const bool target_is_data = spec_is_data || base_is_data;
    const auto& root_map = target_is_data ? self->mod_data_dirs_ : self->mod_dirs_;
    auto it = root_map.find(mod_id);
    if (it == root_map.end()) {
        JS_ThrowReferenceError(ctx, "Unknown mod context '%s' while importing '%s'", mod_id.c_str(), module_name);
        return nullptr;
    }

    std::error_code ec;
    const auto sandbox_root = std::filesystem::weakly_canonical(std::filesystem::path(it->second), ec);
    if (ec) {
        JS_ThrowReferenceError(ctx, "Cannot resolve mod root while importing '%s'", module_name);
        return nullptr;
    }

    std::filesystem::path raw_target;
    if (spec_is_data) {
        const std::string_view sub = spec.substr(5);
        if (sub.empty()) {
            JS_ThrowReferenceError(ctx, "Empty 'data:' module specifier");
            return nullptr;
        }
        const std::filesystem::path sub_p(utf8_to_wide(std::string(sub)));
        if (sub_p.is_absolute() || sub_p.has_root_name() || sub_p.has_root_directory()) {
            JS_ThrowReferenceError(ctx, "Import '%s' escapes mod data directory '%s'", module_name, mod_id.c_str());
            return nullptr;
        }
        raw_target = sandbox_root / sub_p;
    } else {
        const std::filesystem::path base_rel(utf8_to_wide(std::string(base_sv.substr(slash + 1))));
        const std::filesystem::path base_dir = (sandbox_root / base_rel).parent_path();
        raw_target = base_dir / utf8_to_wide(std::string(spec));
    }

    auto try_candidate = [&](const std::filesystem::path& p, std::filesystem::path& out_canon) -> bool {
        std::error_code cec;
        if (!std::filesystem::is_regular_file(p, cec) || cec) return false;
        auto canon = std::filesystem::weakly_canonical(p, cec);
        if (cec || !is_path_within_dir(canon, sandbox_root)) return false;
        out_canon = std::move(canon);
        return true;
    };

    std::filesystem::path resolved;
    const bool found =
        try_candidate(raw_target, resolved) ||
        try_candidate(std::filesystem::path(raw_target.wstring() + L".js"), resolved) ||
        try_candidate(std::filesystem::path(raw_target.wstring() + L".mjs"), resolved) ||
        try_candidate(raw_target / L"index.js", resolved) ||
        try_candidate(raw_target / L"index.mjs", resolved);

    if (!found) {
        std::error_code tec;
        auto attempted = std::filesystem::weakly_canonical(raw_target, tec);
        if (!tec && !is_path_within_dir(attempted, sandbox_root)) {
            JS_ThrowReferenceError(
                ctx, "Import '%s' escapes mod %s directory '%s'",
                module_name, target_is_data ? "data" : "", mod_id.c_str());
        } else {
            JS_ThrowReferenceError(ctx, "Cannot find module '%s' imported from '%s'", module_name, module_base_name);
        }
        return nullptr;
    }

    const auto rel = std::filesystem::relative(resolved, sandbox_root, ec);
    if (ec || rel.empty()) {
        JS_ThrowReferenceError(ctx, "Failed to normalize module '%s'", module_name);
        return nullptr;
    }

    const std::string canonical_name =
        (target_is_data ? "data:" : "") + mod_id + "/" + wide_to_utf8(rel.generic_wstring());
    char* out = static_cast<char*>(js_malloc(ctx, canonical_name.size() + 1));
    if (!out) return nullptr;
    std::memcpy(out, canonical_name.c_str(), canonical_name.size() + 1);
    return out;
}

JSModuleDef* QuickJsEngine::js_module_loader(JSContext* ctx, const char* module_name,
                                             void* opaque, JSValueConst attributes) {
    auto* self = static_cast<QuickJsEngine*>(opaque);
    if (!self || !module_name) {
        JS_ThrowReferenceError(ctx, "Invalid module name");
        return nullptr;
    }

    std::string_view name_sv(module_name);
    const bool is_data = (name_sv.rfind("data:", 0) == 0);
    if (is_data) {
        name_sv.remove_prefix(5);
    }

    const size_t slash = name_sv.find('/');
    if (slash == std::string_view::npos) {
        JS_ThrowReferenceError(ctx, "Invalid canonical module name '%s'", module_name);
        return nullptr;
    }

    const std::string mod_id(name_sv.substr(0, slash));
    const auto& root_map = is_data ? self->mod_data_dirs_ : self->mod_dirs_;
    auto it = root_map.find(mod_id);
    if (it == root_map.end()) {
        JS_ThrowReferenceError(ctx, "Unknown mod '%s' for module '%s'", mod_id.c_str(), module_name);
        return nullptr;
    }

    std::error_code ec;
    const auto sandbox_root = std::filesystem::weakly_canonical(std::filesystem::path(it->second), ec);
    const auto full_path = std::filesystem::weakly_canonical(
        sandbox_root / utf8_to_wide(std::string(name_sv.substr(slash + 1))), ec);
    if (ec || !is_path_within_dir(full_path, sandbox_root)) {
        JS_ThrowReferenceError(ctx, "Module '%s' escapes mod sandbox directory", module_name);
        return nullptr;
    }

    std::string source;
    if (!read_utf8_file(full_path, source)) {
        JS_ThrowReferenceError(ctx, "Could not read module '%s'", module_name);
        return nullptr;
    }

    bool load_as_json = ends_with_ci(name_sv, ".json");
    if (!JS_IsUndefined(attributes)) {
        JSValue type_v = JS_GetPropertyStr(ctx, attributes, "type");
        if (JS_IsException(type_v)) return nullptr;
        if (JS_IsString(type_v)) {
            const char* t = JS_ToCString(ctx, type_v);
            if (!t) {
                JS_FreeValue(ctx, type_v);
                return nullptr;
            }
            if (std::strcmp(t, "json") == 0) {
                load_as_json = true;
            } else {
                JS_ThrowTypeError(ctx, "Unsupported module import type '%s'", t);
                JS_FreeCString(ctx, t);
                JS_FreeValue(ctx, type_v);
                return nullptr;
            }
            JS_FreeCString(ctx, t);
        }
        JS_FreeValue(ctx, type_v);
    }

    if (load_as_json) {
        JSValue parsed = JS_ParseJSON(ctx, source.c_str(), source.size(), module_name);
        if (JS_IsException(parsed)) return nullptr;
        JSModuleDef* m = JS_NewCModule(ctx, module_name, json_module_init);
        if (!m) {
            JS_FreeValue(ctx, parsed);
            return nullptr;
        }
        JS_AddModuleExport(ctx, m, "default");
        JS_SetModulePrivateValue(ctx, m, parsed);
        return m;
    }

    JSValue func_val = JS_Eval(ctx, source.c_str(), source.size(), module_name,
                               JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(func_val)) {
        return nullptr;
    }

    auto* m = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(func_val));
    if (!set_module_import_meta(ctx, m, module_name, false)) {
        JS_FreeValue(ctx, func_val);
        return nullptr;
    }
    // The module is already registered in QuickJS's loaded_modules list; release the local tag handle.
    JS_FreeValue(ctx, func_val);
    return m;
}

bool QuickJsEngine::load_mod(ModDescriptor& mod) {
    if (!js_ctx_) {
        mod.last_error = "QuickJS context not initialized";
        return false;
    }

    const auto entry_path = std::filesystem::path(mod.mod_dir) / utf8_to_wide(mod.entry_file);
    std::string source;
    if (!read_utf8_file(entry_path, source)) {
        mod.last_error = "Cannot open entry file: " + wide_to_utf8(entry_path.wstring());
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(mod.data_dir, ec);
    const auto mod_root   = std::filesystem::weakly_canonical(std::filesystem::path(mod.mod_dir), ec);
    const auto entry_canon = std::filesystem::weakly_canonical(entry_path, ec);
    std::string rel_entry = mod.entry_file;
    if (!ec && is_path_within_dir(entry_canon, mod_root)) {
        const auto rel = std::filesystem::relative(entry_canon, mod_root, ec);
        if (!ec && !rel.empty()) {
            rel_entry = wide_to_utf8(rel.generic_wstring());
        }
    }

    mod_dirs_[mod.id]      = mod.mod_dir;
    mod_data_dirs_[mod.id] = mod.data_dir;

    const std::string  prev_owner    = active_mod_id_;
    const std::wstring prev_mod_dir  = active_mod_dir_;
    const std::wstring prev_data_dir = active_data_dir_;
    active_mod_id_   = mod.id;
    active_mod_dir_  = mod.mod_dir;
    active_data_dir_ = mod.data_dir;

    auto restore_active = [&]() {
        active_mod_id_   = prev_owner;
        active_mod_dir_  = prev_mod_dir;
        active_data_dir_ = prev_data_dir;
    };

    // Compile and evaluate as a standard ES Module so each mod has its own top-level scope,
    // exact line numbers in stack traces, and native `import` / `export` across files in the same mod.
    const std::string module_name = mod.id + "/" + rel_entry;
    JSValue func_val = JS_Eval(js_ctx_, source.c_str(), source.size(), module_name.c_str(),
                               JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(func_val)) {
        mod.last_error = format_js_exception(js_ctx_);
        restore_active();
        return false;
    }

    if (JS_ResolveModule(js_ctx_, func_val) < 0) {
        mod.last_error = format_js_exception(js_ctx_);
        JS_FreeValue(js_ctx_, func_val);
        restore_active();
        return false;
    }

    auto* m = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(func_val));
    if (!set_module_import_meta(js_ctx_, m, module_name.c_str(), true)) {
        mod.last_error = format_js_exception(js_ctx_);
        JS_FreeValue(js_ctx_, func_val);
        restore_active();
        return false;
    }

    JSValue res = JS_EvalFunction(js_ctx_, func_val);
    if (JS_IsException(res)) {
        mod.last_error = format_js_exception(js_ctx_);
        restore_active();
        return false;
    }

    // Drain microtasks while active_mod_* is still bound to this mod.
    tick();

    bool ok = true;
    if (JS_IsPromise(res)) {
        JS_PromiseMarkAsHandled(js_ctx_, res);
        if (JS_PromiseState(js_ctx_, res) == JS_PROMISE_REJECTED) {
            JSValue reason = JS_PromiseResult(js_ctx_, res);
            mod.last_error = format_js_error_value(js_ctx_, reason);
            JS_FreeValue(js_ctx_, reason);
            ok = false;
        }
    }
    JS_FreeValue(js_ctx_, res);
    restore_active();
    return ok;
}

bool QuickJsEngine::eval_repl(const std::string& code, std::string& out_result) {
    if (!js_ctx_) {
        out_result = "QuickJS context not initialized";
        return false;
    }
    JSValue res = JS_Eval(js_ctx_, code.c_str(), code.size(), "<repl>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(res)) {
        out_result = format_js_exception(js_ctx_);
        JS_FreeValue(js_ctx_, res);
        return false;
    }
    const char* s = JS_ToCString(js_ctx_, res);
    out_result = s ? s : "undefined";
    if (s) JS_FreeCString(js_ctx_, s);
    JS_FreeValue(js_ctx_, res);
    tick();
    return true;
}

void QuickJsEngine::tick() {
    if (!js_rt_) return;
    JSContext* pctx = nullptr;
    int status = 0;
    while ((status = JS_ExecutePendingJob(js_rt_, &pctx)) > 0) {
        // Drain Promise microtasks
    }
    if (status < 0 && pctx) {
        log_error("QuickJS", "Unhandled promise rejection: " + format_js_exception(pctx));
    }
}

void QuickJsEngine::invoke_void_callback(uint64_t hook_id) {
    if (!js_ctx_) return;
    auto it = callbacks_.find(hook_id);
    if (it == callbacks_.end()) return;

    const std::string  prev_owner    = active_mod_id_;
    const std::wstring prev_mod_dir  = active_mod_dir_;
    const std::wstring prev_data_dir = active_data_dir_;
    active_mod_id_ = it->second.owner;
    if (auto mit = mod_dirs_.find(active_mod_id_); mit != mod_dirs_.end()) {
        active_mod_dir_ = mit->second;
    }
    if (auto dit = mod_data_dirs_.find(active_mod_id_); dit != mod_data_dirs_.end()) {
        active_data_dir_ = dit->second;
    }

    JSValue fn = JS_DupValue(js_ctx_, it->second.fn);
    JSValue ret = JS_Call(js_ctx_, fn, JS_UNDEFINED, 0, nullptr);
    if (JS_IsException(ret)) {
        log_error(active_mod_id_, "JS callback error: " + format_js_exception(js_ctx_));
    } else {
        tick();
        if (JS_IsPromise(ret)) {
            JS_PromiseMarkAsHandled(js_ctx_, ret);
            if (JS_PromiseState(js_ctx_, ret) == JS_PROMISE_REJECTED) {
                JSValue reason = JS_PromiseResult(js_ctx_, ret);
                log_error(active_mod_id_, "JS async callback error: " + format_js_error_value(js_ctx_, reason));
                JS_FreeValue(js_ctx_, reason);
            }
        }
    }
    JS_FreeValue(js_ctx_, ret);
    JS_FreeValue(js_ctx_, fn);

    active_mod_id_   = prev_owner;
    active_mod_dir_  = prev_mod_dir;
    active_data_dir_ = prev_data_dir;
}

void QuickJsEngine::invoke_room_callback(uint64_t hook_id, const RoomHookContext& room_ctx) {
    if (!js_ctx_) return;
    auto it = callbacks_.find(hook_id);
    if (it == callbacks_.end()) return;

    const std::string  prev_owner    = active_mod_id_;
    const std::wstring prev_mod_dir  = active_mod_dir_;
    const std::wstring prev_data_dir = active_data_dir_;
    active_mod_id_ = it->second.owner;
    if (auto mit = mod_dirs_.find(active_mod_id_); mit != mod_dirs_.end()) {
        active_mod_dir_ = mit->second;
    }
    if (auto dit = mod_data_dirs_.find(active_mod_id_); dit != mod_data_dirs_.end()) {
        active_data_dir_ = dit->second;
    }

    JSValue arg = JS_NewInt32(js_ctx_, room_ctx.room_id);

    JSValue fn = JS_DupValue(js_ctx_, it->second.fn);
    JSValue ret = JS_Call(js_ctx_, fn, JS_UNDEFINED, 1, &arg);
    if (JS_IsException(ret)) {
        log_error(active_mod_id_, "JS room callback error: " + format_js_exception(js_ctx_));
    } else {
        tick();
        if (JS_IsPromise(ret)) {
            JS_PromiseMarkAsHandled(js_ctx_, ret);
            if (JS_PromiseState(js_ctx_, ret) == JS_PROMISE_REJECTED) {
                JSValue reason = JS_PromiseResult(js_ctx_, ret);
                log_error(active_mod_id_, "JS async room callback error: " + format_js_error_value(js_ctx_, reason));
                JS_FreeValue(js_ctx_, reason);
            }
        }
    }
    JS_FreeValue(js_ctx_, ret);
    JS_FreeValue(js_ctx_, fn);
    JS_FreeValue(js_ctx_, arg);

    active_mod_id_   = prev_owner;
    active_mod_dir_  = prev_mod_dir;
    active_data_dir_ = prev_data_dir;
}

void QuickJsEngine::invoke_event_callback(uint64_t hook_id, EventHookContext& ev_ctx) {
    if (!js_ctx_) return;
    auto it = callbacks_.find(hook_id);
    if (it == callbacks_.end()) return;

    const std::string  prev_owner    = active_mod_id_;
    const std::wstring prev_mod_dir  = active_mod_dir_;
    const std::wstring prev_data_dir = active_data_dir_;
    active_mod_id_ = it->second.owner;
    if (auto mit = mod_dirs_.find(active_mod_id_); mit != mod_dirs_.end()) {
        active_mod_dir_ = mit->second;
    }
    if (auto dit = mod_data_dirs_.find(active_mod_id_); dit != mod_data_dirs_.end()) {
        active_data_dir_ = dit->second;
    }

    JSValue arg = JS_NewObject(js_ctx_);
    JS_SetPropertyStr(js_ctx_, arg, "self",         JS_NewInt32(js_ctx_, ev_ctx.self_id));
    JS_SetPropertyStr(js_ctx_, arg, "other",        JS_NewInt32(js_ctx_, ev_ctx.other_id));
    JS_SetPropertyStr(js_ctx_, arg, "object_index", JS_NewInt32(js_ctx_, ev_ctx.object_index));
    JS_SetPropertyStr(js_ctx_, arg, "event_type",   JS_NewInt32(js_ctx_, ev_ctx.event_type));
    JS_SetPropertyStr(js_ctx_, arg, "event_number", JS_NewInt32(js_ctx_, ev_ctx.event_number));
    JS_SetPropertyStr(js_ctx_, arg, "cancel",       JS_NewBool(js_ctx_, ev_ctx.cancel ? 1 : 0));

    JSValue fn = JS_DupValue(js_ctx_, it->second.fn);
    JSValue ret = JS_Call(js_ctx_, fn, JS_UNDEFINED, 1, &arg);
    if (JS_IsException(ret)) {
        log_error(active_mod_id_, "JS event hook error: " + format_js_exception(js_ctx_));
    } else {
        if (JS_IsBool(ret) && JS_ToBool(js_ctx_, ret) == 0) {
            ev_ctx.cancel = true;
        }
        JSValue cancel_v = JS_GetPropertyStr(js_ctx_, arg, "cancel");
        if (JS_ToBool(js_ctx_, cancel_v) != 0) {
            ev_ctx.cancel = true;
        }
        JS_FreeValue(js_ctx_, cancel_v);
    }

    JS_FreeValue(js_ctx_, ret);
    JS_FreeValue(js_ctx_, fn);
    JS_FreeValue(js_ctx_, arg);

    tick();
    active_mod_id_   = prev_owner;
    active_mod_dir_  = prev_mod_dir;
    active_data_dir_ = prev_data_dir;
}

JSValue QuickJsEngine::js_call_original_trampoline(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    if (magic < 0 || static_cast<size_t>(magic) >= t_active_call_bridges.size()) {
        return JS_ThrowInternalError(ctx, "call_original() is no longer active");
    }
    ActiveCallBridge* bridge = t_active_call_bridges[static_cast<size_t>(magic)];
    if (!bridge || !bridge->ctx || !bridge->ctx->call_original) {
        return JS_UNDEFINED;
    }

    std::vector<GMValue> call_args;
    if (argc > 0) {
        call_args.reserve(static_cast<size_t>(argc));
        for (int i = 0; i < argc; ++i) {
            call_args.push_back(js_to_gm(ctx, argv[i]));
        }
    } else {
        // Default to current (possibly mutated) ctx.args array.
        JSValue js_args = JS_GetPropertyStr(ctx, bridge->ctx_obj, "args");
        if (JS_IsArray(js_args)) {
            JSValue len_v = JS_GetPropertyStr(ctx, js_args, "length");
            uint32_t len = 0;
            JS_ToUint32(ctx, &len, len_v);
            JS_FreeValue(ctx, len_v);
            call_args.reserve(len);
            for (uint32_t i = 0; i < len; ++i) {
                JSValue elem = JS_GetPropertyUint32(ctx, js_args, i);
                call_args.push_back(js_to_gm(ctx, elem));
                JS_FreeValue(ctx, elem);
            }
        } else {
            call_args = bridge->ctx->args;
        }
        JS_FreeValue(ctx, js_args);
    }

    GMValue res = bridge->ctx->call_original(call_args);
    bridge->has_orig_result  = true;
    bridge->last_orig_result = res;
    return gm_to_js(ctx, res);
}

void QuickJsEngine::invoke_call_callback(uint64_t hook_id, BuiltinCallContext& call_ctx) {
    if (!js_ctx_) return;
    auto it = callbacks_.find(hook_id);
    if (it == callbacks_.end()) return;

    const std::string  prev_owner    = active_mod_id_;
    const std::wstring prev_mod_dir  = active_mod_dir_;
    const std::wstring prev_data_dir = active_data_dir_;
    active_mod_id_ = it->second.owner;
    if (auto mit = mod_dirs_.find(active_mod_id_); mit != mod_dirs_.end()) {
        active_mod_dir_ = mit->second;
    }
    if (auto dit = mod_data_dirs_.find(active_mod_id_); dit != mod_data_dirs_.end()) {
        active_data_dir_ = dit->second;
    }

    JSValue arg = JS_NewObject(js_ctx_);
    JS_SetPropertyStr(js_ctx_, arg, "name",   JS_NewString(js_ctx_, call_ctx.name.c_str()));
    JS_SetPropertyStr(js_ctx_, arg, "self",   JS_NewInt32(js_ctx_, call_ctx.self_id));
    JS_SetPropertyStr(js_ctx_, arg, "other",  JS_NewInt32(js_ctx_, call_ctx.other_id));
    JS_SetPropertyStr(js_ctx_, arg, "cancel", JS_NewBool(js_ctx_, call_ctx.cancel ? 1 : 0));

    JSValue js_args = JS_NewArray(js_ctx_);
    for (uint32_t i = 0; i < static_cast<uint32_t>(call_ctx.args.size()); ++i) {
        JS_SetPropertyUint32(js_ctx_, js_args, i, gm_to_js(js_ctx_, call_ctx.args[i]));
    }
    JS_SetPropertyStr(js_ctx_, arg, "args", js_args);

    ActiveCallBridge bridge;
    bridge.ctx     = &call_ctx;
    bridge.ctx_obj = arg;
    const int bridge_idx = static_cast<int>(t_active_call_bridges.size());
    t_active_call_bridges.push_back(&bridge);

    JS_SetPropertyStr(js_ctx_, arg, "call_original",
                      JS_NewCFunctionMagic(js_ctx_, js_call_original_trampoline, "call_original",
                                           0, JS_CFUNC_generic_magic, bridge_idx));

    JSValue fn = JS_DupValue(js_ctx_, it->second.fn);
    JSValue ret = JS_Call(js_ctx_, fn, JS_UNDEFINED, 1, &arg);

    t_active_call_bridges.pop_back();

    if (JS_IsException(ret)) {
        log_error(active_mod_id_, "JS call hook (" + call_ctx.name + ") error: " + format_js_exception(js_ctx_));
    } else {
        // Sync any in-place edits made to ctx.args back to BuiltinCallContext::args.
        JSValue updated_args = JS_GetPropertyStr(js_ctx_, arg, "args");
        if (JS_IsArray(updated_args)) {
            JSValue len_v = JS_GetPropertyStr(js_ctx_, updated_args, "length");
            uint32_t len = 0;
            JS_ToUint32(js_ctx_, &len, len_v);
            JS_FreeValue(js_ctx_, len_v);
            call_ctx.args.clear();
            call_ctx.args.reserve(len);
            for (uint32_t i = 0; i < len; ++i) {
                JSValue elem = JS_GetPropertyUint32(js_ctx_, updated_args, i);
                call_ctx.args.push_back(js_to_gm(js_ctx_, elem));
                JS_FreeValue(js_ctx_, elem);
            }
        }
        JS_FreeValue(js_ctx_, updated_args);

        JSValue cancel_v = JS_GetPropertyStr(js_ctx_, arg, "cancel");
        if (JS_ToBool(js_ctx_, cancel_v) != 0) {
            call_ctx.cancel = true;
        }
        JS_FreeValue(js_ctx_, cancel_v);

        if (call_ctx.called_original) {
            call_ctx.result = !JS_IsUndefined(ret)
                                  ? js_to_gm(js_ctx_, ret)
                                  : (bridge.has_orig_result ? bridge.last_orig_result : GMValue::make_undefined());
        } else if (call_ctx.cancel) {
            call_ctx.result = js_to_gm(js_ctx_, ret);
        }
    }

    JS_FreeValue(js_ctx_, ret);
    JS_FreeValue(js_ctx_, fn);
    JS_FreeValue(js_ctx_, arg);

    tick();
    active_mod_id_   = prev_owner;
    active_mod_dir_  = prev_mod_dir;
    active_data_dir_ = prev_data_dir;
}

// ============================================================================
// JS <-> GMValue conversion
// ============================================================================

GMValue QuickJsEngine::js_to_gm(JSContext* ctx, JSValueConst v, int depth) {
    if (JS_IsUndefined(v) || JS_IsNull(v)) return GMValue::make_undefined();
    if (JS_IsBool(v)) return GMValue::make_bool(JS_ToBool(ctx, v) != 0);
    if (JS_IsNumber(v)) {
        double d = 0.0;
        JS_ToFloat64(ctx, &d, v);
        return GMValue::make_real(d);
    }
    if (JS_IsString(v)) {
        const char* s = JS_ToCString(ctx, v);
        std::string out = s ? s : "";
        if (s) JS_FreeCString(ctx, s);
        return GMValue::make_string(std::move(out));
    }
    if (JS_IsArray(v)) {
        std::vector<GMValue> elems;
        if (depth >= 8) return GMValue::make_array(std::move(elems));
        JSValue len_v = JS_GetPropertyStr(ctx, v, "length");
        uint32_t len = 0;
        JS_ToUint32(ctx, &len, len_v);
        JS_FreeValue(ctx, len_v);
        elems.reserve(len);
        for (uint32_t i = 0; i < len; ++i) {
            JSValue item = JS_GetPropertyUint32(ctx, v, i);
            elems.push_back(js_to_gm(ctx, item, depth + 1));
            JS_FreeValue(ctx, item);
        }
        return GMValue::make_array(std::move(elems));
    }
    return GMValue::make_undefined();
}

JSValue QuickJsEngine::gm_to_js(JSContext* ctx, const GMValue& v) {
    switch (v.kind) {
        case GMValue::Kind::Undefined: return JS_UNDEFINED;
        case GMValue::Kind::Real:      return JS_NewFloat64(ctx, v.real_val);
        case GMValue::Kind::Int64:     return JS_NewInt64(ctx, v.int_val);
        case GMValue::Kind::Bool:      return JS_NewBool(ctx, v.bool_val ? 1 : 0);
        case GMValue::Kind::String:    return JS_NewStringLen(ctx, v.str_val.c_str(), v.str_val.size());
        case GMValue::Kind::Pointer:   return JS_NewInt64(ctx, static_cast<int64_t>(v.ptr_val));
        case GMValue::Kind::Array: {
            JSValue arr = JS_NewArray(ctx);
            for (uint32_t i = 0; i < static_cast<uint32_t>(v.arr_val.size()); ++i) {
                JS_SetPropertyUint32(ctx, arr, i, gm_to_js(ctx, v.arr_val[i]));
            }
            return arr;
        }
    }
    return JS_UNDEFINED;
}

// ============================================================================
// JS Bindings Installation
// ============================================================================

void QuickJsEngine::install_globals() {
    JSValue global = JS_GetGlobalObject(js_ctx_);

    // console
    JSValue console_obj = JS_NewObject(js_ctx_);
    JS_SetPropertyStr(js_ctx_, console_obj, "debug", JS_NewCFunctionMagic(js_ctx_, js_console_log, "debug", 1, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(js_ctx_, console_obj, "log",   JS_NewCFunctionMagic(js_ctx_, js_console_log, "log",   1, JS_CFUNC_generic_magic, 1));
    JS_SetPropertyStr(js_ctx_, console_obj, "info",  JS_NewCFunctionMagic(js_ctx_, js_console_log, "info",  1, JS_CFUNC_generic_magic, 1));
    JS_SetPropertyStr(js_ctx_, console_obj, "warn",  JS_NewCFunctionMagic(js_ctx_, js_console_log, "warn",  1, JS_CFUNC_generic_magic, 2));
    JS_SetPropertyStr(js_ctx_, console_obj, "error", JS_NewCFunctionMagic(js_ctx_, js_console_log, "error", 1, JS_CFUNC_generic_magic, 3));
    JS_SetPropertyStr(js_ctx_, global, "console", console_obj);

    // gm (GML snake_case style)
    JSValue gm_obj = JS_NewObject(js_ctx_);
    JS_SetPropertyStr(js_ctx_, gm_obj, "runtime_kind",               JS_NewCFunctionMagic(js_ctx_, js_gm_runtime_prop, "runtime_kind",       0, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(js_ctx_, gm_obj, "runtime_arch",               JS_NewCFunctionMagic(js_ctx_, js_gm_runtime_prop, "runtime_arch",       0, JS_CFUNC_generic_magic, 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "exe_name",                   JS_NewCFunctionMagic(js_ctx_, js_gm_runtime_prop, "exe_name",           0, JS_CFUNC_generic_magic, 2));
    JS_SetPropertyStr(js_ctx_, gm_obj, "builtin_count",              JS_NewCFunctionMagic(js_ctx_, js_gm_runtime_prop, "builtin_count",      0, JS_CFUNC_generic_magic, 3));
    JS_SetPropertyStr(js_ctx_, gm_obj, "yyc_function_count",         JS_NewCFunctionMagic(js_ctx_, js_gm_runtime_prop, "yyc_function_count", 0, JS_CFUNC_generic_magic, 4));
    JS_SetPropertyStr(js_ctx_, gm_obj, "frame_count",                JS_NewCFunction(js_ctx_, js_gm_frame, "frame_count", 0));
    JS_SetPropertyStr(js_ctx_, gm_obj, "call",                       JS_NewCFunction(js_ctx_, js_gm_call, "call", 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "builtin_exists",             JS_NewCFunction(js_ctx_, js_gm_has_builtin, "builtin_exists", 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "variable_global_get",        JS_NewCFunction(js_ctx_, js_gm_get_global, "variable_global_get", 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "variable_global_set",        JS_NewCFunction(js_ctx_, js_gm_set_global, "variable_global_set", 2));
    JS_SetPropertyStr(js_ctx_, gm_obj, "variable_builtin_get",       JS_NewCFunction(js_ctx_, js_gm_get_builtin, "variable_builtin_get", 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "variable_builtin_set",       JS_NewCFunction(js_ctx_, js_gm_set_builtin, "variable_builtin_set", 2));
    JS_SetPropertyStr(js_ctx_, gm_obj, "variable_instance_get",      JS_NewCFunction(js_ctx_, js_gm_get_var, "variable_instance_get", 2));
    JS_SetPropertyStr(js_ctx_, gm_obj, "variable_instance_set",      JS_NewCFunction(js_ctx_, js_gm_set_var, "variable_instance_set", 3));
    JS_SetPropertyStr(js_ctx_, gm_obj, "variable_instance_get_names",JS_NewCFunction(js_ctx_, js_gm_get_var_names, "variable_instance_get_names", 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "asset_get_index",            JS_NewCFunction(js_ctx_, js_gm_find_asset, "asset_get_index", 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "instance_list",              JS_NewCFunction(js_ctx_, js_gm_instances, "instance_list", 0));
    JS_SetPropertyStr(js_ctx_, gm_obj, "instance_create",            JS_NewCFunction(js_ctx_, js_gm_instance_create, "instance_create", 3));
    JS_SetPropertyStr(js_ctx_, gm_obj, "instance_destroy",           JS_NewCFunction(js_ctx_, js_gm_instance_destroy, "instance_destroy", 0));
    JS_SetPropertyStr(js_ctx_, gm_obj, "with",                       JS_NewCFunction(js_ctx_, js_gm_with, "with", 2));
    JS_SetPropertyStr(js_ctx_, gm_obj, "font_add",                   JS_NewCFunction(js_ctx_, js_gm_font_add, "font_add", 2));
    JS_SetPropertyStr(js_ctx_, gm_obj, "font_delete",                JS_NewCFunction(js_ctx_, js_gm_font_delete, "font_delete", 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "font_exists",                JS_NewCFunction(js_ctx_, js_gm_font_exists, "font_exists", 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "draw_set_font",              JS_NewCFunction(js_ctx_, js_gm_draw_set_font, "draw_set_font", 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "draw_get_font",              JS_NewCFunction(js_ctx_, js_gm_draw_get_font, "draw_get_font", 0));
    JS_SetPropertyStr(js_ctx_, gm_obj, "draw_text",                  JS_NewCFunction(js_ctx_, js_gm_draw_text, "draw_text", 3));
    JS_SetPropertyStr(js_ctx_, gm_obj, "string_width",               JS_NewCFunction(js_ctx_, js_gm_string_width, "string_width", 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "string_height",              JS_NewCFunction(js_ctx_, js_gm_string_height, "string_height", 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "hook_step_pre",              JS_NewCFunctionMagic(js_ctx_, js_gm_register_hook, "hook_step_pre",   1, JS_CFUNC_generic_magic, static_cast<int>(HookPhase::StepPre)));
    JS_SetPropertyStr(js_ctx_, gm_obj, "hook_step_post",             JS_NewCFunctionMagic(js_ctx_, js_gm_register_hook, "hook_step_post",  1, JS_CFUNC_generic_magic, static_cast<int>(HookPhase::StepPost)));
    JS_SetPropertyStr(js_ctx_, gm_obj, "hook_draw_world",            JS_NewCFunctionMagic(js_ctx_, js_gm_register_hook, "hook_draw_world", 1, JS_CFUNC_generic_magic, static_cast<int>(HookPhase::DrawWorld)));
    JS_SetPropertyStr(js_ctx_, gm_obj, "hook_draw_gui",              JS_NewCFunctionMagic(js_ctx_, js_gm_register_hook, "hook_draw_gui",   1, JS_CFUNC_generic_magic, static_cast<int>(HookPhase::DrawGui)));
    JS_SetPropertyStr(js_ctx_, gm_obj, "hook_room_start",            JS_NewCFunctionMagic(js_ctx_, js_gm_register_hook, "hook_room_start", 1, JS_CFUNC_generic_magic, static_cast<int>(HookPhase::RoomStart)));
    JS_SetPropertyStr(js_ctx_, gm_obj, "hook_room_end",              JS_NewCFunctionMagic(js_ctx_, js_gm_register_hook, "hook_room_end",   1, JS_CFUNC_generic_magic, static_cast<int>(HookPhase::RoomEnd)));
    JS_SetPropertyStr(js_ctx_, gm_obj, "hook_event_pre",             JS_NewCFunctionMagic(js_ctx_, js_gm_register_event_hook, "hook_event_pre",  4, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(js_ctx_, gm_obj, "hook_event_post",            JS_NewCFunctionMagic(js_ctx_, js_gm_register_event_hook, "hook_event_post", 4, JS_CFUNC_generic_magic, 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "hook_builtin",               JS_NewCFunctionMagic(js_ctx_, js_gm_register_call_hook,  "hook_builtin",    2, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(js_ctx_, gm_obj, "hook_yyc",                   JS_NewCFunctionMagic(js_ctx_, js_gm_register_call_hook,  "hook_yyc",        2, JS_CFUNC_generic_magic, 1));
    JS_SetPropertyStr(js_ctx_, gm_obj, "yyc_function_list",          JS_NewCFunction(js_ctx_, js_gm_yyc_list, "yyc_function_list", 0));
    JS_SetPropertyStr(js_ctx_, gm_obj, "hook_remove",                JS_NewCFunction(js_ctx_, js_gm_off_hook, "hook_remove", 1));
    JS_SetPropertyStr(js_ctx_, global, "gm", gm_obj);

    // fs (sandboxed to active mod's data/<mod_id>/ folder + asset bridges for GMS sandbox)
    JSValue fs_obj = JS_NewObject(js_ctx_);
    JS_SetPropertyStr(js_ctx_, fs_obj, "read_text",       JS_NewCFunction(js_ctx_, js_fs_read_text, "read_text", 1));
    JS_SetPropertyStr(js_ctx_, fs_obj, "write_text",      JS_NewCFunction(js_ctx_, js_fs_write_text, "write_text", 2));
    JS_SetPropertyStr(js_ctx_, fs_obj, "exists",          JS_NewCFunction(js_ctx_, js_fs_exists, "exists", 1));
    JS_SetPropertyStr(js_ctx_, fs_obj, "is_dir",          JS_NewCFunction(js_ctx_, js_fs_is_dir, "is_dir", 0));
    JS_SetPropertyStr(js_ctx_, fs_obj, "list_dir",        JS_NewCFunction(js_ctx_, js_fs_list_dir, "list_dir", 0));
    JS_SetPropertyStr(js_ctx_, fs_obj, "asset_path",      JS_NewCFunction(js_ctx_, js_fs_asset_path, "asset_path", 1));
    JS_SetPropertyStr(js_ctx_, fs_obj, "data_asset_path", JS_NewCFunction(js_ctx_, js_fs_data_asset_path, "data_asset_path", 1));
    JS_SetPropertyStr(js_ctx_, global, "fs", fs_obj);

    // Register all built-in GML numeric constants directly onto globalThis.
    for (const auto& c : kGmlConstants) {
        JS_SetPropertyStr(js_ctx_, global, c.name, JS_NewFloat64(js_ctx_, c.value));
    }

    JS_FreeValue(js_ctx_, global);

    // Install cached `gml` Proxy so scripts can invoke any built-in GML function directly:
    //   gml.draw_text(16, 14, "hello");
    //   gml.draw_sprite_ext(spr, img, x, y, 1, 1, 0, c_white, 0.5);
    static constexpr const char kBootstrapJs[] =
        "(() => {"
        "  const cache = Object.create(null);"
        "  globalThis.gml = new Proxy(cache, {"
        "    get(target, prop) {"
        "      if (typeof prop !== 'string') return undefined;"
        "      let fn = target[prop];"
        "      if (!fn) {"
        "        fn = (...args) => gm.call(prop, ...args);"
        "        target[prop] = fn;"
        "      }"
        "      return fn;"
        "    }"
        "  });"
        "})();";
    JSValue boot = JS_Eval(js_ctx_, kBootstrapJs, sizeof(kBootstrapJs) - 1, "<bootstrap>", JS_EVAL_TYPE_GLOBAL);
    JS_FreeValue(js_ctx_, boot);
}

// ============================================================================
// JS Native Method Implementations
// ============================================================================

JSValue QuickJsEngine::js_console_log(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    auto* self = from_ctx(ctx);
    std::string line;
    for (int i = 0; i < argc; ++i) {
        if (i > 0) line.push_back(' ');
        const char* s = JS_ToCString(ctx, argv[i]);
        if (s) {
            line += s;
            JS_FreeCString(ctx, s);
        }
    }
    const auto level = static_cast<LogLevel>(magic);
    log_write(level, self ? self->active_mod_id_ : "JS", line);
    return JS_UNDEFINED;
}

JSValue QuickJsEngine::js_gm_runtime_prop(JSContext* ctx, JSValueConst, int, JSValueConst*, int magic) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_) {
        return (magic == 3 || magic == 4) ? JS_NewInt64(ctx, 0) : JS_NewString(ctx, "");
    }
    auto info = self->runtime_->get_info();
    switch (magic) {
        case 0: return JS_NewString(ctx, gm_runtime_kind_name(info.kind));
        case 1: return JS_NewString(ctx, pe_arch_name(info.arch));
        case 2: return JS_NewString(ctx, info.exe_name.c_str());
        case 3: return JS_NewInt64(ctx, static_cast<int64_t>(info.builtin_count));
        case 4: return JS_NewInt64(ctx, static_cast<int64_t>(info.yyc_func_count));
        default: return JS_UNDEFINED;
    }
}

JSValue QuickJsEngine::js_gm_frame(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    return JS_NewInt64(ctx, static_cast<int64_t>(CoreApp::instance().frame_count()));
}

JSValue QuickJsEngine::js_gm_call(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 1) return JS_UNDEFINED;
    const char* name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_UNDEFINED;

    std::vector<GMValue> args;
    args.reserve(static_cast<size_t>(argc - 1));
    for (int i = 1; i < argc; ++i) {
        args.push_back(js_to_gm(ctx, argv[i]));
    }
    auto res = self->runtime_->call_builtin(name, args);
    JS_FreeCString(ctx, name);
    return res ? gm_to_js(ctx, *res) : JS_UNDEFINED;
}

JSValue QuickJsEngine::js_gm_has_builtin(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 1) return JS_FALSE;
    const char* name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_FALSE;
    bool has = self->runtime_->has_builtin(name);
    JS_FreeCString(ctx, name);
    return JS_NewBool(ctx, has ? 1 : 0);
}

namespace {

std::vector<int32_t> parse_js_array_indices(JSContext* ctx, int argc, JSValueConst* argv, int start_arg) {
    std::vector<int32_t> indices;
    for (int i = start_arg; i < argc; ++i) {
        if (JS_IsUndefined(argv[i]) || JS_IsNull(argv[i])) continue;
        int32_t idx = -1;
        JS_ToInt32(ctx, &idx, argv[i]);
        indices.push_back(idx);
    }
    return indices;
}

} // namespace

JSValue QuickJsEngine::js_gm_get_global(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 1) return JS_UNDEFINED;
    const char* name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_UNDEFINED;
    auto indices = parse_js_array_indices(ctx, argc, argv, 1);
    auto res = self->runtime_->get_global_var(name, std::span<const int32_t>(indices));
    JS_FreeCString(ctx, name);
    return res ? gm_to_js(ctx, *res) : JS_UNDEFINED;
}

JSValue QuickJsEngine::js_gm_set_global(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 2) return JS_FALSE;
    const char* name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_FALSE;
    auto indices = parse_js_array_indices(ctx, argc, argv, 2);
    bool ok = self->runtime_->set_global_var(name, js_to_gm(ctx, argv[1]), std::span<const int32_t>(indices));
    JS_FreeCString(ctx, name);
    return JS_NewBool(ctx, ok ? 1 : 0);
}

JSValue QuickJsEngine::js_gm_get_builtin(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 1) return JS_UNDEFINED;
    const char* name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_UNDEFINED;
    int32_t arr_idx = -1;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JS_ToInt32(ctx, &arr_idx, argv[1]);
    }
    auto res = self->runtime_->get_builtin_var(name, arr_idx);
    JS_FreeCString(ctx, name);
    return res ? gm_to_js(ctx, *res) : JS_UNDEFINED;
}

JSValue QuickJsEngine::js_gm_set_builtin(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 2) return JS_FALSE;
    const char* name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_FALSE;
    int32_t arr_idx = -1;
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        JS_ToInt32(ctx, &arr_idx, argv[2]);
    }
    bool ok = self->runtime_->set_builtin_var(name, js_to_gm(ctx, argv[1]), arr_idx);
    JS_FreeCString(ctx, name);
    return JS_NewBool(ctx, ok ? 1 : 0);
}

JSValue QuickJsEngine::js_gm_get_var(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 2) return JS_UNDEFINED;
    int32_t inst_id = -1;
    JS_ToInt32(ctx, &inst_id, argv[0]);
    const char* name = JS_ToCString(ctx, argv[1]);
    if (!name) return JS_UNDEFINED;
    auto indices = parse_js_array_indices(ctx, argc, argv, 2);
    auto res = self->runtime_->get_instance_var(inst_id, name, std::span<const int32_t>(indices));
    JS_FreeCString(ctx, name);
    return res ? gm_to_js(ctx, *res) : JS_UNDEFINED;
}

JSValue QuickJsEngine::js_gm_set_var(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 3) return JS_FALSE;
    int32_t inst_id = -1;
    JS_ToInt32(ctx, &inst_id, argv[0]);
    const char* name = JS_ToCString(ctx, argv[1]);
    if (!name) return JS_FALSE;
    auto indices = parse_js_array_indices(ctx, argc, argv, 3);
    bool ok = self->runtime_->set_instance_var(inst_id, name, js_to_gm(ctx, argv[2]), std::span<const int32_t>(indices));
    JS_FreeCString(ctx, name);
    return JS_NewBool(ctx, ok ? 1 : 0);
}

JSValue QuickJsEngine::js_gm_get_var_names(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 1) return JS_NewArray(ctx);
    int32_t inst_id = -1;
    JS_ToInt32(ctx, &inst_id, argv[0]);
    auto names = self->runtime_->get_instance_var_names(inst_id);
    JSValue arr = JS_NewArray(ctx);
    for (uint32_t i = 0; i < static_cast<uint32_t>(names.size()); ++i) {
        JS_SetPropertyUint32(ctx, arr, i, JS_NewString(ctx, names[i].c_str()));
    }
    return arr;
}

JSValue QuickJsEngine::js_gm_find_asset(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 1) return JS_NewInt32(ctx, -1);
    const char* name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_NewInt32(ctx, -1);
    int32_t idx = self->runtime_->find_asset_index(name);
    JS_FreeCString(ctx, name);
    return JS_NewInt32(ctx, idx);
}

JSValue QuickJsEngine::js_gm_instances(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_) return JS_NewArray(ctx);
    int32_t target = -3; // all
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (JS_IsString(argv[0])) {
            const char* name = JS_ToCString(ctx, argv[0]);
            if (name) {
                target = self->runtime_->find_asset_index(name);
                JS_FreeCString(ctx, name);
                if (target < 0) return JS_NewArray(ctx);
            }
        } else {
            JS_ToInt32(ctx, &target, argv[0]);
        }
    }
    auto ids = self->runtime_->list_instance_ids(target);
    JSValue arr = JS_NewArray(ctx);
    for (uint32_t i = 0; i < static_cast<uint32_t>(ids.size()); ++i) {
        JS_SetPropertyUint32(ctx, arr, i, JS_NewInt32(ctx, ids[i]));
    }
    return arr;
}

JSValue QuickJsEngine::js_gm_instance_create(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 3) {
        return JS_NewInt32(ctx, -4); // noone
    }

    double x = 0.0;
    double y = 0.0;
    JS_ToFloat64(ctx, &x, argv[0]);
    JS_ToFloat64(ctx, &y, argv[1]);

    int32_t obj_id = -1;
    if (JS_IsString(argv[2])) {
        const char* name = JS_ToCString(ctx, argv[2]);
        if (name) {
            obj_id = self->runtime_->find_asset_index(name);
            JS_FreeCString(ctx, name);
        }
    } else if (JS_IsNumber(argv[2])) {
        JS_ToInt32(ctx, &obj_id, argv[2]);
    }
    if (obj_id < 0) return JS_NewInt32(ctx, -4);

    const bool has_depth = (argc >= 4 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3]));
    double depth = 0.0;
    if (has_depth) {
        JS_ToFloat64(ctx, &depth, argv[3]);
    }

    const bool has_ic  = self->runtime_->has_builtin("instance_create");
    const bool has_icd = self->runtime_->has_builtin("instance_create_depth");

    std::optional<GMValue> res;
    if (!has_ic || (has_depth && has_icd)) {
        if (has_icd) {
            GMValue args[4] = {
                GMValue::make_real(x),
                GMValue::make_real(y),
                GMValue::make_real(depth),
                GMValue::make_real(static_cast<double>(obj_id)),
            };
            res = self->runtime_->call_builtin("instance_create_depth", std::span(args, 4));
        }
    } else {
        GMValue args[3] = {
            GMValue::make_real(x),
            GMValue::make_real(y),
            GMValue::make_real(static_cast<double>(obj_id)),
        };
        res = self->runtime_->call_builtin("instance_create", std::span(args, 3));
        if (has_depth && res && res->is_number()) {
            const int32_t created_id = res->as_int32(-4);
            if (created_id >= 100000) {
                self->runtime_->set_instance_var(created_id, "depth", GMValue::make_real(depth));
            }
        }
    }

    if (res && res->is_number()) {
        return JS_NewInt32(ctx, res->as_int32(-4));
    }
    return JS_NewInt32(ctx, -4);
}

JSValue QuickJsEngine::js_gm_instance_destroy(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_) return JS_UNDEFINED;

    int32_t target = -1; // default: self
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (JS_IsString(argv[0])) {
            const char* name = JS_ToCString(ctx, argv[0]);
            if (name) {
                target = self->runtime_->find_asset_index(name);
                JS_FreeCString(ctx, name);
            }
            if (target < 0) return JS_UNDEFINED;
        } else if (JS_IsNumber(argv[0])) {
            JS_ToInt32(ctx, &target, argv[0]);
        } else {
            return JS_UNDEFINED;
        }
    }

    bool execute_event = true;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        execute_event = (JS_ToBool(ctx, argv[1]) != 0);
    }

    self->runtime_->destroy_instance(target, execute_event);
    return JS_UNDEFINED;
}

JSValue QuickJsEngine::js_gm_with(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->runtime_ || argc < 2 || !JS_IsFunction(ctx, argv[1])) {
        return JS_ThrowTypeError(ctx, "gm.with(target, callback) expects a target and callback function");
    }

    int32_t target = -4; // noone
    if (JS_IsString(argv[0])) {
        const char* name = JS_ToCString(ctx, argv[0]);
        if (name) {
            target = self->runtime_->find_asset_index(name);
            JS_FreeCString(ctx, name);
        }
        if (target < 0) return JS_NewInt32(ctx, 0);
    } else if (JS_IsNumber(argv[0])) {
        JS_ToInt32(ctx, &target, argv[0]);
    } else {
        return JS_NewInt32(ctx, 0);
    }

    if (target == -4) return JS_NewInt32(ctx, 0);

    void* const prev_self_ptr = IGMRuntime::current_self_ptr();
    const int32_t prev_self_id = IGMRuntime::current_self_id();
    JSValueConst fn = argv[1];

    auto invoke_for = [&](void* inst_ptr, int32_t inst_id, bool& stop) -> bool {
        if (!inst_ptr) return false;
        IGMRuntime::ScopedInstanceContext guard(inst_ptr, prev_self_ptr, inst_id, prev_self_id);
        JSValue arg = JS_NewInt32(ctx, inst_id);
        JSValue ret = JS_Call(ctx, fn, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, arg);
        if (JS_IsException(ret)) {
            stop = true;
            JS_FreeValue(ctx, ret);
            return true; // Propagate exception after cleanup
        }
        if (JS_IsBool(ret) && JS_ToBool(ctx, ret) == 0) {
            stop = true;
        }
        JS_FreeValue(ctx, ret);
        return false;
    };

    if (target == -1) { // self
        if (!prev_self_ptr) return JS_NewInt32(ctx, 0);
        bool stop = false;
        if (invoke_for(prev_self_ptr, prev_self_id, stop)) return JS_EXCEPTION;
        return JS_NewInt32(ctx, 1);
    }
    if (target == -2) { // other
        void* const prev_other_ptr = IGMRuntime::current_other_ptr();
        if (!prev_other_ptr) return JS_NewInt32(ctx, 0);
        bool stop = false;
        if (invoke_for(prev_other_ptr, IGMRuntime::current_other_id(), stop)) return JS_EXCEPTION;
        return JS_NewInt32(ctx, 1);
    }
    if (target >= 100000) { // single instance ID
        void* ptr = self->runtime_->find_instance_ptr(target);
        if (!ptr) return JS_NewInt32(ctx, 0);
        bool stop = false;
        if (invoke_for(ptr, target, stop)) return JS_EXCEPTION;
        return JS_NewInt32(ctx, 1);
    }
    if (target == -3 || target >= 0) { // all or object index
        auto ids = self->runtime_->list_instance_ids(target);
        int32_t visited = 0;
        bool stop = false;
        for (int32_t id : ids) {
            void* ptr = self->runtime_->find_instance_ptr(id);
            if (!ptr) continue;
            ++visited;
            if (invoke_for(ptr, id, stop)) return JS_EXCEPTION;
            if (stop) break;
        }
        return JS_NewInt32(ctx, visited);
    }

    return JS_NewInt32(ctx, 0);
}

JSValue QuickJsEngine::js_gm_font_add(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || argc < 2) return JS_NewInt32(ctx, -1);

    const char* name_c = JS_ToCString(ctx, argv[0]);
    if (!name_c) return JS_NewInt32(ctx, -1);
    std::string name(name_c);
    JS_FreeCString(ctx, name_c);

    double size_d = 14.0;
    if (JS_ToFloat64(ctx, &size_d, argv[1]) != 0 || !std::isfinite(size_d)) {
        size_d = 14.0;
    }
    const int32_t size_px = static_cast<int32_t>(std::lround(size_d));
    const bool bold   = (argc >= 3) && (JS_ToBool(ctx, argv[2]) > 0);
    const bool italic = (argc >= 4) && (JS_ToBool(ctx, argv[3]) > 0);

    std::filesystem::path font_file;
    const bool is_data_font = (name.rfind("data:", 0) == 0);
    const bool looks_like_file =
        is_data_font ||
        ends_with_ci(name, ".ttf") || ends_with_ci(name, ".otf") ||
        ends_with_ci(name, ".ttc") || ends_with_ci(name, ".fon") ||
        name.find('/') != std::string::npos || name.find('\\') != std::string::npos;

    if (looks_like_file) {
        const std::wstring base_dir = is_data_font
                                          ? self->active_data_dir_
                                          : (!self->active_mod_dir_.empty()
                                                 ? self->active_mod_dir_
                                                 : CoreApp::instance().mods_dir());
        const std::string rel_font = is_data_font ? name.substr(5) : name;
        if (!resolve_sandbox_path(base_dir, rel_font, font_file)) {
            log_warn(self->active_mod_id_, "font_add rejected invalid/out-of-sandbox font path: " + name);
            return JS_NewInt32(ctx, -1);
        }
    }

    const int32_t handle = CoreApp::instance().font_atlas().font_add(name, size_px, bold, italic, font_file);
    return JS_NewInt32(ctx, handle);
}

JSValue QuickJsEngine::js_gm_font_delete(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    int32_t handle = -1;
    if (JS_ToInt32(ctx, &handle, argv[0]) == 0) {
        CoreApp::instance().font_atlas().font_delete(handle);
    }
    return JS_UNDEFINED;
}

JSValue QuickJsEngine::js_gm_font_exists(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_FALSE;
    int32_t handle = -1;
    if (JS_ToInt32(ctx, &handle, argv[0]) != 0) return JS_FALSE;
    return JS_NewBool(ctx, CoreApp::instance().font_atlas().font_exists(handle) ? 1 : 0);
}

JSValue QuickJsEngine::js_gm_draw_set_font(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1 || JS_IsNull(argv[0]) || JS_IsUndefined(argv[0])) {
        CoreApp::instance().font_atlas().set_current_font(-1);
        return JS_UNDEFINED;
    }
    int32_t handle = -1;
    if (JS_ToInt32(ctx, &handle, argv[0]) == 0) {
        CoreApp::instance().font_atlas().set_current_font(handle);
    }
    return JS_UNDEFINED;
}

JSValue QuickJsEngine::js_gm_draw_get_font(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    return JS_NewInt32(ctx, CoreApp::instance().font_atlas().get_current_font());
}

JSValue QuickJsEngine::js_gm_draw_text(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_UNDEFINED;
    double x = 0.0;
    double y = 0.0;
    if (JS_ToFloat64(ctx, &x, argv[0]) != 0 || JS_ToFloat64(ctx, &y, argv[1]) != 0) {
        return JS_UNDEFINED;
    }
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[2]);
    if (!s) return JS_UNDEFINED;
    CoreApp::instance().font_atlas().draw_text(x, y, std::string_view(s, len));
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

JSValue QuickJsEngine::js_gm_string_width(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewFloat64(ctx, 0.0);
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s) return JS_NewFloat64(ctx, 0.0);
    const double w = CoreApp::instance().font_atlas().string_width(std::string_view(s, len));
    JS_FreeCString(ctx, s);
    return JS_NewFloat64(ctx, w);
}

JSValue QuickJsEngine::js_gm_string_height(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewFloat64(ctx, 0.0);
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s) return JS_NewFloat64(ctx, 0.0);
    const double h = CoreApp::instance().font_atlas().string_height(std::string_view(s, len));
    JS_FreeCString(ctx, s);
    return JS_NewFloat64(ctx, h);
}

JSValue QuickJsEngine::js_gm_register_hook(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    auto* self = from_ctx(ctx);
    if (!self || !self->hook_bus_ || argc < 1 || !JS_IsFunction(ctx, argv[0])) {
        return JS_ThrowTypeError(ctx, "Expected callback function");
    }

    const auto phase = static_cast<HookPhase>(magic);
    uint64_t hook_id = 0;

    if (phase == HookPhase::RoomStart || phase == HookPhase::RoomEnd) {
        auto id_slot = std::make_shared<uint64_t>(0);
        hook_id = self->hook_bus_->add_room_hook(phase, self->active_mod_id_,
            [self, id_slot](const RoomHookContext& rctx) { self->invoke_room_callback(*id_slot, rctx); });
        *id_slot = hook_id;
    } else {
        auto id_slot = std::make_shared<uint64_t>(0);
        hook_id = self->hook_bus_->add_void_hook(phase, self->active_mod_id_,
            [self, id_slot]() { self->invoke_void_callback(*id_slot); });
        *id_slot = hook_id;
    }

    self->callbacks_[hook_id] = CallbackRecord{
        .hook_id = hook_id,
        .owner   = self->active_mod_id_,
        .fn      = JS_DupValue(ctx, argv[0]),
    };

    return JS_NewInt64(ctx, static_cast<int64_t>(hook_id));
}

JSValue QuickJsEngine::js_gm_register_event_hook(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    auto* self = from_ctx(ctx);
    if (!self || !self->hook_bus_ || !self->runtime_ || argc < 4 || !JS_IsFunction(ctx, argv[3])) {
        return JS_ThrowTypeError(ctx, "Expected (object, ev_type, ev_number, callback)");
    }

    int32_t obj_idx = -3; // all
    if (JS_IsString(argv[0])) {
        const char* s = JS_ToCString(ctx, argv[0]);
        if (s) {
            obj_idx = self->runtime_->find_asset_index(s);
            JS_FreeCString(ctx, s);
        }
        if (obj_idx < 0) return JS_NewInt64(ctx, 0);
    } else {
        JS_ToInt32(ctx, &obj_idx, argv[0]);
    }

    int32_t ev_type = -1;
    JS_ToInt32(ctx, &ev_type, argv[1]);

    int32_t ev_num = -1;
    if (JS_IsString(argv[2])) {
        const char* s = JS_ToCString(ctx, argv[2]);
        if (s) {
            ev_num = self->runtime_->find_asset_index(s);
            JS_FreeCString(ctx, s);
        }
        if (ev_num < 0) return JS_NewInt64(ctx, 0);
    } else if (!JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        JS_ToInt32(ctx, &ev_num, argv[2]);
    }

    const bool is_post = (magic != 0);
    auto id_slot = std::make_shared<uint64_t>(0);
    const uint64_t hook_id = self->hook_bus_->add_event_hook(
        is_post, obj_idx, ev_type, ev_num, self->active_mod_id_,
        [self, id_slot](EventHookContext& ectx) { self->invoke_event_callback(*id_slot, ectx); });
    *id_slot = hook_id;

    self->callbacks_[hook_id] = CallbackRecord{
        .hook_id = hook_id,
        .owner   = self->active_mod_id_,
        .fn      = JS_DupValue(ctx, argv[3]),
    };
    return JS_NewInt64(ctx, static_cast<int64_t>(hook_id));
}

JSValue QuickJsEngine::js_gm_register_call_hook(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    auto* self = from_ctx(ctx);
    if (!self || !self->hook_bus_ || argc < 2 || !JS_IsString(argv[0]) || !JS_IsFunction(ctx, argv[1])) {
        return JS_ThrowTypeError(ctx, "Expected (name, callback)");
    }

    const char* raw_name = JS_ToCString(ctx, argv[0]);
    if (!raw_name) return JS_NewInt64(ctx, 0);
    std::string name(raw_name);
    JS_FreeCString(ctx, raw_name);

    const bool is_yyc = (magic != 0);
    auto id_slot = std::make_shared<uint64_t>(0);
    const uint64_t hook_id = is_yyc
        ? self->hook_bus_->add_yyc_hook(
              std::move(name), self->active_mod_id_,
              [self, id_slot](BuiltinCallContext& cctx) { self->invoke_call_callback(*id_slot, cctx); })
        : self->hook_bus_->add_builtin_hook(
              std::move(name), self->active_mod_id_,
              [self, id_slot](BuiltinCallContext& cctx) { self->invoke_call_callback(*id_slot, cctx); });

    if (hook_id == 0) {
        return JS_NewInt64(ctx, 0);
    }
    *id_slot = hook_id;

    self->callbacks_[hook_id] = CallbackRecord{
        .hook_id = hook_id,
        .owner   = self->active_mod_id_,
        .fn      = JS_DupValue(ctx, argv[1]),
    };
    return JS_NewInt64(ctx, static_cast<int64_t>(hook_id));
}

JSValue QuickJsEngine::js_gm_yyc_list(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    auto* self = from_ctx(ctx);
    JSValue arr = JS_NewArray(ctx);
    if (!self || !self->runtime_) return arr;
    auto list = self->runtime_->list_yyc_functions();
    for (uint32_t i = 0; i < static_cast<uint32_t>(list.size()); ++i) {
        JS_SetPropertyUint32(ctx, arr, i, JS_NewString(ctx, list[i].c_str()));
    }
    return arr;
}

JSValue QuickJsEngine::js_gm_off_hook(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || !self->hook_bus_ || argc < 1) return JS_UNDEFINED;
    int64_t id = 0;
    JS_ToInt64(ctx, &id, argv[0]);
    const uint64_t uid = static_cast<uint64_t>(id);
    self->hook_bus_->remove_by_id(uid);
    if (auto it = self->callbacks_.find(uid); it != self->callbacks_.end()) {
        JS_FreeValue(ctx, it->second.fn);
        self->callbacks_.erase(it);
    }
    return JS_UNDEFINED;
}

// ============================================================================
// fs.* sandboxed mod storage helpers
// ============================================================================

JSValue QuickJsEngine::js_fs_read_text(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || argc < 1) return JS_NULL;
    const char* rel = JS_ToCString(ctx, argv[0]);
    if (!rel) return JS_NULL;

    std::filesystem::path p;
    bool ok = resolve_sandbox_path(self->active_data_dir_, rel, p);
    JS_FreeCString(ctx, rel);
    if (!ok) return JS_NULL;

    std::ifstream fin(p, std::ios::binary);
    if (!fin) return JS_NULL;
    std::ostringstream ss;
    ss << fin.rdbuf();
    std::string content = ss.str();
    return JS_NewStringLen(ctx, content.c_str(), content.size());
}

JSValue QuickJsEngine::js_fs_write_text(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || argc < 2) return JS_FALSE;
    const char* rel = JS_ToCString(ctx, argv[0]);
    const char* data = JS_ToCString(ctx, argv[1]);
    if (!rel || !data) {
        if (rel) JS_FreeCString(ctx, rel);
        if (data) JS_FreeCString(ctx, data);
        return JS_FALSE;
    }

    std::filesystem::path p;
    bool ok = resolve_sandbox_path(self->active_data_dir_, rel, p);
    if (ok) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream fout(p, std::ios::binary | std::ios::trunc);
        if (fout) {
            fout << data;
            ok = fout.good();
        } else {
            ok = false;
        }
    }

    JS_FreeCString(ctx, rel);
    JS_FreeCString(ctx, data);
    return JS_NewBool(ctx, ok ? 1 : 0);
}

JSValue QuickJsEngine::js_fs_exists(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || argc < 1) return JS_FALSE;
    const char* rel = JS_ToCString(ctx, argv[0]);
    if (!rel) return JS_FALSE;

    std::filesystem::path p;
    std::error_code ec;
    const bool ok = resolve_sandbox_path(self->active_data_dir_, rel, p) && std::filesystem::exists(p, ec) && !ec;
    JS_FreeCString(ctx, rel);
    return JS_NewBool(ctx, ok ? 1 : 0);
}

JSValue QuickJsEngine::js_fs_is_dir(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self) return JS_FALSE;

    std::string rel;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        const char* s = JS_ToCString(ctx, argv[0]);
        if (!s) return JS_FALSE;
        rel = s;
        JS_FreeCString(ctx, s);
    }

    std::filesystem::path p;
    std::error_code ec;
    const bool ok = resolve_sandbox_path(self->active_data_dir_, rel, p, true) &&
                    std::filesystem::is_directory(p, ec) && !ec;
    return JS_NewBool(ctx, ok ? 1 : 0);
}

JSValue QuickJsEngine::js_fs_list_dir(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    JSValue arr = JS_NewArray(ctx);
    if (!self) return arr;

    std::string rel;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        const char* s = JS_ToCString(ctx, argv[0]);
        if (!s) return arr;
        rel = s;
        JS_FreeCString(ctx, s);
    }

    std::filesystem::path dir;
    std::error_code ec;
    if (!resolve_sandbox_path(self->active_data_dir_, rel, dir, true) ||
        !std::filesystem::is_directory(dir, ec) || ec) {
        return arr;
    }

    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        names.push_back(wide_to_utf8(entry.path().filename().wstring()));
    }
    std::sort(names.begin(), names.end());

    for (uint32_t i = 0; i < static_cast<uint32_t>(names.size()); ++i) {
        JS_SetPropertyUint32(ctx, arr, i, JS_NewStringLen(ctx, names[i].c_str(), names[i].size()));
    }
    return arr;
}

namespace {

// User-mode definition of NTFS mount-point reparse data (no admin rights required on Windows).
struct NtfsMountPointReparseBuffer {
    DWORD ReparseTag;
    WORD  ReparseDataLength;
    WORD  Reserved;
    WORD  SubstituteNameOffset;
    WORD  SubstituteNameLength;
    WORD  PrintNameOffset;
    WORD  PrintNameLength;
    WCHAR PathBuffer[1];
};

bool create_ntfs_junction(const std::wstring& link_dir, const std::wstring& target_dir) {
    std::error_code ec;
    std::wstring abs_target = std::filesystem::weakly_canonical(target_dir, ec).wstring();
    if (ec || abs_target.empty()) {
        abs_target = std::filesystem::absolute(target_dir, ec).wstring();
    }
    if (abs_target.size() > 3 && (abs_target.back() == L'\\' || abs_target.back() == L'/')) {
        abs_target.pop_back();
    }

    const DWORD attrs = GetFileAttributesW(link_dir.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            // Re-point existing junction cleanly in case mods_dir moved.
            RemoveDirectoryW(link_dir.c_str());
        } else {
            return false;
        }
    }

    std::filesystem::create_directories(std::filesystem::path(link_dir).parent_path(), ec);
    if (!CreateDirectoryW(link_dir.c_str(), nullptr)) {
        return false;
    }

    HANDLE h = CreateFileW(
        link_dir.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        RemoveDirectoryW(link_dir.c_str());
        return false;
    }

    const std::wstring sub = L"\\??\\" + abs_target;
    const std::wstring prt = abs_target;
    const size_t sub_bytes = sub.size() * sizeof(wchar_t);
    const size_t prt_bytes = prt.size() * sizeof(wchar_t);
    const size_t data_len  = 8 + (sub_bytes + sizeof(wchar_t)) + (prt_bytes + sizeof(wchar_t));
    const size_t total_len = 8 + data_len;

    std::vector<uint8_t> raw(total_len, 0);
    auto* rdb = reinterpret_cast<NtfsMountPointReparseBuffer*>(raw.data());
    rdb->ReparseTag           = IO_REPARSE_TAG_MOUNT_POINT;
    rdb->ReparseDataLength    = static_cast<WORD>(data_len);
    rdb->Reserved             = 0;
    rdb->SubstituteNameOffset = 0;
    rdb->SubstituteNameLength = static_cast<WORD>(sub_bytes);
    rdb->PrintNameOffset      = static_cast<WORD>(sub_bytes + sizeof(wchar_t));
    rdb->PrintNameLength      = static_cast<WORD>(prt_bytes);

    auto* buf = reinterpret_cast<uint8_t*>(rdb->PathBuffer);
    std::memcpy(buf, sub.data(), sub_bytes);
    std::memcpy(buf + rdb->PrintNameOffset, prt.data(), prt_bytes);

    DWORD bytes_returned = 0;
    const BOOL ok = DeviceIoControl(
        h, FSCTL_SET_REPARSE_POINT,
        raw.data(), static_cast<DWORD>(total_len),
        nullptr, 0, &bytes_returned, nullptr);
    CloseHandle(h);
    if (!ok) {
        RemoveDirectoryW(link_dir.c_str());
        return false;
    }
    return true;
}

} // namespace

void QuickJsEngine::cleanup_asset_bridge() {
    auto cleanup_one = [](SandboxBridge& b) {
        if (!b.junction_dir.empty()) {
            const DWORD attrs = GetFileAttributesW(b.junction_dir.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                // Only removes the NTFS reparse point itself; never touches target mod/data files.
                RemoveDirectoryW(b.junction_dir.c_str());
            }
            b.junction_dir.clear();
        }
        if (!b.cache_dir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(b.cache_dir, ec);
            b.cache_dir.clear();
        }
        b.junction_attempted = false;
    };
    cleanup_one(mods_bridge_);
    cleanup_one(data_bridge_);
}

std::string QuickJsEngine::resolve_asset_for_engine(const std::filesystem::path& src_path,
                                                    const std::filesystem::path& rel_from_root,
                                                    const std::wstring& host_root_dir,
                                                    const wchar_t* junction_name,
                                                    const wchar_t* cache_name,
                                                    SandboxBridge& bridge) {
    if (!runtime_) return wide_to_utf8(src_path.wstring());

    const auto kind = runtime_->get_info().kind;
    // GM8 has no filesystem sandbox: pass the real absolute path directly (with 8.3 ASCII fallback on GM8.0).
    if (kind == GMRuntimeKind::GM80 || kind == GMRuntimeKind::GM81) {
        std::wstring wp = src_path.wstring();
        if (kind == GMRuntimeKind::GM80) {
            bool non_ascii = false;
            for (wchar_t ch : wp) {
                if (ch > 0x7F) { non_ascii = true; break; }
            }
            if (non_ascii) {
                wchar_t short_buf[MAX_PATH] = {};
                const DWORD len = GetShortPathNameW(wp.c_str(), short_buf, MAX_PATH);
                if (len > 0 && len < MAX_PATH) {
                    wp.assign(short_buf, len);
                }
            }
        }
        return wide_to_utf8(wp);
    }

    // GMS1 / GMS2 enforce a filesystem sandbox allowing `game_save_id` (%LOCALAPPDATA%\<Game>\).
    std::wstring sandbox_root;
    if (auto v = runtime_->get_builtin_var("game_save_id"); v && v->is_string() && !v->str_val.empty()) {
        sandbox_root = utf8_to_wide(v->str_val);
    } else if (auto tv = runtime_->get_builtin_var("temp_directory"); tv && tv->is_string() && !tv->str_val.empty()) {
        sandbox_root = utf8_to_wide(tv->str_val);
    }
    if (sandbox_root.empty()) {
        return wide_to_utf8(src_path.wstring());
    }

    std::error_code ec;
    const std::filesystem::path host_root = std::filesystem::weakly_canonical(host_root_dir, ec);
    const std::filesystem::path abs_src   = std::filesystem::weakly_canonical(src_path, ec);
    if (ec || rel_from_root.empty() || rel_from_root.wstring().rfind(L"..", 0) == 0) {
        return wide_to_utf8(src_path.wstring());
    }

    // Strategy 1: Zero-copy NTFS Directory Junction (<game_save_id>\<junction_name> -> <host_root>),
    // verified directly against the game's own sandboxed `file_exists()` built-in.
    if (!bridge.junction_attempted) {
        bridge.junction_attempted = true;
        const std::filesystem::path junc = std::filesystem::path(sandbox_root) / junction_name;
        if (create_ntfs_junction(junc.wstring(), host_root.wstring())) {
            bridge.junction_dir = junc.wstring();
            log_info("QuickJS", "Bridged folder into GMS sandbox via NTFS junction: " + wide_to_utf8(bridge.junction_dir));
        }
    }

    if (!bridge.junction_dir.empty()) {
        const std::filesystem::path junc_file = std::filesystem::path(bridge.junction_dir) / rel_from_root;
        const std::string junc_utf8 = wide_to_utf8(junc_file.wstring());
        GMValue arg = GMValue::make_string(junc_utf8);
        auto ex = runtime_->call_builtin("file_exists", std::span(&arg, 1));
        if (ex && ex->as_bool()) {
            return junc_utf8;
        }
    }

    // Strategy 2 (fallback for non-NTFS drives or runners that canonicalize reparse points):
    // Stage a copy inside <game_save_id>\<cache_name>\<rel_from_root>, skipping copy when unchanged.
    const std::filesystem::path cache_root = std::filesystem::path(sandbox_root) / cache_name;
    bridge.cache_dir = cache_root.wstring();
    const std::filesystem::path dst = cache_root / rel_from_root;

    bool need_copy = true;
    if (std::filesystem::exists(dst, ec)) {
        const auto s_sz = std::filesystem::file_size(abs_src, ec);
        const auto d_sz = std::filesystem::file_size(dst, ec);
        const auto s_tm = std::filesystem::last_write_time(abs_src, ec);
        const auto d_tm = std::filesystem::last_write_time(dst, ec);
        if (!ec && s_sz == d_sz && s_tm == d_tm) {
            need_copy = false;
        }
    }
    if (need_copy) {
        std::filesystem::create_directories(dst.parent_path(), ec);
        std::filesystem::copy_file(abs_src, dst, std::filesystem::copy_options::overwrite_existing, ec);
        if (!ec) {
            const auto s_tm = std::filesystem::last_write_time(abs_src, ec);
            if (!ec) std::filesystem::last_write_time(dst, s_tm, ec);
        }
    }
    return wide_to_utf8(dst.wstring());
}

JSValue QuickJsEngine::js_fs_asset_path(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || argc < 1) return JS_NULL;
    const char* rel = JS_ToCString(ctx, argv[0]);
    if (!rel) return JS_NULL;

    const bool has_mod = !self->active_mod_dir_.empty();
    const std::wstring base_dir = has_mod ? self->active_mod_dir_ : CoreApp::instance().mods_dir();
    std::filesystem::path src;
    std::error_code ec;
    const bool ok = resolve_sandbox_path(base_dir, rel, src) && std::filesystem::exists(src, ec) && !ec;
    JS_FreeCString(ctx, rel);
    if (!ok) return JS_NULL;

    // Build virtual relative path `<mod_id>/<rel_within_mod>` so dev mods linked via NTFS junction work seamlessly.
    const std::filesystem::path base_canon = std::filesystem::weakly_canonical(base_dir, ec);
    const std::filesystem::path rel_within = std::filesystem::relative(src, base_canon, ec);
    const std::filesystem::path rel_from_root =
        (has_mod && !self->active_mod_id_.empty())
            ? (std::filesystem::path(utf8_to_wide(self->active_mod_id_)) / rel_within)
            : rel_within;

    const std::string resolved = self->resolve_asset_for_engine(
        src, rel_from_root, CoreApp::instance().mods_dir(), L"_gmml_mods", L"_gmml_cache_mods", self->mods_bridge_);
    return JS_NewStringLen(ctx, resolved.c_str(), resolved.size());
}

JSValue QuickJsEngine::js_fs_data_asset_path(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (!self || argc < 1) return JS_NULL;
    const char* rel = JS_ToCString(ctx, argv[0]);
    if (!rel) return JS_NULL;

    std::filesystem::path src;
    std::error_code ec;
    const bool ok = resolve_sandbox_path(self->active_data_dir_, rel, src) &&
                    std::filesystem::exists(src, ec) && !ec;
    JS_FreeCString(ctx, rel);
    if (!ok) return JS_NULL;

    const std::filesystem::path base_canon = std::filesystem::weakly_canonical(self->active_data_dir_, ec);
    const std::filesystem::path rel_within = std::filesystem::relative(src, base_canon, ec);
    const std::filesystem::path rel_from_root =
        std::filesystem::path(utf8_to_wide(self->active_mod_id_)) / rel_within;

    const std::string resolved = self->resolve_asset_for_engine(
        src, rel_from_root, CoreApp::instance().data_dir(), L"_gmml_data", L"_gmml_cache_data", self->data_bridge_);
    return JS_NewStringLen(ctx, resolved.c_str(), resolved.size());
}

} // namespace gmml
