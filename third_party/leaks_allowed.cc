// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// For programs of others that end without giving back all of their memory.

// The name is the one that AddressSanitizer looks for.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wreserved-identifier"
extern "C" const char *__asan_default_options();
extern "C" const char *__asan_default_options() { return "detect_leaks=0"; }
#pragma clang diagnostic pop
