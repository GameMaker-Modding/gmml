#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace gmml {

enum class LogLevel : uint8_t {
    Debug = 0,
    Info  = 1,
    Warn  = 2,
    Error = 3,
};

struct LogEntry {
    LogLevel    level = LogLevel::Info;
    uint64_t    timestamp_ms = 0;
    std::string source;
    std::string message;
};

using LogSink = std::function<void(const LogEntry&)>;

void log_init(const std::wstring& log_file_path);
void log_shutdown();
void log_set_sink(LogSink sink);
void log_write(LogLevel level, std::string_view source, std::string_view message);
const char* log_level_name(LogLevel level);

void log_debug(std::string_view source, std::string_view msg);
void log_info(std::string_view source, std::string_view msg);
void log_warn(std::string_view source, std::string_view msg);
void log_error(std::string_view source, std::string_view msg);

std::string wide_to_utf8(std::wstring_view wide);
std::wstring utf8_to_wide(std::string_view utf8);

} // namespace gmml
