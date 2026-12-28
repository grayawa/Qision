// SPDX-License-Identifier: GPL-3.0-or-later
package main

// wakeboardd's V201 back end locks the composite's surface for the CPU around each swap. The first list (vision.go)
// takes the two calls out, because here such a lock carries the whole picture off the GPU and back
// (docs/vision/frames.md).
const (
	visionSwapLock   = 0x100080F38 // bl IOSurfaceLock, in _rt_v201_display_submit_surface
	visionSwapUnlock = 0x100080F9C // bl IOSurfaceUnlock
)
