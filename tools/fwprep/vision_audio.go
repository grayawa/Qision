// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"fmt"
	"os"
	"path/filepath"

	"github.com/blacktop/go-plist"
)

// visionVADBlockSize is the IO block, in frames, that visionOS's Virtual Audio gives its
// aggregate devices. Virtual Audio reads it from its defaults (VADBlockSize in
// com.apple.audio.virtualaudio, "Defaults key VADBlockSize was defined to N samples") and
// otherwise takes 10 ms of the aggregate's rate. Under Pision the aggregate runs at 44.1 kHz:
// it is built on Virtual Audio's own Null_Device, which runs at that rate. Ten ms is then 441
// frames. The speaker's DSP graph (speaker_general) has a fixed slice of 480 frames, and
// AudioDSPGraph refuses every 441-frame cycle ("cannot preflight because slice duration is
// not equal to graph's fixed slice duration"), so the speaker gets only silence. With 480
// the graph runs and the samples reach the link (docs/vision/sound.md).
// SHORTCUT in kind: a real headset presumably runs the speaker at 48 kHz, where 10 ms is
// 480 frames anyway. A value the user has set is kept.
const visionVADBlockSize = 480

func seedVisionAudioBlockSize(root string) error {
	path := filepath.Join(root, "private/var/mobile/Library/Preferences/com.apple.audio.virtualaudio.plist")
	if raw, err := os.ReadFile(path); err == nil {
		prefs := map[string]any{}
		if _, err := plist.Unmarshal(raw, &prefs); err == nil {
			if _, ok := prefs["VADBlockSize"]; ok {
				return nil
			}
		}
	} else if !os.IsNotExist(err) {
		return err
	}
	return mergePlist(path, map[string]any{"VADBlockSize": visionVADBlockSize})
}

// visionSpeakerGraph is Pision's own speaker DSP graph for visionOS, written in DSPGraph's
// text form in place of the tuning's speaker_general.dspg for the acoustic ID the registry
// gives (visionAcousticID). LASTING configuration, not a shortcut: the firmware's graph is
// Vision Pro's speaker tuning (loudness normalization, EQs, DRC, an EQ per driver and speaker
// protection driven by a power model), made for drivers Pision does not have. Through it a
// -12 dBFS tone reached the link at -38 dBFS, its two sides folded together
// (docs/vision/sound.md). The link goes to Android, which processes for the
// headset's own speakers; the guest should hand it the mix as the app made it.
//
// The graph keeps what Virtual Audio drives and the shape it expects:
//   - the same name, and a stereo input;
//   - non-finite protection (a NaN or an infinity never reaches the link);
//   - the variable-EQ box, named "volume" as Virtual Audio's software volume addresses it,
//     with the graph parameters "volu" and "veqg" on its parameters 7 and 5;
//   - four outputs, each side on two adjacent ones ([L, L, R, R]), which the guest driver
//     folds back to stereo by side (guest/audio/downmix.h);
//   - the rate the speaker runs at under Pision, 44.1 kHz (Virtual Audio's aggregate is built
//     on its 44.1 kHz null device, see visionVADBlockSize): the AudioUnit that wraps the graph
//     refuses a graph whose formats are at another rate. The firmware's graph says 48 kHz and
//     takes the device's rate from its strips, which name boxes of its own.
//
// The tuning's strips for the graph (speaker_general.propstrip and .austrip) configure the
// firmware graph's boxes; a strip that names a box this graph lacks makes the chain fail, so
// they are set aside too. Each file is kept beside itself as .orig, and
// restoreVisionSpeakerGraph puts all three back.
const visionSpeakerGraph = `graphName speaker_general
; Pision (tools/fwprep/vision_audio.go): the app's mix with only Virtual Audio's volume
; applied, each side copied to its two outputs.

in in
out out

box guard nfnp 1 1
box volume (aufx vrq2 appl) 1 1
box sides split 1 2
box outputs join 4 1

format mix ( 44100 2 )
format side ( 44100 1 )
format speaker ( 44100 4 )

wire in guard mix
wire guard volume mix
wire volume sides mix
wire (sides 0) (outputs 0) side
wire (sides 0) (outputs 1) side
wire (sides 1) (outputs 2) side
wire (sides 1) (outputs 3) side
wire outputs out speaker

param volu 0
wireGraphParam volu (volume 7 0 0)
param veqg 0
wireGraphParam veqg (volume 5 0 0)
`

// visionSpeakerGraphPath is where Virtual Audio reads the speaker graph of acoustic ID `id`.
func visionSpeakerGraphPath(root string, id int) string {
	return filepath.Join(root, "Library/Audio/Tunings", fmt.Sprintf("AID%d", id), "VAD/speaker_general.dspg")
}

// visionSpeakerStrips are the tuning files beside the speaker graph that configure the
// firmware graph's boxes, set aside while Pision's graph is in place.
var visionSpeakerStrips = []string{"speaker_general.propstrip", "speaker_general.austrip"}

// setAside renames path to path.orig unless that exists already (an earlier run's).
func setAside(path string) error {
	if _, err := os.Stat(path + ".orig"); err == nil {
		return os.Remove(path)
	} else if !os.IsNotExist(err) {
		return err
	}
	return os.Rename(path, path+".orig")
}

// installVisionSpeakerGraph writes visionSpeakerGraph over the tuning's speaker graph and sets
// its strips aside, keeping each firmware file as .orig the first time. A root without the
// tuning is left as it is.
func installVisionSpeakerGraph(root string) error {
	path := visionSpeakerGraphPath(root, visionAcousticID)
	cur, err := os.ReadFile(path)
	if err != nil && !os.IsNotExist(err) {
		return err
	}
	tmp := path + ".tmp"
	if string(cur) != visionSpeakerGraph {
		// An older update may have moved the original before writing its replacement.
		if _, backupErr := os.ReadFile(path + ".orig"); os.IsNotExist(backupErr) {
			if os.IsNotExist(err) {
				return nil // no tuning
			}
			if err := writeFileAtomic(path+".orig", cur); err != nil {
				return err
			}
		} else if backupErr != nil {
			return backupErr
		}
		if err := os.WriteFile(tmp, []byte(visionSpeakerGraph), 0o644); err != nil {
			return err
		}
		defer os.Remove(tmp)
	}
	for _, name := range visionSpeakerStrips {
		strip := filepath.Join(filepath.Dir(path), name)
		if _, err := os.Stat(strip); err == nil {
			if err := setAside(strip); err != nil {
				return err
			}
		} else if !os.IsNotExist(err) {
			return err
		}
	}
	if string(cur) == visionSpeakerGraph {
		return nil
	}
	return os.Rename(tmp, path)
}

// restoreVisionSpeakerGraph puts the firmware's speaker graph and its strips back from .orig.
func restoreVisionSpeakerGraph(root string) error {
	path := visionSpeakerGraphPath(root, visionAcousticID)
	for _, name := range append([]string{filepath.Base(path)}, visionSpeakerStrips...) {
		file := filepath.Join(filepath.Dir(path), name)
		if _, err := os.Stat(file + ".orig"); err != nil {
			if os.IsNotExist(err) {
				continue
			}
			return err
		}
		if err := os.Rename(file+".orig", file); err != nil {
			return err
		}
	}
	return nil
}
