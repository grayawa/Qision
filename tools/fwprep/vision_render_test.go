// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"fmt"
	"os"
	"path/filepath"
	"testing"

	"github.com/blacktop/go-plist"
)

func TestSeedVisionRenderPrefs(t *testing.T) {
	root := t.TempDir()
	path := filepath.Join(root, realitySimulationManagedRelPath)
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
	if err := seedVisionRenderPrefs(root); err != nil {
		t.Fatal(err)
	}
	fresh := read()
	for _, key := range []string{"LimitRenderingToFrameBounds", "EnableDynamicIBLLighting"} {
		if fresh[key] != false {
			t.Fatalf("%s = %v, want false", key, fresh[key])
		}
	}
	if _, ok := fresh["DefaultIBLIntensityExponent"]; ok {
		t.Fatal("overrode the system's default light intensity")
	}
	// A value already there stays, and so do other keys; a key that is missing is added.
	raw, err := plist.Marshal(map[string]any{"LimitRenderingToFrameBounds": true, "Other": "x"}, plist.BinaryFormat)
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, raw, 0o644); err != nil {
		t.Fatal(err)
	}
	if err := seedVisionRenderPrefs(root); err != nil {
		t.Fatal(err)
	}
	if p := read(); p["LimitRenderingToFrameBounds"] != true || p["EnableDynamicIBLLighting"] != false || p["Other"] != "x" {
		t.Fatalf("preferences: %v", p)
	}
	// Remove the old recentre override once and keep explicit lighting choices across starts.
	if err := mergePlist(path, map[string]any{
		"RecenterAnimationEnabled":    false,
		"EnableDynamicIBLLighting":    true,
		"DefaultIBLIntensityExponent": -0.5,
	}); err != nil {
		t.Fatal(err)
	}
	for range 2 {
		if err := seedVisionRenderPrefs(root); err != nil {
			t.Fatal(err)
		}
		p := read()
		if p["RecenterAnimationEnabled"] != nil || p["Other"] != "x" {
			t.Fatalf("preferences: %v", p)
		}
		if p["EnableDynamicIBLLighting"] != true || p["DefaultIBLIntensityExponent"] != -0.5 {
			t.Fatalf("changed the existing lighting preferences: %v", p)
		}
	}
	// A file that is not a dictionary is reported and left alone.
	if err := os.WriteFile(path, []byte("not a plist"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := seedVisionRenderPrefs(root); err == nil {
		t.Fatal("a broken file was accepted")
	}
	if raw, _ := os.ReadFile(path); string(raw) != "not a plist" {
		t.Fatalf("a broken file was rewritten: %q", raw)
	}
}

func TestSeedVisionPipelinePrefs(t *testing.T) {
	root := t.TempDir()
	path := filepath.Join(root, "private/var/Managed Preferences/mobile/com.apple.backboardd.plist")
	const key = "fallbackRenderingMode"
	for _, want := range []int{2, 1} { // the seeded value, then one already there
		if want == 1 {
			if err := mergePlist(path, map[string]any{key: want}); err != nil {
				t.Fatal(err)
			}
		}
		if err := seedVisionPipelinePrefs(root); err != nil {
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
		if fmt.Sprint(prefs[key]) != fmt.Sprint(want) {
			t.Fatalf("%s = %v, want %v", key, prefs[key], want)
		}
	}
}

// Both values are written, once and again, beside the other setting of the file, which stays.
func TestSyncVisionTextPref(t *testing.T) {
	root := t.TempDir()
	path := filepath.Join(root, backboardManagedRelPath)
	if err := seedVisionPipelinePrefs(root); err != nil {
		t.Fatal(err)
	}
	for range 2 {
		if err := syncVisionTextPref(root); err != nil {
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
		for key, want := range map[string]string{visionTextBiasPref: "-0.5", visionTextBiasEndPref: "-0.5", "fallbackRenderingMode": "2"} {
			if fmt.Sprint(prefs[key]) != want {
				t.Fatalf("%s: %v", key, prefs)
			}
		}
	}
}

func TestVisionEnvironmentTAA(t *testing.T) {
	// Interpret the two byte accesses at the call site. x0 and x22 both hold
	// the new configuration, x19 the render loop. The next call takes x0, w1.
	var code []uint32
	for _, p := range visionCodePatches {
		if p.addr == visionEnvironmentTAA {
			code = p.words
		}
	}
	if len(code) != 2 {
		t.Fatal("missing environment configuration patch")
	}
	for _, foveated := range []byte{0, 1} {
		var reg [32]uint64
		var memory [2048]byte
		reg[0], reg[22], reg[19] = 128, 128, 1024
		memory[128+0x4d] = foveated
		memory[1024+0x24a] = 1 - foveated
		for _, word := range code {
			at := reg[word>>5&31] + uint64(word>>10&4095)
			target := word & 31
			switch word >> 22 {
			case 0x39400000 >> 22:
				reg[target] = uint64(memory[at])
			case 0x39000000 >> 22:
				memory[at] = byte(reg[target])
			default:
				t.Fatalf("unexpected instruction %#x", word)
			}
		}
		if reg[0] != 128 || reg[1] != uint64(foveated) || memory[1024+0x24a] != foveated {
			t.Fatal("loop and setter must follow this configuration")
		}
	}
}
