// SPDX-License-Identifier: GPL-3.0-or-later
// The reader of ikernel's service with the headset's tracking (kernel/vision_tracking.h; docs/vision/tracking.md,
// "The record"). Only arkitd may open it, and it is only there in full VR.
#pragma once
#include <stdbool.h>

#include "../../kernel/vision_tracking_layout.h"

typedef struct PisionTracking PisionTracking;

// Whether ikernel has the service at all.
bool pision_tracking_there(void);
// A connection for `kinds` (kIdtrHead, kIdtrHands, kIdtrGaze, kIdtrNow). While it is open the headset is asked for them. NULL: refused.
PisionTracking *pision_tracking_open(uint32_t kinds);
void pision_tracking_close(PisionTracking *t);
// Waits until there is a record newer than *have, at most `ms` milliseconds, copies the newest and puts its number in
// *have: 1. 0: there was none in that time. -1: the connection is no good any more.
int pision_tracking_next(PisionTracking *t, uint64_t *have, unsigned ms, IdtrRecord *out);
// The head at this moment, for a connection with kIdtrNow. False: it is not known.
bool pision_tracking_now(PisionTracking *t, IdtrNow *out);
// Where the inertial sensor is on the head: ikernel makes its samples for that place, and none before.
bool pision_tracking_sensor(PisionTracking *t, const IdtrPose *place);
