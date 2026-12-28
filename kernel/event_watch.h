// SPDX-License-Identifier: GPL-3.0-or-later

// The values of the GPU's shared events a process opened as IOSurfaceSharedEvents, kept in its
// memory as XNU's page is: IOSurface.framework reads signaledValue from an address, with no call,
// so the value has to follow the event as the GPU moves it (kernel/iosurface.cpp, method 38).
//
// One thread a process follows all of them, with one wait at the GPU's host. An event is followed
// while the process holds the port it was opened by: the framework takes a right of its own on
// that port before it opens the event and gives it back in -dealloc, so once the port no longer
// names the event here, nothing reads its value. The thread ends when no event is left.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace idroid::eventwatch {

// The value of event `name`, which this process holds as `port`: followed from now on, at 0 until
// it is heard of. Null where there is no memory for it.
std::atomic<uint64_t>* open(uint32_t port, uint64_t name);

// The event is at least at `value`, as a wait for it or a set of it by this process showed. The
// host's values only grow, and the thread may have seen a later one: a lower one changes nothing.
void seen(uint64_t name, uint64_t value);

// Both execve and POSIX_SPAWN_SETEXEC wait here after guest siblings exit,
// before the current GPU connections or guest mappings go away. A fork's
// child calls reset directly, since it inherited no watcher thread.
void stop();
// Forgets the events, in a fork's child (which has no such thread, nor its parent's ports) and at
// an exec.
void reset();

// How many events are followed, and the pages their values take (tests).
size_t followed();
size_t pages();

}  // namespace idroid::eventwatch
