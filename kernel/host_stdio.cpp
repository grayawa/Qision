// SPDX-License-Identifier: GPL-3.0-or-later

#include "host_stdio.h"

#include <cstdio>

// The linker's names for --wrap=fopen (CMakeLists.txt).
extern "C" FILE* __real_fopen(const char* path, const char* mode);
extern "C" FILE* __wrap_fopen(const char* path, const char* mode) {
  idroid::Hold hold(idroid::host_stdio::g_fopen_lock);
  return __real_fopen(path, mode);
}
