#pragma once
#include <cstdio>
#include <cstdarg>
#include <mutex>

namespace rf {
// Optional log file (set at startup to <data folder>/refract.log). Lines go to stderr and the file.
inline std::FILE*& logFile() { static std::FILE* f = nullptr; return f; }
inline std::mutex& logMutex() { static std::mutex m; return m; }
inline void logf(const char* fmt, ...) {
    char buf[2048];
    va_list ap; va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lock(logMutex());
    std::fputs(buf, stderr); std::fputc('\n', stderr);
    if (std::FILE* f = logFile()) { std::fputs(buf, f); std::fputc('\n', f); std::fflush(f); }
}
}
#define RF_LOG(...) ::rf::logf(__VA_ARGS__)

namespace rf {
// What the engine is doing right now (e.g. "loading sp_a1_intro1: world+materials"). The crash handler
// writes it to the log so crashes on real game data can be traced without a debugger.
inline char* activity() { static char buf[256] = "starting"; return buf; }
inline void setActivity(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    std::vsnprintf(activity(), 256, fmt, ap);
    va_end(ap);
}
void installCrashHandler();   // core/crash.cpp
}
