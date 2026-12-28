// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the headset's inertial sensor, as Apple's software looks for it. Each process that wants to know
// where the head will be reads it itself, through the firmware's FastpathLib: the predictor in ARKitCore turns
// arkitd's last state of the head on by the samples since then (docs/vision/tracking.md). PICO OS gives no
// app its sensor, so the samples are made from where its tracking has the head now (vision_motion.h, 'IXHN').
//
// Unlike the headset's tracking (vision_tracking.h) it is no secret: a program that may ask for the head's pose
// has these samples on Apple's headset too. Its memory is still read only for all of them, and is cleared
// when the last one closes the device.
#pragma once
#include <atomic>
#include <cstdint>

#include "vision_imu_ring.h"

namespace idroid::vision_imu {

// The registry: kSensor's child is kInterfaceClass, and its child kNub is the one that is opened, by the plug-in
// kPlugIn for the type kPlugInType.
inline constexpr char kSensor[] = "AOP_imu", kInterfaceClass[] = "AppleSPUFastpathInterface", kNub[] = "imu800",
                      kNubClass[] = "PisionInertialSensor",
                      kPlugInType[] = "53EA6734-C70E-4635-9CF5-4FAF05B4F230",
                      kPlugIn[] = "AppleSPU.kext/PlugIns/FastpathLib.plugin";
// The shared memory, before the first fork, if the headset's tracking is there at all.
void init();

// The device's calls, in the process that makes them. They answer a kern_return_t (an IOReturn).
int32_t open();
void close();
int32_t map(uint64_t* address, uint64_t* size);
// Whether [address, address + size) meets the memory as this process has it mapped (vision_tracking::meets).
inline std::atomic<uint64_t> g_mapped{0};
inline bool meets(uint64_t address, uint64_t size) {
  const uint64_t at = g_mapped.load(std::memory_order_acquire);
  return at && address < at + kMemoryBytes && (address >= at || size > at - address);
}

// In the process that serves the panel link: a sample for a moment of mach_absolute_time. Degrees a second and g, in
// the sensor's axes.
void sent(uint64_t time_mach, const float gyro[3], const float accel[3]);

// This process's image is another one now: it has nothing open.
void image();
// A process is gone, however it ended.
void task_gone(int32_t pid);

}  // namespace idroid::vision_imu
