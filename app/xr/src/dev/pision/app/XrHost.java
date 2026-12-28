// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.app.Activity;

/**
 * The native OpenXR host (app/xr/jni/xr_host.c, libpisionxr.so): an OpenXR session with visionOS all around the
 * wearer, fed by the display link's frames (app/jni/display_sink.h). It runs on a thread of its own from start to
 * stop and calls back here with the gaze, the hands and the head for visionOS.
 */
final class XrHost {
    interface Listener {
        /**
         * visionOS's input: the gaze and both hands (PanelLink.naturalInput). False where the link did
         * not take it. The native thread; the array is its own, to be read before returning.
         */
        boolean onNaturalInput(int flags, float[] values);

        /**
         * Where the head is for the frame the wearer sees at `nanos` (PanelLink.headPose).
         * False where the link did not take it. As onNaturalInput.
         */
        boolean onHead(int flags, long nanos, float[] values);

        /**
         * Once a session: the wearer's two eyes (XrEyes), the size the runtime would have a
         * picture for one of them, and whether it can show the room. The native thread.
         */
        void onEyes(float[] eyes, int width, int height, boolean roomOffered);

        /**
         * The headset's tracking for a frame, as visionOS asked for it (wantTracking): a whole record
         * for PanelLink.tracking. last: this session's last. False where the link did not take it. Between the
         * frames the same with where the head is now, a record of its own kind. Two native threads, each with a
         * buffer of its own, to be read before returning.
         */
        boolean onTracking(java.nio.ByteBuffer record, boolean last);

        /**
         * visionOS gives no sign of life (xr_hang.h); said again after as long, should it stay so. oldPictures: its
         * pictures come, all drawn for one pose of the head; else none does. The native thread.
         */
        void onHung(boolean oldPictures);

        /** visionOS's picture shows, or does not any more. The native thread. */
        void onPicture(boolean shows);

        /** Home was pressed on the host's own controls (visionOS). The native thread. */
        void onHome();

        /**
         * visionOS's Digital Crown turns by so many notches or parts of one, up for more, while the
         * board's Immersion is held (app/xr/jni/xr_crown.h). The native thread.
         */
        void onCrown(float notches);

        /**
         * The Home key goes down and stays so, or comes up: a hold makes visionOS bring its windows
         * to the front (app/xr/jni/xr_recentre.h). False where it could not be sent. The native thread.
         */
        boolean onHomeKey(boolean down);

        /** The check of the eye tracking is over: degrees off, or negative: no gaze came. The native thread. */
        void onGazeChecked(String result, float offset, float places, float noise);

        /** The runtime ended the session, or the person asked to leave. Any thread. */
        void onExit(boolean failed);
    }

    /** Whether this build carries the host and the OpenXR loader. */
    static final boolean LOADED = load();

    private static volatile Listener listener;

    private static boolean load() {
        try {
            System.loadLibrary("idroidpanel");  // the display link it takes frames from
            System.loadLibrary("openxr_loader");
            System.loadLibrary("pisionxr");
            return true;
        } catch (Throwable t) {
            return false;
        }
    }

    /**
     * Starts the session's thread for this activity; false where it cannot start. eyePermission: whether the app may
     * use eye tracking; without it the head's direction is the gaze. buttons: the pictures of the host's own buttons
     * (XrButtons). words: its start picture and the words for while visionOS does not show (XrWords). room: the room shows
     * where visionOS draws nothing and while it does not show; else black, but for the wearer's safety (xr_scene.h).
     */
    static synchronized boolean start(Activity activity, Listener l, boolean eyePermission, java.nio.ByteBuffer buttons,
            java.nio.ByteBuffer words, boolean room) {
        if (!LOADED) return false;
        // Opened again before Android has ended the activity before this one: its session goes now, while its callbacks
        // are still its own.
        if (listener != null) stop(listener);
        listener = l;
        if (!nativeStart(activity, eyePermission, buttons, words, room)) {
            listener = null;
            return false;
        }
        VisionFront.host(true);
        return true;
    }

    /** What a page of our own knows of the front (VisionFront, which alone calls this, while the host runs). */
    static void front(int front) {
        if (LOADED) nativeFront(front);
    }

    /** What the visionOS that runs draws for (VisionMode.started); null: not for eyes, and nothing can show it. */
    static void eyes(float[] eyes) {
        if (LOADED) nativeEyes(eyes);
    }

    /**
     * A developer's test of whether anybody waits for a picture released before the GPU is done with it (xr_marker.h).
     * Before start: whether the device is made so that the test can run.
     */
    static void markerAble(boolean able) {
        if (LOADED) nativeMarkerAble(able);
    }

    /** That test for so many seconds, from the next XR frame on. At any time; it says in the log if it cannot run. */
    static void markerTest(int seconds) {
        if (LOADED) nativeMarkerTest(seconds);
    }

    /**
     * Whether the ikernel that runs has a service for the headset's tracking (visionOS's always has). Without it
     * nothing of the tracking is asked for or sent (xr_record.h). Before start.
     */
    static void offerTracking(boolean on) {
        if (LOADED) nativeOfferTracking(on);
    }

    /** The kinds of tracking visionOS wants from now on: 1 the head, 2 the hands, 4 the gaze; 0 none. */
    static void wantTracking(int kinds) {
        if (LOADED) nativeWantTracking(kinds);
    }

    /** How many whole minutes visionOS's first start has taken so far: its words say so (XrWords). 0: they do not. */
    static void startMinutes(int minutes) {
        if (LOADED) nativeStartMinutes(minutes);
    }

    /** Whether visionOS has its Home View up (HomeReady). */
    static void ready(boolean ready) {
        if (LOADED) nativeReady(ready);
    }

    /** visionOS hung and is about to be started again: the start picture says so until it is there (VisionHang). */
    static void startsAgain() {
        if (LOADED) nativeStartsAgain();
    }

    /** Ends this listener's session and waits for its thread. False: it is over already, or another activity's by now. */
    static synchronized boolean stop(Listener l) {
        if (!LOADED || l == null || l != listener) return false;
        VisionFront.host(false);
        nativeStop();
        listener = null;
        return true;
    }

    // Called from the native thread.
    private static boolean onNaturalInput(int flags, float[] values) {
        Listener l = listener;
        return l != null && l.onNaturalInput(flags, values);
    }

    private static boolean onHead(int flags, long nanos, float[] values) {
        Listener l = listener;
        return l != null && l.onHead(flags, nanos, values);
    }

    private static boolean onTracking(java.nio.ByteBuffer record, boolean last) {
        Listener l = listener;
        record.clear();
        return l != null && l.onTracking(record, last);
    }

    private static void onEyes(float[] eyes, int width, int height, boolean roomOffered) {
        Listener l = listener;
        if (l != null) l.onEyes(eyes, width, height, roomOffered);
    }

    private static void onHome() {
        Listener l = listener;
        if (l != null) l.onHome();
    }

    private static void onCrown(float notches) {
        Listener l = listener;
        if (l != null) l.onCrown(notches);
    }

    private static boolean onHomeKey(boolean down) {
        Listener l = listener;
        return l != null && l.onHomeKey(down);
    }

    private static void onGazeChecked(String result, float offset, float places, float noise) {
        Listener l = listener;
        if (l != null) l.onGazeChecked(result, offset, places, noise);
    }

    private static void onDisplay(boolean shown) {
        VisionHandoff.spaceFrame(shown);
    }

    private static void onPicture(boolean shows) {
        Listener l = listener;
        if (l != null) l.onPicture(shows);
    }

    private static void onHung(boolean oldPictures) {
        Listener l = listener;
        if (l != null) l.onHung(oldPictures);
    }

    private static void onExit(boolean failed) {
        Listener l = listener;
        if (l != null) l.onExit(failed);
    }

    /** Shows nine points one after another, twice, and measures how far the gaze is from each (xr_gaze_check.h). */
    static void checkGaze() {
        if (LOADED) nativeCheckGaze();
    }

    /** A look at the point (u, v) before the wearer and a pinch, through the path of the gaze and the hands (tests). */
    static void testTap(float u, float v) {
        if (LOADED) nativeTestTap(u, v);
    }

    private static native boolean nativeStart(Activity activity, boolean eyePermission, java.nio.ByteBuffer buttons,
            java.nio.ByteBuffer words, boolean room);

    private static native void nativeEyes(float[] eyes);

    private static native void nativeMarkerAble(boolean able);
    private static native void nativeMarkerTest(int seconds);
    private static native void nativeFront(int front);
    private static native void nativeOfferTracking(boolean on);
    private static native void nativeWantTracking(int kinds);

    private static native void nativeReady(boolean ready);

    private static native void nativeStartMinutes(int minutes);

    private static native void nativeStartsAgain();

    private static native void nativeTestTap(float u, float v);

    private static native void nativeCheckGaze();

    private static native void nativeStop();

    private XrHost() {}
}
