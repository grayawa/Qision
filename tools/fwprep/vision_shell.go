// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"

	"github.com/blacktop/go-plist"
)

// SurfBoard is visionOS's shell. Its settings are managed preferences of the user (what a
// configuration profile would leave), as SpringBoard's are (springBoardManagedRelPath):
// SurfBoard rewrites its own com.apple.SurfBoard.plist.
const surfBoardManagedRelPath = "private/var/Managed Preferences/mobile/com.apple.SurfBoard.plist"

// seedVisionShellPrefs turns SurfBoard's automatic display adjustment off. It drives Vision
// Pro's motorized lens spacing through an IOHIDDevice under bora-aop, which does not exist
// here, and SurfBoard's launch waits up to 60 s for it on the main thread (+[IPDDevice
// initWithQueue:…], IPDControl) before the shell can draw. LASTING configuration, not a
// shortcut: the guest has no such device to drive (docs/vision/firmware.md). A value
// already set is kept.
func seedVisionShellPrefs(root string) error {
	return seedPreference(filepath.Join(root, surfBoardManagedRelPath), "EnableDisplayAdjustment", false)
}

// assistantd rewrites its own com.apple.assistant.plist, so this one too is a managed preference.
const assistantManagedRelPath = "private/var/Managed Preferences/mobile/com.apple.assistant.plist"

// seedVisionAssistantPrefs keeps assistantd from opening Siri in advance. It does that once in
// every boot, so that Siri's orb comes faster later (-[ADDaemon _prewarmOrb], AssistantServices),
// as soon as SurfBoard says it has started. SurfBoard asks for the Home View just then, and drops
// that request if it finds Siri's scene in the foreground: visionOS stays black
// (docs/vision/starting.md, "The Home View without a press"). Siri stays switched on; only its first opening after
// a boot takes longer. It can go once the Home View no longer loses that race without it. A value
// already set is kept.
func seedVisionAssistantPrefs(root string) error {
	return seedPreference(filepath.Join(root, assistantManagedRelPath), "Prewarm Orb Enabled", false)
}

// seedPreference sets one key of a preferences file, unless the file has a value for it.
func seedPreference(path, key string, value any) error {
	if raw, err := os.ReadFile(path); err == nil {
		prefs := map[string]any{}
		if _, err := plist.Unmarshal(raw, &prefs); err == nil {
			if _, ok := prefs[key]; ok {
				return nil
			}
		}
	} else if !os.IsNotExist(err) {
		return err
	}
	return mergePlist(path, map[string]any{key: value})
}
