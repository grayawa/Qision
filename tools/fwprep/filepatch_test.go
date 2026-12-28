// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"os"
	"path/filepath"
	"regexp"
	"testing"
)

// A thin arm64e Mach-O with one segment, __TEXT at 0x100000000, covering the whole 0x2000-byte
// file. Its code is a run of distinct words: word i at 0x100001000+4i is 0xD5000000+i.
func testMacho() []byte {
	b := make([]byte, 0x2000)
	le := binary.LittleEndian
	le.PutUint32(b[0:], 0xFEEDFACF) // MH_MAGIC_64
	le.PutUint32(b[4:], 0x0100000C) // CPU_TYPE_ARM64
	le.PutUint32(b[8:], 2)          // CPU_SUBTYPE_ARM64E
	le.PutUint32(b[12:], 2)         // MH_EXECUTE
	le.PutUint32(b[16:], 1)         // ncmds
	le.PutUint32(b[20:], 72)        // sizeofcmds
	c := b[32:]
	le.PutUint32(c[0:], 0x19) // LC_SEGMENT_64
	le.PutUint32(c[4:], 72)
	copy(c[8:], "__TEXT")
	le.PutUint64(c[24:], 0x100000000) // vmaddr
	le.PutUint64(c[32:], 0x2000)      // vmsize
	le.PutUint64(c[40:], 0)           // fileoff
	le.PutUint64(c[48:], 0x2000)      // filesize
	le.PutUint32(c[56:], 5)           // maxprot
	le.PutUint32(c[60:], 5)           // initprot
	for i := 0; i < 0x400; i++ {
		le.PutUint32(b[0x1000+4*i:], 0xD5000000+uint32(i))
	}
	return b
}

func sumOf(b []byte) string {
	s := sha256.Sum256(b)
	return hex.EncodeToString(s[:])
}

func TestPatchFile(t *testing.T) {
	root := t.TempDir()
	orig := testMacho()
	path := filepath.Join(root, "usr/libexec/d")
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, orig, 0o755); err != nil {
		t.Fatal(err)
	}
	fp := filePatch{path: "usr/libexec/d", sum: sumOf(orig), patches: []fileCodePatch{
		{addr: 0x100001010, expect: []uint32{0xD5000004, 0xD5000005}, words: []uint32{0x52800000, 0xD65F03C0}},
		{addr: 0x100001100, expect: []uint32{0xD5000040}, words: []uint32{0x14000001}},
	}}
	changed, err := patchFile(root, fp)
	if err != nil || !changed {
		t.Fatalf("patchFile = %v, %v; want a change", changed, err)
	}
	b, _ := os.ReadFile(path)
	le := binary.LittleEndian
	for off, want := range map[int]uint32{0x1010: 0x52800000, 0x1014: 0xD65F03C0, 0x1100: 0x14000001, 0x1018: 0xD5000006} {
		if got := le.Uint32(b[off:]); got != want {
			t.Errorf("word at %#x = %#x, want %#x", off, got, want)
		}
	}
	if st, _ := os.Stat(path); st.Mode().Perm() != 0o755 {
		t.Errorf("mode = %v, want 0755", st.Mode())
	}
	// Patched already: the sum still matches, and nothing is written again.
	if changed, err := patchFile(root, fp); err != nil || changed {
		t.Errorf("second patchFile = %v, %v; want no change", changed, err)
	}

	// A half-patched file (one site done) is finished.
	half := bytes.Clone(orig)
	le.PutUint32(half[0x1100:], 0x14000001)
	os.WriteFile(path, half, 0o755)
	if changed, err := patchFile(root, fp); err != nil || !changed {
		t.Errorf("half-patched: patchFile = %v, %v; want a change", changed, err)
	}
	if b, _ := os.ReadFile(path); le.Uint32(b[0x1010:]) != 0x52800000 {
		t.Error("half-patched file not finished")
	}

	// Another build of the file: left as it is, which is an error.
	other := bytes.Clone(orig)
	other[0x1800] ^= 1
	os.WriteFile(path, other, 0o755)
	if changed, err := patchFile(root, fp); !errors.Is(err, errAnotherFile) || changed {
		t.Errorf("other build: patchFile = %v, %v; want no change and errAnotherFile", changed, err)
	}
	if b, _ := os.ReadFile(path); !bytes.Equal(b, other) {
		t.Error("another build's file was changed")
	}
	// The same build with other words at a site, as an earlier fwprep's: the sum says that it is the file.
	former := bytes.Clone(orig)
	le.PutUint32(former[0x1010:], 0x12345678)
	os.WriteFile(path, former, 0o755)
	if changed, err := patchFile(root, fp); err != nil || !changed {
		t.Errorf("former words: patchFile = %v, %v; want a change", changed, err)
	}
	if b, _ := os.ReadFile(path); le.Uint32(b[0x1010:]) != 0x52800000 {
		t.Error("the former words are still there")
	}

	// An address no segment holds is an error in the list.
	os.WriteFile(path, orig, 0o755)
	bad := fp
	bad.patches = []fileCodePatch{{addr: 0x100002000, expect: []uint32{0}, words: []uint32{0}}}
	if _, err := patchFile(root, bad); err == nil {
		t.Error("an address past the segment was taken")
	}
	// A missing file is not an error: the root may not have it.
	if changed, err := patchFile(root, filePatch{path: "usr/libexec/none", sum: fp.sum}); err != nil || changed {
		t.Errorf("missing file: %v, %v", changed, err)
	}
}

func TestVisionFilePatchesWellFormed(t *testing.T) {
	hexSum := regexp.MustCompile(`^[0-9a-f]{64}$`)
	for _, fp := range visionFilePatches {
		if !hexSum.MatchString(fp.sum) || fp.build == "" || fp.path == "" || fp.path[0] == '/' || len(fp.patches) == 0 {
			t.Errorf("%s: malformed", fp.path)
		}
		for _, p := range fp.patches {
			if len(p.expect) == 0 || len(p.expect) != len(p.words) || p.addr%4 != 0 {
				t.Errorf("%s: patch at %#x malformed", fp.path, p.addr)
			}
		}
	}
	if len(filePatchesFor(visionRoot(t, nil))) != len(visionFilePatches) {
		t.Error("a visionOS root does not get the vision file patches")
	}
	if filePatchesFor(t.TempDir()) != nil {
		t.Error("another root gets file patches")
	}
}

// The wakeboardd patches against the firmware's file, where a root is at hand
// (IDROID_VISION_ROOT; skipped otherwise, as nothing of Apple's is in the repository).
func TestVisionFilePatchesOnFirmware(t *testing.T) {
	src := os.Getenv("IDROID_VISION_ROOT")
	if src == "" {
		t.Skip("IDROID_VISION_ROOT not set")
	}
	for _, fp := range visionFilePatches {
		b, err := os.ReadFile(filepath.Join(src, fp.path))
		if err != nil {
			t.Fatal(err)
		}
		root := t.TempDir()
		path := filepath.Join(root, fp.path)
		os.MkdirAll(filepath.Dir(path), 0o755)
		os.WriteFile(path, b, 0o755)
		if changed, err := patchFile(root, fp); err != nil || !changed {
			t.Errorf("%s: patchFile = %v, %v; want a change", fp.path, changed, err)
		}
		if again, err := patchFile(root, fp); err != nil || again {
			t.Errorf("%s: patched twice: %v, %v", fp.path, again, err)
		}
	}
}

// fwprep job, which runs at each boot, brings a visionOS root's executables' patches up to date.
func TestJobPatchesVisionFiles(t *testing.T) {
	root := visionRoot(t, nil)
	orig := testMacho()
	path := filepath.Join(root, "usr/libexec/d")
	os.MkdirAll(filepath.Dir(path), 0o755)
	if err := os.WriteFile(path, orig, 0o755); err != nil {
		t.Fatal(err)
	}
	saved := visionFilePatches
	defer func() { visionFilePatches = saved }()
	visionFilePatches = []filePatch{{path: "usr/libexec/d", sum: sumOf(orig), patches: []fileCodePatch{
		{addr: 0x100001000, expect: []uint32{0xD5000000}, words: []uint32{0x52800000}}}}}
	if err := jobCmd([]string{"-root", root}); err != nil {
		t.Fatal(err)
	}
	if b, _ := os.ReadFile(path); binary.LittleEndian.Uint32(b[0x1000:]) != 0x52800000 {
		t.Error("fwprep job left the file unpatched")
	}
}
