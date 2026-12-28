// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"testing"
)

// The test app's installer runs only in a root that has it, and is gone with it.
func TestVisionInstallJobWithItsBinary(t *testing.T) {
	root := t.TempDir()
	jobs := map[string]any{}
	visionOwnJobs(root, jobs)
	if jobs[visionInstallJobKey] != nil {
		t.Error("the installer's job is there without the installer")
	}
	program := filepath.Join(root, "usr/local/bin/vision-install")
	if err := os.MkdirAll(filepath.Dir(program), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(program, nil, 0o755); err != nil {
		t.Fatal(err)
	}
	visionOwnJobs(root, jobs)
	job, _ := jobs[visionInstallJobKey].(map[string]any)
	if job == nil || job["RunAtLoad"] != true || job["UserName"] != "root" || job["KeepAlive"] != nil {
		t.Errorf("the installer's job is %v", job)
	}
	if err := os.Remove(program); err != nil {
		t.Fatal(err)
	}
	visionOwnJobs(root, jobs)
	if jobs[visionInstallJobKey] != nil {
		t.Error("the installer's job outlived the installer")
	}
}
