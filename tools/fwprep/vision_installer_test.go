// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"testing"
)

// The installer's job comes with its program, waits on its socket, and never runs at the start.
func TestVisionInstallerJob(t *testing.T) {
	root := t.TempDir()
	job := func() map[string]any {
		jobs := map[string]any{visionInstallerJobKey: "of an earlier start"}
		visionOwnJobs(root, jobs)
		j, _ := jobs[visionInstallerJobKey].(map[string]any)
		return j
	}
	dir := func(rel string) {
		t.Helper()
		if err := os.MkdirAll(filepath.Join(root, rel), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	if j := job(); j != nil {
		t.Errorf("without the program: %v", j)
	}
	dir("usr/libexec")
	if err := os.WriteFile(filepath.Join(root, visionInstallerProgram), nil, 0o755); err != nil {
		t.Fatal(err)
	}
	j := job()
	wake, _ := j["Sockets"].(map[string]any)["Wake"].(map[string]any)
	if wake["SockPathName"] != visionInstallerSocket || j["KeepAlive"] != nil {
		t.Errorf("the job: %v", j)
	}
	// Whatever was left for it, visionOS's start is not to do it.
	for _, left := range []string{"private/var/mobile/Media/iDroidInbox/job", "private/var/mobile/Library/iDroidInstallTransactions/job"} {
		dir(left)
	}
	if _, runs := job()["RunAtLoad"]; runs {
		t.Error("it runs at the start")
	}
}
