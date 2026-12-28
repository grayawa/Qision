// SPDX-License-Identifier: GPL-3.0-or-later

// Keeps the C library's lock over its table of FILEs free across a guest fork.
//
// bionic's fopen takes a mutex of its own to find a free FILE, and its fork does not
// take care of it (glibc's does). A child forked while another thread was inside fopen
// inherits the mutex locked by a thread it does not have, and hangs at its first fopen.
// sysconf(_SC_NPROCESSORS_CONF) opens a FILE too, so not even avoiding fopen in the
// child would do. The mutex is private to bionic: instead, ikernel links with
// --wrap=fopen, which sends every fopen of the program, those inside bionic included,
// through host_stdio.cpp and g_fopen_lock, and fork_guest holds g_fopen_lock.
#pragma once

#include "lock.h"

namespace idroid::host_stdio {

inline Lock g_fopen_lock;

// Around ::fork() alone: between the two the caller must not open a FILE.
inline void before_fork() { g_fopen_lock.lock(); }
inline void after_fork() { g_fopen_lock.unlock(); }

}  // namespace idroid::host_stdio
