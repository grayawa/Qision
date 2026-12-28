// SPDX-License-Identifier: GPL-3.0-or-later
package main

// Code patches for a root's own executables, the ones outside the shared cache (a daemon's
// Mach-O under /usr/libexec, say). codePatches cover the cache; these cover a single file.
//
// A patch names the file by its path in the root and by the SHA-256 of the file as the
// firmware has it, and each change by its unslid address and the instruction words the firmware
// has there. The sum is taken with every patched site holding the firmware's words, whatever is
// there now, so the same check holds before and after the file is patched, and whichever fwprep
// patched it before: each run starts from the firmware's own bytes. A file that is already as
// the list wants it is not written again. One with another sum is left alone, never half
// patched. In a root of the firmware the patches are for that is an error, for the file then
// runs without any of them; in another firmware's root it is as it should be, and a note.
//
// So a site has to stay in the list, at its full length, once others have a build with it. One
// that is no longer wanted gets the firmware's words (words as expect).
//
// The file's code signature is not made again. ikernel verifies no signature
// (kernel/codesign.cpp): it reads the identifier, team ID and entitlements, which a patch leaves
// as they are, and so is the CodeDirectory and its cdhash, so the process keeps its identity.
// Only the page hashes no longer match, and nothing here checks them.

import (
	"bytes"
	"crypto/sha256"
	"debug/macho"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"path/filepath"

	"github.com/blacktop/go-plist"
)

// fileCodePatch replaces the words at an unslid address of a file's Mach-O.
type fileCodePatch struct {
	addr   uint64
	expect []uint32 // the firmware's
	words  []uint32
}

// filePatch is the set of changes to one file of a root.
type filePatch struct {
	path    string // in the root, without a leading slash
	sum     string // SHA-256, in hex, of the unpatched file (see above)
	build   string // the firmware that has it (SystemVersion.plist's ProductBuildVersion)
	patches []fileCodePatch
}

// filePatchesFor returns the file patches a root gets.
func filePatchesFor(root string) []filePatch {
	if isVision(root) {
		return visionFilePatches
	}
	return nil
}

// errAnotherFile is patchFile's answer for a file that is not the one its patches are for.
var errAnotherFile = errors.New("is not the build its patches are for: left as it is, with none of them")

// patchRootFiles applies the root's file patches, as `fwprep job` does at each boot. A file that
// fails keeps no other from its patches, and its error is the job's, which the app logs.
func patchRootFiles(root string) error {
	var errs []error
	for _, fp := range filePatchesFor(root) {
		_, err := patchFile(root, fp)
		if errors.Is(err, errAnotherFile) && productBuild(root) != fp.build {
			fmt.Fprintf(os.Stderr, "fwprep: %v\n", err)
			continue
		}
		if err != nil {
			errs = append(errs, err)
		}
	}
	return errors.Join(errs...)
}

// patchFile applies one file patch and says whether it changed the file. A missing file is no
// error; one whose sum is not the patch's is left as it is, and that is one (errAnotherFile).
func patchFile(root string, fp filePatch) (bool, error) {
	path := filepath.Join(root, fp.path)
	b, err := os.ReadFile(path)
	if os.IsNotExist(err) {
		return false, nil
	} else if err != nil {
		return false, err
	}
	offs, err := machoFileOffsets(b, fp.patches)
	if err != nil {
		return false, fmt.Errorf("%s: %w", fp.path, err)
	}
	// The unpatched file: every site holds the firmware's words again. What was there does not
	// matter, for the sum says that nothing else of the file differs.
	orig := bytes.Clone(b)
	done := true
	for i, p := range fp.patches {
		if len(p.expect) != len(p.words) {
			return false, fmt.Errorf("%s: patch at %#x has %d expected words for %d", fp.path, p.addr, len(p.expect), len(p.words))
		}
		for j := range p.words {
			o := offs[i] + 4*j
			binary.LittleEndian.PutUint32(orig[o:], p.expect[j])
			done = done && binary.LittleEndian.Uint32(b[o:]) == p.words[j]
		}
	}
	if sum := sha256.Sum256(orig); hex.EncodeToString(sum[:]) != fp.sum {
		return false, fmt.Errorf("%s %w", fp.path, errAnotherFile)
	}
	if done {
		return false, nil
	}
	for i, p := range fp.patches {
		for j, w := range p.words {
			binary.LittleEndian.PutUint32(b[offs[i]+4*j:], w)
		}
	}
	st, err := os.Stat(path)
	if err != nil {
		return false, err
	}
	tmp := path + ".idroid-patch"
	if err := os.WriteFile(tmp, b, st.Mode().Perm()); err != nil {
		return false, err
	}
	if err := os.Chmod(tmp, st.Mode().Perm()); err != nil { // umask
		os.Remove(tmp)
		return false, err
	}
	if err := os.Rename(tmp, path); err != nil {
		os.Remove(tmp)
		return false, err
	}
	return true, nil
}

// machoFileOffsets maps each patch's address to its offset in a thin 64-bit Mach-O, through
// the segment that holds it in the file.
func machoFileOffsets(b []byte, patches []fileCodePatch) ([]int, error) {
	f, err := macho.NewFile(bytes.NewReader(b))
	if err != nil {
		return nil, fmt.Errorf("not a thin Mach-O: %w", err)
	}
	defer f.Close()
	offs := make([]int, len(patches))
	for i, p := range patches {
		n := uint64(4 * len(p.words))
		offs[i] = -1
		for _, l := range f.Loads {
			s, ok := l.(*macho.Segment)
			if !ok || p.addr < s.Addr || p.addr+n > s.Addr+s.Filesz {
				continue
			}
			if o := s.Offset + (p.addr - s.Addr); o+n <= uint64(len(b)) {
				offs[i] = int(o)
			}
			break
		}
		if offs[i] < 0 {
			return nil, fmt.Errorf("no segment holds %#x in the file", p.addr)
		}
	}
	return offs, nil
}

// productBuild returns SystemVersion.plist's ProductBuildVersion for root, or "" if unavailable.
func productBuild(root string) string {
	b, err := os.ReadFile(filepath.Join(root, "System/Library/CoreServices/SystemVersion.plist"))
	if err != nil {
		return ""
	}
	var sv struct{ ProductBuildVersion string }
	if _, err := plist.Unmarshal(b, &sv); err != nil {
		return ""
	}
	return sv.ProductBuildVersion
}
