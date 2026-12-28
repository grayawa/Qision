// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"encoding/binary"
	"errors"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
)

const wakeboarddPath = "usr/libexec/wakeboardd"

// wakeboarddAsPatched gives a Mach-O that has the words the list expects, and nothing of the firmware's beside them.
func wakeboarddAsPatched(patches []fileCodePatch) []byte {
	const base, size = 0x100000000, 0x150000
	b := append(testMacho(), make([]byte, size-0x2000)...)
	le := binary.LittleEndian
	le.PutUint64(b[32+32:], size) // vmsize
	le.PutUint64(b[32+48:], size) // filesize
	for _, p := range patches {
		for j, w := range p.expect {
			le.PutUint32(b[p.addr-base+uint64(4*j):], w)
		}
	}
	return b
}

// Every place that a build others have has written to in the firmware's executables, by the number of words. A place
// comes in with the list, and stays from the first build for others on: today's list has to put all of these words back.
var everPatched = map[string]map[uint64]int{
	"usr/libexec/wakeboardd": {
		0x100021E78: 3, 0x1000220F4: 2,
		0x10004F960: 1, 0x100080CD0: 6, 0x100080F38: 1, 0x100080F9C: 1,
		0x100081FC0: 2, 0x100081FD8: 2, 0x100082294: 3, 0x1000B78F4: 1, 0x1000B7914: 1,
		0x1000B7950: 1, 0x1000B7990: 1, 0x1000BEE9C: 1, 0x1000C6580: 2,
	},
	"System/Library/PrivateFrameworks/CVCalibration.framework/Daemon/cvcalibrationd": {
		0x1001489A8: 4,
	},
}

// placed gives the words of a list by address.
func placed(patches []fileCodePatch, words func(fileCodePatch) []uint32) map[uint64]uint32 {
	m := map[uint64]uint32{}
	for _, p := range patches {
		for j, w := range words(p) {
			m[p.addr+uint64(4*j)] = w
		}
	}
	return m
}

func TestNoPlaceIsForgotten(t *testing.T) {
	seen := 0
	for _, fp := range visionFilePatches {
		have := placed(fp.patches, func(p fileCodePatch) []uint32 { return p.expect })
		for addr, n := range everPatched[fp.path] {
			seen++
			for j := range n {
				if _, ok := have[addr+uint64(4*j)]; !ok {
					t.Errorf("%s: a build has patched %d words at %#x, and the list has only %d: its file is unknown now",
						fp.path, n, addr, j)
					break
				}
			}
		}
	}
	if seen != 16 {
		t.Errorf("%d places looked at: a file is no longer in the list", seen)
	}
}

// Whatever words are at our places, the file becomes what the firmware's own becomes, and a second time changes nothing.
func TestFilesWithOtherWords(t *testing.T) {
	for _, now := range visionFilePatches {
		orig := wakeboarddAsPatched(now.patches)
		now.sum = sumOf(orig)
		junk := now
		junk.patches = slices.Clone(now.patches)
		for i := range junk.patches {
			p := &junk.patches[i]
			p.words = slices.Repeat([]uint32{0x12345678}, len(p.words))
		}
		root := visionRoot(t, nil)
		path := filepath.Join(root, now.path)
		if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
			t.Fatal(err)
		}
		left := func(lists ...filePatch) []byte {
			if err := os.WriteFile(path, orig, 0o755); err != nil {
				t.Fatal(err)
			}
			for i, fp := range lists {
				if _, err := patchFile(root, fp); err != nil {
					t.Fatalf("%s, list %d: %v", now.path, i, err)
				}
			}
			b, err := os.ReadFile(path)
			if err != nil {
				t.Fatal(err)
			}
			return b
		}
		want := left(now)
		if bytes.Equal(want, orig) {
			t.Fatalf("%s is not patched", now.path)
		}
		if !bytes.Equal(left(junk, now), want) || !bytes.Equal(left(now, now), want) {
			t.Errorf("%s does not become this build's", now.path)
		}
	}
}

// A file of the firmware we know that is not the one our patches are for ends the job with an error, after the other
// files are done. In another firmware's root it is only noted.
func TestAnotherFileIsLoud(t *testing.T) {
	saved := visionFilePatches
	t.Cleanup(func() { visionFilePatches = saved })
	i := slices.IndexFunc(saved, func(f filePatch) bool { return f.path == wakeboarddPath })
	orig := wakeboarddAsPatched(saved[i].patches)
	good := filePatch{path: "usr/libexec/good", build: visionBuild, sum: sumOf(orig), patches: saved[i].patches}
	bad := good
	bad.path, bad.sum = wakeboarddPath, sumOf(nil)
	visionFilePatches = []filePatch{bad, good}
	root := visionRoot(t, nil)
	put := func() {
		for _, fp := range visionFilePatches {
			path := filepath.Join(root, fp.path)
			if err := errors.Join(os.MkdirAll(filepath.Dir(path), 0o755), os.WriteFile(path, orig, 0o755)); err != nil {
				t.Fatal(err)
			}
		}
	}
	look := func(when string) {
		if b, _ := os.ReadFile(filepath.Join(root, bad.path)); !bytes.Equal(b, orig) {
			t.Errorf("%s: a file that is not ours is changed", when)
		}
		if b, _ := os.ReadFile(filepath.Join(root, good.path)); bytes.Equal(b, orig) {
			t.Errorf("%s: the other file is not patched", when)
		}
	}
	put()
	if err := jobCmd([]string{"-root", root}); !errors.Is(err, errAnotherFile) || !strings.Contains(err.Error(), bad.path) {
		t.Errorf("the job ends with %v", err)
	}
	look("the firmware we know")
	put()
	if err := writePlist(filepath.Join(root, "System/Library/CoreServices/SystemVersion.plist"), map[string]any{
		"ProductName": visionProductName, "ProductVersion": "27.2.1", "ProductBuildVersion": "24N124"}); err != nil {
		t.Fatal(err)
	}
	if err := jobCmd([]string{"-root", root}); err != nil {
		t.Errorf("another firmware: the job ends with %v", err)
	}
	look("another firmware")
}
