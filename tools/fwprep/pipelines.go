// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bufio"
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"flag"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
)

// The GPU pipelines a system makes at its first start, prepared before that start.
//
// gpu-host keeps the pipelines its guest made and makes them again when it is asked to
// (reims-vgpu's graphics/precompile.rs, REIMS_VGPU_PRECOMPILE). A new install has none of them.
// So we ship a list that names them, and the shader libraries come from the root that the user's
// own device has prepared: nothing of Apple's is in the list.
//
//	fwprep pipelines -root DIR -list FILE -out DIR    fills gpu-host's directory from a list
//	fwprep pipelines -root DIR -export DIR -list FILE writes a list from a directory that a run filled
//
// The list is text, a record a line:
//
//	pipelines 1
//	library KEY PATH
//	pipeline OFFSET=LIBRARY,... FORM [DRAWN]
//
// KEY is the library's content key (libraryKey), PATH where it lies in the root, LIBRARY the
// number of its line, from 0. FORM is the create as gpu-host was sent it, in our own protocol
// (reims-vgpu's wire.rs): formats, counts, constant values and names, no code. packForm writes it.
// DRAWN, in hex, is another form of the pipeline that a draw needed (metal2vulkan's DrawForm: which
// colours the pass lacks, which eye's draw it is, and 4 bytes for each texture of a special format).
const pipelineListHeader = "pipelines 1"

// The start of an entry in gpu-host's directory (precompile.rs, MAGIC and MAGIC_DRAWN).
const (
	pipelineEntryMagic = "RVGPC001"
	pipelineDrawnMagic = "RVGPC002"
	pipelineDrawnSize  = 16 // at least, and a multiple of 4
)

func isDrawnForm(b []byte) bool { return len(b) >= pipelineDrawnSize && len(b)%4 == 0 }

type libraryKey [32]byte

type pipelineLibrary struct {
	key  libraryKey
	path string // from the root
}

type pipelineUse struct {
	offset  uint32 // where in the form the library's id goes
	library int
}

// libraryAt is a use as gpu-host's directory has it.
type libraryAt struct {
	offset uint32
	key    libraryKey
}

type pipelineEntry struct {
	uses  []pipelineUse
	form  []byte
	drawn []byte // none, or a form of a draw's
}

type pipelineList struct {
	libraries []pipelineLibrary
	entries   []pipelineEntry
}

func pipelinesCmd(args []string) error {
	fl := flag.NewFlagSet("pipelines", flag.ExitOnError)
	root := fl.String("root", "", "the root")
	list := fl.String("list", "", "the list")
	out := fl.String("out", "", "gpu-host's directory to fill (REIMS_VGPU_PRECOMPILE)")
	export := fl.String("export", "", "gpu-host's directory to write the list from")
	fl.Parse(args)
	if *root == "" || *list == "" || (*out == "") == (*export == "") || fl.NArg() != 0 {
		usage()
	}
	if *export != "" {
		return exportPipelines(*root, *export, *list)
	}
	f, err := os.Open(*list)
	if err != nil {
		return err
	}
	defer f.Close()
	l, err := readPipelineList(f)
	if err != nil {
		return fmt.Errorf("%s: %w", *list, err)
	}
	return fillPipelines(*root, l, *out)
}

// fillPipelines writes the list's entries, and the libraries they name, into gpu-host's
// directory. What does not fit this root any more (a library that is gone or has changed) is
// left out with the pipelines that name it: they are then made at their first use, as without
// the list.
func fillPipelines(root string, l *pipelineList, out string) error {
	for _, dir := range []string{"entries", "blobs"} {
		if err := os.MkdirAll(filepath.Join(out, dir), 0o755); err != nil {
			return err
		}
	}
	have := make([]bool, len(l.libraries))
	missing := 0
	for i, lib := range l.libraries {
		data, err := airLibrary(filepath.Join(root, filepath.FromSlash(lib.path)))
		if err == nil && keyOfLibrary(data) != lib.key {
			err = errors.New("another library than the list's")
		}
		if err != nil {
			missing++
			fmt.Fprintf(os.Stderr, "fwprep: pipelines: %s: %v\n", lib.path, err)
			continue
		}
		if err := writeIfMissing(filepath.Join(out, "blobs", hex.EncodeToString(lib.key[:])), data); err != nil {
			return err
		}
		have[i] = true
		fmt.Printf("progress %d %d\n", i+1, len(l.libraries))
	}
	written := 0
next:
	for i, e := range l.entries {
		for _, u := range e.uses {
			if !have[u.library] {
				continue next
			}
		}
		name, data := encodeEntry(l, e, uint64(i))
		if err := writeIfMissing(filepath.Join(out, "entries", name), data); err != nil {
			return err
		}
		written++
	}
	fmt.Printf("%d of %d pipelines, %d of %d libraries\n",
		written, len(l.entries), len(l.libraries)-missing, len(l.libraries))
	return nil
}

// exportPipelines writes the list of the pipelines in gpu-host's directory `from`, in the order
// in which they were first made. A library that is no file of the root has no place in it: it was
// made while the system ran.
func exportPipelines(root, from, list string) error {
	names, err := os.ReadDir(filepath.Join(from, "entries"))
	if err != nil {
		return err
	}
	type kept struct {
		uses  []libraryAt
		form  []byte
		drawn []byte
		order uint64
		name  string
	}
	var all []kept
	for _, n := range names {
		data, err := os.ReadFile(filepath.Join(from, "entries", n.Name()))
		if err != nil {
			return err
		}
		form, drawn, uses, order, ok := decodeEntry(n.Name(), data)
		if !ok {
			fmt.Fprintf(os.Stderr, "fwprep: pipelines: %s is no entry\n", n.Name())
			continue
		}
		all = append(all, kept{uses, form, drawn, order, n.Name()})
	}
	sort.Slice(all, func(i, j int) bool {
		if all[i].order != all[j].order {
			return all[i].order < all[j].order
		}
		return all[i].name < all[j].name
	})
	files, err := findLibraries(root)
	if err != nil {
		return err
	}
	var l pipelineList
	number := map[libraryKey]int{}
	left := 0
next:
	for _, k := range all {
		e := pipelineEntry{form: k.form, drawn: k.drawn}
		if len(k.uses) == 0 {
			left++
			continue
		}
		for _, u := range k.uses {
			if _, ok := files[u.key]; !ok {
				left++
				continue next
			}
		}
		for _, u := range k.uses {
			n, ok := number[u.key]
			if !ok {
				n = len(l.libraries)
				number[u.key] = n
				l.libraries = append(l.libraries, pipelineLibrary{u.key, files[u.key]})
			}
			e.uses = append(e.uses, pipelineUse{u.offset, n})
		}
		l.entries = append(l.entries, e)
	}
	var text bytes.Buffer
	writePipelineList(&text, &l)
	if err := os.WriteFile(list, text.Bytes(), 0o644); err != nil {
		return err
	}
	fmt.Printf("%d pipelines, %d libraries; %d pipelines left out, whose library is no file of the root\n",
		len(l.entries), len(l.libraries), left)
	return nil
}

// findLibraries gives the path of each .metallib under the root by its content key: the first
// in the order of their names where several are the same.
// The Data volume is left out. A new install has none of what visionOS and its user put there, and
// its paths would tell of them.
func findLibraries(root string) (map[libraryKey]string, error) {
	found := map[libraryKey]string{}
	data := filepath.Join(root, "private", "var")
	err := filepath.WalkDir(root, func(path string, d fs.DirEntry, err error) error {
		if err == nil && d.IsDir() && path == data {
			return fs.SkipDir
		}
		if err != nil || !d.Type().IsRegular() || !strings.HasSuffix(path, ".metallib") {
			return nil // a directory that cannot be read has none for us
		}
		data, err := airLibrary(path)
		if err != nil {
			return nil
		}
		rel, err := filepath.Rel(root, path)
		if err != nil {
			return err
		}
		key := keyOfLibrary(data)
		if _, ok := found[key]; !ok {
			found[key] = filepath.ToSlash(rel)
		}
		return nil
	})
	return found, err
}

// airLibrary reads the part of a .metallib that gpu-host is sent: of a universal file the slice
// of generic code alone, whose processor type is airCPU.
func airLibrary(path string) ([]byte, error) {
	const airCPU = 0x01000017
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil {
		return nil, err
	}
	size := uint64(info.Size())
	offset, length := uint64(0), size
	var head [8]byte
	if _, err := io.ReadFull(f, head[:]); err != nil {
		return nil, err
	}
	be := binary.BigEndian
	if magic := be.Uint32(head[:]); magic == 0xcafebabe || magic == 0xcafebabf {
		entry := 20
		if magic == 0xcafebabf {
			entry = 32
		}
		count := uint64(be.Uint32(head[4:]))
		if count > 1024 {
			return nil, errors.New("no universal library")
		}
		table := make([]byte, int(count)*entry)
		if _, err := io.ReadFull(f, table); err != nil {
			return nil, err
		}
		length = 0
		for ; len(table) > 0; table = table[entry:] {
			if be.Uint32(table) != airCPU {
				continue
			}
			if entry == 32 {
				offset, length = be.Uint64(table[8:]), be.Uint64(table[16:])
			} else {
				offset, length = uint64(be.Uint32(table[8:])), uint64(be.Uint32(table[12:]))
			}
			break
		}
	}
	if length < 4 || offset > size || length > size-offset {
		return nil, errors.New("no library of generic code")
	}
	data := make([]byte, length)
	if _, err := f.ReadAt(data, int64(offset)); err != nil {
		return nil, err
	}
	if !bytes.HasPrefix(data, []byte("MTLB")) {
		return nil, errors.New("no library")
	}
	return data, nil
}

// keyOfLibrary is the key gpu-host keeps a library under (reims-vgpu's decode/library.rs): of
// all but its bitcode, where the hashes of its functions vouch for that, else of all of it.
func keyOfLibrary(data []byte) libraryKey {
	if at, end, ok := vouchedBitcode(data); ok {
		return keyOfPieces("rgfx-library-v2", data[:at], data[end:])
	}
	return keyOfPieces("rgfx-library-whole-v2", data)
}

// keyOfPieces is the SHA-256 of the prefix and of the SHA-256 of each 256 KiB of the runs, taken
// as one.
func keyOfPieces(prefix string, runs ...[]byte) (key libraryKey) {
	const piece = 256 << 10
	all := sha256.New()
	io.WriteString(all, prefix)
	part := sha256.New()
	filled := 0
	for _, run := range runs {
		for len(run) > 0 {
			n := min(piece-filled, len(run))
			part.Write(run[:n])
			run = run[n:]
			if filled += n; filled == piece {
				all.Write(part.Sum(nil))
				part.Reset()
				filled = 0
			}
		}
	}
	if filled > 0 {
		all.Write(part.Sum(nil))
	}
	copy(key[:], all.Sum(nil))
	return key
}

// vouchedBitcode gives where the bitcode section of a .metallib lies, if every function's HASH is
// the SHA-256 of its bitcode and the functions cover the section, each byte once.
func vouchedBitcode(data []byte) (at, end uint64, ok bool) {
	le := binary.LittleEndian
	size := uint64(len(data))
	if size < 0x58 {
		return
	}
	listAt, listLen := le.Uint64(data[0x18:]), le.Uint64(data[0x20:])
	at, length := le.Uint64(data[0x48:]), le.Uint64(data[0x50:])
	if at < 0x58 || at > size || length > size-at || listAt > size-4 || listLen > size-4-listAt {
		return
	}
	end = at + length
	section := data[at:end]
	list := data[listAt+4 : listAt+4+listLen]
	type function struct {
		offset, length uint64
		hash           [32]byte
	}
	var functions []function
	for n := le.Uint32(data[listAt:]); n > 0; n-- {
		if len(list) < 8 {
			return
		}
		entry := uint64(le.Uint32(list))
		if entry < 8 || entry > uint64(len(list)) {
			return
		}
		tags := list[4:entry]
		list = list[entry:]
		var f function
		seen := map[string]bool{}
		for {
			if len(tags) < 4 {
				return
			}
			name := string(tags[:4])
			if name == "ENDT" {
				break
			}
			if len(tags) < 6 || len(tags)-6 < int(le.Uint16(tags[4:])) {
				return
			}
			value := tags[6 : 6+int(le.Uint16(tags[4:]))]
			tags = tags[6+len(value):]
			want := map[string]int{"HASH": 32, "MDSZ": 8, "OFFT": 24}[name]
			if want == 0 {
				continue
			}
			if len(value) != want || seen[name] {
				return
			}
			seen[name] = true
			switch name {
			case "HASH":
				copy(f.hash[:], value)
			case "MDSZ":
				f.length = le.Uint64(value)
			case "OFFT":
				f.offset = le.Uint64(value[16:])
			}
		}
		if len(seen) != 3 {
			return
		}
		functions = append(functions, f)
	}
	sort.Slice(functions, func(i, j int) bool {
		a, b := functions[i], functions[j]
		if a.offset != b.offset {
			return a.offset < b.offset
		}
		if a.length != b.length {
			return a.length < b.length
		}
		return bytes.Compare(a.hash[:], b.hash[:]) < 0
	})
	next := uint64(0)
	for i, f := range functions {
		if i > 0 && f == functions[i-1] {
			continue // two functions of one range
		}
		if f.offset != next || f.length > length-next || sha256.Sum256(section[next:next+f.length]) != f.hash {
			return
		}
		next += f.length
	}
	return at, end, next == length
}

// encodeEntry is one entry of gpu-host's directory, and its name there: the SHA-256 of all but
// the time it was first seen, which here is its place in the list.
func encodeEntry(l *pipelineList, e pipelineEntry, order uint64) (string, []byte) {
	le := binary.LittleEndian
	data := []byte(pipelineEntryMagic)
	if len(e.drawn) != 0 {
		data = []byte(pipelineDrawnMagic)
	}
	data = le.AppendUint32(data, uint32(len(e.form)))
	data = append(data, e.form...)
	data = le.AppendUint32(data, uint32(len(e.uses)))
	for _, u := range e.uses {
		data = le.AppendUint32(data, u.offset)
		data = append(data, l.libraries[u.library].key[:]...)
	}
	data = append(data, e.drawn...)
	name := sha256.Sum256(data)
	return hex.EncodeToString(name[:]), le.AppendUint64(data, order)
}

func decodeEntry(name string, data []byte) (form, drawn []byte, uses []libraryAt, order uint64, ok bool) {
	le := binary.LittleEndian
	if len(data) < 24 {
		return
	}
	magic := string(data[:8])
	if magic != pipelineEntryMagic && magic != pipelineDrawnMagic {
		return
	}
	body := data[:len(data)-8]
	order = le.Uint64(data[len(body):])
	if sum := sha256.Sum256(body); hex.EncodeToString(sum[:]) != name {
		return
	}
	n := uint64(le.Uint32(body[8:]))
	if n > uint64(len(body)-16) {
		return
	}
	form, body = body[12:12+n], body[12+n:]
	count := uint64(le.Uint32(body))
	if body = body[4:]; uint64(len(body)) < count*36 {
		return
	}
	body, drawn = body[:count*36], body[count*36:]
	if magic == pipelineDrawnMagic && !isDrawnForm(drawn) || magic == pipelineEntryMagic && len(drawn) != 0 {
		return
	}
	for ; len(body) > 0; body = body[36:] {
		u := libraryAt{offset: le.Uint32(body)}
		copy(u.key[:], body[4:])
		uses = append(uses, u)
	}
	return form, drawn, uses, order, true
}

func writePipelineList(w io.Writer, l *pipelineList) {
	fmt.Fprintln(w, pipelineListHeader)
	for _, lib := range l.libraries {
		fmt.Fprintf(w, "library %x %s\n", lib.key, lib.path)
	}
	for _, e := range l.entries {
		uses := make([]string, len(e.uses))
		for i, u := range e.uses {
			uses[i] = fmt.Sprintf("%d=%d", u.offset, u.library)
		}
		fmt.Fprintf(w, "pipeline %s %s", strings.Join(uses, ","), packForm(e.form))
		if len(e.drawn) != 0 {
			fmt.Fprintf(w, " %x", e.drawn)
		}
		fmt.Fprintln(w)
	}
}

func readPipelineList(r io.Reader) (*pipelineList, error) {
	var l pipelineList
	in := bufio.NewScanner(r)
	in.Buffer(nil, 16<<20)
	header := false
	for line := 1; in.Scan(); line++ {
		text := in.Text()
		if line == 1 {
			if header = text == pipelineListHeader; !header {
				break
			}
			continue
		}
		if text == "" || text[0] == '#' {
			continue
		}
		bad := func(err error) (*pipelineList, error) { return nil, fmt.Errorf("line %d: %w", line, err) }
		kind, rest, _ := strings.Cut(text, " ")
		first, last, ok := strings.Cut(rest, " ")
		if !ok {
			return bad(errors.New("too short"))
		}
		switch kind {
		case "library":
			key, err := hex.DecodeString(first)
			if err != nil || len(key) != len(libraryKey{}) {
				return bad(errors.New("no key"))
			}
			if !filepath.IsLocal(filepath.FromSlash(last)) {
				return bad(errors.New("a path out of the root"))
			}
			l.libraries = append(l.libraries, pipelineLibrary{libraryKey(key), last})
		case "pipeline":
			packed, drawn, isDrawn := strings.Cut(last, " ")
			form, err := unpackForm(packed)
			if err != nil {
				return bad(err)
			}
			e := pipelineEntry{form: form}
			if isDrawn {
				if e.drawn, err = hex.DecodeString(drawn); err != nil || !isDrawnForm(e.drawn) {
					return bad(errors.New("no form of a draw's"))
				}
			}
			for _, use := range strings.Split(first, ",") {
				at, lib, _ := strings.Cut(use, "=")
				offset, err := strconv.ParseUint(at, 10, 32)
				if err != nil {
					return bad(err)
				}
				n, err := strconv.Atoi(lib)
				if err != nil {
					return bad(err)
				}
				if n < 0 || n >= len(l.libraries) || offset+8 > uint64(len(form)) {
					return bad(errors.New("a library that is not there"))
				}
				e.uses = append(e.uses, pipelineUse{uint32(offset), n})
			}
			l.entries = append(l.entries, e)
		default:
			return bad(fmt.Errorf("what is %q", kind))
		}
	}
	if err := in.Err(); err != nil {
		return nil, err
	}
	if !header {
		return nil, errors.New("no list of pipelines")
	}
	return &l, nil
}

// packForm writes bytes so that somebody can read the names in them: "text" for four or more
// characters of a name, *N for N zeros (two or more), and two hexadecimal digits for any other.
func packForm(form []byte) string {
	var b strings.Builder
	name := func(c byte) bool { return c > ' ' && c < 0x7f && c != '"' }
	run := func(i int, is func(byte) bool) int {
		n := 0
		for i+n < len(form) && is(form[i+n]) {
			n++
		}
		return n
	}
	for i := 0; i < len(form); {
		if n := run(i, func(c byte) bool { return c == 0 }); n >= 2 {
			fmt.Fprintf(&b, "*%d.", n)
			i += n
		} else if n := run(i, name); n >= 4 {
			fmt.Fprintf(&b, "\"%s\"", form[i:i+n])
			i += n
		} else {
			fmt.Fprintf(&b, "%02x", form[i])
			i++
		}
	}
	return b.String()
}

func unpackForm(text string) ([]byte, error) {
	const most = 16 << 20
	var form []byte
	for len(text) > 0 {
		switch text[0] {
		case '*':
			count, rest, ok := strings.Cut(text[1:], ".")
			n, err := strconv.Atoi(count)
			if !ok || err != nil || n < 0 || n > most-len(form) {
				return nil, errors.New("a run of zeros that is none")
			}
			form = append(form, make([]byte, n)...)
			text = rest
		case '"':
			name, rest, ok := strings.Cut(text[1:], "\"")
			if !ok {
				return nil, errors.New("a name without its end")
			}
			form = append(form, name...)
			text = rest
		default:
			if len(text) < 2 {
				return nil, errors.New("half a byte")
			}
			c, err := hex.DecodeString(text[:2])
			if err != nil {
				return nil, err
			}
			form = append(form, c...)
			text = text[2:]
		}
	}
	return form, nil
}

// writeIfMissing writes a file whole or not at all; one that is there names its own content.
func writeIfMissing(path string, data []byte) error {
	if info, err := os.Stat(path); err == nil && info.Size() == int64(len(data)) {
		return nil
	}
	if err := os.WriteFile(path+".new", data, 0o644); err != nil {
		return err
	}
	return os.Rename(path+".new", path)
}
