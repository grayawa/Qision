// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"debug/macho"
	"encoding/binary"
	"os"
	"path/filepath"
	"slices"
	"testing"
)

const visionNop = 0xD503201F

func visionSwapWords(t *testing.T, list []filePatch) (lock, unlock fileCodePatch) {
	t.Helper()
	for _, fp := range list {
		for _, p := range fp.patches {
			switch p.addr {
			case visionSwapLock:
				lock = p
			case visionSwapUnlock:
				unlock = p
			}
		}
	}
	if lock.addr == 0 || unlock.addr == 0 {
		t.Fatal("no patch for the swap's lock")
	}
	return
}

// The swap's CPU lock is taken out.
func TestVisionSwapLock(t *testing.T) {
	lock, unlock := visionSwapWords(t, filePatchesFor(visionRoot(t, nil)))
	for _, p := range []fileCodePatch{lock, unlock} {
		if !slices.Equal(p.words, []uint32{visionNop}) || p.expect[0]>>26 != 0x25 {
			t.Errorf("%#x: %#x for %#x", p.addr, p.words, p.expect)
		}
	}
}

// machoCalls gives, for the words from `from` to `to` (unslid, inclusive) of a thin Mach-O, the imported symbol each
// `bl` calls through its stub ("" for a call that is no stub's), in order.
func machoCalls(t *testing.T, b []byte, from, to uint64) []string {
	t.Helper()
	f, err := macho.NewFile(bytes.NewReader(b))
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	if f.Symtab == nil || f.Dysymtab == nil {
		t.Fatal("no symbol tables")
	}
	// The stubs' section: its first indirect symbol and a stub's size are the section's two reserved words, which
	// debug/macho does not keep, so they are read from the segment's load command (section_64, 80 bytes each after
	// the 72 of segment_command_64; reserved1 at 68, reserved2 at 72).
	type stubs struct{ addr, size, first, each uint64 }
	var all []stubs
	for _, l := range f.Loads {
		seg, ok := l.(*macho.Segment)
		if !ok {
			continue
		}
		raw := seg.Raw()
		for o := 72; o+80 <= len(raw); o += 80 {
			if flags := binary.LittleEndian.Uint32(raw[o+64:]); flags&0xff != 8 { // S_SYMBOL_STUBS
				continue
			}
			all = append(all, stubs{binary.LittleEndian.Uint64(raw[o+32:]), binary.LittleEndian.Uint64(raw[o+40:]),
				uint64(binary.LittleEndian.Uint32(raw[o+68:])), uint64(binary.LittleEndian.Uint32(raw[o+72:]))})
		}
	}
	if len(all) == 0 {
		t.Fatal("no stubs")
	}
	var places []fileCodePatch
	for a := from; a <= to; a += 4 {
		places = append(places, fileCodePatch{addr: a, words: []uint32{0}})
	}
	offs, err := machoFileOffsets(b, places)
	if err != nil {
		t.Fatal(err)
	}
	var calls []string
	for i, o := range offs {
		w := binary.LittleEndian.Uint32(b[o:])
		if w>>26 != 0x25 { // bl
			continue
		}
		target := places[i].addr + uint64(int64(int32(w<<6))>>4)
		name := ""
		for _, s := range all {
			if target < s.addr || target >= s.addr+s.size || s.each == 0 {
				continue
			}
			if n := s.first + (target-s.addr)/s.each; n < uint64(len(f.Dysymtab.IndirectSyms)) {
				if sym := f.Dysymtab.IndirectSyms[n]; int(sym) < len(f.Symtab.Syms) {
					name = f.Symtab.Syms[sym].Name
				}
			}
		}
		calls = append(calls, name)
	}
	return calls
}

// Against the firmware's wakeboardd, where a root is at hand (IDROID_VISION_ROOT; skipped otherwise): the two calls
// that are taken out are the surface's lock and unlock, what lies between them only tells the framebuffer of the
// swap, and the patched file has neither call left.
func TestVisionSwapLockOnFirmware(t *testing.T) {
	src := os.Getenv("IDROID_VISION_ROOT")
	if src == "" {
		t.Skip("IDROID_VISION_ROOT not set")
	}
	const file = "usr/libexec/wakeboardd"
	b, err := os.ReadFile(filepath.Join(src, file))
	if err != nil {
		t.Fatal(err)
	}
	// From `bl IOMobileFramebufferSwapBegin` to the unlock: the whole of what the function does to the display.
	const begin = 0x100080F1C
	want := []string{"_IOMobileFramebufferSwapBegin", "_mach_wait_until", "_IOSurfaceLock", "_IOMobileFramebufferSwapSetLayer",
		"_IOMobileFramebufferSwapEnd", "_IOMobileFramebufferSwapWaitWithTimeout", "_IOSurfaceUnlock"}
	if have := machoCalls(t, b, begin, visionSwapUnlock); !slices.Equal(have, want) {
		t.Fatalf("the firmware's swap calls %q, want %q", have, want)
	}
	if have := machoCalls(t, b, visionSwapLock, visionSwapLock); !slices.Equal(have, []string{"_IOSurfaceLock"}) {
		t.Errorf("%#x calls %q", uint64(visionSwapLock), have)
	}
	root := visionRoot(t, nil)
	path := filepath.Join(root, file)
	os.MkdirAll(filepath.Dir(path), 0o755)
	os.WriteFile(path, b, 0o755)
	if err := patchRootFiles(root); err != nil {
		t.Fatal(err)
	}
	patched, _ := os.ReadFile(path)
	if have := machoCalls(t, patched, begin, visionSwapUnlock); !slices.Equal(have, slices.Concat(want[:2], want[3:6])) {
		t.Errorf("the patched swap calls %q", have)
	}
}
