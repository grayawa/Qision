// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"slices"
	"testing"
)

// arkitd's start leaves out both waits for the cameras, tells nobody of its Polaris context, and opens the services of our
// list only (TestVisionTrackedServices), no control service. It looks for added algorithms.
func TestVisionArkitdStart(t *testing.T) {
	patched := map[uint64]uint32{}
	for _, p := range visionCodePatches {
		if p.sum == "" && len(p.expect) != len(p.words) {
			t.Fatalf("patch at %#x: %d words for %d", p.addr, len(p.words), len(p.expect))
		}
		for i, w := range p.words {
			a := p.addr + 4*uint64(i)
			if _, twice := patched[a]; twice {
				t.Fatalf("%#x is patched twice", a)
			}
			patched[a] = w
		}
	}
	const (
		waitForCamera   = 0x1BA9B0058
		waitForSnapshot = 0x1BA9B00B8
		schedulerEnd    = 0x1BA9B00BC // the releases before the epilogue
	)
	w := patched[waitForCamera]
	if to := waitForCamera + 4*uint64(w&0x3FFFFFF); w>>26 != 5 || to != schedulerEnd || to <= waitForSnapshot {
		t.Errorf("the wait for the camera provider becomes %#x, want a branch to %#x", w, schedulerEnd)
	}
	for _, c := range []struct {
		addr uint64
		want uint32
		what string
	}{
		{0x1BA9B0E00, insnNop, "publishContext: nop"},
		{0x1BA999248, 0xAA1503E2, "the allowed set: mov x2, x21"},
		{0x1BA99924C, 0xD2800003, "no disallowed set: mov x3, #0"},
		{0x1BA99A14C, 0xD2800000, "no control listener: mov x0, #0"},
		{0x1BA9725AC, insnNop, "added algorithms, the first question: nop"},
		{0x1BA9725C8, insnNop, "added algorithms, the second question: nop"},
	} {
		if got := patched[c.addr]; got != c.want {
			t.Errorf("%s at %#x: %#x, want %#x", c.what, c.addr, got, c.want)
		}
	}
}

// arkitd leaves out the two algorithms of Apple's list and the three that ours stand in for. The loop is followed as a
// processor would, with the list in x19.
func TestVisionArkitdLeavesOutAlgorithms(t *testing.T) {
	const start, end, page, addObject = 0x1BA99933C, 0x1BA99936C, 0x1E102F000, 0x1C0003C90
	for _, p := range visionCodePatches {
		if p.addr != start {
			continue
		}
		w := p.words
		if len(w) != (end-start)/4 {
			t.Fatalf("%d words", len(w))
		}
		at := func(pc uint64) uint32 { return w[(pc-start)/4] }
		half := func(a uint64) uint64 { return uint64(at(a&^3) >> (8 * (a & 2)) & 0xFFFF) }
		signed := func(v uint32, bits int) uint64 { return uint64(int64(v) << (64 - bits) >> (64 - bits)) }
		var x [32]uint64
		x[19] = 0x1234
		var slots []uint64
		pc := uint64(start)
		for steps := 0; pc != end; steps++ {
			if pc < start || pc > end || steps > 100 {
				t.Fatalf("goes astray at %#x", pc)
			}
			i, next := at(pc), pc+4
			d, n, m := i&31, i>>5&31, i>>16&31
			switch {
			case i>>24 == 0x10: // adr
				x[d] = pc + 4*signed(i>>5&0x7FFFF, 19)
			case i>>21 == 0x3C2 && i>>10&3 == 1: // ldrh, and on
				x[d] = half(x[n])
				x[n] += signed(i>>12&0x1FF, 9)
			case i>>24 == 0x34: // cbz w
				if x[d] == 0 {
					next = pc + 4*signed(i>>5&0x7FFFF, 19)
				}
			case i>>31 == 1 && i>>24&31 == 0x10: // adrp
				x[d] = pc&^0xFFF + signed(i>>5&0x7FFFF<<2|i>>29&3, 21)<<12
			case i&0xFFE0FC00 == 0xF8606800: // ldr x, [x, x]
				if x[n] != page {
					t.Fatalf("a class is looked for in %#x", x[n])
				}
				slots, x[d] = append(slots, x[m]), 0xC1A55
			case i&0xFFE0FFE0 == 0xAA0003E0: // mov
				x[d] = x[m]
			case i>>26 == 0x25: // bl
				if to := pc + 4*signed(i&0x3FFFFFF, 26); to != addObject || x[0] != 0x1234 || x[2] != 0xC1A55 {
					t.Fatalf("calls %#x with %#x, %#x", to, x[0], x[2])
				}
				for r := 0; r < 19; r++ {
					x[r] = 0xDEAD // whatever a call leaves there
				}
			case i>>26 == 5: // b
				next = pc + 4*signed(i&0x3FFFFFF, 26)
			default:
				t.Fatalf("%#x at %#x", i, pc)
			}
			pc = next
		}
		if want := []uint64{0x608, 0x2C8, 0x530, 0x7D8, 0x7B8}; !slices.Equal(slots, want) {
			t.Errorf("leaves out %#x, want %#x", slots, want)
		}
		return
	}
	t.Fatal("no patch")
}
