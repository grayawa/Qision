// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/blacktop/go-plist"
)

func TestSeedVisionAudioBlockSize(t *testing.T) {
	root := t.TempDir()
	path := filepath.Join(root, "private/var/mobile/Library/Preferences/com.apple.audio.virtualaudio.plist")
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
	if err := seedVisionAudioBlockSize(root); err != nil {
		t.Fatal(err)
	}
	if v, ok := read()["VADBlockSize"].(uint64); !ok || v != visionVADBlockSize {
		t.Fatalf("VADBlockSize = %v", read()["VADBlockSize"])
	}
	// A value set by the user stays.
	if err := mergePlist(path, map[string]any{"VADBlockSize": 1024, "Other": true}); err != nil {
		t.Fatal(err)
	}
	if err := seedVisionAudioBlockSize(root); err != nil {
		t.Fatal(err)
	}
	if p := read(); p["VADBlockSize"].(uint64) != 1024 || p["Other"] != true {
		t.Fatalf("user prefs changed: %v", p)
	}
}

func TestInstallVisionSpeakerGraph(t *testing.T) {
	root := t.TempDir()
	// No tuning: nothing is written.
	if err := installVisionSpeakerGraph(root); err != nil {
		t.Fatal(err)
	}
	path := visionSpeakerGraphPath(root, visionAcousticID)
	if _, err := os.Stat(path); !os.IsNotExist(err) {
		t.Fatalf("graph written into a root without the tuning: %v", err)
	}
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		t.Fatal(err)
	}
	const firmware = "graphName speaker_general\n; the firmware's\n"
	if err := os.WriteFile(path, []byte(firmware), 0o644); err != nil {
		t.Fatal(err)
	}
	strips := map[string]string{}
	for _, name := range visionSpeakerStrips {
		strips[name] = "strip " + name
		if err := os.WriteFile(filepath.Join(filepath.Dir(path), name), []byte(strips[name]), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	read := func(p string) string {
		b, err := os.ReadFile(p)
		if err != nil {
			t.Fatal(err)
		}
		return string(b)
	}
	for i := 0; i < 2; i++ { // the second run changes nothing, .orig included
		if err := installVisionSpeakerGraph(root); err != nil {
			t.Fatal(err)
		}
		if read(path) != visionSpeakerGraph || read(path+".orig") != firmware {
			t.Fatalf("run %d: graph or .orig wrong", i)
		}
		for name, body := range strips {
			strip := filepath.Join(filepath.Dir(path), name)
			if _, err := os.Stat(strip); !os.IsNotExist(err) {
				t.Fatalf("run %d: %s not set aside", i, name)
			}
			if read(strip+".orig") != body {
				t.Fatalf("run %d: %s.orig wrong", i, name)
			}
		}
	}
	if err := restoreVisionSpeakerGraph(root); err != nil {
		t.Fatal(err)
	}
	if read(path) != firmware {
		t.Fatal("restore did not bring the firmware's graph back")
	}
	for name, body := range strips {
		if read(filepath.Join(filepath.Dir(path), name)) != body {
			t.Fatalf("restore did not bring %s back", name)
		}
	}
	if _, err := os.Stat(path + ".orig"); !os.IsNotExist(err) {
		t.Fatal(".orig left after restore")
	}
}

// The graph's shape: what Virtual Audio drives and what the guest driver folds.
func TestVisionSpeakerGraphShape(t *testing.T) {
	for _, want := range []string{
		"graphName speaker_general\n",
		"box volume (aufx vrq2 appl) 1 1\n",
		"format mix ( 44100 2 )\n",
		"format speaker ( 44100 4 )\n",
		"wire outputs out speaker\n",
		"wireGraphParam volu (volume 7 0 0)\n",
		"wireGraphParam veqg (volume 5 0 0)\n",
		"wire (sides 0) (outputs 0) side\nwire (sides 0) (outputs 1) side\nwire (sides 1) (outputs 2) side\nwire (sides 1) (outputs 3) side\n",
	} {
		if !strings.Contains(visionSpeakerGraph, want) {
			t.Errorf("graph lacks %q", want)
		}
	}
}

func TestSpeakerGraphRetry(t *testing.T) {
	root := t.TempDir()
	path := visionSpeakerGraphPath(root, visionAcousticID)
	if err := os.MkdirAll(path+".tmp", 0o755); err != nil {
		t.Fatal(err)
	}
	const original = "original graph"
	if err := os.WriteFile(path, []byte(original), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := installVisionSpeakerGraph(root); err == nil {
		t.Fatal("temporary file is a directory")
	}
	if got, err := os.ReadFile(path); err != nil || string(got) != original {
		t.Errorf("live graph after write failure: %q, %v", got, err)
	}
	if err := os.Remove(path + ".tmp"); err != nil {
		t.Fatal(err)
	}
	// Also recover the backup-only state left by earlier releases.
	if err := os.Rename(path, path+".orig"); err != nil && !os.IsNotExist(err) {
		t.Fatal(err)
	}
	for range 2 {
		if err := installVisionSpeakerGraph(root); err != nil {
			t.Fatal(err)
		}
		if got, err := os.ReadFile(path); err != nil || string(got) != visionSpeakerGraph {
			t.Errorf("retry: %q, %v", got, err)
		}
	}
	if err := restoreVisionSpeakerGraph(root); err != nil {
		t.Fatal(err)
	}
	if got, err := os.ReadFile(path); err != nil || string(got) != original {
		t.Fatalf("original graph: %q, %v", got, err)
	}
}
