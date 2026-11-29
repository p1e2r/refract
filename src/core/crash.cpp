// Minimal crash handler: logs the current activity + signal, then exits. Async-signal-unsafe calls are
// acceptable here because the process is going down anyway and the log is the only diagnostic we get.
#include "core/log.h"
#include <csignal>
#include <cstdlib>

namespace rf {

static void onCrash(int sig) {
    const char* name = sig == SIGSEGV ? "SIGSEGV (invalid memory access)" : sig == SIGABRT ? "SIGABRT (abort)"
                     : sig == SIGFPE ? "SIGFPE" : sig == SIGILL ? "SIGILL" : "signal";
    if (std::FILE* f = logFile()) {
        std::fprintf(f, "\n*** Refract crashed: %s while: %s\n*** Please send this log file.\n", name, activity());
        std::fflush(f);
    }
    std::fprintf(stderr, "\n*** Refract crashed: %s while: %s\n", name, activity());
    std::_Exit(128 + sig);
}

void installCrashHandler() {
    std::signal(SIGSEGV, onCrash);
    std::signal(SIGABRT, onCrash);
    std::signal(SIGFPE, onCrash);
    std::signal(SIGILL, onCrash);
}

} // namespace rf
