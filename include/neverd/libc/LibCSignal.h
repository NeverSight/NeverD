#ifndef NEVERD_LIBC_LIBCSIGNAL_H
#define NEVERD_LIBC_LIBCSIGNAL_H

#include "neverd/libc/LibCNames.h"

#include <array>
#include <string_view>

namespace neverd::libc {

/// ISO C signal.h — signal handling
inline constexpr std::string_view kSignalHeader = "signal.h";

/// SIGRTMIN and SIGRTMAX call the __libc_current_ routines.
inline constexpr std::array kSignalFunctions = {
    "kill",
    "raise",
    "sigaction",
    "sigaddset",
    "sigaltstack",
    "sigdelset",
    "sigemptyset",
    "sigfillset",
    "signal",
    "sigprocmask",
    "pthread_sigmask",
    "pthread_kill",
    "sigismember",
    "sigsuspend",
    "sigpending",
    "sigwait",
    "sigwaitinfo",
    "sigtimedwait",
    "sigqueue",
    "killpg",
    "psignal",
    "psiginfo",
    "siginterrupt",
    "__libc_current_sigrtmax",
    "__libc_current_sigrtmin",
};

/// Fixed arity of the signal.h functions.  {IntArgs, FpArgs}.
inline constexpr auto kSignalArity = std::to_array<LibCArityEntry>({
    {"kill", {2, 0}},
    {"raise", {1, 0}},
    {"sigaction", {3, 0}},
    {"sigaddset", {2, 0}},
    {"sigaltstack", {2, 0}},
    {"sigdelset", {2, 0}},
    {"sigemptyset", {1, 0}},
    {"sigfillset", {1, 0}},
    {"signal", {2, 0}},
    {"sigprocmask", {3, 0}},
    {"pthread_sigmask", {3, 0}},
    {"pthread_kill", {2, 0}},
    {"sigismember", {2, 0}},
    {"sigsuspend", {1, 0}},
    {"sigpending", {1, 0}},
    {"sigwait", {2, 0}},
    {"sigwaitinfo", {2, 0}},
    {"sigtimedwait", {3, 0}},
    {"sigqueue", {3, 0}},
    {"killpg", {2, 0}},
    {"psignal", {2, 0}},
    {"psiginfo", {2, 0}},
    {"siginterrupt", {2, 0}},
    {"__libc_current_sigrtmax", {0, 0}},
    {"__libc_current_sigrtmin", {0, 0}},
});

} // namespace neverd::libc

#endif // NEVERD_LIBC_LIBCSIGNAL_H
