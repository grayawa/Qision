// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/blacktop/go-plist"
)

// The DNS bridge's job comes with its binary and goes with it, mDNSResponder's service with
// it, and no other daemon of the phone's is registered.
func TestVisionRegistersDNSWithItsBinary(t *testing.T) {
	const service = "com.apple.dnssd.service"
	root := visionRoot(t, map[string]any{mdnsJobKey: map[string]any{
		"Label": "com.apple.mDNSResponder", "MachServices": map[string]any{service: true, "other": true}}})
	jobs := func() map[string]any {
		t.Helper()
		if err := pruneVisionLaunchd(root); err != nil {
			t.Fatal(err)
		}
		b, err := os.ReadFile(filepath.Join(root, "System/Library/xpc/launchd.plist"))
		if err != nil {
			t.Fatal(err)
		}
		var doc map[string]any
		if _, err := plist.Unmarshal(b, &doc); err != nil {
			t.Fatal(err)
		}
		return doc["LaunchDaemons"].(map[string]any)
	}
	mdnsHas := func(j map[string]any) bool {
		return j[mdnsJobKey].(map[string]any)["MachServices"].(map[string]any)[service] != nil
	}
	if j := jobs(); len(j) != 1 || !mdnsHas(j) {
		t.Errorf("without the binary: %v", j)
	}
	bin := filepath.Join(root, "usr/libexec/idroid-dns")
	if err := os.MkdirAll(filepath.Dir(bin), 0o755); err != nil {
		t.Fatal(err)
	}
	// A phone's location daemon left in the root is not registered either.
	for _, p := range []string{bin, filepath.Join(root, "usr/libexec/idroid-location")} {
		if err := os.WriteFile(p, nil, 0o755); err != nil {
			t.Fatal(err)
		}
	}
	j := jobs()
	dns, _ := j[dnsJobKey].(map[string]any)
	if len(j) != 2 || mdnsHas(j) || dns["RunAtLoad"] != true || dns["MachServices"].(map[string]any)[service] != true {
		t.Errorf("with the binary: %v", j)
	}
	if err := os.Remove(bin); err != nil {
		t.Fatal(err)
	}
	if j := jobs(); len(j) != 1 || !mdnsHas(j) {
		t.Errorf("after its removal: %v", j)
	}
}
