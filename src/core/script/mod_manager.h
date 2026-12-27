#pragma once

#include "core/hook_bus.h"
#include "core/runtime.h"
#include "core/script/script_engine.h"

#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace gmml {

class ModManager {
public:
    ModManager() = default;
    ~ModManager();

    void initialize(const std::wstring& mods_dir, const std::wstring& data_dir,
                    IGMRuntime* runtime, HookBus* hook_bus,
                    std::optional<std::unordered_set<std::string>> enabled_filter = std::nullopt);
    void discover_mods();
    void load_all();
    void unload_all();

    bool eval_repl(const std::string& code, std::string& out_result);
    void tick();

    const std::vector<ModDescriptor>& list_mods() const { return mods_; }

private:
    std::wstring                                   mods_dir_;
    std::wstring                                   data_dir_;
    IGMRuntime*                                    runtime_ = nullptr;
    HookBus*                                       hook_bus_ = nullptr;
    std::optional<std::unordered_set<std::string>> enabled_filter_;
    std::unique_ptr<IScriptEngine>                 engine_;
    std::vector<ModDescriptor>                     mods_;
};

} // namespace gmml
