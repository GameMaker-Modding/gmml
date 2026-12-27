#include "common/log.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <mutex>

namespace gmml {

namespace {

std::mutex    g_log_mutex;
std::ofstream g_log_file;
LogSink       g_log_sink;

uint64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

} // namespace

const char* log_level_name(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO";
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERROR";
    }
    return "INFO";
}

void log_init(const std::wstring& log_file_path) {
    std::lock_guard lock(g_log_mutex);
    if (g_log_file.is_open()) {
        g_log_file.close();
    }
    if (!log_file_path.empty()) {
        g_log_file.open(log_file_path, std::ios::out | std::ios::trunc);
    }
}

void log_shutdown() {
    std::lock_guard lock(g_log_mutex);
    g_log_sink = nullptr;
    if (g_log_file.is_open()) {
        g_log_file.flush();
        g_log_file.close();
    }
}

void log_set_sink(LogSink sink) {
    std::lock_guard lock(g_log_mutex);
    g_log_sink = std::move(sink);
}

void log_write(LogLevel level, std::string_view source, std::string_view message) {
    LogEntry entry{
        .level        = level,
        .timestamp_ms = now_ms(),
        .source       = std::string(source),
        .message      = std::string(message),
    };

    LogSink sink_copy;
    {
        std::lock_guard lock(g_log_mutex);
        if (g_log_file.is_open()) {
            g_log_file << "[" << log_level_name(level) << "] [" << entry.source << "] "
                       << entry.message << "\n";
            g_log_file.flush();
        }
        sink_copy = g_log_sink;
    }

    std::string dbg = "[" + std::string(log_level_name(level)) + "] [" + entry.source + "] " + entry.message + "\n";
    OutputDebugStringA(dbg.c_str());

    if (sink_copy) {
        sink_copy(entry);
    }
}

void log_debug(std::string_view source, std::string_view msg) { log_write(LogLevel::Debug, source, msg); }
void log_info(std::string_view source, std::string_view msg)  { log_write(LogLevel::Info, source, msg); }
void log_warn(std::string_view source, std::string_view msg)  { log_write(LogLevel::Warn, source, msg); }
void log_error(std::string_view source, std::string_view msg) { log_write(LogLevel::Error, source, msg); }

std::string wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                     nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                     nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                        out.data(), needed);
    return out;
}

} // namespace gmml
