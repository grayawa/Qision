// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"fmt"
	"os"
	"path/filepath"

	"github.com/blacktop/go-plist"
)

// wakeboardd is visionOS's compositor. It runs as root and reads its preferences there; the
// firmware has no file for this domain.
const wakeboardRelPath = "private/var/root/Library/Preferences/com.apple.wakeboardd.plist"

// How long wakeboardd waits for a frame before it ends the renderer, in seconds. Its own
// default is 2.
const (
	lateFrameKillAgeKey = "hmd.late-frame.kill-age"
	lateFrameKillAge    = 60.0
)

// seedVisionFrameLimit gives backboardd's renderer time for its first pipelines. With an empty
// shader cache a single pipeline creation took up to 23 s here, no frame came meanwhile, and
// wakeboardd killed backboardd for it before the shell was up; 15 s was not enough
// (docs/vision/starting.md).
//
// It stays, also where the pipelines are made before the start (docs/vision/gpu.md):
// one that was not among them can still take up to 20 s, and a shell whose renderer was ended does
// not come back. Do not go back to 2 s while that is so. The price is that a real hang of the
// renderer shows for a minute before it is restarted. A value already set is kept.
func seedVisionFrameLimit(root string) error {
	return seedPreference(filepath.Join(root, wakeboardRelPath), lateFrameKillAgeKey, lateFrameKillAge)
}

// How many frames without a picture of visionOS's wakeboardd lets pass before it asks itself for the layer
// with Apple's logo: before the first one, by its own default 12, a fifth of a second, and in what it calls a
// protection transition, by default none. It asks as soon as either count is reached, so with the second at 0
// it asks at once, whatever the first says (measured in it on the headset).
var logoAllowanceKeys = []string{
	"hmd.black-frame-allowance.before-first-client-frame",
	"hmd.black-frame-allowance.for-protection-transition",
}

const (
	logoAllowance       = 10800 // three minutes at 60 a second, two at 90: one count for both
	logoAllowanceBefore = 7200  // ours in older builds: only 80 s at 90
)

// seedVisionBootLogo keeps that layer out of a start. Its picture has 8184 x 8184 pixels and took some
// 550 MiB of graphics memory for seconds, just when a start is closest to the headset's limit (docs/vision/memory.md).
// Nobody saw it: the app shows its own board until visionOS's first picture. A visionOS that hangs still
// comes to it. A value that is not ours stays.
func seedVisionBootLogo(root string) error {
	path := filepath.Join(root, wakeboardRelPath)
	prefs, err := wakeboardPrefs(path)
	if err != nil {
		return err
	}
	wanted := map[string]any{}
	for _, key := range logoAllowanceKeys {
		if value, set := prefs[key]; !set || value == uint64(logoAllowanceBefore) {
			wanted[key] = logoAllowance
		}
	}
	if len(wanted) == 0 {
		return nil
	}
	return mergePlist(path, wanted)
}

// wakeboardPrefs reads wakeboardd's preferences: none where there is no file.
func wakeboardPrefs(path string) (map[string]any, error) {
	prefs := map[string]any{}
	raw, err := os.ReadFile(path)
	if os.IsNotExist(err) {
		return prefs, nil
	}
	if err != nil {
		return nil, err
	}
	if _, err := plist.Unmarshal(raw, &prefs); err != nil || prefs == nil {
		return nil, fmt.Errorf("%s: cannot read compositor preferences", path)
	}
	return prefs, nil
}

// _rt_v201_vsync_queue_enable takes an integer override or the display's own 60, which is what visionOS runs at here.
// With fast, for our tests, syncVisionClock sets the override to 90, the rate of PICO's display; without, it takes that
// out again, also from a root of a build that had 90 by default (docs/vision/frames.md, "What sets the pace").
// What was set before is kept beside it, also "nothing". The two keys change together, so an interrupted job cannot
// leave 90 set without a way back.
const compositorFPS = "hmd.compositor.fps"

func syncVisionClock(root string, fast bool) error {
	const saved = "PisionPreviousCompositorFPS"
	path := filepath.Join(root, wakeboardRelPath)
	prefs, err := wakeboardPrefs(path)
	if err != nil {
		return err
	}
	old, active := prefs[saved]
	rate, set := prefs[compositorFPS]
	if fast {
		if active && rate == uint64(90) {
			return nil
		}
		if !active {
			old = false // absent
			if set && rate != uint64(90) {
				old = rate
			}
		}
		return mergePlist(path, map[string]any{saved: old, compositorFPS: 90})
	}
	if !active {
		if rate != uint64(90) {
			return nil
		}
		old = false // 90 set by hand: what was before it nobody knows
	}
	delete(prefs, saved)
	if rate == uint64(90) {
		if old == false {
			delete(prefs, compositorFPS)
		} else {
			prefs[compositorFPS] = old
		}
	}
	if err := writePlist(path+".tmp", prefs); err != nil {
		return err
	}
	return os.Rename(path+".tmp", path)
}
