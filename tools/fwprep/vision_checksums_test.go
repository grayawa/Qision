// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"crypto/sha256"
	"encoding/hex"
	"testing"
)

// Count by address, including runs spread across entries or listed out of order.
func TestVisionLongRuns(t *testing.T) {
	check := func(file string, words map[uint64]bool) {
		for addr := range words {
			if words[addr-4] {
				continue
			}
			n := 1
			for words[addr+4*uint64(n)] {
				n++
			}
			if n >= 8 {
				t.Errorf("%s at %#x: use a digest for %d consecutive firmware words", file, addr, n)
			}
		}
	}
	cache := map[uint64]bool{}
	for _, p := range visionCodePatches {
		if p.sum != "" {
			if digest, err := hex.DecodeString(p.sum); err != nil || len(digest) != sha256.Size || len(p.expect) != 0 {
				t.Errorf("invalid checksum site at %#x", p.addr)
			}
		} else if len(p.expect) != len(p.words) {
			t.Errorf("incomplete check at %#x", p.addr)
		}
		for i := range p.expect {
			cache[p.addr+4*uint64(i)] = true
		}
	}
	check("cache", cache)
	for _, f := range visionFilePatches {
		words := map[uint64]bool{}
		for _, p := range f.patches {
			for i := range p.expect {
				words[p.addr+4*uint64(i)] = true
			}
		}
		check(f.path, words)
	}
}
