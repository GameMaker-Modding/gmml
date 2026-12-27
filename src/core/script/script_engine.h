#pragma once

#include "core/hook_bus.h"
#include "core/runtime.h"

#include <string>

namespace gmml {

struct ModDescriptor {
    std::string  id;
    std::string  name;
    std::string  version;
    std::string  author;
    std::string  entry_file;
    std::wstring mod_dir;
    std::wstring data_dir;
    bool         enabled = true;
    bool         loaded = false;
    std::string  last_error;
};

class IScriptEngine {
public:
    virtual ~IScriptEngine() = default;

    virtual bool initialize(IGMRuntime* runtime, HookBus* hook_bus) = 0;
    virtual void shutdown() = 0;

    virtual bool load_mod(ModDescriptor& mod) = 0;
    virtual void unload_all_mods() = 0;
    virtual bool eval_repl(const std::string& code, std::string& out_result) = 0;
    virtual void tick() = 0;
};

} // namespace gmml
