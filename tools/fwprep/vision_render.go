// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"fmt"
	"os"
	"path/filepath"

	"github.com/blacktop/go-plist"
)

// RealitySimulation draws visionOS's picture in backboardd. Its settings are read from its own
// domain, which backboardd rewrites; the managed copy wins, as for SurfBoard
// (surfBoardManagedRelPath).
const realitySimulationManagedRelPath = "private/var/Managed Preferences/mobile/com.apple.RealitySimulation.plist"

// visionRenderPrefs are the settings of RealitySimulation that this machine needs otherwise than
// a headset. LASTING configuration.
//
// LimitRenderingToFrameBounds: with it, and with nothing of visionOS in view, backboardd hands
// over a drawable that it neither draws nor clears: _RSCameraEntityInit sets skipManagedForceClear
// where the setting is on and the hardware is physical. Vision Pro's compositor is told which
// part of a drawable was drawn. Here the whole drawable is shown, so the last picture stayed and
// went along with the head. Off, such a frame is cleared to transparent, and visionOS no longer
// reports the drawn part, which nothing here reads (docs/vision/full-vr.md, "Nothing in
// view").
//
// EnableDynamicIBLLighting: without a guest camera stream the exposure estimate leaves
// the shared space's image-based light near its minimum. Use RealitySimulation's default
// intensity. RenderingEffectsSystem still blends in the immersive environment's light.
// Revisit this setting if camera estimates become available (docs/vision/picture.md).
//
// RecenterAnimationEnabled, visionOS's own recentre with its fade, is not among them: arkitd answers it. A root made
// earlier may have it switched off, and seedVisionRenderPrefs takes that out.
var visionRenderPrefs = map[string]any{
	"LimitRenderingToFrameBounds": false,
	"EnableDynamicIBLLighting":    false,
}

// seedVisionRenderPrefs sets visionRenderPrefs. A value already set is kept.
func seedVisionRenderPrefs(root string) error {
	path := filepath.Join(root, realitySimulationManagedRelPath)
	prefs := map[string]any{}
	if raw, err := os.ReadFile(path); err == nil {
		if _, err := plist.Unmarshal(raw, &prefs); err != nil {
			return fmt.Errorf("%s: %w", path, err)
		}
	} else if !os.IsNotExist(err) {
		return err
	}
	if prefs["RecenterAnimationEnabled"] == false {
		delete(prefs, "RecenterAnimationEnabled")
		if err := writePlist(path+".tmp", prefs); err != nil {
			return err
		}
		if err := os.Rename(path+".tmp", path); err != nil {
			return err
		}
	}
	missing := map[string]any{}
	for key, value := range visionRenderPrefs {
		if _, ok := prefs[key]; !ok {
			missing[key] = value
		}
	}
	if len(missing) == 0 {
		return nil
	}
	return mergePlist(path, missing)
}

// CoreRE, which draws visionOS's layers in backboardd, reads its settings from the process's own
// defaults (re::Defaults).
const backboardManagedRelPath = "private/var/Managed Preferences/mobile/com.apple.backboardd.plist"

// seedVisionPipelinePrefs keeps CoreRE from drawing with its general pipelines. CoreRE has two of
// each: the one made for the layer's features, and a general one with nearly every feature in it,
// which it draws with until the other is compiled. On an Adreno 840 the general one takes 50 to 100
// times as long: the frames in which an app opens took 100 to 360 ms of the GPU each
// (docs/vision/frames.md). fallbackRenderingMode is CoreRE's own setting: with 2, a
// layer whose pipeline is not there yet is left out of the picture until it is. Its other setting,
// compilePipelinesSynchronously, makes the draw wait instead, and the picture then stands still.
// LASTING configuration while the general pipelines are that slow. A value already set is kept.
func seedVisionPipelinePrefs(root string) error {
	return seedPreference(filepath.Join(root, backboardManagedRelPath), "fallbackRenderingMode", 2)
}

const (
	visionTextBiasPref    = "CARELodBiasStartValue"
	visionTextBiasEndPref = "CARELodBiasEndValue"
	visionTextBias        = -0.5
)

// syncVisionTextPref: text and pictures in windows are drawn sharper, always.
//
// A layer has about three texels for each pixel of the picture, so CoreRE reads it between two of its mip levels, and the
// smaller of them is coarser than the picture. CARELodBiasStartValue is CoreRE's own setting for how many levels further up
// or down it reads, 0 where nothing sets it. Half a level nearer to the full size gives small text the contrast that a picture
// of 2592 pixels has without it, and it flickers as little as with the best filter; a whole level flickers half as
// much again (docs/vision/picture.md, "The layer's mip levels").
//
// CARELodBiasEndValue is the same where a rate map leaves out most of the pixels, half a level coarser by itself. Whether
// CoreRE goes from one to the other by the place or by the whole map was not read; with one value for both, the sharp
// middle of a map has it either way. Without a rate map it says nothing.
func syncVisionTextPref(root string) error {
	path := filepath.Join(root, backboardManagedRelPath)
	if err := syncValue(path, visionTextBiasPref, visionTextBias); err != nil {
		return err
	}
	return syncValue(path, visionTextBiasEndPref, visionTextBias)
}

const visionEnvironmentTAA = 0x2633034C8

// Encode the accesses from the 24N311 layouts used by RSXRRenderLoop and
// cp_layer_renderer_capabilities_supports_configuration.
func visionEnvironmentTAAPatch() codePatch {
	const (
		loopTAA = 0x24a
		enabled = 0x4d
		loadW1  = 0x39400001
		storeW1 = 0x39000001
		movX0   = 0xaa0003e0
	)
	return codePatch{
		addr:   visionEnvironmentTAA,
		expect: []uint32{loadW1 | loopTAA<<10 | 19<<5, movX0 | 22<<16},
		words:  []uint32{loadW1 | enabled<<10 | 22<<5, storeW1 | loopTAA<<10 | 19<<5},
	}
}
