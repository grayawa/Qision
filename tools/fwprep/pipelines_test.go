// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
)

// A .metallib of our own making: a header, a function list with the three tags a key needs, and
// the functions' "bitcode". `lie` spoils the first function's hash.
func madeLibrary(lie bool, functions ...string) []byte {
	le := binary.LittleEndian
	var code, list []byte
	for i, f := range functions {
		hash := sha256.Sum256([]byte(f))
		if lie && i == 0 {
			hash[0]++
		}
		tag := func(e []byte, name string, value []byte) []byte {
			return append(le.AppendUint16(append(e, name...), uint16(len(value))), value...)
		}
		e := tag(nil, "NAME", []byte("function"))
		e = tag(e, "HASH", hash[:])
		e = tag(e, "MDSZ", le.AppendUint64(nil, uint64(len(f))))
		e = tag(e, "OFFT", le.AppendUint64(make([]byte, 16), uint64(len(code))))
		e = append(e, "ENDT"...)
		list = append(le.AppendUint32(list, uint32(len(e)+4)), e...)
		code = append(code, f...)
	}
	data := make([]byte, 0x58)
	copy(data, "MTLB")
	le.PutUint64(data[0x18:], 0x58)
	le.PutUint64(data[0x20:], uint64(len(list)))
	le.PutUint64(data[0x48:], uint64(0x58+4+len(list)))
	le.PutUint64(data[0x50:], uint64(len(code)))
	data = append(le.AppendUint32(data, uint32(len(functions))), list...)
	return append(data, code...)
}

func universal(cpu uint32, data []byte) []byte {
	be := binary.BigEndian
	out := be.AppendUint32(nil, 0xcafebabe)
	out = be.AppendUint32(out, 2)
	other := []byte("code for one GPU")
	for _, s := range []struct {
		cpu   uint32
		at, n int
	}{{0x01000013, 48, len(other)}, {cpu, 48 + len(other), len(data)}} {
		for _, v := range []uint32{s.cpu, 0, uint32(s.at), uint32(s.n), 0} {
			out = be.AppendUint32(out, v)
		}
	}
	return append(append(out, other...), data...)
}

func TestLibraryKey(t *testing.T) {
	lib := madeLibrary(false, "one function", "another")
	at, end, ok := vouchedBitcode(lib)
	if !ok || string(lib[at:end]) != "one functionanother" {
		t.Fatalf("bitcode at %d to %d, %v", at, end, ok)
	}
	// The bitcode is named by the hashes, which are outside it.
	if keyOfLibrary(lib) != keyOfPieces("rgfx-library-v2", lib[:at]) {
		t.Error("not the key of what is outside the bitcode")
	}
	if keyOfLibrary(lib) == keyOfLibrary(madeLibrary(false, "one function", "anothes")) {
		t.Error("another function, the same key")
	}
	lied := madeLibrary(true, "one function", "another")
	if keyOfLibrary(lied) != keyOfPieces("rgfx-library-whole-v2", lied) {
		t.Error("a hash that is not the bitcode's was believed")
	}
	for n := range lib {
		keyOfLibrary(lib[:n]) // cut anywhere: no panic
	}
	// Pieces do not depend on how the runs are cut.
	long := bytes.Repeat([]byte("0123456789"), 60000)
	if keyOfPieces("p", long) != keyOfPieces("p", long[:300000], long[300000:]) {
		t.Error("two runs, another key")
	}
}

func TestAirLibrary(t *testing.T) {
	dir := t.TempDir()
	lib := madeLibrary(false, "code")
	for name, c := range map[string]struct {
		data []byte
		ok   bool
	}{
		"plain":     {lib, true},
		"universal": {universal(0x01000017, lib), true},
		"others":    {universal(0x01000014, lib), false},
		"cut":       {universal(0x01000017, lib)[:100], false},
		"none":      {[]byte("no library at all"), false},
		"empty":     {nil, false},
	} {
		path := filepath.Join(dir, name)
		if err := os.WriteFile(path, c.data, 0o644); err != nil {
			t.Fatal(err)
		}
		got, err := airLibrary(path)
		if c.ok != (err == nil) || c.ok && !bytes.Equal(got, lib) {
			t.Errorf("%s: %d bytes, %v", name, len(got), err)
		}
	}
}

func TestPackForm(t *testing.T) {
	for _, form := range [][]byte{
		nil, {0}, {0, 0}, []byte("abc"), []byte("main0\x00\x00\x00"), []byte("say \"hello\" *3. there"),
		{1, 0, 2, 0, 0, 0xff}, bytes.Repeat([]byte{0}, 300),
	} {
		text := packForm(form)
		got, err := unpackForm(text)
		if err != nil || !bytes.Equal(got, form) {
			t.Errorf("%q -> %s -> %q, %v", form, text, got, err)
		}
		if strings.ContainsAny(text, " \n") {
			t.Errorf("%s is no single word", text)
		}
	}
	for _, bad := range []string{"*", "*3", "*-1.", "*99999999999.", "\"open", "0", "zz"} {
		if _, err := unpackForm(bad); err == nil {
			t.Errorf("%q was taken", bad)
		}
	}
}

// What a run left is written as a list, and the list fills an empty directory with the same
// files, but for the pipeline whose library was made while the system ran.
func TestPipelinesThereAndBack(t *testing.T) {
	root, kept, out := t.TempDir(), t.TempDir(), t.TempDir()
	libs := [][]byte{madeLibrary(false, "a"), madeLibrary(false, "b", "c"), madeLibrary(false, "stitched")}
	paths := []string{"System/Library/One.framework/default.metallib", "System/Library/Two two.metallib"}
	for i, p := range paths {
		p = filepath.Join(root, p)
		data := libs[i]
		if i == 1 {
			data = universal(0x01000017, data)
		}
		if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(p, data, 0o644); err != nil {
			t.Fatal(err)
		}
	}
	// A library of the Data volume is none of the firmware's: its pipelines have no place in the list.
	theirs := filepath.Join(root, "private/var/containers/Bundle/default.metallib")
	if err := os.MkdirAll(filepath.Dir(theirs), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(theirs, libs[2], 0o644); err != nil {
		t.Fatal(err)
	}
	made := &pipelineList{}
	for _, d := range libs {
		made.libraries = append(made.libraries, pipelineLibrary{key: keyOfLibrary(d)})
	}
	form := append(bytes.Repeat([]byte{0}, 40), "vertexMain"...)
	made.entries = []pipelineEntry{
		{[]pipelineUse{{8, 1}, {16, 0}}, form, nil},
		{[]pipelineUse{{8, 2}}, form, nil},
		{[]pipelineUse{{8, 1}}, form, []byte("sixteen bytes or, with a slot, 4 more...")},
		{[]pipelineUse{{8, 1}}, form, nil},
	}
	os.Mkdir(filepath.Join(kept, "entries"), 0o755)
	want := map[string][]byte{}
	for i, e := range made.entries {
		name, data := encodeEntry(made, e, uint64(100-i))
		if err := os.WriteFile(filepath.Join(kept, "entries", name), data, 0o644); err != nil {
			t.Fatal(err)
		}
		if i != 1 {
			want[name] = data[:len(data)-8]
		}
	}
	os.WriteFile(filepath.Join(kept, "entries", "noise"), []byte("noise"), 0o644)
	list := filepath.Join(t.TempDir(), "list")
	if err := exportPipelines(root, kept, list); err != nil {
		t.Fatal(err)
	}
	text, _ := os.ReadFile(list)
	l, err := readPipelineList(bytes.NewReader(text))
	if err != nil {
		t.Fatalf("%v in\n%s", err, text)
	}
	// The one seen first is first, and the library it needs has the first number.
	if len(l.entries) != 3 || !bytes.Equal(l.entries[1].drawn, made.entries[2].drawn) || len(l.libraries) != 2 || l.libraries[0].path != paths[1] ||
		!reflect.DeepEqual(l.entries[0].uses, []pipelineUse{{8, 0}}) || !bytes.Contains(text, []byte(`"vertexMain"`)) {
		t.Errorf("the list is\n%s", text)
	}
	if err := fillPipelines(root, l, out); err != nil {
		t.Fatal(err)
	}
	names, _ := os.ReadDir(filepath.Join(out, "entries"))
	if len(names) != len(want) {
		t.Errorf("%d entries, not %d", len(names), len(want))
	}
	for name, body := range want {
		got, err := os.ReadFile(filepath.Join(out, "entries", name))
		if err != nil || !bytes.Equal(got[:len(got)-8], body) {
			t.Errorf("entry %s: %v", name, err)
		}
	}
	for _, d := range libs[:2] {
		key := keyOfLibrary(d)
		got, err := os.ReadFile(filepath.Join(out, "blobs", hex.EncodeToString(key[:])))
		if err != nil || !bytes.Equal(got, d) {
			t.Errorf("library %x: %v", key, err)
		}
	}

	// A root with another library: its pipelines are left out, the others stay.
	if err := os.WriteFile(filepath.Join(root, paths[0]), libs[2], 0o644); err != nil {
		t.Fatal(err)
	}
	out = t.TempDir()
	if err := fillPipelines(root, l, out); err != nil {
		t.Fatal(err)
	}
	if names, _ := os.ReadDir(filepath.Join(out, "entries")); len(names) != 2 {
		t.Errorf("%d entries with a library gone", len(names))
	}
}

func TestPipelineListRefusals(t *testing.T) {
	key := strings.Repeat("ab", 32)
	for _, bad := range []string{
		"", "pipelines 2\n",
		"pipelines 1\nlibrary " + key + " ../../etc/passwd\n",
		"pipelines 1\nlibrary abcd a\n",
		"pipelines 1\npipeline 0=0 *40.\n",
		"pipelines 1\nlibrary " + key + " a\npipeline 36=0 *40.\n",
		"pipelines 1\nlibrary " + key + " a\npipeline 0=-1 *40.\n",
		"pipelines 1\nlibrary " + key + " a\npipeline 0=0 *40. abcd\n",
		"pipelines 1\nlibrary " + key + " a\npipeline 0=0 *40. " + key[:36] + "\n",
		"pipelines 1\nsomething else here\n",
	} {
		if _, err := readPipelineList(strings.NewReader(bad)); err == nil {
			t.Errorf("%q was taken", bad)
		}
	}
	l, err := readPipelineList(strings.NewReader("pipelines 1\n# a note\n\nlibrary " + key + " a b\npipeline 0=0 *40.\n"))
	if err != nil || len(l.entries) != 1 || l.libraries[0].path != "a b" {
		t.Errorf("%+v, %v", l, err)
	}
}
