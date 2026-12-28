// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"

	"github.com/blacktop/go-plist"
)

// Every spared service is on one list only, and once.
func TestVisionSparedLabelsOnce(t *testing.T) {
	seen := map[string]bool{}
	for _, l := range slices.Concat(visionDisabledLabels, visionSparedLabels) {
		if seen[l] || !strings.HasPrefix(l, "com.apple.") {
			t.Errorf("%s: twice, or not a label", l)
		}
		seen[l] = true
	}
	for l := range visionJobEnvironment {
		if seen[l] {
			t.Errorf("%s has an environment here and is taken out", l)
		}
	}
	// Those that apps and the user's checks of them may ask for stay (vision_services.go).
	for _, l := range []string{"com.apple.triald", "com.apple.frauddefensed", "com.apple.amsengagementd", "com.apple.privacyaccountingd"} {
		if seen[l] {
			t.Errorf("%s is taken out", l)
		}
	}
}

// fwprep job takes the spared services out, and brings one back once it is off the list.
func TestVisionSparedServiceComesBack(t *testing.T) {
	const spared, kept = "com.apple.analyticsd", "com.apple.privacyaccountingd"
	jobs := map[string]any{}
	for _, l := range []string{spared, kept} {
		jobs["/System/Library/LaunchDaemons/"+l+".plist"] = map[string]any{"Label": l}
	}
	root := visionRoot(t, jobs)
	has := func(label string) bool {
		t.Helper()
		if err := jobCmd([]string{"-root", root}); err != nil {
			t.Fatal(err)
		}
		b, err := os.ReadFile(filepath.Join(root, "System/Library/xpc/launchd.plist"))
		if err != nil {
			t.Fatal(err)
		}
		var doc map[string]map[string]any
		if _, err := plist.Unmarshal(b, &doc); err != nil {
			t.Fatal(err)
		}
		return doc["LaunchDaemons"]["/System/Library/LaunchDaemons/"+label+".plist"] != nil
	}
	if has(spared) || !has(kept) {
		t.Errorf("%s there: %v, %s there: %v", spared, has(spared), kept, has(kept))
	}
	labels := visionSparedLabels
	defer func() { visionSparedLabels = labels }()
	visionSparedLabels = slices.DeleteFunc(slices.Clone(labels), func(l string) bool { return l == spared })
	if !has(spared) {
		t.Errorf("%s did not come back", spared)
	}
}

// fwprep job takes the activities of visionSparedActivities out, and nothing else of their jobs or of others'.
func TestVisionSparedActivities(t *testing.T) {
	const label, other = "com.apple.remotemanagementd", "com.apple.privacyaccountingd"
	jobs := map[string]any{}
	for _, l := range []string{label, other} {
		jobs["/System/Library/LaunchDaemons/"+l+".plist"] = map[string]any{"Label": l,
			"MachServices": map[string]any{l: true},
			"LaunchEvents": map[string]any{
				"com.apple.notifyd.matching": map[string]any{"changed": map[string]any{}},
				"com.apple.bg.system.task": map[string]any{
					"com.apple.remotemanagement.on-reboot": map[string]any{"Priority": "Utility"},
					"com.apple.remotemanagement.daily":     map[string]any{"Priority": "Maintenance"}}}}
	}
	root := visionRoot(t, jobs)
	if err := jobCmd([]string{"-root", root}); err != nil {
		t.Fatal(err)
	}
	b, err := os.ReadFile(filepath.Join(root, "System/Library/xpc/launchd.plist"))
	if err != nil {
		t.Fatal(err)
	}
	var doc map[string]map[string]map[string]any
	if _, err := plist.Unmarshal(b, &doc); err != nil {
		t.Fatal(err)
	}
	for l, want := range map[string]int{label: 1, other: 2} {
		job := doc["LaunchDaemons"]["/System/Library/LaunchDaemons/"+l+".plist"]
		events, _ := job["LaunchEvents"].(map[string]any)
		tasks, _ := events["com.apple.bg.system.task"].(map[string]any)
		if len(tasks) != want || tasks["com.apple.remotemanagement.daily"] == nil {
			t.Errorf("%s has the activities %v", l, tasks)
		}
		if services, _ := job["MachServices"].(map[string]any); len(services) != 1 || len(events) != 2 {
			t.Errorf("%s changed: %v", l, job)
		}
	}
}
