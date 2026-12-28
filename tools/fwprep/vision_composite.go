// SPDX-License-Identifier: GPL-3.0-or-later
package main

// wakeboardd draws the panel's picture from the frames of visionOS's layers with a vertex function
// and a fragment function for each number of layers, 1 to 5. On the V201 back end, which Pision
// runs, they show the first layer of a texture alone, as that display has one view. With a layer for
// each eye the composite has two views (vision.go) and needs functions that
// know them: ours, shaders/composite.metal, go into its library in their place.

import (
	"bytes"
	"crypto/sha256"
	_ "embed"
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"
	"slices"
)

//go:embed shaders/composite.metallib
var visionCompositeLibrary []byte

const (
	visionCompositePath = "usr/share/wakeboardd.bundle/default.metallib"
	// SHA-256 of the firmware's (27.3, 24N311).
	visionCompositeSum = "3eb65c09755dfc80779263329e0ace425f69053f1ff31216cf39d92050f188a8"
	// What we add to the firmware's file name for the copy of it that is kept.
	visionCompositeKept = ".orig"
)

// What our functions took the place of in the firmware's library: the size of each one's bitcode, in
// the order they lie in, from the start of the bitcode's part; and the sizes of that part and of the
// file. With these numbers firmwareMetallib undoes replaceMetalFunctions.
var visionCompositeReplaced = metallibReplaced{
	file: 109908, bitcode: 88928,
	functions: []metalFunctionSize{
		{"composite_N_layers_vertex_func", 3344},
		{"composite_1_layers_frag_func", 4896},
		{"composite_2_layers_frag_func", 5072},
		{"composite_3_layers_frag_func", 5264},
		{"composite_4_layers_frag_func", 5440},
		{"composite_5_layers_frag_func", 5616},
	},
}

// installVisionComposite puts our functions into wakeboardd's library. It starts from the firmware's
// file each time, which is kept beside it, so a new fwprep's functions replace an old one's. Where
// the copy is missing, the firmware's file is made again from the library with an earlier fwprep's
// functions, and kept. A library that is neither is left as it is, and that is an error: wakeboardd
// would draw with functions that do not go with this fwprep's cache patches.
func installVisionComposite(root string) error {
	path := filepath.Join(root, visionCompositePath)
	now, err := os.ReadFile(path)
	if os.IsNotExist(err) {
		return nil
	} else if err != nil {
		return err
	}
	firmwares := func(b []byte) bool {
		sum := sha256.Sum256(b)
		return hex.EncodeToString(sum[:]) == visionCompositeSum
	}
	kept, err := os.ReadFile(path + visionCompositeKept)
	if err != nil && !os.IsNotExist(err) {
		return err
	}
	from := kept
	if !firmwares(kept) {
		if from = now; !firmwares(now) {
			if from = firmwareMetallib(now, visionCompositeReplaced); !firmwares(from) {
				return fmt.Errorf("%s is neither the firmware's (27.3, 24N311) nor one an earlier fwprep made of it, and there is no %s of it: left as it is", visionCompositePath, visionCompositeKept)
			}
			fmt.Fprintf(os.Stderr, "fwprep: %s: the firmware's file is made again from ours, its copy was missing\n", visionCompositePath)
		}
		if err := writeFileAtomic(path+visionCompositeKept, from); err != nil {
			return err
		}
	}
	out, err := replaceMetalFunctions(from, visionCompositeLibrary)
	if err != nil {
		return fmt.Errorf("%s: %w", visionCompositePath, err)
	}
	if bytes.Equal(out, now) {
		return nil
	}
	return writeFileAtomic(path, out)
}

// A metallib, as far as it is needed here (seen in the files Apple's metallib tool writes): a header
// with the file's size at 16 and, from 24 on, the offset and size of its list of functions, of two
// parts of metadata and of the bitcode. The list is a count and an entry a function: the entry's
// size, itself included, then tags of 4 letters, each with a 2-byte length and its bytes, to ENDT.
// NAME is the name with a 0 after it, MDSZ the size of the bitcode, HASH its SHA-256, and OFFT three
// offsets, each into its part, the last into the bitcode.
const (
	metallibFileSize  = 16
	metallibFunctions = 24
	metallibBitcode   = 72
	metallibHeader    = 88
)

// metalFunction is where the fields of one function lie in the file.
type metalFunction struct {
	name                    string
	hash, bitcode, size     int // offsets of the values of HASH, of OFFT's last and of MDSZ
	bitcodeStart, bitcodeOf uint64
}

func metalFunctions(b []byte) ([]metalFunction, error) {
	u64 := binary.LittleEndian.Uint64
	if len(b) < metallibHeader || string(b[:4]) != "MTLB" || u64(b[metallibFileSize:]) != uint64(len(b)) {
		return nil, fmt.Errorf("not a whole metallib")
	}
	list, code, codeSize := u64(b[metallibFunctions:]), u64(b[metallibBitcode:]), u64(b[metallibBitcode+8:])
	total := uint64(len(b))
	if list > total-4 || code > total || codeSize > total-code {
		return nil, fmt.Errorf("a part lies outside the metallib")
	}
	var out []metalFunction
	at := int(list) + 4
	for n := binary.LittleEndian.Uint32(b[list:]); n > 0; n-- {
		if at+4 > len(b) {
			return nil, fmt.Errorf("the list of functions is cut off")
		}
		end := at + int(binary.LittleEndian.Uint32(b[at:]))
		if end <= at+4 || end > len(b) {
			return nil, fmt.Errorf("a function's entry is cut off")
		}
		f := metalFunction{}
		for p := at + 4; p+4 <= end && string(b[p:p+4]) != "ENDT"; {
			if p+6 > end {
				return nil, fmt.Errorf("a function's tag is cut off")
			}
			v := p + 6
			next := v + int(binary.LittleEndian.Uint16(b[p+4:]))
			if next > end {
				return nil, fmt.Errorf("a function's tag is cut off")
			}
			switch tag, size := string(b[p:p+4]), next-v; {
			case tag == "NAME":
				f.name = string(bytes.TrimRight(b[v:next], "\x00"))
			case tag == "HASH" && size == sha256.Size:
				f.hash = v
			case tag == "MDSZ" && size == 8:
				f.size, f.bitcodeOf = v, u64(b[v:])
			case tag == "OFFT" && size == 24:
				f.bitcode, f.bitcodeStart = v+16, u64(b[v+16:])
			}
			p = next
		}
		if f.name == "" || f.hash == 0 || f.size == 0 || f.bitcode == 0 {
			return nil, fmt.Errorf("function %q has not all of its tags", f.name)
		}
		if f.bitcodeStart > codeSize || f.bitcodeOf > codeSize-f.bitcodeStart {
			return nil, fmt.Errorf("function %q lies outside the bitcode", f.name)
		}
		f.bitcodeStart += code
		out = append(out, f)
		at = end
	}
	return out, nil
}

// replaceMetalFunctions returns `into` with each function of `from` in the place of its own of the
// same name, which it must have. The new bitcode goes to the end of the file, and the bitcode's part
// reaches there, over the parts after it: they keep their places.
func replaceMetalFunctions(into, from []byte) ([]byte, error) {
	old, err := metalFunctions(into)
	if err != nil {
		return nil, err
	}
	fresh, err := metalFunctions(from)
	if err != nil {
		return nil, fmt.Errorf("our functions: %w", err)
	}
	put := binary.LittleEndian.PutUint64
	out := bytes.Clone(into)
	code := binary.LittleEndian.Uint64(into[metallibBitcode:])
	for _, f := range fresh {
		found := false
		for _, o := range old {
			if o.name != f.name {
				continue
			}
			found = true
			for uint64(len(out))%16 != code%16 {
				out = append(out, 0)
			}
			put(out[o.bitcode:], uint64(len(out))-code)
			put(out[o.size:], f.bitcodeOf)
			copy(out[o.hash:], from[f.hash:f.hash+sha256.Size])
			out = append(out, from[f.bitcodeStart:f.bitcodeStart+f.bitcodeOf]...)
		}
		if !found {
			return nil, fmt.Errorf("no function %q to replace", f.name)
		}
	}
	put(out[metallibFileSize:], uint64(len(out)))
	put(out[metallibBitcode+8:], uint64(len(out))-code)
	return out, nil
}

// metallibReplaced is what replaceMetalFunctions overwrites in a library and does not keep.
type metallibReplaced struct {
	file, bitcode uint64
	functions     []metalFunctionSize
}

type metalFunctionSize struct {
	name string
	size uint64
}

// firmwareMetallib undoes replaceMetalFunctions, which leaves the old bitcode where it is: it cuts off
// what was added and lets the functions' entries point to the old bitcode again. The caller checks
// the result by its sum; nil is for a library this cannot be done with.
func firmwareMetallib(b []byte, was metallibReplaced) []byte {
	all, err := metalFunctions(b)
	if err != nil || uint64(len(b)) < was.file {
		return nil
	}
	put := binary.LittleEndian.PutUint64
	out := bytes.Clone(b[:was.file])
	code, at := binary.LittleEndian.Uint64(b[metallibBitcode:]), uint64(0)
	for _, w := range was.functions {
		i := slices.IndexFunc(all, func(f metalFunction) bool { return f.name == w.name })
		if i < 0 || code+at+w.size > was.file || all[i].hash+sha256.Size > len(out) || all[i].bitcode+8 > len(out) || all[i].size+8 > len(out) {
			return nil
		}
		sum := sha256.Sum256(out[code+at : code+at+w.size])
		put(out[all[i].bitcode:], at)
		put(out[all[i].size:], w.size)
		copy(out[all[i].hash:], sum[:])
		at += w.size
	}
	put(out[metallibFileSize:], was.file)
	put(out[metallibBitcode+8:], was.bitcode)
	return out
}
