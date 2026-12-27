#include "core/core_app.h"

#include "common/ipc_protocol.h"
#include "common/log.h"
#include "common/pe_utils.h"
#include "core/backend_gms/gms_runtime.h"
#ifndef _WIN64
#include "core/backend_gm8/gm8_runtime.h"
#endif

#include <windows.h>

#include <filesystem>

namespace gmml {

// ============================================================================
// Thread-local `self` / `other` instance execution context stack
// ============================================================================

namespace {

struct InstanceContextFrame {
    void*   self_ptr = nullptr;
    void*   other_ptr = nullptr;
    int32_t self_id = -1;
    int32_t other_id = -1;
};

thread_local std::vector<InstanceContextFrame> t_instance_ctx_stack;

} // namespace

IGMRuntime::ScopedInstanceContext::ScopedInstanceContext(void* self_ptr, void* other_ptr,
                                                         int32_t self_id, int32_t other_id) {
    t_instance_ctx_stack.push_back(InstanceContextFrame{self_ptr, other_ptr, self_id, other_id});
}

IGMRuntime::ScopedInstanceContext::~ScopedInstanceContext() {
    if (!t_instance_ctx_stack.empty()) {
        t_instance_ctx_stack.pop_back();
    }
}

void* IGMRuntime::current_self_ptr() {
    return t_instance_ctx_stack.empty() ? nullptr : t_instance_ctx_stack.back().self_ptr;
}

void* IGMRuntime::current_other_ptr() {
    return t_instance_ctx_stack.empty() ? nullptr : t_instance_ctx_stack.back().other_ptr;
}

int32_t IGMRuntime::current_self_id() {
    return t_instance_ctx_stack.empty() ? -1 : t_instance_ctx_stack.back().self_id;
}

int32_t IGMRuntime::current_other_id() {
    return t_instance_ctx_stack.empty() ? -1 : t_instance_ctx_stack.back().other_id;
}

// ============================================================================
// Default IGMRuntime helpers implemented over call_builtin
// ============================================================================

int32_t IGMRuntime::get_current_room_id() {
    auto v = get_builtin_var("room");
    if (v && v->is_number()) return v->as_int32(-1);
    return -1;
}

std::string IGMRuntime::get_room_name(int32_t room_id) {
    if (room_id < 0) return "<none>";
    GMValue arg = GMValue::make_real(static_cast<double>(room_id));
    auto res = call_builtin("room_get_name", std::span(&arg, 1));
    if (res && res->is_string()) return res->str_val;
    return "room_" + std::to_string(room_id);
}

std::string IGMRuntime::get_object_name(int32_t obj_id) {
    if (obj_id < 0) return "<none>";
    GMValue arg = GMValue::make_real(static_cast<double>(obj_id));
    auto res = call_builtin("object_get_name", std::span(&arg, 1));
    if (res && res->is_string()) return res->str_val;
    return "obj_" + std::to_string(obj_id);
}

std::string IGMRuntime::get_sprite_name(int32_t spr_id) {
    if (spr_id < 0) return "<none>";
    GMValue arg = GMValue::make_real(static_cast<double>(spr_id));
    if (has_builtin("sprite_exists")) {
        auto ex = call_builtin("sprite_exists", std::span(&arg, 1));
        if (!ex || !ex->as_bool()) return "<none>";
    }
    auto res = call_builtin("sprite_get_name", std::span(&arg, 1));
    if (res && res->is_string() && !res->str_val.empty()) return res->str_val;
    return "spr_" + std::to_string(spr_id);
}

std::string IGMRuntime::get_path_name(int32_t path_id) {
    if (path_id < 0) return "<none>";
    GMValue arg = GMValue::make_real(static_cast<double>(path_id));
    if (has_builtin("path_exists")) {
        auto ex = call_builtin("path_exists", std::span(&arg, 1));
        if (!ex || !ex->as_bool()) return "<none>";
    }
    if (has_builtin("path_get_name")) {
        auto res = call_builtin("path_get_name", std::span(&arg, 1));
        if (res && res->is_string() && !res->str_val.empty()) return res->str_val;
    }
    return "path_" + std::to_string(path_id);
}

int32_t IGMRuntime::find_asset_index(std::string_view name) {
    if (has_builtin("asset_get_index")) {
        GMValue arg = GMValue::make_string(std::string(name));
        auto res = call_builtin("asset_get_index", std::span(&arg, 1));
        if (res && res->is_number()) return res->as_int32(-1);
    }
    return -1;
}

double IGMRuntime::get_fps() {
    auto v = get_builtin_var("fps");
    if (v && v->is_number()) return v->as_real(0.0);
    return 0.0;
}

std::optional<double> IGMRuntime::get_draw_font() {
    if (auto v = call_builtin("draw_get_font", {})) return v->as_real(-1.0);
    return std::nullopt;
}

std::optional<double> IGMRuntime::get_draw_halign() {
    if (auto v = call_builtin("draw_get_halign", {})) return v->as_real(0.0);
    return std::nullopt;
}

std::optional<double> IGMRuntime::get_draw_valign() {
    if (auto v = call_builtin("draw_get_valign", {})) return v->as_real(0.0);
    return std::nullopt;
}

void IGMRuntime::destroy_instance(int32_t target, bool execute_event) {
    if (target == -4) return; // noone
    if (target == -1 && !current_self_ptr()) {
        log_warn("Runtime", "gm.instance_destroy() called without an active self instance");
        return;
    }
    if (target == -2 && !current_other_ptr()) {
        log_warn("Runtime", "gm.instance_destroy(other) called without an active other instance");
        return;
    }
    GMValue args[2] = {
        GMValue::make_real(static_cast<double>(target)),
        GMValue::make_bool(execute_event),
    };
    call_builtin("instance_destroy", std::span(args, 2));
}

std::vector<int32_t> IGMRuntime::list_instance_ids(int32_t obj_or_all) {
    std::vector<int32_t> ids;
    GMValue target = GMValue::make_real(static_cast<double>(obj_or_all));
    auto count_v = call_builtin("instance_number", std::span(&target, 1));
    if (!count_v || !count_v->is_number()) return ids;

    const int32_t count = count_v->as_int32(0);
    if (count <= 0 || count > 20000) return ids;
    ids.reserve(static_cast<size_t>(count));

    for (int32_t i = 0; i < count; ++i) {
        GMValue args[2] = {target, GMValue::make_real(static_cast<double>(i))};
        auto id_v = call_builtin("instance_find", std::span(args, 2));
        if (id_v && id_v->is_number()) {
            const int32_t id = id_v->as_int32(-4);
            if (id >= 100000) {
                ids.push_back(id);
            }
        }
    }
    return ids;
}

std::vector<InstanceSummary> IGMRuntime::list_instances(std::string_view object_filter) {
    std::vector<InstanceSummary> out;
    auto ids = list_instance_ids(-3);
    out.reserve(ids.size());

    std::string filter_lower(object_filter);
    for (char& c : filter_lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    for (int32_t id : ids) {
        InstanceSummary s;
        s.id = id;
        if (auto v = get_instance_var(id, "object_index")) s.object_index = v->as_int32(-1);
        s.object_name = get_object_name(s.object_index);

        if (!filter_lower.empty()) {
            std::string obj_lower = s.object_name;
            for (char& c : obj_lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (obj_lower.find(filter_lower) == std::string::npos) {
                continue;
            }
        }

        if (auto v = get_instance_var(id, "x"))           s.x = v->as_real();
        if (auto v = get_instance_var(id, "y"))           s.y = v->as_real();
        if (auto v = get_instance_var(id, "hspeed"))      s.hspeed = v->as_real();
        if (auto v = get_instance_var(id, "vspeed"))      s.vspeed = v->as_real();
        if (auto v = get_instance_var(id, "sprite_index")) s.sprite_index = v->as_int32(-1);
        if (auto v = get_instance_var(id, "image_index")) s.image_index = v->as_real();
        if (auto v = get_instance_var(id, "visible"))     s.visible = v->as_bool();
        if (auto v = get_instance_var(id, "solid"))       s.solid = v->as_bool();
        if (auto v = get_instance_var(id, "bbox_left"))   s.bbox_left = v->as_real();
        if (auto v = get_instance_var(id, "bbox_top"))    s.bbox_top = v->as_real();
        if (auto v = get_instance_var(id, "bbox_right"))  s.bbox_right = v->as_real();
        if (auto v = get_instance_var(id, "bbox_bottom")) s.bbox_bottom = v->as_real();

        out.push_back(std::move(s));
    }
    return out;
}

std::optional<InstanceDetail> IGMRuntime::inspect_instance(int32_t inst_id) {
    GMValue arg = GMValue::make_real(static_cast<double>(inst_id));
    auto exists_v = call_builtin("instance_exists", std::span(&arg, 1));
    if (!exists_v || !exists_v->as_bool()) {
        return std::nullopt;
    }

    auto read_var = [&](std::string_view name) -> std::optional<GMValue> {
        return get_instance_var(inst_id, name);
    };

    auto push_var = [&](InstanceVarGroup& g, const char* name, const std::optional<GMValue>& val,
                        bool editable = true, std::string custom_display = {}) {
        if (!val) return;
        InstanceVarEntry e;
        e.name     = name;
        e.value    = *val;
        e.display  = custom_display.empty() ? val->to_display_string() : std::move(custom_display);
        e.editable = editable;
        g.vars.push_back(std::move(e));
    };

    InstanceDetail d;
    d.summary.id = inst_id;

    // 1. Motion (matches GM8 debugger top section)
    {
        InstanceVarGroup g;
        g.name = "Motion";
        auto vx = read_var("x");
        auto vy = read_var("y");
        auto vh = read_var("hspeed");
        auto vv = read_var("vspeed");
        if (vx) d.summary.x = vx->as_real();
        if (vy) d.summary.y = vy->as_real();
        if (vh) d.summary.hspeed = vh->as_real();
        if (vv) d.summary.vspeed = vv->as_real();

        push_var(g, "x",                 vx);
        push_var(g, "y",                 vy);
        push_var(g, "direction",         read_var("direction"));
        push_var(g, "speed",             read_var("speed"));
        push_var(g, "hspeed",            vh);
        push_var(g, "vspeed",            vv);
        push_var(g, "friction",          read_var("friction"));
        push_var(g, "gravity",           read_var("gravity"));
        push_var(g, "gravity_direction", read_var("gravity_direction"));
        d.builtin_groups.push_back(std::move(g));
    }

    // 2. Instance & Sprite (matches GM8 debugger second section + cross-version image_* fields)
    {
        InstanceVarGroup g;
        g.name = "Instance & Sprite";

        auto v_obj = read_var("object_index");
        if (v_obj) d.summary.object_index = v_obj->as_int32(-1);
        d.summary.object_name = get_object_name(d.summary.object_index);

        auto v_spr = read_var("sprite_index");
        if (v_spr) d.summary.sprite_index = v_spr->as_int32(-1);
        auto v_img = read_var("image_index");
        if (v_img) d.summary.image_index = v_img->as_real();
        auto v_mask = read_var("mask_index");
        auto v_solid = read_var("solid");
        if (v_solid) d.summary.solid = v_solid->as_bool();
        auto v_vis = read_var("visible");
        if (v_vis) d.summary.visible = v_vis->as_bool();

        auto format_sprite_idx = [&](const std::optional<GMValue>& v) -> std::string {
            if (!v) return {};
            const int32_t idx = v->as_int32(-1);
            if (idx < 0) return std::to_string(idx);
            const std::string sn = get_sprite_name(idx);
            if (sn == "<none>") return std::to_string(idx);
            return std::to_string(idx) + " (" + sn + ")";
        };

        auto format_blend = [&](const std::optional<GMValue>& v) -> std::string {
            if (!v || !v->is_number()) return {};
            const uint32_t bgr = static_cast<uint32_t>(v->as_int64(0)) & 0xFFFFFFu;
            char buf[48];
            std::snprintf(buf, sizeof(buf), "%u (0x%06X)", bgr, bgr);
            return buf;
        };

        push_var(g, "id",           GMValue::make_int(inst_id), false);
        push_var(g, "object_index", v_obj, false,
                 v_obj ? (std::to_string(d.summary.object_index) + " (" + d.summary.object_name + ")") : std::string{});
        push_var(g, "sprite_index", v_spr, true, format_sprite_idx(v_spr));
        push_var(g, "image_index",  v_img);
        push_var(g, "image_single", read_var("image_single")); // GM8 / GMS1 only; omitted if undefined on GMS2
        push_var(g, "image_speed",  read_var("image_speed"));
        push_var(g, "image_xscale", read_var("image_xscale"));
        push_var(g, "image_yscale", read_var("image_yscale"));
        push_var(g, "image_angle",  read_var("image_angle"));
        auto v_blend = read_var("image_blend");
        push_var(g, "image_blend",  v_blend, true, format_blend(v_blend));
        push_var(g, "image_alpha",  read_var("image_alpha"));
        push_var(g, "mask_index",   v_mask, true, format_sprite_idx(v_mask));
        push_var(g, "solid",        v_solid);
        push_var(g, "visible",      v_vis);
        push_var(g, "persistent",   read_var("persistent"));
        push_var(g, "depth",        read_var("depth"));
        d.builtin_groups.push_back(std::move(g));
    }

    // 3. Path (matches GM8 debugger third section)
    {
        InstanceVarGroup g;
        g.name = "Path";
        auto v_path = read_var("path_index");
        std::string path_disp;
        if (v_path) {
            const int32_t pid = v_path->as_int32(-1);
            if (pid >= 0) {
                const std::string pn = get_path_name(pid);
                path_disp = (pn == "<none>") ? std::to_string(pid) : (std::to_string(pid) + " (" + pn + ")");
            } else {
                path_disp = std::to_string(pid);
            }
        }
        push_var(g, "path_index",       v_path, false, path_disp);
        push_var(g, "path_position",    read_var("path_position"));
        push_var(g, "path_speed",       read_var("path_speed"));
        push_var(g, "path_orientation", read_var("path_orientation"));
        push_var(g, "path_scale",       read_var("path_scale"));
        d.builtin_groups.push_back(std::move(g));
    }

    // 4. Bounding Box (read-only)
    {
        InstanceVarGroup g;
        g.name = "Bounding Box";
        auto vl = read_var("bbox_left");
        auto vt = read_var("bbox_top");
        auto vr = read_var("bbox_right");
        auto vb = read_var("bbox_bottom");
        if (vl) d.summary.bbox_left   = vl->as_real();
        if (vt) d.summary.bbox_top    = vt->as_real();
        if (vr) d.summary.bbox_right  = vr->as_real();
        if (vb) d.summary.bbox_bottom = vb->as_real();
        push_var(g, "bbox_left",   vl, false);
        push_var(g, "bbox_top",    vt, false);
        push_var(g, "bbox_right",  vr, false);
        push_var(g, "bbox_bottom", vb, false);
        d.builtin_groups.push_back(std::move(g));
    }

    // 5. Alarms [0..11]
    d.alarms.resize(12, -1);
    if (auto arr = get_instance_var(inst_id, "alarm"); arr && arr->kind == GMValue::Kind::Array) {
        for (size_t i = 0; i < 12 && i < arr->arr_val.size(); ++i) {
            d.alarms[i] = arr->arr_val[i].as_int32(-1);
        }
    } else {
        for (int32_t i = 0; i < 12; ++i) {
            if (auto v = get_instance_var(inst_id, "alarm", i)) {
                d.alarms[static_cast<size_t>(i)] = v->as_int32(-1);
            }
        }
    }

    // 6. Local / Custom Instance Variables
    auto var_names = get_instance_var_names(inst_id);
    for (const auto& vn : var_names) {
        auto val = get_instance_var(inst_id, vn);
        d.custom_vars.emplace_back(vn, val.value_or(GMValue::make_undefined()));
    }

    return d;
}

// ============================================================================
// CoreApp
// ============================================================================

CoreApp& CoreApp::instance() {
    static CoreApp app;
    return app;
}

bool CoreApp::initialize(void* dll_module) {
    if (initialized_.exchange(true)) {
        return true;
    }

    dll_module_ = dll_module;

    // Resolve GMML root directory: if DLL sits in <root>/build/bin or <root>/bin, locate sibling mods/ folder.
    std::filesystem::path dll_dir(get_module_directory(dll_module));
    root_dir_ = dll_dir.wstring();
    std::filesystem::path candidate = dll_dir / L"mods";
    if (!std::filesystem::exists(candidate)) {
        // Also check 2 levels up (development layout: build/bin -> repo root)
        auto dev_root = dll_dir.parent_path().parent_path();
        if (std::filesystem::exists(dev_root / L"mods")) {
            root_dir_ = dev_root.wstring();
            candidate = dev_root / L"mods";
        }
    }
    mods_dir_ = candidate.wstring();

    // Check GMML_MODS_DIR environment override (set by launcher when configured).
    wchar_t env_mods[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"GMML_MODS_DIR", env_mods, MAX_PATH) > 0) {
        mods_dir_ = env_mods;
    }

    // Separate user data directory (<root>/data, sibling of mods/) so mod upgrades never touch user data.
    data_dir_ = (std::filesystem::path(mods_dir_).parent_path() / L"data").wstring();
    wchar_t env_data[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"GMML_DATA_DIR", env_data, MAX_PATH) > 0) {
        data_dir_ = env_data;
    }

    // Check GMML_ENABLED_MODS per-game mod selection (UTF-8 JSON array of mod IDs passed by launcher).
    enabled_mods_filter_.reset();
    if (const DWORD needed = GetEnvironmentVariableW(L"GMML_ENABLED_MODS", nullptr, 0); needed > 0) {
        std::wstring raw_w(needed, L'\0');
        const DWORD copied = GetEnvironmentVariableW(L"GMML_ENABLED_MODS", raw_w.data(), needed);
        if (copied > 0) {
            raw_w.resize(copied);
            try {
                auto j = nlohmann::json::parse(wide_to_utf8(raw_w));
                if (j.is_array()) {
                    std::unordered_set<std::string> filter;
                    for (const auto& item : j) {
                        if (item.is_string()) {
                            filter.insert(item.get<std::string>());
                        }
                    }
                    enabled_mods_filter_ = std::move(filter);
                }
            } catch (...) {
                // Fall back to enabling all discovered mods if malformed
            }
        }
    }

    const uint32_t pid = GetCurrentProcessId();

    // Do not create per-PID log files on disk by default (logs stream live to the Launcher Console
    // and OutputDebugString). Set GMML_LOG=1 for a single overwritten `gmml_latest.log`, or set
    // GMML_LOG=<file_path> to log to a specific path.
    wchar_t env_log[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"GMML_LOG", env_log, MAX_PATH) > 0 && env_log[0] != L'\0' &&
        std::wstring_view(env_log) != L"0") {
        std::filesystem::path log_path =
            (std::wstring_view(env_log) == L"1") ? (dll_dir / L"gmml_latest.log") : std::filesystem::path(env_log);
        log_init(log_path.wstring());
    } else {
        log_init(L"");
    }

    log_set_sink([this](const LogEntry& entry) {
        nlohmann::json msg = make_ipc_message("log", {
            {"level", log_level_name(entry.level)},
            {"source", entry.source},
            {"message", entry.message},
            {"ts", entry.timestamp_ms},
        });
        {
            std::lock_guard lock(log_history_mutex_);
            if (log_history_.size() >= 256) {
                log_history_.pop_front();
            }
            log_history_.push_back(msg);
        }
        ipc_.send(msg);
    });

    log_info("Core", "GMML Core initializing in PID " + std::to_string(pid));
    log_info("Core", "Mods directory: " + wide_to_utf8(mods_dir_));
    log_info("Core", "Data directory: " + wide_to_utf8(data_dir_));

    const GMRuntimeKind kind = detect_current_process_runtime();
    log_info("Core", std::string("Detected runtime: ") + gm_runtime_kind_name(kind));

#ifndef _WIN64
    if (kind == GMRuntimeKind::GM80 || kind == GMRuntimeKind::GM81) {
        runtime_ = std::make_unique<Gm8Runtime>(kind);
    } else
#endif
    {
        runtime_ = std::make_unique<GmsRuntime>(kind);
    }

    hook_bus_.set_runtime(runtime_.get());
    font_atlas_.initialize(runtime_.get());

    RuntimeCallbacks cbs{
        .on_step_pre    = [this]() { on_step_pre(); },
        .on_step_post   = [this]() { on_step_post(); },
        .on_draw_world  = [this]() { on_draw_world(); },
        .on_draw_gui    = [this]() { on_draw_gui(); },
        .has_event_hook = [this](int32_t obj_idx, int32_t ev_type, int32_t ev_num) {
            return mods_bootstrapped_.load(std::memory_order_relaxed) &&
                   hook_bus_.matches_event(obj_idx, ev_type, ev_num);
        },
        .on_event_pre   = [this](EventHookContext& ctx) { hook_bus_.dispatch_event(false, ctx); },
        .on_event_post  = [this](EventHookContext& ctx) { hook_bus_.dispatch_event(true, ctx); },
    };

    if (!runtime_->initialize(std::move(cbs))) {
        log_error("Core", "Runtime backend initialization failed");
    } else {
        auto info = runtime_->get_info();
        log_info("Core", "Runtime ready: step=" + std::string(info.step_hooked ? "yes" : "no") +
                         " draw_gui=" + std::string(info.draw_hooked ? "yes" : "no") +
                         " draw_world=" + std::string(info.draw_world_hooked ? "yes" : "no") +
                         " event=" + std::string(info.event_hooked ? "yes" : "no") +
                         " builtins=" + std::to_string(info.builtin_count));
    }

    // Start Named Pipe IPC server for launcher communication.
    ipc_.start(
        make_ipc_pipe_name(pid),
        [this](const nlohmann::json& msg) { on_ipc_message(msg); },
        [this]() { on_ipc_connected(); }
    );

    // Signal suspended-launch readiness event if launcher is waiting.
    const std::wstring ev_name = L"Local\\gmml_ready_" + std::to_wstring(pid);
    if (HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, ev_name.c_str())) {
        SetEvent(ev);
        CloseHandle(ev);
    }

    return true;
}

void CoreApp::shutdown() {
    if (!initialized_.exchange(false)) {
        return;
    }
    ipc_.stop();
    mod_manager_.unload_all();
    font_atlas_.shutdown();
    hook_bus_.clear();
    hook_bus_.set_runtime(nullptr);
    if (runtime_) {
        runtime_->shutdown();
        runtime_.reset();
    }
    log_shutdown();
}

void CoreApp::send_ipc(const nlohmann::json& msg) {
    ipc_.send(msg);
}

void CoreApp::on_step_pre() {
    if (!mods_bootstrapped_.exchange(true)) {
        log_info("Core", "Game main loop entered; loading mods from " + wide_to_utf8(mods_dir_));
        mod_manager_.initialize(mods_dir_, data_dir_, runtime_.get(), &hook_bus_, enabled_mods_filter_);
        mod_manager_.load_all();
        send_hello();
    }

    const int32_t curr_room = runtime_->get_current_room_id();
    if (curr_room >= 0 && curr_room != last_room_id_) {
        if (last_room_id_ >= 0) {
            hook_bus_.dispatch_room(HookPhase::RoomEnd, RoomHookContext{last_room_id_, last_room_name_});
        }
        last_room_id_   = curr_room;
        last_room_name_ = runtime_->get_room_name(curr_room);
        hook_bus_.dispatch_room(HookPhase::RoomStart, RoomHookContext{last_room_id_, last_room_name_});
    }

    hook_bus_.dispatch_void(HookPhase::StepPre);
}

void CoreApp::on_step_post() {
    frame_count_.fetch_add(1);
    hook_bus_.dispatch_void(HookPhase::StepPost);
    mod_manager_.tick();
    process_pending_ipc_on_main_thread();
}

CoreApp::DrawStateSnapshot CoreApp::save_draw_state() {
    DrawStateSnapshot s;
    if (!runtime_) return s;
    if (auto v = runtime_->call_builtin("draw_get_color", {})) { s.color = v->as_real(0.0);  s.has_color = true; }
    if (auto v = runtime_->call_builtin("draw_get_alpha", {})) { s.alpha = v->as_real(1.0);  s.has_alpha = true; }
    if (auto v = runtime_->get_draw_font())                    { s.font = *v;                s.has_font = true; }
    if (auto v = runtime_->get_draw_halign())                  { s.halign = *v;              s.has_halign = true; }
    if (auto v = runtime_->get_draw_valign())                  { s.valign = *v;              s.has_valign = true; }
    s.gmml_font = font_atlas_.get_current_font();
    return s;
}

void CoreApp::restore_draw_state(const DrawStateSnapshot& s) {
    if (!runtime_) return;
    if (s.has_color) {
        GMValue v = GMValue::make_real(s.color);
        runtime_->call_builtin("draw_set_color", std::span(&v, 1));
    }
    if (s.has_alpha) {
        GMValue v = GMValue::make_real(s.alpha);
        runtime_->call_builtin("draw_set_alpha", std::span(&v, 1));
    }
    if (s.has_font) {
        GMValue v = GMValue::make_real(s.font);
        runtime_->call_builtin("draw_set_font", std::span(&v, 1));
    }
    if (s.has_halign) {
        GMValue v = GMValue::make_real(s.halign);
        runtime_->call_builtin("draw_set_halign", std::span(&v, 1));
    }
    if (s.has_valign) {
        GMValue v = GMValue::make_real(s.valign);
        runtime_->call_builtin("draw_set_valign", std::span(&v, 1));
    }
    font_atlas_.set_current_font(s.gmml_font);
}

void CoreApp::on_draw_world() {
    if (!mods_bootstrapped_.load()) return;
    auto snap = save_draw_state();
    hook_bus_.dispatch_void(HookPhase::DrawWorld);
    restore_draw_state(snap);
}

void CoreApp::on_draw_gui() {
    if (!mods_bootstrapped_.load()) return;
    auto snap = save_draw_state();
    hook_bus_.dispatch_void(HookPhase::DrawGui);
    restore_draw_state(snap);
}

void CoreApp::on_ipc_connected() {
    send_hello();
    // Replay early startup logs so the Launcher Console shows boot/resolver messages without disk log files.
    std::vector<nlohmann::json> history;
    {
        std::lock_guard lock(log_history_mutex_);
        history.assign(log_history_.begin(), log_history_.end());
    }
    for (const auto& msg : history) {
        ipc_.send(msg);
    }
}

void CoreApp::on_ipc_message(const nlohmann::json& msg) {
    const std::string type = msg.value("type", "");
    if (type == "ping") {
        ipc_.send(make_ipc_message("pong", {{"pid", GetCurrentProcessId()}}, msg.value("id", 0ULL)));
        return;
    }
    std::lock_guard lock(ipc_queue_mutex_);
    ipc_queue_.push(msg);
}

void CoreApp::process_pending_ipc_on_main_thread() {
    std::queue<nlohmann::json> local;
    {
        std::lock_guard lock(ipc_queue_mutex_);
        local.swap(ipc_queue_);
    }
    while (!local.empty()) {
        handle_ipc_command_on_main_thread(local.front());
        local.pop();
    }
}

void CoreApp::send_hello() {
    if (!runtime_) return;
    auto info = runtime_->get_info();
    ipc_.send(make_ipc_message("hello", {
        {"pid", GetCurrentProcessId()},
        {"exe", info.exe_name},
        {"arch", pe_arch_name(info.arch)},
        {"runtime", gm_runtime_kind_name(info.kind)},
        {"builtin_count", info.builtin_count},
        {"yyc_func_count", info.yyc_func_count},
        {"step_hooked", info.step_hooked},
        {"draw_hooked", info.draw_hooked},
    }));
}

void CoreApp::send_state_snapshot(uint64_t req_id) {
    if (!runtime_) return;
    auto info = runtime_->get_info();
    nlohmann::json mods_arr = nlohmann::json::array();
    for (const auto& m : mod_manager_.list_mods()) {
        mods_arr.push_back({
            {"id", m.id},
            {"name", m.name},
            {"version", m.version},
            {"author", m.author},
            {"enabled", m.enabled},
            {"loaded", m.loaded},
            {"error", m.last_error},
        });
    }

    ipc_.send(make_ipc_message("state_snapshot", {
        {"pid", GetCurrentProcessId()},
        {"runtime", gm_runtime_kind_name(info.kind)},
        {"arch", pe_arch_name(info.arch)},
        {"builtin_count", info.builtin_count},
        {"yyc_func_count", info.yyc_func_count},
        {"frame", frame_count_.load()},
        {"fps", runtime_->get_fps()},
        {"room_id", last_room_id_},
        {"room_name", last_room_name_},
        {"instance_count", runtime_->list_instance_ids(-3).size()},
        {"mods", mods_arr},
    }, req_id));
}

void CoreApp::handle_ipc_command_on_main_thread(const nlohmann::json& msg) {
    if (!runtime_) return;
    const std::string type = msg.value("type", "");
    const uint64_t req_id  = msg.value("id", 0ULL);
    const auto payload     = msg.value("payload", nlohmann::json::object());

    if (type == "get_state") {
        send_state_snapshot(req_id);
    } else if (type == "list_instances") {
        const std::string filter = payload.value("filter", "");
        auto list = runtime_->list_instances(filter);
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& s : list) {
            arr.push_back({
                {"id", s.id},
                {"object_index", s.object_index},
                {"object_name", s.object_name},
                {"x", s.x},
                {"y", s.y},
                {"hspeed", s.hspeed},
                {"vspeed", s.vspeed},
                {"sprite_index", s.sprite_index},
                {"image_index", s.image_index},
                {"visible", s.visible},
                {"solid", s.solid},
                {"bbox", {s.bbox_left, s.bbox_top, s.bbox_right, s.bbox_bottom}},
            });
        }
        ipc_.send(make_ipc_message("instances_list", {{"instances", arr}}, req_id));
    } else if (type == "inspect_instance") {
        const int32_t inst_id = payload.value("id", -1);
        auto detail = runtime_->inspect_instance(inst_id);
        if (!detail) {
            ipc_.send(make_ipc_message("instance_detail", {{"found", false}, {"id", inst_id}}, req_id));
            return;
        }
        auto format_raw_edit_value = [](const GMValue& v) -> std::string {
            if (v.is_string()) return "\"" + v.str_val + "\"";
            return v.to_display_string();
        };

        nlohmann::json bgroups = nlohmann::json::array();
        for (const auto& grp : detail->builtin_groups) {
            nlohmann::json vars_arr = nlohmann::json::array();
            for (const auto& e : grp.vars) {
                vars_arr.push_back({
                    {"name", e.name},
                    {"value", e.value.to_json()},
                    {"display", e.value.is_string() ? ("\"" + e.display + "\"") : e.display},
                    {"raw", format_raw_edit_value(e.value)},
                    {"array_index", e.array_index},
                    {"editable", e.editable},
                });
            }
            bgroups.push_back({{"name", grp.name}, {"vars", vars_arr}});
        }

        nlohmann::json cvars = nlohmann::json::array();
        for (const auto& [k, v] : detail->custom_vars) {
            const std::string disp = v.is_string() ? ("\"" + v.str_val + "\"") : v.to_display_string();
            cvars.push_back({
                {"name", k},
                {"value", v.to_json()},
                {"display", disp},
                {"raw", format_raw_edit_value(v)},
                {"array_index", -1},
                {"editable", v.kind != GMValue::Kind::Array && v.kind != GMValue::Kind::Pointer},
            });
        }
        ipc_.send(make_ipc_message("instance_detail", {
            {"found", true},
            {"id", detail->summary.id},
            {"object_index", detail->summary.object_index},
            {"object_name", detail->summary.object_name},
            {"x", detail->summary.x},
            {"y", detail->summary.y},
            {"hspeed", detail->summary.hspeed},
            {"vspeed", detail->summary.vspeed},
            {"sprite_index", detail->summary.sprite_index},
            {"image_index", detail->summary.image_index},
            {"visible", detail->summary.visible},
            {"solid", detail->summary.solid},
            {"bbox", {detail->summary.bbox_left, detail->summary.bbox_top,
                      detail->summary.bbox_right, detail->summary.bbox_bottom}},
            {"builtin_groups", bgroups},
            {"alarms", detail->alarms},
            {"custom_vars", cvars},
        }, req_id));
    } else if (type == "set_instance_var") {
        const int32_t inst_id = payload.value("id", -1);
        const std::string name = payload.value("name", "");
        const int32_t arr_idx = payload.value("array_index", -1);
        const GMValue val = GMValue::from_json(payload.value("value", nlohmann::json{}));
        const bool ok = runtime_->set_instance_var(inst_id, name, val, arr_idx);
        ipc_.send(make_ipc_message("set_var_result", {{"ok", ok}}, req_id));
    } else if (type == "get_global_var") {
        const std::string name = payload.value("name", "");
        const int32_t arr_idx = payload.value("array_index", -1);
        auto val = runtime_->get_global_var(name, arr_idx);
        ipc_.send(make_ipc_message("global_var_result", {
            {"name", name},
            {"found", val.has_value()},
            {"value", val ? val->to_json() : nlohmann::json(nullptr)},
            {"display", val ? val->to_display_string() : "undefined"},
        }, req_id));
    } else if (type == "set_global_var") {
        const std::string name = payload.value("name", "");
        const int32_t arr_idx = payload.value("array_index", -1);
        const GMValue val = GMValue::from_json(payload.value("value", nlohmann::json{}));
        const bool ok = runtime_->set_global_var(name, val, arr_idx);
        ipc_.send(make_ipc_message("set_var_result", {{"ok", ok}}, req_id));
    } else if (type == "eval_js") {
        const std::string code = payload.value("code", "");
        std::string output;
        const bool ok = mod_manager_.eval_repl(code, output);
        ipc_.send(make_ipc_message("eval_result", {{"ok", ok}, {"output", output}}, req_id));
    }
}

} // namespace gmml
