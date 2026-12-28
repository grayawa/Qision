// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
)

const visionInstallJobKey = "/System/Library/LaunchDaemons/dev.pision.vision-install.plist"

// visionTestJob gives a visionOS root the job that installs our test app (guest/vision/tracking-test) while its installer
// is in the root. Only scripts/install-tracking-test.sh puts it there; no package carries it, so a user's visionOS has
// neither. The view service test (guest/vision/view-host, scripts/vision-view-service.sh) runs as the same job, in the
// installer's place.
func visionTestJob(root string, jobs map[string]any) {
	const program = "/usr/local/bin/vision-install"
	delete(jobs, visionInstallJobKey)
	if _, err := os.Stat(filepath.Join(root, program)); err != nil {
		return
	}
	jobs[visionInstallJobKey] = map[string]any{
		"Label":             "dev.pision.vision-install",
		"ProgramArguments":  []any{program, "/private/var/pision"},
		"UserName":          "root",
		"RunAtLoad":         true,
		"StandardOutPath":   "/private/var/pision/install.log",
		"StandardErrorPath": "/private/var/pision/install.log",
	}
}
