// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"

	"github.com/blacktop/go-plist"
)

// Apply the real patcher twice, including a cache prepared before originals were kept.
func TestVisionPatchesOverTheirOwn(t *testing.T) {
	defer selectCodePatches(t.TempDir())
	activePatches = visionCodePatches
	b := visionSiteImage(visionCodePatches)
	first := bytes.Clone(b)
	if n, err := applyCodePatches(first); err != nil || n != len(visionCodePatches) || bytes.Equal(first, b) {
		t.Fatalf("first pass: %d sites, %v", n, err)
	}
	second := bytes.Clone(first)
	if n, err := applyCodePatches(second); err != nil || n != len(visionCodePatches) || !bytes.Equal(first, second) {
		t.Fatalf("second pass: %d sites, %v", n, err)
	}
	for _, p := range visionCodePatches {
		if p.addr == 0x2BB4BE104 && p.words[0] == 0x52800000 {
			return
		}
	}
	t.Error("the travel mode is asked for: backboardd and arkitd would wait for each other")
}

// arkitd's list of services, by following the patched code: which of the page's constants lie in the array it hands on,
// and that nothing of the frame lies where another part of it is.
func TestVisionTrackedServices(t *testing.T) {
	code := map[uint64]uint32{}
	for _, p := range visionCodePatches {
		for i, w := range p.words {
			code[p.addr+4*uint64(i)] = w
		}
	}
	// ldr/str Xt, [Xn, #imm] and stp/ldp Xt, Xu, [Xn, #imm] of 8-byte registers.
	regs, stack := map[uint32]uint32{}, map[uint32]uint32{}
	const page, deref = 1 << 16, 1 << 17
	for at := uint64(0x1BA9991B4); at <= 0x1BA999200; at += 4 {
		w, known := code[at]
		if !known {
			if at != 0x1BA9991C4 && at != 0x1BA9991C8 { // x8 and x19: NSSet's class
				t.Fatalf("%#x is not patched", at)
			}
			delete(regs, 8)
			continue
		}
		d, n, d2 := w&31, w>>5&31, w>>10&31
		switch {
		case w == insnNop:
		case w == 0xF012C0CA:
			regs[10] = page
		case w>>22 == 0xF9400000>>22 && regs[n] == page:
			regs[d] = page | w>>10&0xfff*8
		case w>>22 == 0xF9400000>>22 && w>>10&0xfff == 0 && regs[n]&page != 0:
			regs[d] = regs[n] | deref
		case w>>22 == 0xF9000000>>22 && n == 31:
			stack[w>>10&0xfff*8] = regs[d]
		case w>>22 == 0xA9000000>>22 && n == 31:
			stack[w>>15&0x7f*8], stack[w>>15&0x7f*8+8] = regs[d], regs[d2]
		default:
			t.Fatalf("%#x: %#x is not understood", at, w)
		}
	}
	for i, want := range []uint32{0x8e0, 0x938, 0xa78, 0x9f0, 0x958, 0x968} {
		if have := stack[8+8*uint32(i)]; have != want|page|deref {
			t.Errorf("entry %d is %#x, want %#x", i, have, want)
		}
	}
	if count := code[0x1BA999210] >> 5 & 0xffff; count != 6 {
		t.Errorf("%d services", count)
	}
	// The frame as it is built and as it is taken down; the array ends below the first saved register.
	for _, pair := range [][2]uint64{{0x1BA9991A4, 0x1BA999288}, {0x1BA9991A8, 0x1BA999284}, {0x1BA9991AC, 0x1BA999280}} {
		save, load := code[pair[0]], code[pair[1]]
		if save|1<<22 != load || save>>15&0x7f*8 < 8+8*uint32(len(stack)) || save>>15&0x7f*8+16 > 0x70 {
			t.Errorf("%#x and %#x: %#x, %#x", pair[0], pair[1], save, load)
		}
	}
	if code[0x1BA9991A0]>>10&0xfff != 0x70 || code[0x1BA99928C]>>10&0xfff != 0x70 {
		t.Error("the frame's size")
	}
}

// Whether visionOS hears that the headset is worn: "on the head" decides, and somebody else's setting beside that stays.
func TestVisionWornPref(t *testing.T) {
	root := t.TempDir()
	path := filepath.Join(root, accessibilityManagedRelPath)
	for _, other := range []bool{false, false, true} {
		if other {
			if err := mergePlist(path, map[string]any{"Other": "x"}); err != nil {
				t.Fatal(err)
			}
		}
		if err := setVisionWornPref(root); err != nil {
			t.Fatal(err)
		}
		raw, err := os.ReadFile(path)
		if err != nil {
			t.Fatal(err)
		}
		prefs := map[string]any{}
		if _, err := plist.Unmarshal(raw, &prefs); err != nil {
			t.Fatal(err)
		}
		if prefs[visionWornPref] != true || (prefs["Other"] == "x") != other {
			t.Fatalf("%v", prefs)
		}
	}
}
