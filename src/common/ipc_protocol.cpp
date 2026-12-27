#include "common/ipc_protocol.h"

namespace gmml {

std::wstring make_ipc_pipe_name(uint32_t pid) {
    return L"\\\\.\\pipe\\gmml_" + std::to_wstring(pid);
}

nlohmann::json make_ipc_message(const std::string& type, const nlohmann::json& payload, uint64_t id) {
    return nlohmann::json{
        {"type", type},
        {"id", id},
        {"payload", payload},
    };
}

} // namespace gmml
