#pragma once
#include <cstdio>
#include <cstdarg>

namespace rf {
inline void logf(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    std::fputc('\n', stderr);
    va_end(ap);
}
}
#define RF_LOG(...) ::rf::logf(__VA_ARGS__)
