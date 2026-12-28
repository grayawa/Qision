// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"os"
	"path/filepath"
	"slices"
	"testing"
)

// metallibOf makes a library of functions, each bitcode[i] for names[i], with `after` behind the
// bitcode.
func metallibOf(names []string, bitcode [][]byte, after string) []byte {
	le := binary.LittleEndian
	tag := func(name string, v []byte) []byte {
		return append(le.AppendUint16([]byte(name), uint16(len(v))), v...)
	}
	var list, code []byte
	list = le.AppendUint32(nil, uint32(len(names)))
	for i, name := range names {
		sum := sha256.Sum256(bitcode[i])
		at := le.AppendUint64(make([]byte, 16), uint64(len(code)))
		e := slices.Concat(tag("NAME", []byte(name+"\x00")), tag("TYPE", []byte{1}), tag("HASH", sum[:]),
			tag("OFFT", at), tag("MDSZ", le.AppendUint64(nil, uint64(len(bitcode[i])))), []byte("ENDT"))
		list = append(le.AppendUint32(list, uint32(len(e)+4)), e...)
		code = append(code, bitcode[i]...)
	}
	b := make([]byte, metallibHeader)
	copy(b, "MTLB")
	le.PutUint64(b[metallibFunctions:], metallibHeader)
	le.PutUint64(b[metallibFunctions+8:], uint64(len(list)))
	le.PutUint64(b[metallibBitcode:], uint64(metallibHeader+len(list)))
	le.PutUint64(b[metallibBitcode+8:], uint64(len(code)))
	b = slices.Concat(b, list, code, []byte(after))
	le.PutUint64(b[metallibFileSize:], uint64(len(b)))
	return b
}

func metalBitcode(t *testing.T, b []byte) map[string]string {
	t.Helper()
	all, err := metalFunctions(b)
	if err != nil {
		t.Fatal(err)
	}
	out := map[string]string{}
	for _, f := range all {
		code := b[f.bitcodeStart : f.bitcodeStart+f.bitcodeOf]
		if sum := sha256.Sum256(code); !bytes.Equal(sum[:], b[f.hash:f.hash+sha256.Size]) {
			t.Errorf("%s: the hash is not its bitcode's", f.name)
		}
		out[f.name] = string(code)
	}
	return out
}

func TestReplaceMetalFunctions(t *testing.T) {
	theirs := metallibOf([]string{"a", "b", "c"}, [][]byte{[]byte("A its own"), []byte("B"), []byte("C its own")}, "what follows")
	ours := metallibOf([]string{"c", "a"}, [][]byte{[]byte("C, longer than the one it replaces"), []byte("A new")}, "")
	out, err := replaceMetalFunctions(theirs, ours)
	if err != nil {
		t.Fatal(err)
	}
	got := metalBitcode(t, out)
	if len(got) != 3 || got["a"] != "A new" || got["b"] != "B" || got["c"] != "C, longer than the one it replaces" {
		t.Errorf("%q", got)
	}
	if !bytes.Contains(out, []byte("what follows")) || bytes.Index(out, []byte("what follows")) != bytes.Index(theirs, []byte("what follows")) {
		t.Error("the parts after the bitcode moved")
	}
	if _, err := replaceMetalFunctions(theirs, metallibOf([]string{"d"}, [][]byte{[]byte("D")}, "")); err == nil {
		t.Error("a function that is not there was replaced")
	}
	for n := range theirs {
		if _, err := replaceMetalFunctions(theirs[:n], ours); err == nil {
			t.Fatalf("a library cut off after %d bytes was taken", n)
		}
	}
}

// What was replaced comes back byte for byte, also after a second replacement on top of the first, and
// a library that was cut off or never had the functions gives nothing.
func TestFirmwareMetallib(t *testing.T) {
	names := []string{"a", "b", "c"}
	theirs := metallibOf(names, [][]byte{[]byte("A its own"), []byte("B, too"), []byte("C stays")}, "what follows")
	was := metallibReplaced{file: uint64(len(theirs)), bitcode: 9 + 6 + 7, functions: []metalFunctionSize{{"a", 9}, {"b", 6}}}
	first, err := replaceMetalFunctions(theirs, metallibOf([]string{"b", "a"}, [][]byte{[]byte("B new and longer"), []byte("A")}, ""))
	if err != nil {
		t.Fatal(err)
	}
	second, err := replaceMetalFunctions(first, metallibOf([]string{"a", "b"}, [][]byte{[]byte("A newer"), []byte("B newer")}, ""))
	if err != nil {
		t.Fatal(err)
	}
	for i, b := range [][]byte{theirs, first, second} {
		if got := firmwareMetallib(b, was); !bytes.Equal(got, theirs) {
			t.Errorf("%d: not the library it was", i)
		}
	}
	for n := range first {
		if firmwareMetallib(first[:n], was) != nil {
			t.Fatalf("a library cut off after %d bytes was taken", n)
		}
	}
	other := metallibOf([]string{"a", "d"}, [][]byte{[]byte("A its own"), bytes.Repeat([]byte("D"), 200)}, "")
	if firmwareMetallib(other, was) != nil {
		t.Error("a library without the functions was taken")
	}
}

// The library fwprep holds has the functions wakeboardd asks for by name, and no path of the computer
// that made it.
func TestVisionCompositeLibrary(t *testing.T) {
	got := metalBitcode(t, visionCompositeLibrary)
	want := []string{"composite_N_layers_vertex_func", "composite_1_layers_frag_func", "composite_2_layers_frag_func",
		"composite_3_layers_frag_func", "composite_4_layers_frag_func", "composite_5_layers_frag_func"}
	for _, name := range want {
		if got[name] == "" {
			t.Errorf("no %s", name)
		}
	}
	if len(got) != len(want) {
		t.Errorf("%d functions, not %d", len(got), len(want))
	}
	if bytes.Contains(visionCompositeLibrary, []byte("/Users/")) {
		t.Error("it holds a path")
	}
}

// Another build's library stays as it is, with an error, and a root without one is no error.
func TestInstallVisionCompositeOtherBuild(t *testing.T) {
	root := t.TempDir()
	if err := installVisionComposite(root); err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(root, visionCompositePath)
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		t.Fatal(err)
	}
	other := metallibOf([]string{"composite_N_layers_vertex_func"}, [][]byte{[]byte("another")}, "")
	if err := os.WriteFile(path, other, 0o644); err != nil {
		t.Fatal(err)
	}
	if err := installVisionComposite(root); err == nil {
		t.Error("no error for another build's library")
	}
	if b, _ := os.ReadFile(path); !bytes.Equal(b, other) {
		t.Error("another build's library was changed")
	}
	if _, err := os.Stat(path + visionCompositeKept); !os.IsNotExist(err) {
		t.Error("another build's library was kept as the firmware's")
	}
}

// The firmware's own library, where PISION_WAKEBOARDD_LIBRARY names a copy of it: ours go in, the rest
// stay, a second run changes nothing, and a changed one is made again from the copy that is kept.
func TestInstallVisionCompositeFirmware(t *testing.T) {
	from := os.Getenv("PISION_WAKEBOARDD_LIBRARY")
	if from == "" {
		t.Skip("no PISION_WAKEBOARDD_LIBRARY")
	}
	firmwares, err := os.ReadFile(from)
	if err != nil {
		t.Fatal(err)
	}
	root := t.TempDir()
	path := filepath.Join(root, visionCompositePath)
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, firmwares, 0o644); err != nil {
		t.Fatal(err)
	}
	var first []byte
	for range 3 {
		if err := installVisionComposite(root); err != nil {
			t.Fatal(err)
		}
		b, err := os.ReadFile(path)
		if err != nil {
			t.Fatal(err)
		}
		if first == nil {
			first = b
		} else if !bytes.Equal(b, first) {
			t.Error("another run made another library")
		}
		if err := os.WriteFile(path, append(b[:len(b):len(b)], 1), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	// The copy is lost: it comes back, from the library of this fwprep and from one with an earlier
	// one's functions, and the library is this one's afterwards.
	earlier := metallibOf([]string{"composite_1_layers_frag_func", "composite_N_layers_vertex_func"}, [][]byte{[]byte("an earlier one"), []byte("another")}, "")
	older, err := replaceMetalFunctions(firmwares, earlier)
	if err != nil {
		t.Fatal(err)
	}
	libraries := [][]byte{first, older}
	if from := os.Getenv("PISION_EARLIER_LIBRARY"); from != "" {
		b, err := os.ReadFile(from)
		if err != nil {
			t.Fatal(err)
		}
		libraries = append(libraries, b)
	}
	for i, b := range libraries {
		if err := errors.Join(os.Remove(path+visionCompositeKept), os.WriteFile(path, b, 0o644)); err != nil {
			t.Fatal(err)
		}
		if err := installVisionComposite(root); err != nil {
			t.Errorf("%d: %v", i, err)
		}
		if kept, _ := os.ReadFile(path + visionCompositeKept); !bytes.Equal(kept, firmwares) {
			t.Errorf("%d: the copy is not the firmware's", i)
		}
		if now, _ := os.ReadFile(path); !bytes.Equal(now, first) {
			t.Errorf("%d: not this fwprep's library", i)
		}
	}
	was, got, ours := metalBitcode(t, firmwares), metalBitcode(t, first), metalBitcode(t, visionCompositeLibrary)
	if len(got) != len(was) {
		t.Errorf("%d functions, not %d", len(got), len(was))
	}
	for name, code := range was {
		if o, ok := ours[name]; ok {
			code = o
		}
		if got[name] != code {
			t.Errorf("%s is another", name)
		}
	}
	if out := os.Getenv("PISION_COMPOSITE_OUT"); out != "" {
		if err := os.WriteFile(out, first, 0o644); err != nil {
			t.Fatal(err)
		}
	}
}
