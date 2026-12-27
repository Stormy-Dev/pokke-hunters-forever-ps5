// Forced into the diag's copies of the tests (diag/CMakeLists.txt): their printf goes
// to stderr, which reaches the log (stdout's printf does not on the console).
#pragma once
#include <cstdio>
#define printf(...) fprintf(stderr, __VA_ARGS__)
