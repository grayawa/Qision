// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strings"

	"golang.org/x/sys/unix"
)

// The pending file still contains only a digest. For checksum sites keep
// the verified firmware bytes separately, even after the update finishes.
type pendingPatch struct {
	path     string
	record   []byte
	original []byte
	previous *codePatch // an earlier release interrupted before its last write
}

func visionPending(file string, p *codePatch, off uint64, old []uint32) pendingPatch {
	name := fmt.Sprintf(".pision-patch-%x", p.addr)
	pair := fmt.Sprintf("%s %s %x %x %x %x", visionCacheUUID, filepath.Base(file), off, p.addr, old, p.words)
	sum := sha256.Sum256([]byte(pair))
	return pendingPatch{path: filepath.Join(filepath.Dir(file), name), record: sum[:]}
}

// Keep the originals with the firmware download so publishing root.new
// does not move them. For a standalone cache keep them in its directory.
func (p pendingPatch) originalPath(site *codePatch) string {
	dir := filepath.Dir(p.path)
	if root, ok := strings.CutSuffix(dir, "/"+iosCacheDir); ok {
		dir = filepath.Join(filepath.Dir(root), "firmware")
	}
	return filepath.Join(dir, fmt.Sprintf(".pision-original-%s-%x", visionCacheUUID, site.addr))
}

// Called only after every site in this file has passed its checks.
func (p pendingPatch) begin(site *codePatch) error {
	if p.original != nil {
		path := p.originalPath(site)
		if err := os.MkdirAll(filepath.Dir(path), 0o700); err != nil {
			return err
		}
		if err := writeFileAtomicMode(path, p.original, 0o600); err != nil {
			return err
		}
	}
	return writeFileAtomic(p.path, p.record)
}

// A copy from the user's installation is usable only for the exact
// firmware sequence. A later release can restore it under the same check.
func (p pendingPatch) firmwareWords(site *codePatch) ([]uint32, error) {
	if site.sum == "" {
		return site.expect, nil
	}
	data, err := os.ReadFile(p.originalPath(site))
	if err != nil {
		return nil, err
	}
	if sum := sha256.Sum256(data); len(data) != len(site.words)*4 || hex.EncodeToString(sum[:]) != site.sum {
		return nil, fmt.Errorf("patch at %#x: unexpected saved original", site.addr)
	}
	words := make([]uint32, len(site.words))
	for i := range words {
		words[i] = le.Uint32(data[i*4:])
	}
	return words, nil
}

// The only intermediate state the writer can leave is a prefix of the new
// sequence followed by the suffix of the verified previous sequence.
func checkVisionPending(file string, p *codePatch, off uint64, b []byte) (pendingPatch, bool, error) {
	have := make([]uint32, len(p.words))
	for i := range have {
		have[i] = le.Uint32(b[off+uint64(i)*4:])
	}
	next := visionPending(file, p, off, have)
	record, err := os.ReadFile(next.path)
	if os.IsNotExist(err) {
		return next, false, nil
	}
	if err != nil {
		return pendingPatch{}, false, err
	}
	next.record = record
	matches := func(old []uint32) bool {
		if len(old) != len(have) {
			return false
		}
		for _, target := range append([][]uint32{p.words}, p.was...) {
			if len(target) != len(have) || slices.Equal(old, target) {
				continue
			}
			step := *p
			step.words = target
			if !bytes.Equal(record, visionPending(file, &step, off, old).record) {
				continue
			}
			i := 0
			for i < len(have) && have[i] == target[i] {
				i++
			}
			if !slices.Equal(have[i:], old[i:]) {
				return false
			}
			if !slices.Equal(target, p.words) {
				next.previous = &step
			}
			return true
		}
		return false
	}
	// A previously patched cache may predate the saved originals.
	for _, old := range p.was {
		if matches(old) {
			return next, true, nil
		}
	}
	old, err := next.firmwareWords(p)
	if err != nil {
		return pendingPatch{}, false, err
	}
	if matches(old) {
		return next, true, nil
	}
	return pendingPatch{}, false, fmt.Errorf("patch at %#x: unexpected pending transition", p.addr)
}

func (p pendingPatch) finish(b []byte, off, end uint64) error {
	page := uint64(os.Getpagesize())
	if err := unix.Msync(b[off-off%page:end], unix.MS_SYNC); err != nil {
		return err
	}
	return os.Remove(p.path)
}
