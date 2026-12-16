#ifndef MOCKTAIL_COMPAT_CRASH_REPORTER_H_
#define MOCKTAIL_COMPAT_CRASH_REPORTER_H_

#include <signal.h>

namespace mocktail::compat {

bool InstallCrashReporter();

bool CrashReporterOwns(int signal_number);

// Makes writes to a closed pipe or socket fail with EPIPE instead of killing
// the process. Unlike SIG_IGN, exec'd programs get the default action back.
bool IgnoreBrokenPipes();

// Without its own signal stack, a thread that overflows its stack dies with no
// crash report. The 64 KiB stack is freed when the thread exits.
void InstallThreadCrashStack();

int SetGuestCrashAction(int signal_number, const struct sigaction* action,
                        struct sigaction* old_action);

}

#endif
