// SPDX-License-Identifier: GPL-3.0-or-later
#include "measure.h"
#include "refusals.h"

static inline void hand_places_put(HandPlaces* h, int joint, float x, float y, float z) { h->at[joint] = rig_v3(x, y, z); }
