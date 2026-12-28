// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: what visionOS's picture shows of the room, and where a hand and the content are in it.
//
// The one place that says so, in visionOS's world: metres, x right, y up, -z ahead. For ikernel
// (vision_input.h), whose touches and test input are points of one flat picture; tools/panel.py reads
// these lines too, so keep their form.
//
// All of it is said from the head at rest, upright and looking along -z: the origin of visionOS's
// world, where the shell places the Home View before it asks for the first pose. ikernel carries it
// to where the head is (vision_input.h, HeadFrame).
//
// With a picture for each eye (--vision-eyes) the field of view is that of vision_eyes.h instead.
#pragma once

// The tangents of half the picture's field of view: 90 degrees across, 16:9. Measured on 24N311
// as the projection backboardd draws the panel with (1.0 and 1.7778, no offset).
static const double kVisionViewTanX = 1.0;
static const double kVisionViewTanY = 0.5625;
// Where a hand rests, from the head, for a client that has no hand of its own (a touch, panel.py):
// low and to the right, at the reach of a bent arm.
static const double kVisionHandX = 0.2;
static const double kVisionHandY = -0.4;
static const double kVisionHandZ = -0.4;
// Where the content is that a finger drags: visionOS moves it by the metres the hand moves, so the
// hand has to go as far as the finger does on a picture this far ahead. The distance is the Home
// View's own (RSUserSettings' default for HomeUILaunchDistance on 24N311). An app opened from the
// Home View is at 2.0 (HomeUIAppLaunchDistance, 0.8, more), so it follows by 0.6 of the finger's way.
static const double kVisionContentZ = -1.2;
