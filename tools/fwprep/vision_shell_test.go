// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/blacktop/go-plist"
)

func TestSeedVisionShellPrefs(t *testing.T) {
	root := t.TempDir()
	path := filepath.Join(root, surfBoardManagedRelPath)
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
	if err := seedVisionShellPrefs(root); err != nil {
		t.Fatal(err)
	}
	if v, ok := read()["EnableDisplayAdjustment"].(bool); !ok || v {
		t.Fatalf("EnableDisplayAdjustment = %v, want false", read()["EnableDisplayAdjustment"])
	}
	// A value already there stays, and so do other keys.
	if err := mergePlist(path, map[string]any{"EnableDisplayAdjustment": true, "Other": "x"}); err != nil {
		t.Fatal(err)
	}
	if err := seedVisionShellPrefs(root); err != nil {
		t.Fatal(err)
	}
	if p := read(); p["EnableDisplayAdjustment"] != true || p["Other"] != "x" {
		t.Fatalf("preferences changed: %v", p)
	}
	// A file that is not a dictionary is reported and left alone.
	if err := os.WriteFile(path, []byte("not a plist"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := seedVisionShellPrefs(root); err == nil {
		t.Fatal("a broken file was accepted")
	}
	if raw, _ := os.ReadFile(path); string(raw) != "not a plist" {
		t.Fatalf("a broken file was rewritten: %q", raw)
	}
}

func TestSeedVisionAssistantPrefs(t *testing.T) {
	root := t.TempDir()
	path := filepath.Join(root, "private/var/Managed Preferences/mobile/com.apple.assistant.plist")
	const key = "Prewarm Orb Enabled"
	for _, want := range []bool{false, true} { // the seeded value, then one already there
		if want {
			if err := mergePlist(path, map[string]any{key: true}); err != nil {
				t.Fatal(err)
			}
		}
		if err := seedVisionAssistantPrefs(root); err != nil {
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
		if v, ok := prefs[key].(bool); !ok || v != want {
			t.Fatalf("%s = %v, want %v", key, prefs[key], want)
		}
	}
}
