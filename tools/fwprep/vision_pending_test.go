// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"encoding/hex"
	"os"
	"path/filepath"
	"slices"
	"testing"
)

func TestVisionPendingPatch(t *testing.T) {
	root := visionRoot(t, map[string]any{})
	dir := filepath.Join(root, "System/Library/Caches/com.apple.dyld")
	if err := os.MkdirAll(dir, 0o755); err != nil {
		t.Fatal(err)
	}
	defer selectCodePatches(t.TempDir())
	file := filepath.Join(dir, "dyld_shared_cache_arm64e")
	// Exercise the real list with a made-up original at one checksum site.
	list := slices.Clone(visionCodePatches)
	i := slices.IndexFunc(list, func(p codePatch) bool { return p.sum != "" })
	if i < 0 {
		t.Fatal("missing checksum site")
	}
	old := slices.Repeat([]uint32{0x12345678}, len(list[i].words))
	var raw []byte
	for _, w := range old {
		raw = le.AppendUint32(raw, w)
	}
	list[i].sum = sumOf(raw)
	p := list[i]
	patchesByCache[visionCacheUUID] = list
	defer func() { patchesByCache[visionCacheUUID] = visionCodePatches }()
	const off = 0x1000
	image := func(split int) []byte {
		b := make([]byte, off+4*len(p.words))
		copy(b, "dyld_v1  arm64e")
		uuid, _ := hex.DecodeString(visionCacheUUID)
		copy(b[0x58:], uuid)
		le.PutUint32(b[0x10:], 0x100)
		le.PutUint32(b[0x14:], 1)
		le.PutUint64(b[0x100:], p.addr)
		le.PutUint64(b[0x108:], uint64(len(b)-off))
		le.PutUint64(b[0x110:], off)
		for i, w := range old {
			if i < split {
				w = p.words[i]
			}
			le.PutUint32(b[off+4*i:], w)
		}
		return b
	}
	write := func(path string, data []byte) {
		t.Helper()
		if err := os.WriteFile(path, data, 0o600); err != nil {
			t.Fatal(err)
		}
	}
	check := func(b []byte, ok bool) {
		t.Helper()
		write(file, b)
		if err := patchCache(dir); (err == nil) != ok {
			t.Fatalf("patch result %v, want success %t", err, ok)
		}
		want := b
		if ok {
			want = image(len(p.words))
		}
		if got, err := os.ReadFile(file); err != nil || !bytes.Equal(got, want) {
			t.Fatalf("unexpected cache contents: %v", err)
		}
	}
	check(image(0), true)
	check(image(len(p.words)), true)
	check(image(1), false)
	pending := visionPending(file, &p, off, old)
	if got, err := pending.firmwareWords(&p); err != nil || !slices.Equal(got, old) {
		t.Fatalf("saved original: %v", err)
	}
	path := pending.originalPath(&p)
	if filepath.Dir(path) != filepath.Join(filepath.Dir(root), "firmware") {
		t.Fatal("saved original would move with the root")
	}
	write(pending.path, pending.record)
	for _, bad := range [][]byte{raw[4:], append(bytes.Clone(raw[4:]), 0, 0, 0, 0)} {
		write(path, bad)
		check(image(1), false)
	}
	write(path, raw)
	for i := 0; i <= len(p.words); i++ {
		write(pending.path, pending.record)
		check(image(i), true)
		if _, err := os.Stat(pending.path); !os.IsNotExist(err) {
			t.Fatalf("pending record after split %d: %v", i, err)
		}
		check(image(len(p.words)), true)
	}
	for _, bad := range [][]byte{
		[]byte("unknown"), visionPending(file, &p, off+4, old).record,
		visionPending(file, &p, off, append(slices.Clone(old[1:]), insnNop)).record,
		visionPending(file+".1", &p, off, old).record,
	} {
		write(pending.path, bad)
		check(image(1), false)
	}
	write(pending.path, pending.record)
	b := image(2)
	b[off+8] ^= 1
	check(b, false)
	b = image(2)
	le.PutUint32(b[off+12:], p.words[3])
	check(b, false)
	// A failed job must not advance the stamp. The same transition can
	// finish on the next start, then stay current without its record.
	rest := slices.DeleteFunc(slices.Clone(visionCodePatches), func(site codePatch) bool { return site.addr == p.addr })
	write(file+".01", visionSiteImage(rest))
	stamp := filepath.Join(root, "System/Library/Caches/idroid/cache-patches.version")
	if err := refreshCachePatches(root); err == nil {
		t.Fatal("accepted an out-of-order write")
	}
	if _, err := os.Stat(stamp); !os.IsNotExist(err) {
		t.Fatal("stamped a failed transition")
	}
	write(file, image(2))
	for range 2 {
		if err := refreshCachePatches(root); err != nil {
			t.Fatal(err)
		}
		if got, err := os.ReadFile(stamp); err != nil || string(got) != visionPatchVersion() {
			t.Fatalf("stamp %q, %v", got, err)
		}
		if got, err := os.ReadFile(file); err != nil || !bytes.Equal(got, image(len(p.words))) {
			t.Fatalf("unfinished transition: %v", err)
		}
	}
	// A later release can retire the replacement without embedding the
	// original or mistaking the installed replacement for that original.
	restore, err := pending.firmwareWords(&p)
	if err != nil {
		t.Fatal(err)
	}
	list[i].words, list[i].was = restore, [][]uint32{p.words}
	if err := patchCache(dir); err != nil {
		t.Fatal(err)
	}
	if got, err := os.ReadFile(file); err != nil || !bytes.Equal(got, image(0)) {
		t.Fatalf("restoring the site: %v", err)
	}
	if got, err := pending.firmwareWords(&p); err != nil || !slices.Equal(got, old) {
		t.Fatalf("original changed during restore: %v", err)
	}
}

// A release can change its replacement. Only a whole previous replacement
// or its recorded transition to the new one is known, even without a backup.
func TestVisionPreviousRelease(t *testing.T) {
	defer selectCodePatches(t.TempDir())
	defer func() { patchesByCache[visionCacheUUID] = visionCodePatches }()
	dir := t.TempDir()
	file := filepath.Join(dir, "dyld_shared_cache_arm64e")
	for _, n := range []int{1, 2, 9} {
		old := slices.Repeat([]uint32{1}, n)
		p := codePatch{addr: 0x1000, expect: make([]uint32, n), words: slices.Repeat([]uint32{2}, n),
			was: [][]uint32{old, slices.Repeat([]uint32{3}, n)}}
		if n >= 8 {
			p.expect, p.sum = nil, sumOf(make([]byte, n*4))
		}
		patchesByCache[visionCacheUUID] = []codePatch{p}
		image := func(words []uint32) []byte {
			return visionSiteImage([]codePatch{{addr: p.addr, expect: words}})
		}
		check := func(words []uint32, ok bool) {
			t.Helper()
			want := image(words)
			if err := os.WriteFile(file, want, 0o600); err != nil {
				t.Fatal(err)
			}
			if err := patchCache(dir); (err == nil) != ok {
				t.Fatalf("%d words, want success %t: %v", n, ok, err)
			}
			if ok {
				want = image(p.words)
			}
			if got, err := os.ReadFile(file); err != nil || !bytes.Equal(got, want) {
				t.Fatalf("cache after %d words: %v", n, err)
			}
		}
		for _, prior := range p.was {
			check(prior, true)
		}
		bad := slices.Clone(old)
		bad[n-1] = 4
		check(bad, false)
		if n == 1 {
			continue
		}
		mixed := slices.Clone(old)
		mixed[0] = p.was[1][0]
		check(mixed, false)
		off := uint64(len(image(old)) - 4*n)
		// An upgrade may arrive while the previous release was still
		// changing the first replacement to the second.
		previous := p
		previous.words = p.was[1]
		interrupted := visionPending(file, &previous, off, old)
		if err := os.WriteFile(interrupted.path, interrupted.record, 0o600); err != nil {
			t.Fatal(err)
		}
		check(mixed, true)
		pending := visionPending(file, &p, off, old)
		for i := 0; i <= n; i++ {
			if err := os.WriteFile(pending.path, pending.record, 0o600); err != nil {
				t.Fatal(err)
			}
			check(slices.Concat(p.words[:i], old[i:]), true)
		}
	}
}

// A second site that does not fit must leave even the first site's
// original and pending files unwritten.
func TestVisionChecksumBeforeWriting(t *testing.T) {
	defer selectCodePatches(t.TempDir())
	defer func() { patchesByCache[visionCacheUUID] = visionCodePatches }()
	dir := t.TempDir()
	file := filepath.Join(dir, "dyld_shared_cache_arm64e")
	original := make([]uint32, 8)
	sites := []codePatch{{addr: 0x1000, expect: original}, {addr: 0x2000, expect: original}}
	b := visionSiteImage(sites)
	b[len(b)-1] ^= 1
	for i := range sites {
		sites[i].expect = nil
		sites[i].sum = sumOf(make([]byte, 32))
		sites[i].words = slices.Repeat([]uint32{1}, 8)
	}
	patchesByCache[visionCacheUUID] = sites
	if err := os.WriteFile(file, b, 0o600); err != nil {
		t.Fatal(err)
	}
	if err := patchCache(dir); err == nil || err.Error() != "dyld_shared_cache_arm64e: patch at 0x2000: not the code it was made for" {
		t.Fatalf("unexpected checksum result: %v", err)
	}
	if got, err := os.ReadFile(file); err != nil || !bytes.Equal(got, b) {
		t.Fatalf("cache changed: %v", err)
	}
	if entries, err := os.ReadDir(dir); err != nil || len(entries) != 1 {
		t.Fatalf("unexpected files: %v, %v", entries, err)
	}
}
