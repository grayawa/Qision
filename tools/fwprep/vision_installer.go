// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
)

const (
	visionInstallerJobKey  = "/System/Library/LaunchDaemons/dev.pision.installd.plist"
	visionInstallerProgram = "/usr/libexec/pision-installd"
	visionInstallerSocket  = "/private/var/run/pision-installd.sock"
)

// visionInstallerJob gives a visionOS root the job of Pision's app installer (guest/vision/installer) while its program is
// there. launchd holds its socket and starts it when the Android side connects, so it is not a process while there is nothing
// to do; launchd's directory watching does not work without the kernel's fsevents. It never runs at visionOS's start: work that
// was left waits until the Home View is up and Pision connects (VisionInstall.java), so that no app can slow a start down.
func visionInstallerJob(root string, jobs map[string]any) {
	delete(jobs, visionInstallerJobKey)
	if _, err := os.Stat(filepath.Join(root, visionInstallerProgram)); err != nil {
		return
	}
	jobs[visionInstallerJobKey] = map[string]any{
		"Label":            "dev.pision.installd",
		"ProgramArguments": []any{visionInstallerProgram},
		"UserName":         "root",
		"Sockets": map[string]any{"Wake": map[string]any{
			"SockFamily":   "Unix",
			"SockPathName": visionInstallerSocket,
			"SockPathMode": uint64(0o600),
		}},
	}
}
