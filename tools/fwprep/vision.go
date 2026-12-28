// SPDX-License-Identifier: GPL-3.0-or-later

// visionOS on Apple Vision Pro (M2): `fwprep install -device RealityDevice14,1` makes a root out
// of visionOS 27.3 (24N311). What the device adds to fwprep lives here; the upstream files carry
// only the hooks that call it (install.go's table through init, identity.go, registry.go,
// data.go, launchd.go).
//
// visionOS takes its real-headset path. What that finds missing here (R1, the tracking cameras,
// the Neural Engine) is answered for by ikernel and by the patches this tool makes
// (docs/vision/README.md). The root is prepared as the other devices' roots are.
package main

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strings"

	"github.com/blacktop/go-plist"
)

const (
	visionDevice = "RealityDevice14,1"
	// The ProductName in a visionOS root's SystemVersion.plist.
	visionProductName = "xrOS"
	visionBuild       = "24N311"
)

// visionFirmware is visionOS 27.3 (24N311) for RealityDevice14,1 (board N301AP). Its IPSW has
// no cryptexes at all (no Cryptex1 entries in its BuildManifest): the shared cache is on the
// System volume, as on a watch, and install takes it from there (firmwareSet.cryptexImage "").
var visionFirmware = firmwareSet{
	ipswSize:       13160895523,
	systemImage:    "141-78498-077.dmg.aea",
	systemSize:     visionSystemSize,
	deviceTree:     "DeviceTree.n301ap.im4p",
	deviceTreeSize: 47085,
}

// The System volume's AEA member, stored (not compressed) in the IPSW: its size in the ZIP.
const visionSystemSize = 12482248704

// The panel a new root starts with. visionOS has no built-in panel to copy (each eye has its own
// micro-OLED), so this is a size of our own: 2560×1440 at @2x, 16:9. The app replaces it by the
// size of the two eyes' pictures (VisionStart.java). The density is nominal (the real panels'
// ~3400 ppi would make any physical size meaningless); kernel/main.cpp accepts 120 to 1000.
var visionPanel = [3]int{2560, 1440, 264}

const visionDisplayScale = 2

// The UUID in the header of visionOS 27.3 (24N311)'s main shared-cache file. It needs an entry
// of its own in patchesByCache: a cache with none gets codePatches, which are made for other
// caches' addresses and fail on this one.
const visionCacheUUID = "247b083496ef34c9b4c5cb74995cad9f"

// Code patches for visionOS 27.3 (24N311)'s shared cache, by unslid address (as codePatches).
var visionCodePatches = []codePatch{
	// PerceptionSystem's settings: -[PLSSettings doesProductTypeSupportMSG] is YES when
	// MGGetProductType() is one of the two Vision Pro product types, and polarisd's
	// -[PSOrchestrator initWithQueue:withGSTManager:...] then makes a reader of the sensor
	// coprocessor's stream (ps_msg_rt_reader_create), whose MSGController throws
	// "Failed to Instantiate MSGController" with no AppleMSGKext service, which nothing here
	// provides: polarisd ends at each start. Polaris's clients wait for it with no timeout
	// (-[PSSGClient registerClient]); the first is the HAL's IO context in audiomxd, so MX
	// never finishes initializing and AVAudioSession, and with it backboardd's
	// RCPSharedSimulation (its PlacementSystem), waits forever. The once block that answers
	// asks for the product type with `bl MGGetProductType`; it becomes mov w0, #0, which
	// matches neither, so the answer is NO and polarisd takes its own path for a product with
	// no such stream.
	{addr: 0x25DF41248, expect: []uint32{0x9489E762}, words: []uint32{0x52800000}},
	// ARKit's travel mode: backboardd's breakthrough server (-[SABSBreakthroughServer
	// initWithQueue:], passthrough breakthrough) asks ARCSLAMIsTravelModeEnabledFastCheck(),
	// which makes a synchronous NSXPC call to arkitd on backboardd's main thread. arkitd never
	// answers: at that moment it waits for backboardd itself, for its word that ARProcessMonitor hears
	// of input events. So neither would ever go on. The function's first two instructions (pacibsp; sub sp)
	// become mov w0, #0; ret, so travel mode is off without asking. That gives up travel mode
	// (SLAM tuned for moving vehicles), which needs the cameras anyway (docs/vision/display.md).
	{addr: 0x2BB4BE104, expect: []uint32{0xD503237F, 0xD10203FF}, words: []uint32{0x52800000, 0xD65F03C0}},
	// CoreBrightness's Mako client: -[BLControl openMakoClient] starts talking to makod, the
	// headset's display-output service, when MGGetProductType() is one of the two Vision Pro
	// product types. Its first request (-[CBMakoController renderingNominalContent] →
	// -[MKSDisplayController displayOutputState]) is a synchronous XPC call made on BLControl's
	// queue, and backboardd's main thread later waits on that queue
	// (-[BLControl copyPropertyWithKey:client:]). makod never answers: its main builds an
	// MSGController for the sensor coprocessor at once and ends on "Failed to Instantiate
	// MSGController". TEMPORARY: the product-type call becomes mov x0, #0, which matches neither
	// type, so BLControl leaves Mako out, as on a product without it. That gives up Mako's
	// display-output state in brightness decisions (nominal or not). It goes when makod can run
	// without the coprocessor (docs/vision/display.md).
	{addr: 0x1CEF6ED4C, expect: []uint32{0x944613B1}, words: []uint32{0xD2800000}},
	// ARCFastPathPredictorUpdateStates can run while the headset has no predictor yet (display.md).
	// Keep the NULL guard on the update only. A missing pose is handled by __refreshPose itself.
	{addr: 0x2BB62A1DC, expect: []uint32{0x17FC10CC}, words: []uint32{0xB5821980}},
	// RSXRRenderLoop starts with environment TAA off until it has a layer configuration.
	// The hardware test alone would ask for it even when Metal offers no rate maps.
	{addr: 0x263300010, expect: []uint32{0x39092AA0}, words: []uint32{0x39092ABF}},
	// __createEnvironmentSession (24N311). Configuration creation has just returned x0,
	// saved in x22 and checked for null. Read that configuration's foveation flag (the
	// byte checked by CompositorNonUI before allowing TAA), keep the loop's copy in sync,
	// and pass it to the original TAA setter. x0 is still the configuration. No change
	// to the compositor's validation or to any other layer.
	visionEnvironmentTAAPatch(),
	// backboardd's check, at each of its starts, whether the system was updated since the last one:
	// RealitySimulation's RSShaderCacheManagerClearCacheIfNeeded then deletes Metal's shader cache. An
	// unchanged system is one where a signature beside the cache fits a key in the Secure Enclave. There is
	// none, so the key cannot be made, and the answer was "updated" at every start, after 1.6 to 2 s in which
	// securityd and ctkd come up and backboardd's main thread waits. The answer is "updated" before the check
	// begins, so its block returns at once: `pacibsp` becomes `ret`. The cache is deleted as before.
	// EXIT: a Secure Enclave key that ikernel can make and sign with (docs/vision/firmware.md).
	{addr: visionUpdateCheck, expect: []uint32{0xD503237F}, words: []uint32{0xD65F03C0}},
	// Two heaps that CoreRE makes in backboardd at its start and that nothing is placed in: 257 and 32 MiB of the
	// GPU's memory, which stands behind a whole heap here from the start (docs/vision/memory.md).
	//
	// CARenderPersistentData's heap has room for one texture of 8192 by 8192, an intermediate step of copying a
	// layer's picture into a pixel buffer. The one place that takes textures from it, in
	// RenderGraphCALayerNode::execute, runs only with CoreRE's setting CAREEnableSyncManager, which is off. The heap is
	// for 64 by 64 now (mov w2, #0x2000 → #0x40, the width and the height). EXIT: with that setting on, the heap has to
	// have its size again; without the size such a copy is left out, which CoreRE allows for.
	{addr: visionLayerCopyHeap, expect: []uint32{0x52840002}, words: []uint32{0x52800802}},
	{addr: visionLayerCopyHeap + 0x14, expect: []uint32{0x52840002}, words: []uint32{0x52800802}},
	// RenderGraphResourceAllocationManager::init makes the render graph's first heap before anything asks for one, and
	// marks it to be kept through frames that do not use it. It makes any other heap when a texture first needs it, and
	// lets it go after a frame without one; so it does with this one now: the call and the mark go.
	{addr: visionFirstGraphHeap, expect: []uint32{0x940000DF, 0x52800039, 0x3900C419},
		words: []uint32{insnNop, 0x52800039, insnNop}},
	// TEMPORARY: polarisd keeps serving without its MSG watchdog. In its liveness setup,
	// MSGWatchdogCreate fails (there is no AppleMSG coprocessor), and on physical hardware that
	// aborts polarisd; it restarted every few seconds and its clients lost their replies
	// (userexperiencemanagerd aborted in _getreply, and SurfBoard waited forever for its UXM
	// blackboard assertion). The `bl _ps_util_check_is_running_on_physical_hardware` after the
	// failed create becomes `mov w0, #0`, the path polarisd already takes without hardware: no
	// watchdog handle. What it gives up: the MSG watchdog's liveness checks on polarisd, which
	// need the coprocessor anyway.
	{addr: 0x25DEF6E28, expect: []uint32{0x94014CE6}, words: []uint32{0x52800000}},
	// arkitd without cameras. It opens its services as the last step of its start, which never came; whoever asks one waits
	// for the answer with no timeout (-[ARRemoteService _waitUntilStarted:]). What its services put out comes from the
	// headset's own tracking (guest/arkit, docs/vision/tracking.md).
	//
	// -[ARPolarisGraphScheduler initWithDaemonConfiguration:polarisSession:isDryRun:]: the call of
	// WAIT_FOR_CAMERA_PROVIDER becomes a branch to the function's end, past the warm-up of the
	// camera streams and WAIT_FOR_CV_CALIBRATION_SNAPSHOT too. Both wait with no timeout for
	// Polaris sessions that the cameras provide. On Apple's virtual devices the function leaves out
	// the first by itself, but ARIsKnownVirtualDevice also tells every app that nothing is supported.
	{addr: 0x1BA9B0058, expect: []uint32{0x955AA8AE}, words: []uint32{branch(0x1BA9B0058, 0x1BA9B00BC)}},
	// -[ARPolarisGraphScheduler populateGraphContext:algorithmSupportedStatus:] does not publish
	// arkitd's Polaris context. Published, other processes could ask for its resources, and arkitd
	// aborts at a request for one it has no algorithm for ("Unable to find algorithms set providing
	// keys"). arkitd_objecttracking waits for this context and so goes on waiting.
	{addr: 0x1BA9B0E00, expect: []uint32{0x955AC3F8}, words: []uint32{insnNop}},
	// -[ARMainDaemonConfiguration serviceRestrictions] lists four services that arkitd must not open, those of
	// arkitd_objecttracking. It becomes a list of those that it opens (visionServicePatches), and is
	// handed on as the allowed set, with no disallowed one.
	{addr: 0x1BA999248, expect: []uint32{0xD2800002, 0xAA1503E3}, words: []uint32{0xAA1503E2, 0xD2800003}}, // mov x2, #0; mov x3, x21 → mov x2, x21; mov x3, #0
	// -[ARServer initWithDaemonConfiguration:…] makes no ARControlListener, which would open three
	// services outside that list (control, notificationControl, systemModeControl).
	{addr: 0x1BA99A14C, expect: []uint32{0x955B15CD}, words: []uint32{0xD2800000}}, // bl init… → mov x0, #0
	// arkitd's loader of added algorithms. It takes the bundles of /System/Library/ARKit/Bundles, whose Info.plist
	// names classes under ARAlgorithms, and registers those after Apple's own; but only where ARInternalOSBuild()
	// says yes and a developer's preference is set. Both `cbz w0` past the loading go, so it always looks; the
	// function itself stays as it is, because others ask it too. The folder is not in the firmware: without our bundle
	// there (guest/arkit) nothing is loaded, and without ikernel's service none of its algorithms is supported
	// (docs/vision/tracking.md, "The bundle in arkitd"). ARKit has no way in for finished tracking that needs no patch.
	{addr: 0x1BA9725AC, expect: []uint32{0x34000200}, words: []uint32{insnNop}},
	{addr: 0x1BA9725C8, expect: []uint32{0x34000120}, words: []uint32{insnNop}},
	// -[ARMainDaemonConfiguration algorithmRestrictions]: the list of Apple's algorithms that arkitd leaves out, before
	// the added ones join, gets every class that guest/arkit has an algorithm of ours for. arkitd keeps all classes in
	// one set without an order, so either may get a resource, and Apple's keeps it although the cameras it needs are
	// missing; the preference that disables an algorithm changes nothing about that. The two calls that add a class
	// each become a loop over a table, which is their last four words: a class is the place of its reference in the
	// page 0x1E102F000, and 0 ends it. There is room for seven.
	{addr: 0x1BA99933C, sum: "db3c0c82a1677b37feb778e5a621da6595be996bfd6066f82f7d3ac2c3f6a7eb",
		words: []uint32{
			0x10000114,                         // adr x20, the table (the function sets x20 only later)
			0x78402688,                         // next: ldrh w8, [x20], #2
			0x34000148,                         // cbz w8, past the table
			0xD01334A9,                         // adrp x9, 0x1E102F000
			0xF8686922,                         // ldr x2, [x9, x8]: the class
			0xAA1303E0,                         // mov x0, x19: the list
			call(0x1BA999354, visionAddObject), // bl addObject:
			branch(0x1BA999358, 0x1BA999340),   // b next
			0x608 | 0x2C8<<16,                  // ARObjectTrackingAlgorithm, ARAccessoryTrackingAlgorithm: Apple's own two
			0x530 | 0x7D8<<16,                  // ARGazeGraphAlgorithm, HandsAlgorithm
			0x7B8,                              // ARWorldTrackingAlgorithm
			0,
		}},
}

// The shared cache's stub that sends addObject:.
const visionAddObject = 0x1C0003C90

// The version of visionCodePatches that `fwprep job` stamps a visionOS root's cache with
// (refreshCachePatches); bump it whenever the list changes. 1: Polaris, CVCalibration;
// 2: ARKit's travel mode, CoreBrightness's Mako client; 3: a fixed head pose; 4: the
// environment's TAA off; 5: polarisd without its MSG watchdog, SurfBoard's world-tracking
// notifications; 6: a worn headset, the device anchor without a predictor; 7: that device
// anchor tracked at the fixed pose; 8: world tracking steady and normal, and given to each
// new handler at once; 9: SurfBoard's simulated presence assertion, in place of 6's worn headset;
// 10: the fixed head pose at the world's origin, not 1.6 m above it; 11: the device anchor's pose
// from ikernel, live; 12: the same pose for apps that ask ARKit; 13: CVCalibration asks
// cvcalibrationd again, ARKit's fast-path predictor off; 14: a view's viewport as its share of the
// texture; 15: arkitd without cameras, for its authorization service; 16: arkitd looks for added
// algorithms; 17: arkitd leaves Apple's gaze algorithm out; 18: both
// eyes in one draw where they are side by side; 19: arkitd leaves out
// those for the hands and the world as well; 20: a second list, for the headset's tracking in arkitd;
// 21: "worn" from arkitd in the second list; 22: the hands;
// 23: no hand service for natural input in the first list; 24: environment TAA follows foveation;
// 25: no wait for a Secure Enclave key at backboardd's start; 26: no heaps that nothing is placed in;
// 27: the second list alone, in place of what stood in for the tracking;
// 28: return a missing pose to RealitySimulation, including after tracking has begun (the
// firmware's own code there);
// 29: no words of builds before 28 are known any more, and 14's and 18's patches for two eyes in one
// texture are out.
const visionCachePatchVersion = "vision-29\n"

// In CoreRE: the width of the texture that CARenderPersistentData's heap is made for, and the call that makes the render
// graph's first heap.
const (
	visionLayerCopyHeap  = 0x1D53B413C
	visionFirstGraphHeap = 0x1D536EAC0
)

// In wakeboardd.
const (
	visionSecondSet = 0x100080CD0 // the making of the display's "protected" surfaces
)

// ___CheckIfOSDidUpdate_block_invoke, in RealitySimulation.
const visionUpdateCheck = 0x26337D698

// Patches to visionOS 27.3 (24N311)'s own executables, outside the shared cache (filepatch.go).
var visionFilePatches = []filePatch{
	// wakeboardd, the headset's compositor, picks its HMD backend from the product type
	// (_get_hmd_type_from_product_type): Apple Vision Pro's two types get the Bora backend,
	// which asks the display driver (PSTDriverServer) for the panels and drives them through the
	// R1's display firmware and its sensor coprocessor (MSGController), none of which is here.
	// Type 2 is the built-in V201 backend, which draws into one IOMobileFramebuffer main display
	// (the registry's arm-io/disp0, visionAddedNodes) with no PST, Bora or MSG
	// (docs/vision/display.md).
	{path: "usr/libexec/wakeboardd", build: visionBuild, sum: "629f844235cbd20df8a0f573f75c4138bac779a876e5f34e9404c7880ebf7a18",
		patches: []fileCodePatch{
			// The getter's once block: `bl MGGetProductType` becomes a branch to its own
			// type-2 assignment, so the factory and the registered defaults both see V201.
			{addr: 0x1000BEE9C, expect: []uint32{0x940035CB}, words: []uint32{branch(0x1000BEE9C, 0x1000BEEF8)}},
			// _device_supports_variable_rate_rasterization: on hardware that is not a virtual
			// machine the once block answers YES without asking Metal. It takes the virtual
			// machine's way here, which asks Metal for a rate map of one layer. Our Metal
			// offers none, so visionOS draws without them. Before it says yes, V201 needs a policy
			// table of its own: it has an empty one, and wakeboardd reads the last row of it
			// far outside (docs/vision/picture.md, "Foveated rendering").
			// `cbz w8` of the first test goes, and the block after it leads back to the question;
			// the two other conditions, Metal's older name for the same and the feature flag
			// vm_foveation_enabled, are `bl`s that become `mov w0, #1`.
			{addr: 0x1000B78F4, expect: []uint32{0x340004E8}, words: []uint32{0xD503201F}},
			{addr: 0x1000B7914, expect: []uint32{0x94007323}, words: []uint32{0x52800020}},
			{addr: 0x1000B7950, expect: []uint32{0x940055F6}, words: []uint32{0x52800020}},
			{addr: 0x1000B7990, expect: []uint32{0x52800028}, words: []uint32{branch(0x1000B7990, 0x1000B78F8)}},
			// Two eyes (kernel/vision_eyes.h). V201 is a display with one view, but the layer
			// renderer takes two, and the sites below ask ikernel which it is (vision_head.h's
			// calls), so that the same file does for a flat panel and for the headset. A call
			// comes back with the registers as the replaced instructions left them where there
			// is one view.
			// The capabilities' "one view": `ldrb w8, [x8, #0x10]; cmp w8, #2; cset w1, eq`, where
			// 2 is V201. The kind of display goes to ikernel in w1 and the answer comes back there.
			{addr: 0x100021E78, expect: []uint32{0x39404108, 0x7100091F, 0x1A9F17E1},
				words: []uint32{0x39404101, 0x52AACA30, 0xD4001001}}, // movz w16, #0x5651, lsl #16; svc #0x80
			// The layout of a drawable's textures, `mov x0, x19; mov x1, x21`: ikernel's for two eyes.
			{addr: 0x1000220F4, expect: []uint32{0xAA1303E0, 0xAA1503E1}, words: []uint32{0x52AACA50, 0xD4001001}},
			// V201's configuration on its way to the render thread, as it is on the stack: the eyes'
			// fields of view and places are written there. `ldr x3, [x19, #0x3770]` (a view's size)
			// and `add x1, x19, x20` are done by the call.
			{addr: 0x1000C6580, expect: []uint32{0xF95BBA63, 0x8B140261}, words: []uint32{0x52AACA70, 0xD4001001}},
			// How many views the composite of a frame has, asked where the descriptor's destination
			// and its layers are filled in: 2 where each eye has a layer. `mov x1, x20; mov w2, #1`,
			// twice; a call gives x0 as it was, the back end's state.
			{addr: 0x100081FC0, expect: []uint32{0xAA1403E1, 0x52800022}, words: []uint32{0x52AACAB0, 0xD4001001}},
			{addr: 0x100081FD8, expect: []uint32{0xAA1403E1, 0x52800022}, words: []uint32{0x52AACAB0, 0xD4001001}},
			// The composite draws each view in its turn, and its shader has to know which: the view's
			// triangle begins at vertex 3 x view, `mov x3, #0` becomes `add x3, x24, x24, lsl #1`
			// (vision_composite.go).
			{addr: 0x10004F960, expect: []uint32{0xD2800003}, words: []uint32{0x8B180703}},
			// Between a frame's composite and its swap: from where its layers were drawn, which goes
			// with the picture to the OpenXR host. `add x0, x19, x27; mov x1, x23; mov x2, x21`.
			{addr: 0x100082294, expect: []uint32{0x8B1B0260, 0xAA1703E1, 0xAA1503E2},
				words: []uint32{0x52AACA90, 0xD4001001, 0xD503201F}},
			// The swap itself (_rt_v201_display_submit_surface) holds a CPU lock of the composite's
			// surface, one to write, from before SwapSetLayer until after SwapWaitWithTimeout, and
			// touches no pixel under it. Where the surface is the GPU's own memory that costs nothing.
			// Here the GPU keeps its copy of a surface apart from the pages (gpu/host/gpu-host.cpp), so
			// each lock had the whole picture written to the pages, and each lock to write had the next
			// use read it back: at every swap, in the one thread that composites
			// (docs/vision/frames.md). `bl IOSurfaceLock` and `bl IOSurfaceUnlock` become
			// `nop`; nothing reads their results. What it gives up: the surface's seed no longer moves at
			// a swap, and its pages hold what the GPU drew only when someone asks (iosurface::cpu_reads,
			// as the panel link and the first picture's look do).
			{addr: visionSwapLock, expect: []uint32{0x94012D78}, words: []uint32{0xD503201F}},
			{addr: visionSwapUnlock, expect: []uint32{0x94012D6B}, words: []uint32{0xD503201F}},
			// V201 makes two sets of two surfaces of the panel's size (_rt_v201_display_init): one for what
			// it shows, and a "protected" one for frames with a protected layer, which a display with a
			// secure path would keep from being read. Here there is no such path, both are the same kind
			// of surface, and the second set was never drawn into, but each surface has its image in the
			// GPU's memory all the same: 53 MiB at 4032 x 1712 (docs/vision/memory.md). The
			// second call that makes a set becomes `mov x0, x24; bl CFRetain`: the first set once more.
			// The pool takes the surface of the same number from either set, and never two at a time
			// (_rt_v201_surface_pool_init), so a protected frame is shown like any other.
			{addr: visionSecondSet, expect: []uint32{0x29400680, 0x528A4822, 0x72A848E2, 0xAA1503E3, 0xAA1703E4, 0x9400022D},
				words: []uint32{0xAA1803E0, call(visionSecondSet+4, 0x1000CBED8), insnNop, insnNop, insnNop, insnNop}},
		}},
	// cvcalibrationd serves the headset's calibration to every CVCalibration client. On Vision
	// Pro's product types it first waits for hardware that is not here (the IPD motors, an
	// IOHIDDevice under bora-aop; DisplayControl, the cover glasses; RealityCamera) and gives up
	// with __os_crash. It skips all of that in a virtual machine: a once block sets a flag,
	// "this is hardware", from kern.hv_vmm_present, and with the flag clear the daemon goes
	// straight to building its calibration, here from the firmware's own nominal blobs for the
	// headset (NominalBlob/N301). The patch is to the daemon's initial data: the flag (a byte, 1
	// in the file) becomes 0 and its dispatch_once token, 8 bytes after it, reads as done (-1),
	// so only this process takes that path; kern.hv_vmm_present stays 0 for the rest of the
	// system. What it gives up: the IPD follows our settings (vision_calibration.go), not a motor, and
	// clients' motor requests have nothing to drive (docs/vision/firmware.md).
	{path: "System/Library/PrivateFrameworks/CVCalibration.framework/Daemon/cvcalibrationd", build: visionBuild,
		sum: "cf974f1ed5161c9884bc607bc41ac37ed0fad2b01e5b740384b517f4a709ef20",
		patches: []fileCodePatch{
			{addr: 0x1001489A8, expect: []uint32{1, 0, 0, 0}, words: []uint32{0, 0, 0xFFFFFFFF, 0xFFFFFFFF}},
		}},
}

// visionCalibrationDefaults are the calibration values that are ours, not the firmware's:
// cvcalibrationd's settings (vision_calibration.go writes them into its preferences). Everything
// else it serves (lens and display geometry, color, camera intrinsics and extrinsics) is the
// firmware's nominal calibration of Vision Pro.
var visionCalibrationDefaults = []struct {
	key   string
	value int
}{
	// The interpupillary distance (IPD), as the positions of the left and of the right display,
	// each the reading of that side's motor encoder, in encoder units. 19496 on both sides makes
	// CVCalibrationSnapshotGetIPD, which clients ask, answer 65.0 mm, near the adult mean. It was
	// found by trying values against that answer, as the conversion is part of the nominal
	// calibration. (The "OM-OM distance" the daemon logs is not this one.) It holds until the headset
	// has said the wearer's own distance (visionEyeDistance in vision_calibration.go).
	{"IPDL", 19496},
	{"IPDR", 19496},
	// Milliseconds between readings of the displays' temperature from the SMC, by which the
	// daemon corrects its calibration; 0 is never. There is no such sensor here, and the daemon would ask
	// every 4 s and log a failure.
	// It stays 0 unless PICO's calibration comes with a thermal model.
	{"DispfTemperatureCheckInterval", 0},
}

func init() {
	firmwares[visionDevice] = visionFirmware
	panels[visionDevice] = visionPanel
	visionCodePatches = slices.Concat(visionCodePatches, visionServicePatches)
	patchesByCache[visionCacheUUID] = visionCodePatches
}

// isVisionModel says whether a device tree's model is a visionOS device's.
// call encodes `bl to` at from.
func call(from, to uint64) uint32 { return 0x94000000 | branch(from, to)&0x3FFFFFF }

func isVisionModel(model string) bool { return strings.HasPrefix(model, "RealityDevice") }

// isVision says whether the root's firmware is visionOS (SystemVersion.plist's ProductName).
func isVision(root string) bool { return productName(root) == visionProductName }

// visionHostname is the identity file's hostname for a visionOS device's tree.
const visionHostname = "Apple-Vision-Pro"

// What iBoot would fill in of its own on RealityDevice14,1: the M2 (t8112, chip 0x8112) on
// board 0x42, as its BuildManifest names them (ApChipID, ApBoardID). The serial numbers are
// placeholders the installation's own identity (device_identity.go) replaces.
var visionFills = map[string][]byte{
	"serial-number":           []byte("F2LXJ0NN0N30\x00"),
	"mlb-serial-number":       []byte("C07N30000000000AB\x00"),
	"region-info":             []byte("LL/A\x00"),
	"model-number":            []byte("MQL83\x00"),
	"regulatory-model-number": []byte("A2117\x00"),
	"chip-id":                 u32(0x8112),
	"board-id":                u32(0x42),
}

// visionAdded is what XNU adds to the tree at boot on top of `added`: the phone's fuse state,
// for the phone's reason (an activation to be past before the shell leaves setup), and the
// panel's scale. The tree's own chosen/display-scale is 0: iBoot fills it.
func visionAdded() map[string][]kv {
	chosen := append([]kv{}, phoneAdded["chosen"]...)
	return map[string][]kv{"chosen": append(chosen, kv{"display-scale", vData(u32(visionDisplayScale))})}
}

// Bump whenever what buildRegistry makes of a visionOS tree changes.
const visionRegistryVersion = "vision-10\n"

// visionAcousticID is the acoustic ID the registry's audio node gives a visionOS device. The
// tree in the IPSW is a template for several builds of the headset, and its audio node's
// acoustic-id lists all of them (10001, 10003, 10004, 10005, 10006). iBoot leaves one 32-bit
// value there, as the phone's tree already has (one value, 8008). MobileGestalt's AcousticID
// reads that property and, finding no single value, answers nothing. audiomxd then logs "An
// Acoustic ID was not found on this device", looks for its tunings in
// /Library/Audio/Tunings/AID0, which does not exist, and leaves the speaker out of the route:
// the default route goes to the null device (docs/vision/sound.md).
// SHORTCUT: the first value in the list. Which build of the headset each ID belongs to is not
// known, and the firmware ships the speaker's tunings for all five.
const visionAcousticID = 10001

// visionNarrowAcousticID does iBoot's part for the audio node: a list of acoustic IDs becomes
// one, visionAcousticID if the list has it, and otherwise the list's first.
func visionNarrowAcousticID(n *regNode, model string) {
	if !isVisionModel(model) {
		return
	}
	if n.name == "audio" {
		if v, _ := n.props.get("acoustic-id"); v != nil {
			if b, ok := v.(vData); ok && len(b) > 4 && len(b)%4 == 0 {
				pick := b[:4]
				for i := 0; i < len(b); i += 4 {
					if binary.LittleEndian.Uint32(b[i:]) == visionAcousticID {
						pick = b[i : i+4]
					}
				}
				n.props.set("acoustic-id", vData(append([]byte{}, pick...)))
			}
		}
	}
	for _, c := range n.children {
		visionNarrowAcousticID(c, model)
	}
}

// visionSpeakerEQ does iBoot's part for the speaker's factory EQ: product/audio's speaker-eq-0
// and speaker-eq-1, which iBoot fills from the headset's factory (FDR) data and the IPSW's tree
// leaves out. When VirtualAudio builds the speaker's DSP chain (speaker_general) its post-init
// action "speq" reads both from IODeviceTree:/product/audio; without them it logs "EDT Accessor
// error ... did not return any data" and "Failed to set property speq on the DSP!"
// (docs/vision/sound.md). visionSpeakerEQData is a neutral record set in the layout
// VirtualAudio parses.
func visionSpeakerEQ(n *regNode, model string) {
	if !isVisionModel(model) {
		return
	}
	if n.name == "product" {
		for _, c := range n.children {
			if c.name != "audio" {
				continue
			}
			for _, k := range []string{"speaker-eq-0", "speaker-eq-1"} {
				if v, _ := c.props.get(k); v == nil {
					c.props.set(k, vData(visionSpeakerEQData()))
				}
			}
		}
		return
	}
	for _, c := range n.children {
		visionSpeakerEQ(c, model)
	}
}

// visionSpeakerEQData is one speaker EQ in VirtualAudio's FDR layout: a 7-byte header (16-bit
// version, 1 to 5; record size; record count; filters a record; bytes a filter field, 1, 2, 4
// or 8; one unused byte), the records, and a 16-bit checksum that is 0x10000 less the low 16
// bits of the sum of every byte before it. A record is a 16-bit gain in hundredths of a dB, the
// filters (frequency, gain, Q), and a 32-bit channel ID. This one has a single record with no
// filters, a 0 dB gain, and channel 0, which is no channel VirtualAudio knows, so it falls back
// to the first: a flat EQ.
func visionSpeakerEQData() []byte {
	const version, records, filters, field = 1, 1, 0, 2
	const size = 2 + filters*3*field + 4
	b := []byte{version, 0, size, records, filters, field, 0}
	for i := 0; i < records; i++ {
		b = append(b, make([]byte, size)...)
	}
	sum := 0
	for _, x := range b {
		sum += int(x)
	}
	return binary.LittleEndian.AppendUint16(b, uint16(0x10000-sum&0xffff))
}

// visionDroppedNodes are the nodes of a visionOS tree the registry leaves out, as it leaves out
// wlan and baseband on every device: bora is the R1 coprocessor. launchd runs
// realitycoprocessorloaderd itself early in the boot (the job is not in the job cache), and
// where IONameMatch finds a bora node the loader waits 20 s for its driver before it gives up,
// and the boot with it (docs/vision/starting.md).
func visionDroppedNodes(model string) []string {
	if !isVisionModel(model) {
		return nil
	}
	return []string{"bora"}
}

// visionAddedNodes adds to a visionOS tree the display pipe the phone's tree has and the
// headset's does not: arm-io/disp0, a "display-subsystem" as on the phone, under which
// buildRegistry publishes the framebuffer (IOMobileFramebufferShim). The headset's panels are
// driven through the R1 and its DCPs (the tree's dcp, dcp-sac-controller-l/-r/-s and
// display-crossbar0 nodes), which are not here. With HMD type 2 selected, wakeboardd's V201
// backend draws both eyes into one IOMobileFramebuffer main display and stops at
// IOMobileFramebufferGetMainDisplay without it (docs/vision/display.md).
func visionAddedNodes(tree *regNode, model string, id *ids) {
	if !isVisionModel(model) {
		return
	}
	for _, c := range tree.children {
		if c.name != "arm-io" {
			continue
		}
		for _, d := range c.children {
			if d.name == "disp0" {
				return
			}
		}
		c.children = append(c.children, &regNode{name: "disp0", class: "IOService",
			chain: []string{"IOService", "IORegistryEntry", "OSObject"}, planes: 2, id: id.take(),
			props: vDict{{"name", vData([]byte("disp0\x00"))},
				{"device_type", vData([]byte("display-subsystem\x00"))},
				{"compatible", vData([]byte("disp0,t8112\x00"))}}})
		return
	}
}

// visionDeviceTables returns the registry's fills and additions for a visionOS tree, and
// whether the tree is one.
func visionDeviceTables(model string) (map[string][]byte, map[string][]kv, bool) {
	if !isVisionModel(model) {
		return nil, nil, false
	}
	return visionFills, visionAdded(), true
}

// keepsFirmwareLaunchd says whether `fwprep data` and `fwprep job` leave the root's launchd
// job cache as the firmware has it, but for the jobs visionDisabledLabels and visionSparedLabels
// take out (pruneVisionLaunchd), and its disabled overrides as they are: on visionOS. The phone's prune
// (launchd.go) and disabled list (data.go) are made for iOS's daemons, and stripping
// RunAtLoad/KeepAlive from everything not on the phone's keep list would also stop the headset
// shell's daemons. Of Pision's own guest daemons only the DNS bridge is built for visionOS, and
// registered where it is installed (vision_net.go).
func keepsFirmwareLaunchd(root string) bool { return isVision(root) }

// visionDisabledLabels are the eager jobs of visionOS 27.3 that the first boots under ikernel
// (docs/vision/starting.md) saw end at once in a loop, each for hardware or a
// kernel extension that is not here. launchd respawned them every 10 s for as long as the
// system ran. They are taken out of the job cache, as the phone's disabled daemons are, so
// launchd neither spawns them nor holds their MachServices for clients to wait on.
var visionDisabledLabels = []string{
	// connect_to_kext(): no watchdog kernel extension (the phone disables it too).
	"com.apple.watchdogd",
	// Breaks at start: no NVMe panic region to dump (the phone disables it too).
	"com.apple.DumpPanic",
	// NetworkRelay asserts its policy session's priority (the phone disables it too).
	"com.apple.terminusd",
	// Aborts in VECameraDeviceCreateWithOptions: no headset cameras.
	"com.apple.realitycamerad",
	// Aborts after "Timed out waiting for bora service": the R1 coprocessor's firmware loader.
	"com.apple.realitycoprocessorloaderd",
	// Ends quietly again and again and never answers, without the Secure Enclave's DRM (the phone
	// disables it too, launchd.go). While launchd holds its services a synchronous request waits
	// for good: four daemons, locationd's queue with 11 to 14 clients of locationd, and four apps
	// (docs/vision/starting.md, docs/vision/apps.md). Without the job it fails.
	"com.apple.fairplayd.H2",
	// The key delivery for protected streams, without the Secure Enclave as above (the phone disables
	// it too, launchd.go). Nothing starts it before Safari's first page; from then on it ended with
	// exit status 92 within 30 ms and was started again about once a second for as long as visionOS ran.
	"com.apple.lskdd",
	// Ends at each start on "Failed to Instantiate MSGController": no AppleMSGKext, the link to the
	// sensor coprocessor. Its one known caller at start, BLControl, is patched out (visionCodePatches).
	"com.apple.makod",
	// The index of the apps' files. It breaks at each start: "Failed to init after preparing
	// dependencies", ENODEV (the phone disables it too, launchd.go). launchd starts it whenever an app
	// writes into its container, so it came every 10 s while apps were used, and not at a plain start.
	"com.apple.fileindexerd",
	// Not com.apple.ve.cvcalibrationd, although it breaks in its own code now and then:
	// backboardd's display calibration (DMMDisplayCalibration, CVCalibrationOpen) asks its
	// service, and without the job it gets a null reply and ends on XPC API misuse.
}

// visionJobEnvironment replaces the environment of some of visionOS 27.3's jobs.
var visionJobEnvironment = map[string]map[string]any{
	// wakeboardd makes its pipelines with MTLPipelineOptionFailOnBinaryArchiveMiss against its
	// own default.binary.metallib, whose shaders are compiled for Apple's GPU, unless
	// _device_supports_precompiled_shaders says no: on a virtual machine, or with this variable
	// set. The translated GPU holds none of those binaries, so every lookup misses and
	// wakeboardd aborted entering Run ("can't create intermission background pipeline");
	// with the variable it compiles its pipelines from the library, as on a virtual machine.
	// The firmware's environment for the job applies only to internal builds
	// (#IfVariant HasInternalContent: two Objective-C debug checks), so it is replaced whole.
	"com.apple.wakeboardd": {"WB_ALLOW_METAL_COMPILATION": "1"},
}

// pruneVisionLaunchd makes the job cache again from the firmware's (kept as launchd.plist.orig
// the first time) without the jobs of visionDisabledLabels and visionSparedLabels
// (vision_services.go), without the activities of visionSparedActivities, with visionJobEnvironment's
// environments, and with visionOwnJobs' job. It writes nothing when the cache is that already.
func pruneVisionLaunchd(root string) error {
	cachePath := filepath.Join(root, "System/Library/xpc/launchd.plist")
	origPath := cachePath + ".orig"
	raw, err := os.ReadFile(origPath)
	if os.IsNotExist(err) {
		if raw, err = os.ReadFile(cachePath); os.IsNotExist(err) {
			return nil
		} else if err != nil {
			return err
		}
		if err := writeFileAtomic(origPath, raw); err != nil {
			return fmt.Errorf("backup launchd.plist: %w", err)
		}
	} else if err != nil {
		return err
	}
	var doc map[string]any
	if _, err := plist.Unmarshal(raw, &doc); err != nil {
		return fmt.Errorf("unmarshal launchd.plist.orig: %w", err)
	}
	jobs, ok := doc["LaunchDaemons"].(map[string]any)
	if !ok {
		return fmt.Errorf("launchd.plist.orig has no LaunchDaemons dictionary")
	}
	disabled := map[string]bool{}
	for _, l := range slices.Concat(visionDisabledLabels, visionSparedLabels) {
		disabled[l] = true
	}
	for key, job := range jobs {
		if j, ok := job.(map[string]any); ok {
			label, _ := j["Label"].(string)
			if disabled[label] {
				delete(jobs, key)
				continue
			}
			if env, ok := visionJobEnvironment[label]; ok {
				j["EnvironmentVariables"] = env
			}
			spareActivities(j, visionSparedActivities[label])
		}
	}
	visionOwnJobs(root, jobs)
	out, err := plist.Marshal(doc, plist.BinaryFormat)
	if err != nil {
		return fmt.Errorf("marshal launchd.plist: %w", err)
	}
	if cur, err := os.ReadFile(cachePath); err == nil && bytes.Equal(cur, out) {
		return nil
	}
	return writeLaunchdCache(cachePath, out)
}
