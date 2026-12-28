// SPDX-License-Identifier: GPL-3.0-or-later

package main

// The usage of the headset's Digital Crown, on another of Apple's vendor pages.
const (
	visionCrownUsagePage = 0xff0b
	visionCrownUsage     = 0x01
)

// touchServices is the phone's touch screen. visionOS has none: it takes the position of a touch for a point of the room in
// metres, so a touch screen's touches, 0..1 across the panel, hit nothing. ikernel makes a look and a pinch of what the
// panel link says (kernel/vision_input.h), in arkitd's record of the headset's tracking.
func touchServices(id *ids, model string) []*regNode {
	if isVisionModel(model) {
		return nil
	}
	return []*regNode{hidService(id, "touchscreen", "Touchscreen", 0x0D, 0x04, vDict{{"DisplayIntegrated", vBool(true)}})}
}

// crownServices is visionOS's Digital Crown, as far as it turns: nothing on a phone. SurfBoard
// takes the scroll events of a built-in service with this usage as the crown's turns, a whole
// number of steps each, and moves the immersion by them (ikernel's kernel/vision_input.h sends
// them). A press is the Home button's, which the buttons service has.
func crownServices(id *ids, model string) []*regNode {
	if !isVisionModel(model) {
		return nil
	}
	return []*regNode{hidService(id, "crown", "Digital Crown", visionCrownUsagePage, visionCrownUsage, nil)}
}
