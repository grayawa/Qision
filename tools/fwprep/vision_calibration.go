// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"fmt"
	"math"
	"os"
	"path/filepath"
	"strconv"
	"strings"

	"github.com/blacktop/go-plist"
)

// The preferences of cvcalibrationd, which runs as root.
const cvCalibrationPrefsRelPath = "private/var/root/Library/Preferences/com.apple.ve.CVCalibration.plist"

// The distance between the wearer's eyes in millimetres, which the app writes beside the root before
// each start, once the headset's OpenXR runtime has said it (app/xr, VisionMode.prepare).
const visionEyeDistanceFile = "vision-eye-distance"

// visionEyeDistance is what cvcalibrationd's IPDL and IPDR have to be for the distance the headset
// said, or 0 if there is none or it is no distance of two eyes.
func visionEyeDistance(root string) int {
	raw, err := os.ReadFile(filepath.Join(filepath.Dir(filepath.Clean(root)), visionEyeDistanceFile))
	if err != nil {
		return 0
	}
	mm, err := strconv.ParseFloat(strings.TrimSpace(string(raw)), 64)
	if err != nil || !(mm >= 50 && mm <= 80) {
		fmt.Fprintln(os.Stderr, "fwprep: the eye distance beside the root is not usable")
		return 0
	}
	return visionIPDUnits(mm)
}

// visionIPDUnits turns millimetres into encoder units. A straight line, found by asking the running
// daemon (CVCalibrationSnapshotGetIPD) with five settings from 13000 to 24500: none is off it by more
// than 0.0002 mm.
func visionIPDUnits(mm float64) int {
	const units, at, perUnit = 19496, 65.0002, 0.001876
	return units + int(math.Round((mm-at)/perUnit))
}

// seedVisionCalibrationPrefs gives cvcalibrationd the default calibration values that are ours
// (visionCalibrationDefaults in vision.go), and the wearer's eye distance. The distance the headset said
// replaces the one there, for the headset may be another wearer's; any other value already set is kept.
func seedVisionCalibrationPrefs(root string) error {
	path := filepath.Join(root, cvCalibrationPrefsRelPath)
	prefs := map[string]any{}
	if raw, err := os.ReadFile(path); err == nil {
		if _, err := plist.Unmarshal(raw, &prefs); err != nil {
			prefs = nil // mergePlist reports it and leaves the file
		}
	} else if !os.IsNotExist(err) {
		return err
	}
	missing := map[string]any{}
	for _, d := range visionCalibrationDefaults {
		if _, ok := prefs[d.key]; !ok {
			missing[d.key] = d.value
		}
	}
	if units := visionEyeDistance(root); units != 0 {
		for _, key := range []string{"IPDL", "IPDR"} {
			if fmt.Sprint(prefs[key]) == strconv.Itoa(units) {
				delete(missing, key)
			} else {
				missing[key] = units
			}
		}
		// Without the number: it is the wearer's own.
		fmt.Println("fwprep: the calibration has the eye distance the headset's runtime said")
	}
	if len(missing) == 0 {
		return nil
	}
	return mergePlist(path, missing)
}
