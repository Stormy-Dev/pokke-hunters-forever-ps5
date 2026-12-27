#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
// A title's log: every line goes to the shell's log file (/data/mhforever/<LOG_NAME>) and, when a log host is given, over
// UDP port 9930 to tools/logrecv.py. stdout and stderr become log lines too ("  | " in front), through a pipe a thread
// reads (the console's libc has no funopen, and dup2 onto fd 1/2 may be refused: the FILE pointers are replaced).

namespace mhf::ps5 {

// `log_host`: an IPv4 address, or "" for the file only. Returns false when stdout/stderr could not be redirected.
bool title_log_init(const char *log_host);
void tlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// Waits a moment so the pipe reader has logged what was printed last.
void title_log_flush();

} // namespace mhf::ps5
