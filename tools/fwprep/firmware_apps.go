// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"slices"
	"strings"
)

// firmwareAppsFile says which bundle containers hold apps of the firmware's own, a UUID each line. The removable ones
// (Mail, Calendar) are in /private/var/containers/Bundle/Application beside the apps the user installs, and nothing in a
// bundle tells the two apart: ikernel checks no signer. ikernel believes the entitlements of the listed ones
// (proc::outside_firmware) and not those of the others. Only fwprep writes the file.
const firmwareAppsFile = registryDir + "/firmware-apps"

// noteFirmwareApps keeps that list: `staged` are the containers that this run put the firmware's apps into. A root made
// before the list was there gets it from the containers whose app the firmware has a placeholder of, by its folder's name
// and its identifier; that is done once, because an app installed later can take both.
func noteFirmwareApps(root string, staged []string) error {
	path := filepath.Join(root, firmwareAppsFile)
	b, err := os.ReadFile(path)
	if err != nil && !os.IsNotExist(err) {
		return err
	}
	list := strings.Fields(string(b))
	if err != nil {
		staged = append(slices.Clone(staged), placeholderContainers(root)...)
	}
	had := len(list)
	for _, dir := range staged {
		if uuid := filepath.Base(dir); !slices.Contains(list, uuid) {
			list = append(list, uuid)
		}
	}
	if err == nil && len(list) == had {
		return nil
	}
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		return err
	}
	return writeFileAtomic(path, []byte(strings.Join(append(list, ""), "\n")))
}

func placeholderContainers(root string) []string {
	placeholders := filepath.Join(root, "System/Library/AppPlaceholders")
	existing := existingBundleContainers(filepath.Join(root, "private/var/containers/Bundle/Application"))
	entries, _ := os.ReadDir(placeholders)
	var dirs []string
	for _, e := range entries {
		id, err := appBundleID(filepath.Join(placeholders, e.Name()))
		if err != nil {
			continue
		}
		dir, ok := existing[id]
		if !ok {
			continue
		}
		if own, err := appBundleID(filepath.Join(dir, e.Name())); err == nil && own == id {
			dirs = append(dirs, dir)
		}
	}
	return dirs
}
