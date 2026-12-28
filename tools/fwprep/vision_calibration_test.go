// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"encoding/binary"
	"fmt"
	"os"
	"path/filepath"
	"testing"

	"github.com/blacktop/go-plist"
)

func TestSeedVisionCalibrationPrefs(t *testing.T) {
	home := t.TempDir()
	root := filepath.Join(home, "root")
	path := filepath.Join(root, cvCalibrationPrefsRelPath)
	read := func() map[string]any {
		raw, err := os.ReadFile(path)
		if err != nil {
			t.Fatal(err)
		}
		prefs := map[string]any{}
		if _, err := plist.Unmarshal(raw, &prefs); err != nil {
			t.Fatal(err)
		}
		return prefs
	}
	if err := seedVisionCalibrationPrefs(root); err != nil {
		t.Fatal(err)
	}
	p := read()
	if len(p) != len(visionCalibrationDefaults) {
		t.Fatalf("%d settings written, want %d: %v", len(p), len(visionCalibrationDefaults), p)
	}
	for _, d := range visionCalibrationDefaults {
		if fmt.Sprint(p[d.key]) != fmt.Sprint(d.value) {
			t.Errorf("%s = %v, want %v", d.key, p[d.key], d.value)
		}
	}
	// A value already there stays, other keys stay, and a missing one is filled in.
	os.Remove(path)
	if err := mergePlist(path, map[string]any{"IPDL": 17000, "Other": "x"}); err != nil {
		t.Fatal(err)
	}
	if err := seedVisionCalibrationPrefs(root); err != nil {
		t.Fatal(err)
	}
	p = read()
	if fmt.Sprint(p["IPDL"]) != "17000" || p["Other"] != "x" || p["IPDR"] == nil {
		t.Fatalf("preferences = %v", p)
	}
	// Nothing to add: the file is not written again.
	before, _ := os.Stat(path)
	if err := seedVisionCalibrationPrefs(root); err != nil {
		t.Fatal(err)
	}
	if after, _ := os.Stat(path); !os.SameFile(before, after) {
		t.Error("complete preferences were written again")
	}
	// The headset's distance takes the place of both sides' values, another wearer's of the first one's,
	// and what is no distance changes nothing.
	for _, c := range []struct {
		text string
		want int
	}{{"65.00\n", 19496}, {"60.31", 16996}, {"70", 22161}, {"0.00", 22161}, {"630", 22161}, {"NaN", 22161}, {"x", 22161}, {"60.31", 16996}} {
		if err := os.WriteFile(filepath.Join(home, visionEyeDistanceFile), []byte(c.text), 0o600); err != nil {
			t.Fatal(err)
		}
		if err := seedVisionCalibrationPrefs(root); err != nil {
			t.Fatal(err)
		}
		if p := read(); fmt.Sprint(p["IPDL"], p["IPDR"], p["Other"]) != fmt.Sprint(c.want, c.want, "x") {
			t.Errorf("distance %q: preferences = %v, want %d", c.text, p, c.want)
		}
	}
	before, _ = os.Stat(path)
	if err := seedVisionCalibrationPrefs(root); err != nil {
		t.Fatal(err)
	}
	if after, _ := os.Stat(path); !os.SameFile(before, after) {
		t.Error("the same distance was written again")
	}
	os.Remove(filepath.Join(home, visionEyeDistanceFile))
	// The daemon's answers for five settings, as measured.
	for units, mm := range map[int]float64{13000: 52.8136, 16500: 59.3797, 19496: 65.0002, 22000: 69.6977, 24500: 74.3876} {
		if got := visionIPDUnits(mm); got != units {
			t.Errorf("%.4f mm = %d units, want %d", mm, got, units)
		}
	}
	// A file that is not a dictionary is reported and left alone.
	if err := os.WriteFile(path, []byte("not a plist"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := seedVisionCalibrationPrefs(root); err == nil {
		t.Fatal("a broken file was accepted")
	}
	if raw, _ := os.ReadFile(path); string(raw) != "not a plist" {
		t.Fatalf("a broken file was rewritten: %q", raw)
	}
}

// The daemon's patch clears its hardware flag and marks the flag's once token done, whatever
// else the two 8-byte slots hold.
func TestVisionCalibrationDaemonPatch(t *testing.T) {
	for _, fp := range visionFilePatches {
		if filepath.Base(fp.path) != "cvcalibrationd" {
			continue
		}
		if len(fp.patches) != 1 || len(fp.patches[0].words) != 4 {
			t.Fatalf("patches = %+v", fp.patches)
		}
		b := make([]byte, 16)
		for i, w := range fp.patches[0].words {
			binary.LittleEndian.PutUint32(b[4*i:], w)
		}
		if flag, once := b[0], int64(binary.LittleEndian.Uint64(b[8:])); flag != 0 || once != -1 {
			t.Fatalf("flag %d, once token %d; want 0, -1", flag, once)
		}
		return
	}
	t.Fatal("no patch for cvcalibrationd")
}
