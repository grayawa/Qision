// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: PICO's hands, gaze and head on their way to arkitd: an IOKit service with shared memory, as a
// sensor has (docs/vision/tracking.md, "The record"). The host app sends a record a frame over the
// panel link (hostlink.h, 'IXTR'), each kind only while arkitd has the service open for it.
//
// The memory belongs to arkitd's process, which makes it when it opens the service; the process that serves
// the panel link (backboardd) finds it by a file port and writes. No other process has it, and nothing of it
// is in the arena, which every process maps: there are only the kinds that are asked for and the count.
#pragma once
#include <atomic>
#include <cstdint>

#include "vision_imu.h"
#include "vision_input.h"
#include "vision_tracking_record.h"

namespace idroid::vision_tracking {

inline constexpr char kServiceClass[] = "PisionTracking";
inline constexpr char kReader[] = "/usr/libexec/arkitd";

// Shared state, before the first fork, on visionOS. There the wearer's head, hands and gaze are Apple's own arkitd's to say, and
// visionOS works out itself where the wearer looks and what a pinch does.
void init();

// This process's image becomes `next`; `before` was its last one (or its parent's, in a new process).
// Nothing the old one had open stays.
void image(const char* before, const char* next);
// Whether this process may read: it is kReader, and launchd started it (through xpcproxy).
bool reader();

// The service's calls. They answer a kern_return_t (an IOReturn); each refuses who is no reader.
// A connection for `kinds`: *client is its name in this process.
int32_t open(uint32_t kinds, uint64_t* client);
void close(uint64_t client);
int32_t map(uint64_t client, uint64_t* address, uint64_t* size);
// Where Apple's calibration has the inertial sensor on the head: a position and an orientation in the head's axes.
int32_t sensor(uint64_t client, const float* pose);
// Until there is a record newer than `have`, the connection is closed (kIOReturnAborted) or the time is over.
int32_t wait(uint64_t client, uint64_t have, uint64_t timeout_ms, uint64_t* newest);

// Whether [address, address + size) meets the memory as this process has it mapped, or the inertial sensor's:
// neither is to become writable, nor to be handed on (vm::protect, memobj.cpp).
inline std::atomic<uint64_t> g_mapped{0};
inline bool meets(uint64_t address, uint64_t size) {
  const uint64_t at = g_mapped.load(std::memory_order_acquire);
  return (at && address < at + kMemoryBytes && (address >= at || size > at - address)) || vision_imu::meets(address, size);
}

// In the process that serves the panel link: a record of a connection's, sizeof(Record) bytes; the
// connection's end; and a change of what is asked for, on which it lets go of memory nobody reads.
void sent(int source, const uint8_t* record);
// The head at this moment ('IXHN'): its flags, the room's number, its time, and position, orientation, velocity and
// angular velocity. To arkitd's memory while it asks for kIdtrNow, and to the inertial sensor (vision_imu.h).
void sent_now(int source, uint32_t flags, uint32_t room, uint64_t time_ns, const float* floats);
// What no headset's tracking has: a controller's ray, a touch on the panel, a test that plays a wearer. A look and hands in
// visionOS's world go into each record in place of the headset's own, for as long as they are repeated (half a second), or
// until `in` has ended. So visionOS hears of all of them in one way.
void play(int source, const vision_input::NaturalInput& in);
// And whether the headset counts as worn, whatever its host says: 1 yes, 0 no, -1 as the host says. Until told otherwise.
void play_worn(int worn);
void gone(int source);
void asked();
// Once in that process: the head at this moment while no host says it, and records of it while no host sends any. They
// say whether the headset is worn, too: as a host said it last, with its last record at the latest, and "worn" where no
// connection that is there has said it.
void serve();

// A process is gone, however it ended (ipc::task_destroy, whose lock is held).
void task_gone(int32_t pid);
// In a new process: nothing of its parent's.
void reset_after_fork();

}  // namespace idroid::vision_tracking
