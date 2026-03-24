#pragma once

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <functional>
#include <mutex>

namespace xr::io {

/// Log severity levels, ordered by increasing severity.
enum class LogLevel
{
    kDebug = 0,
    kInfo = 1,
    kWarn = 2,
    kError = 3,
    kOff = 4,  ///< Disable all logging.
};

/// Log callback signature.
/// @param level   Severity level.
/// @param file    Source file name (__FILE__).
/// @param line    Source line number (__LINE__).
/// @param func    Function name (__func__).
/// @param msg     Formatted log message (null-terminated).
using LogCallback = std::function<void(LogLevel level, const char* file, int line, const char* func, const char* msg)>;

/// Compile-time minimum log level.  Messages below this level are compiled out.
/// Override via: -DXR_IO_LOG_LEVEL=0 (Debug) .. 3 (Error).
#ifndef XR_IO_LOG_LEVEL
#ifdef NDEBUG
#define XR_IO_LOG_LEVEL 1  // Info in Release
#else
#define XR_IO_LOG_LEVEL 0  // Debug in Debug builds
#endif
#endif

namespace detail {

/// Default stderr logger (thread-safe via internal mutex).
inline void defaultLogSink(LogLevel level, const char* file, int line, const char* func, const char* msg)
{
    static std::mutex mtx;
    const char* level_str = "UNKNOWN";
    switch (level)
    {
        case LogLevel::kDebug:
            level_str = "DEBUG";
            break;
        case LogLevel::kInfo:
            level_str = "INFO";
            break;
        case LogLevel::kWarn:
            level_str = "WARN";
            break;
        case LogLevel::kError:
            level_str = "ERROR";
            break;
        case LogLevel::kOff:
            level_str = "OFF";
            break;
    }

    // Extract basename from file path.
    const char* basename = file;
    for (const char* p = file; *p; ++p)
    {
        if (*p == '/' || *p == '\\') basename = p + 1;
    }

    // Timestamp HH:MM:SS.mmm
    struct timespec ts
    {
    };
    ::clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm_buf
    {
    };
    ::localtime_r(&ts.tv_sec, &tm_buf);

    char time_buf[24];
    std::snprintf(time_buf, sizeof(time_buf), "%02d:%02d:%02d.%03ld", tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
                  ts.tv_nsec / 1000000);

    std::lock_guard<std::mutex> lock(mtx);
    std::fprintf(stderr, "[%s][xr_io][%s][%s] %s (%s:%d)\n", time_buf, level_str, func, msg, basename, line);
}

}  // namespace detail

}  // namespace xr::io

// ─── Logging Macros ────────────────────────────────────────────────────────────
// Usage:
//   XR_IO_LOG_DEBUG(mgr) << "device registered: " << id;
//   XR_IO_LOG_ERROR(mgr) << "open failed, errno=" << errno;
//
// `mgr` is an IoManager instance (or any object with a log() method matching
// the signature: void log(LogLevel, const char*, int, const char*, const char*)).

#define XR_IO_LOG(level_val, logger_ref, ...)                                      \
    do                                                                             \
    {                                                                              \
        if (static_cast<int>(level_val) >= XR_IO_LOG_LEVEL)                        \
        {                                                                          \
            char _xr_io_buf[512];                                                  \
            std::snprintf(_xr_io_buf, sizeof(_xr_io_buf), __VA_ARGS__);            \
            (logger_ref).log(level_val, __FILE__, __LINE__, __func__, _xr_io_buf); \
        }                                                                          \
    } while (0)

#define XR_IO_LOG_DEBUG(logger_ref, ...) XR_IO_LOG(::xr::io::LogLevel::kDebug, logger_ref, __VA_ARGS__)

#define XR_IO_LOG_INFO(logger_ref, ...) XR_IO_LOG(::xr::io::LogLevel::kInfo, logger_ref, __VA_ARGS__)

#define XR_IO_LOG_WARN(logger_ref, ...) XR_IO_LOG(::xr::io::LogLevel::kWarn, logger_ref, __VA_ARGS__)

#define XR_IO_LOG_ERROR(logger_ref, ...) XR_IO_LOG(::xr::io::LogLevel::kError, logger_ref, __VA_ARGS__)
