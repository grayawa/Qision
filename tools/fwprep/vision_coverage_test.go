// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"encoding/hex"
	"os"
	"path/filepath"
	"testing"
)

// One mapping per site keeps the synthetic cache small.
func visionSiteImage(sites []codePatch) []byte {
	const table = 0x200
	b := make([]byte, table+32*len(sites))
	copy(b, "dyld_v1  arm64e")
	uuid, _ := hex.DecodeString(visionCacheUUID)
	copy(b[0x58:], uuid)
	le.PutUint32(b[0x10:], table)
	le.PutUint32(b[0x14:], uint32(len(sites)))
	for i, p := range sites {
		words := p.expect
		if p.sum != "" {
			words = p.words // a site already patched, with no firmware bytes in the test
		}
		m := b[table+32*i:]
		le.PutUint64(m, p.addr)
		le.PutUint64(m[8:], uint64(4*len(words)))
		le.PutUint64(m[16:], uint64(len(b)))
		for _, w := range words {
			b = le.AppendUint32(b, w)
		}
	}
	return b
}

func TestVisionCacheCoverage(t *testing.T) {
	defer selectCodePatches(t.TempDir())
	for _, tc := range []string{"complete", "wrong UUID", "missing", "duplicate", "wrong word", "old stamp"} {
		t.Run(tc, func(t *testing.T) {
			root := visionRoot(t, map[string]any{})
			cache := filepath.Join(root, "System/Library/Caches")
			file := filepath.Join(cache, "com.apple.dyld/dyld_shared_cache_arm64e")
			stamp := filepath.Join(cache, "idroid/cache-patches.version")
			write := func(name string, b []byte) {
				t.Helper()
				if err := os.MkdirAll(filepath.Dir(name), 0o755); err != nil {
					t.Fatal(err)
				}
				if err := os.WriteFile(name, b, 0o600); err != nil {
					t.Fatal(err)
				}
			}
			main := visionSiteImage(visionCodePatches[:1])
			rest := visionSiteImage(visionCodePatches[1:])
			switch tc {
			case "wrong UUID":
				main[0x58] ^= 1
			case "missing":
				rest = nil
			case "duplicate":
				rest = visionSiteImage(visionCodePatches[:len(visionCodePatches)-1])
			case "wrong word":
				main[len(main)-1] ^= 1
			case "old stamp":
				write(stamp, []byte(visionCachePatchVersion))
				rest = nil
			}
			write(file, main)
			if rest != nil {
				write(file+".01", rest)
			}
			err := refreshCachePatches(root)
			got, readErr := os.ReadFile(stamp)
			if tc == "complete" {
				if err != nil || readErr != nil || string(got) != visionPatchVersion() {
					t.Fatalf("complete cache: %v, stamp %q (%v)", err, got, readErr)
				}
			} else if err == nil || string(got) == visionPatchVersion() {
				t.Fatalf("incomplete cache: %v, stamp %q", err, got)
			}
		})
	}
}
