// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"archive/zip"
	"bytes"
	"errors"
	"io"
	"os"
	"path/filepath"
	"testing"
)

func TestLocalIPSW(t *testing.T) {
	for _, device := range []string{phoneDevice, "Watch7,1", "iPad14,1", macDevice} {
		t.Run(device, func(t *testing.T) { testLocalIPSW(t, firmwares[device].members()) })
	}
}

func testLocalIPSW(t *testing.T, localMembers []ipswMember) {
	for i := range localMembers {
		localMembers[i].size = 3
	}
	build := func(compressed bool, duplicate bool) []byte {
		var b bytes.Buffer
		w := zip.NewWriter(&b)
		for i, m := range localMembers {
			method := uint16(zip.Store)
			if i == 0 || compressed {
				method = zip.Deflate
			}
			f, e := w.CreateHeader(&zip.FileHeader{Name: m.name, Method: method})
			if e != nil {
				t.Fatal(e)
			}
			f.Write([]byte("abc"))
		}
		if duplicate {
			f, _ := w.Create(localMembers[0].name)
			f.Write([]byte("abc"))
		}
		if e := w.Close(); e != nil {
			t.Fatal(e)
		}
		return b.Bytes()
	}
	raw := build(false, false)
	a, e := parseLocalIPSW(bytes.NewReader(raw), int64(len(raw)), localMembers)
	if e != nil {
		t.Fatal(e)
	}
	tree, e := a.tree()
	if e != nil || string(tree) != "abc" {
		t.Fatal(tree, e)
	}
	r, n, e := a.section(localMembers[1].name)
	if e != nil || n != 3 {
		t.Fatal(n, e)
	}
	b := make([]byte, 3)
	if _, e = r.ReadAt(b, 0); e != nil || string(b) != "abc" {
		t.Fatal(b, e)
	}
	if _, e = r.ReadAt(b, 3); e != io.EOF {
		t.Fatal(e)
	}
	// Corrupt the device tree CRC in the central directory, not an AEA member:
	// AEA integrity is checked by the decryptor during installation.
	a.members[localMembers[0].name].CRC32 ^= 1
	if _, e = a.tree(); e == nil {
		t.Fatal("device tree CRC corruption accepted")
	}
	for _, bad := range [][]byte{build(true, false), build(false, true)} {
		if _, e = parseLocalIPSW(bytes.NewReader(bad), int64(len(bad)), localMembers); e == nil {
			t.Fatal("invalid archive accepted")
		}
	}
}

// A file that is not the firmware is said to be that, in words the app knows.
func TestWrongLocalIPSW(t *testing.T) {
	fw := firmwares[visionDevice]
	name := filepath.Join(t.TempDir(), "other.ipsw")
	if e := os.WriteFile(name, []byte("another file"), 0o600); e != nil {
		t.Fatal(e)
	}
	f, e := os.Open(name)
	if e != nil {
		t.Fatal(e)
	}
	defer f.Close()
	if _, e = openLocalIPSW(f, fw); !errors.Is(e, errWrongIPSW) {
		t.Fatal("another size:", e)
	}
	var b bytes.Buffer
	w := zip.NewWriter(&b)
	w.Create("a member of another firmware")
	w.Close()
	for _, raw := range [][]byte{[]byte("no archive"), b.Bytes()} {
		if _, e = parseLocalIPSW(bytes.NewReader(raw), int64(len(raw)), fw.members()); !errors.Is(e, errWrongIPSW) {
			t.Fatal("the right size, another content:", e)
		}
	}
}

// failing is a file that is gone, or was cut, from byte `at` on.
type failing struct {
	*bytes.Reader
	at  int64
	err error
}

func (f *failing) ReadAt(p []byte, off int64) (int, error) {
	if off+int64(len(p)) > f.at {
		return 0, f.err
	}
	return f.Reader.ReadAt(p, off)
}

// A file that goes away while it is read is said to be that, not to be damaged or another one.
func TestLostLocalIPSW(t *testing.T) {
	var b bytes.Buffer
	w := zip.NewWriter(&b)
	members := []ipswMember{{name: "tree", size: 3}, {name: "image", size: 3, stored: true}}
	for _, m := range members {
		f, e := w.CreateHeader(&zip.FileHeader{Name: m.name, Method: zip.Store})
		if e != nil {
			t.Fatal(e)
		}
		f.Write([]byte("abc"))
	}
	w.Close()
	size := int64(b.Len())
	for _, how := range []error{errors.New("input/output error"), io.EOF, io.ErrUnexpectedEOF} {
		file := &failing{bytes.NewReader(b.Bytes()), size, how}
		a, e := parseLocalIPSW(ipswSource{file, size}, size, members)
		if e != nil {
			t.Fatal(e)
		}
		r, n, e := a.section("image")
		if e != nil {
			t.Fatal(e)
		}
		p := make([]byte, n)
		if _, e = r.ReadAt(p, 0); e != nil || string(p) != "abc" {
			t.Fatal(p, e)
		}
		if _, e = (ipswSource{file, size}).ReadAt(p, size-1); e != io.EOF && !errors.Is(e, errLostIPSW) {
			t.Fatal("past its end:", e)
		}
		file.at = 0
		if _, e = r.ReadAt(p, 0); !errors.Is(e, errLostIPSW) {
			t.Fatal("gone while it is read:", e)
		}
		if _, e = parseLocalIPSW(ipswSource{file, size}, size, members); !errors.Is(e, errLostIPSW) || errors.Is(e, errWrongIPSW) {
			t.Fatal("gone as it is opened:", e)
		}
	}
	// Its true end is no fault.
	if n, e := (ipswSource{bytes.NewReader(b.Bytes()), size}).ReadAt(make([]byte, 8), size-3); n != 3 || e != io.EOF {
		t.Fatal(n, e)
	}
}
