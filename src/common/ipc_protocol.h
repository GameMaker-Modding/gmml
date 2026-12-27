#pragma once

#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

namespace gmml {

// Pipe name format: \\.\pipe\gmml_<pid>
std::wstring make_ipc_pipe_name(uint32_t pid);

// Envelope helpers:
//   Message format (JSON line terminated by '\n'):
//   { "type": "...", "id": 123, "payload": { ... } }
nlohmann::json make_ipc_message(const std::string& type, const nlohmann::json& payload, uint64_t id = 0);

} // namespace gmml
