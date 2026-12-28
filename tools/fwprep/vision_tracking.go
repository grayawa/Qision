// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"fmt"
	"os"
	"path/filepath"

	"github.com/blacktop/go-plist"
)

// The wearer's head, hands and gaze are Apple's own arkitd's to say: the headset's tracking goes into it by our bundle of
// algorithms (guest/arkit), and visionOS works out itself where the wearer looks and what a pinch does
// (docs/vision/tracking.md, "The patches"). These patches have arkitd open the services that this takes.
var visionServicePatches = []codePatch{
	// -[ARMainDaemonConfiguration serviceRestrictions], arkitd's list of services. The firmware's has four, in an array on
	// the stack with room for no more: the frame grows by 16 bytes, and the array goes on where the stack's guard was, which
	// is no longer kept or looked at. The entries are the constants that +serviceName of ARKit's daemon services load, all
	// from one page, in x10: authorization; fast-path prediction, the predictor's state; world tracking; prediction, which
	// answers an app with the head at a moment; gaze, for "worn"; and hands. The count says how many of them are listed.
	// Who may look up which of them is ikernel's to say (kernel/vision_services.h), and which app gets the hands the
	// wearer's, in visionOS's own dialog.
	{addr: 0x1BA9991A0, sum: "1369b206411f4f1393e686770fc7e7504e503891676892bb51628510d7a51bf2",
		words: []uint32{
			0xD101C3FF, 0xA90457F6, 0xA9054FF4, 0xA9067BFD, 0x910183FD,
			0xF012C0CA, 0xF9447149, 0xF9400129, 0xF90007E9,
		}},
	{addr: 0x1BA9991CC, sum: "74d1b98cf1247db1fa8e4d3050bcc42f1a114672f52f9c150dba4f382220defb",
		words: []uint32{
			0xF9449D49, 0xF9453D48, 0xF9400129, 0xF9400108, 0xA90123E9,
			0xF944F949, 0xF944AD48, 0xF9400129, 0xF9400108, 0xA90223E9,
			0xF944B549, 0xF9400129, 0xF9001BE9, insnNop,
		}},
	{addr: 0x1BA999210, expect: []uint32{0x52800083}, words: []uint32{0x528000C3}}, // mov w3, #4 → #6
	{addr: 0x1BA999278, expect: []uint32{0x54000101}, words: []uint32{insnNop}},    // b.ne: the stack's guard
	{addr: 0x1BA999280, expect: []uint32{0xA9457BFD}, words: []uint32{0xA9467BFD}}, // ldp x29, x30, [sp, #0x50] → #0x60
	{addr: 0x1BA999284, expect: []uint32{0xA9444FF4}, words: []uint32{0xA9454FF4}}, // ldp x20, x19, [sp, #0x40] → #0x50
	{addr: 0x1BA999288, expect: []uint32{0xA94357F6}, words: []uint32{0xA94457F6}}, // ldp x22, x21, [sp, #0x30] → #0x40
	{addr: 0x1BA99928C, expect: []uint32{0x910183FF}, words: []uint32{0x9101C3FF}}, // add sp, sp, #0x60 → #0x70
}

func visionPatchVersion() string {
	// Recheck stamps from jobs that did not require every site to be present.
	return "all sites: " + visionCachePatchVersion
}

// "On the head" decides alone whether somebody is there, both ways. SurfBoard's usual rule (SFBUserPresenceObservation)
// goes from "nobody" to "somebody" only when there is a gaze as well, and arkitd has none before it is asked for one. This is
// Apple's own mode for wearers whose eyes cannot be tracked.
const (
	accessibilityManagedRelPath = "private/var/Managed Preferences/mobile/com.apple.Accessibility.plist"
	visionWornPref              = "AXMROverrideUseSkinDetectionForUserPresence"
)

func setVisionWornPref(root string) error {
	return syncValue(filepath.Join(root, accessibilityManagedRelPath), visionWornPref, true)
}

// syncValue has a key of a preferences file be the value, or with nil not there. A file without another key goes with it.
func syncValue(path, key string, want any) error {
	prefs := map[string]any{}
	raw, err := os.ReadFile(path)
	if err != nil && !os.IsNotExist(err) {
		return err
	} else if err == nil {
		if _, err := plist.Unmarshal(raw, &prefs); err != nil {
			return fmt.Errorf("%s: %w", path, err)
		}
	}
	value, there := prefs[key]
	if want != nil {
		if value == want {
			return nil
		}
		return mergePlist(path, map[string]any{key: want})
	}
	if !there {
		return nil
	}
	delete(prefs, key)
	if len(prefs) == 0 {
		return os.Remove(path)
	}
	if err := writePlist(path+".tmp", prefs); err != nil {
		return err
	}
	return os.Rename(path+".tmp", path)
}
