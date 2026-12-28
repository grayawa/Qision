// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"fmt"
	"maps"
	"os"
	"path/filepath"
	"syscall"
	"testing"
)

// The app does not start visionOS when `fwprep job` fails (docs/vision/starting.md, "When a start fails"), so its
// error is of what visionOS cannot do without, and of nothing else.
func TestVisionJobFailsForWhatIsRequired(t *testing.T) {
	put := func(t *testing.T, root, rel, text string) {
		t.Helper()
		path := filepath.Join(root, rel)
		if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(path, []byte(text), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	const cache = "System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e"
	for _, c := range []struct {
		name  string
		harm  func(t *testing.T, root string)
		fails bool
	}{
		{"nothing", func(t *testing.T, root string) {}, false},
		{"the job list", func(t *testing.T, root string) { put(t, root, "System/Library/xpc/launchd.plist.orig", "no plist") }, true},
		{"the shared cache", func(t *testing.T, root string) {
			put(t, root, cache, "dyld_v1  arm64e"+string(make([]byte, 0x400)))
		}, true},
		{"wakeboardd", func(t *testing.T, root string) { put(t, root, visionFilePatches[0].path, "no program") }, true},
		{"wakeboardd's functions", func(t *testing.T, root string) { put(t, root, visionCompositePath, "no library") }, true},
		{"wakeboardd's settings", func(t *testing.T, root string) { put(t, root, wakeboardRelPath, "no plist") }, false},
		{"the list of the firmware's apps", func(t *testing.T, root string) {
			put(t, root, "System/Library/Caches/idroid", "in the list's way")
		}, false},
	} {
		t.Run(c.name, func(t *testing.T) {
			root := visionRoot(t, map[string]any{})
			c.harm(t, root)
			if err := jobCmd([]string{"-root", root}); (err != nil) != c.fails {
				t.Errorf("fwprep job: %v; want an error: %v", err, c.fails)
			}
		})
	}
}

// Without the setting of the compositor's rate visionOS runs too, at the display's own.
func TestVisionJobGoesOnWithoutTheRate(t *testing.T) {
	root := visionRoot(t, map[string]any{})
	if err := jobCmd([]string{"-root", root}); err != nil {
		t.Fatal(err)
	}
	// The settings are current, so nothing but the rate wants to write beside them, and cannot.
	if err := os.Mkdir(filepath.Join(root, wakeboardRelPath+".tmp"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := jobCmd([]string{"-root", root, "-vision-90hz"}); err != nil {
		t.Errorf("fwprep job fails for the rate alone: %v", err)
	}
}

// The marks in a root by which a later Pision knows what is done (docs/vision/what-stays.md). A root that is
// current is left alone, file by file: an update without new patches prepares nothing twice.
func TestVisionJobLeavesACurrentRootAlone(t *testing.T) {
	defer selectCodePatches(t.TempDir())
	root := visionRoot(t, map[string]any{"a": map[string]any{"Label": "a"}})
	cache := filepath.Join(root, "System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e")
	if err := os.MkdirAll(filepath.Dir(cache), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(cache, visionSiteImage(visionCodePatches), 0o644); err != nil {
		t.Fatal(err)
	}
	job := func() map[string]string {
		t.Helper()
		if err := jobCmd([]string{"-root", root}); err != nil {
			t.Fatal(err)
		}
		files := map[string]string{}
		if err := filepath.WalkDir(root, func(path string, d os.DirEntry, err error) error {
			if err != nil || d.IsDir() {
				return err
			}
			info, err := d.Info()
			if err != nil {
				return err
			}
			rel, _ := filepath.Rel(root, path)
			files[rel] = fmt.Sprint(info.Size(), info.ModTime().UnixNano(), info.Sys().(*syscall.Stat_t).Ino)
			return nil
		}); err != nil {
			t.Fatal(err)
		}
		return files
	}
	first := job()
	for _, mark := range []string{"System/Library/xpc/launchd.plist.orig", "System/Library/Caches/idroid/cache-patches.version"} {
		if first[mark] == "" {
			t.Errorf("no %s", mark)
		}
	}
	if stamp, err := os.ReadFile(filepath.Join(root, "System/Library/Caches/idroid/cache-patches.version")); err != nil ||
		string(stamp) != visionPatchVersion() {
		t.Errorf("the cache's version is %q, %v", stamp, err)
	}
	if again := job(); !maps.Equal(first, again) {
		for f, was := range again {
			if first[f] != was {
				t.Errorf("%s was written again: %s, then %s", f, first[f], was)
			}
		}
	}
}
