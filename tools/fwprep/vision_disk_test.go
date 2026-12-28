// SPDX-License-Identifier: GPL-3.0-or-later

package main

// Pision's tests of the disk rule in data.go: an image that may be an installed system's is never formatted
// anew (docs/vision/development.md). They stand here and not in data_test.go, which is iDroid's.

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"
)

func TestRetryDisk(t *testing.T) {
	base := t.TempDir()
	root := filepath.Join(base, "root")
	dir := filepath.Join(base, "disks")
	image := filepath.Join(dir, "disk0s1")
	if err := os.Mkdir(dir, 0755); err != nil {
		t.Fatal(err)
	}
	write := func(b []byte) {
		t.Helper()
		if err := os.WriteFile(image, b, 0644); err != nil {
			t.Fatal(err)
		}
	}
	format := filepath.Join(base, "format")
	if err := os.WriteFile(format, []byte("#!/bin/sh\nprintf NXSB | dd of=disks/disk0s1 bs=1 seek=32 conv=notrunc\n"), 0755); err != nil {
		t.Fatal(err)
	}
	write(nil)
	if err := os.Truncate(image, 128<<30); err != nil {
		t.Fatal(err)
	}
	if err := makeDisk(root, format, diskForBoot); err != nil {
		t.Fatal(err)
	}
	f, err := os.Open(image)
	if err != nil {
		t.Fatal(err)
	}
	var magic [4]byte
	_, err = f.ReadAt(magic[:], 32)
	f.Close()
	if err != nil || string(magic[:]) != "NXSB" {
		t.Errorf("blank image reused: %q, %v", magic, err)
	}
	for _, contents := range [][]byte{append(make([]byte, 32), "NXSBkeep"...), []byte("short"), make([]byte, 64)} {
		write(contents)
		err := makeDisk(root, format, diskForBoot)
		if (err == nil) != bytes.Contains(contents, []byte("NXSB")) {
			t.Errorf("existing image %q: %v", contents, err)
		}
		if got, err := os.ReadFile(image); err != nil || !bytes.Equal(got, contents) {
			t.Fatalf("existing image changed: %v", err)
		}
	}
}

func TestInterruptedSetupDisk(t *testing.T) {
	for _, name := range []string{"allocated", "truncated", "formatted", "installed", "published"} {
		t.Run(name, func(t *testing.T) {
			base := t.TempDir()
			root := filepath.Join(base, "root.new")
			image := filepath.Join(base, "disks/disk0s1")
			write := func(path string, data []byte) {
				t.Helper()
				if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
					t.Fatal(err)
				}
				if err := os.WriteFile(path, data, 0o755); err != nil {
					t.Fatal(err)
				}
			}
			format := filepath.Join(base, "format")
			write(format, []byte("#!/bin/sh\nprintf NXSB | dd of=disks/disk0s1 bs=1 seek=32 conv=notrunc\n"))
			before := []byte("short")
			if name == "formatted" {
				before = append(make([]byte, 32), "NXSBkeep"...)
			}
			write(image, before)
			if name == "allocated" {
				if err := os.Truncate(image, 128<<30); err != nil {
					t.Fatal(err)
				}
			}
			installed := name == "installed" || name == "published"
			if name == "truncated" {
				write(filepath.Join(root, ".system-volume"), nil) // install did not finish
			}
			if installed {
				finished := root
				if name == "published" {
					finished = filepath.Join(base, "root")
				}
				write(filepath.Join(finished, ".system-volume"), nil)
				write(filepath.Join(finished, "private/var/.data-volume"), nil)
			}
			err := makeDisk(root, format, diskForInstall)
			if installed {
				if err == nil {
					t.Fatal("did not report unreadable installed image")
				}
			} else if err != nil {
				t.Fatal(err)
			}
			if installed || name == "formatted" {
				if st, err := os.Stat(image); err != nil || st.Size() != int64(len(before)) {
					t.Fatal("existing image replaced")
				}
				if got, err := os.ReadFile(image); err != nil || !bytes.Equal(got, before) {
					t.Fatal("existing image changed")
				}
			} else if ok, err := diskFormatted(image); err != nil || !ok {
				t.Fatalf("setup did not format the partial image: %v", err)
			}
		})
	}
}

func TestInstalledVisionDiskAtStartup(t *testing.T) {
	root := filepath.Join(t.TempDir(), "root")
	if err := os.Rename(visionRoot(t, map[string]any{}), root); err != nil {
		t.Fatal(err)
	}
	image := filepath.Join(filepath.Dir(root), "disks/disk0s1")
	for _, path := range []string{filepath.Join(root, ".system-volume"), filepath.Join(root, "private/var/.data-volume"), image} {
		if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(path, []byte("short"), 0o600); err != nil {
			t.Fatal(err)
		}
	}
	// An unprivileged test sees a read error. A privileged one sees a short header.
	if err := os.Chmod(image, 0); err != nil {
		t.Fatal(err)
	}
	if err := dataCmd([]string{"-root", root, "-ikernel", "/no-formatter"}); err != nil {
		t.Errorf("computer startup: %v", err)
	}
	if err := jobCmd([]string{"-root", root}); err != nil {
		t.Errorf("app startup: %v", err)
	}
	if err := os.Chmod(image, 0o600); err != nil {
		t.Fatal(err)
	}
	if st, err := os.Stat(image); err != nil || st.Size() != 5 {
		t.Fatal("startup replaced unreadable image")
	}
	if got, err := os.ReadFile(image); err != nil || string(got) != "short" {
		t.Fatal("startup changed unreadable image")
	}
}
