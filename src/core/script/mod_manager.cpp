#include "core/script/mod_manager.h"

#include "common/log.h"
#include "core/script/quickjs_engine.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace gmml {

ModManager::~ModManager() {
    unload_all();
}

void ModManager::initialize(const std::wstring& mods_dir, const std::wstring& data_dir,
                            IGMRuntime* runtime, HookBus* hook_bus,
                            std::optional<std::unordered_set<std::string>> enabled_filter) {
    mods_dir_       = mods_dir;
    data_dir_       = data_dir;
    runtime_        = runtime;
    hook_bus_       = hook_bus;
    enabled_filter_ = std::move(enabled_filter);
    engine_         = std::make_unique<QuickJsEngine>();
    engine_->initialize(runtime_, hook_bus_);
    discover_mods();
}

void ModManager::discover_mods() {
    mods_.clear();
    if (mods_dir_.empty() || !std::filesystem::exists(mods_dir_)) {
        log_warn("ModManager", "Mods directory does not exist: " + wide_to_utf8(mods_dir_));
        return;
    }

    for (const auto& entry : std::filesystem::directory_iterator(mods_dir_)) {
        if (!entry.is_directory()) continue;
        const auto manifest_path = entry.path() / L"manifest.json";
        if (!std::filesystem::exists(manifest_path)) continue;

        try {
            std::ifstream f(manifest_path);
            auto j = nlohmann::json::parse(f);

            ModDescriptor desc;
            desc.id         = j.value("id", wide_to_utf8(entry.path().filename().wstring()));
            desc.name       = j.value("name", desc.id);
            desc.version    = j.value("version", "0.1.0");
            desc.author     = j.value("author", "Unknown");
            desc.entry_file = j.value("entry", "main.js");
            desc.enabled    = enabled_filter_.has_value()
                                  ? (enabled_filter_->find(desc.id) != enabled_filter_->end())
                                  : true;
            desc.mod_dir    = entry.path().wstring();
            desc.data_dir   = (std::filesystem::path(data_dir_) / utf8_to_wide(desc.id)).wstring();

            mods_.push_back(std::move(desc));
        } catch (const std::exception& ex) {
            log_error("ModManager", "Failed to parse " + wide_to_utf8(manifest_path.wstring()) + ": " + ex.what());
        }
    }

    std::sort(mods_.begin(), mods_.end(),
              [](const ModDescriptor& a, const ModDescriptor& b) { return a.id < b.id; });
    log_info("ModManager", "Discovered " + std::to_string(mods_.size()) + " mod(s)");
}

void ModManager::load_all() {
    if (!engine_) return;
    for (auto& m : mods_) {
        m.loaded = false;
        m.last_error.clear();
        if (!m.enabled) continue;
        if (engine_->load_mod(m)) {
            m.loaded = true;
            log_info("ModManager", "Loaded mod: " + m.name + " (" + m.id + " v" + m.version + ")");
        } else {
            log_error("ModManager", "Failed to load mod " + m.id + ": " + m.last_error);
        }
    }
}

void ModManager::unload_all() {
    if (engine_) {
        engine_->unload_all_mods();
        engine_->shutdown();
    }
    for (auto& m : mods_) {
        m.loaded = false;
    }
}

bool ModManager::eval_repl(const std::string& code, std::string& out_result) {
    if (!engine_) {
        out_result = "Script engine is not initialized";
        return false;
    }
    return engine_->eval_repl(code, out_result);
}

void ModManager::tick() {
    if (engine_) {
        engine_->tick();
    }
}

} // namespace gmml
