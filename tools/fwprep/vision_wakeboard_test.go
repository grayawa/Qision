// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/blacktop/go-plist"
)

func TestSeedVisionFrameLimit(t *testing.T) {
	root := t.TempDir()
	path := filepath.Join(root, wakeboardRelPath)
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
	if err := seedVisionFrameLimit(root); err != nil {
		t.Fatal(err)
	}
	// A real, not an integer: wakeboardd reads a number of seconds.
	if v, ok := read()[lateFrameKillAgeKey].(float64); !ok || v != lateFrameKillAge {
		t.Fatalf("%s = %v", lateFrameKillAgeKey, read()[lateFrameKillAgeKey])
	}
	// A value already there stays, and so do other keys.
	if err := mergePlist(path, map[string]any{lateFrameKillAgeKey: 2.0, "Other": "x"}); err != nil {
		t.Fatal(err)
	}
	if err := seedVisionFrameLimit(root); err != nil {
		t.Fatal(err)
	}
	if p := read(); p[lateFrameKillAgeKey] != 2.0 || p["Other"] != "x" {
		t.Fatalf("preferences changed: %v", p)
	}
	// A file that is not a dictionary is reported and left alone.
	if err := os.WriteFile(path, []byte("not a plist"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := seedVisionFrameLimit(root); err == nil {
		t.Fatal("a broken file was accepted")
	}
	if raw, _ := os.ReadFile(path); string(raw) != "not a plist" {
		t.Fatalf("a broken file was rewritten: %q", raw)
	}
}

func TestVisionBootLogo(t *testing.T) {
	root := visionRoot(t, map[string]any{})
	path := filepath.Join(root, wakeboardRelPath)
	run := func(first, transition uint64) {
		t.Helper()
		if err := jobCmd([]string{"-root", root}); err != nil {
			t.Fatal(err)
		}
		raw, err := os.ReadFile(path)
		if err != nil {
			t.Fatal(err)
		}
		prefs := map[string]any{}
		if _, err := plist.Unmarshal(raw, &prefs); err != nil {
			t.Fatal(err)
		}
		// An integer: wakeboardd counts frames.
		for i, want := range []uint64{first, transition} {
			if got := prefs[logoAllowanceKeys[i]]; got != want {
				t.Fatalf("%s: got %T %v, want %v", logoAllowanceKeys[i], got, got, want)
			}
		}
		if prefs[lateFrameKillAgeKey] != lateFrameKillAge {
			t.Fatalf("the limit for a late frame is %v", prefs[lateFrameKillAgeKey])
		}
	}
	const ours = uint64(logoAllowance)
	// A root of a build that set the first one alone gets the other, and the count of older builds becomes today's.
	if err := mergePlist(path, map[string]any{logoAllowanceKeys[0]: logoAllowanceBefore}); err != nil {
		t.Fatal(err)
	}
	run(ours, ours)
	if err := mergePlist(path, map[string]any{logoAllowanceKeys[1]: logoAllowanceBefore}); err != nil {
		t.Fatal(err)
	}
	run(ours, ours)
	run(ours, ours)
	// A value set by hand stays.
	if err := mergePlist(path, map[string]any{logoAllowanceKeys[0]: 30}); err != nil {
		t.Fatal(err)
	}
	run(30, ours)
	// A file that cannot be read is reported and left alone.
	if err := os.WriteFile(path, []byte("broken"), 0o644); err != nil {
		t.Fatal(err)
	}
	if seedVisionBootLogo(root) == nil {
		t.Fatal("accepted bad preferences")
	}
	if raw, _ := os.ReadFile(path); string(raw) != "broken" {
		t.Fatalf("a broken file was rewritten: %q", raw)
	}
}

func TestVisionClock(t *testing.T) {
	root := visionRoot(t, map[string]any{})
	path := filepath.Join(root, wakeboardRelPath)
	run := func(fast bool, want any) {
		t.Helper()
		args := []string{"-root", root}
		if fast {
			args = append(args, "-vision-90hz")
		}
		if err := jobCmd(args); err != nil {
			t.Fatal(err)
		}
		raw, err := os.ReadFile(path)
		if err != nil {
			t.Fatal(err)
		}
		var prefs map[string]any
		if _, err := plist.Unmarshal(raw, &prefs); err != nil {
			t.Fatal(err)
		}
		if got := prefs[compositorFPS]; got != want || prefs[lateFrameKillAgeKey] != lateFrameKillAge {
			t.Fatalf("fast=%t: got %T %v, want %v, preferences %v", fast, got, got, want, prefs)
		}
	}
	run(false, nil) // the display's own 60
	run(true, uint64(90))
	run(true, uint64(90))
	run(false, nil) // also after a build that had 90 by default
	if err := mergePlist(path, map[string]any{compositorFPS: 60}); err != nil {
		t.Fatal(err)
	}
	run(false, uint64(60))
	run(true, uint64(90))
	run(false, uint64(60))
	// 90 set by hand is no way back from 90.
	for _, first := range []bool{true, false} {
		if err := mergePlist(path, map[string]any{compositorFPS: 90}); err != nil {
			t.Fatal(err)
		}
		if first {
			run(true, uint64(90))
		}
		run(false, nil)
	}
	if err := os.WriteFile(path, []byte("broken"), 0644); err != nil {
		t.Fatal(err)
	}
	if syncVisionClock(root, true) == nil {
		t.Fatal("accepted bad preferences")
	}
}
