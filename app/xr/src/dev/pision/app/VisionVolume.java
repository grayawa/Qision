// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.SystemClock;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/**
 * Pision: who sets how loud visionOS is. Android's media volume does, and it alone.
 *
 * visionOS turns its own sound down by its own volume, 60 * (1 - sqrt(v)) dB, and starts at half
 * (docs/vision/sound.md): 17.6 dB that no key of the headset brings back. So each start of
 * visionOS is told GUEST, once, as soon as its speaker's driver answers, which is before anything
 * plays. After that its volume is the wearer's, who may change it inside visionOS until the next
 * start. The app does not carry the two volumes across for visionOS as for the others (VolumeLink): they would
 * turn the sound down twice. Nor does it set Android's volume for visionOS: on PICO OS that call
 * reaches a volume of the app's own, not the headset's, which the keys change (the same document).
 */
final class VisionVolume {
    private static final String TAG = "PisionVolume";
    /** visionOS's volume. Not 1: its loudness normalizer lifts a full-scale sound 2 dB over full scale. */
    static final float GUEST = 0.9f;
    private static final int MAGIC = 0x4C564449;  // 'IDVL' (kernel/hostlink.h)
    private static final long RETRY_MS = 100, GIVE_UP_MS = 10 * 60_000;

    /** VisionMode.bootArguments's: visionOS is about to start. */
    static void starting(File home) {
        final int boot = Kernel.generation();
        Thread t = new Thread(() -> tell(new File(home, "volume.sock"), boot), "vision-volume");
        t.setDaemon(true);
        t.start();
    }

    /** One record to the driver in the guest, over ikernel's volume link, as soon as that is there. */
    private static void tell(File socket, int boot) {
        long since = SystemClock.elapsedRealtime();
        byte[] record = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).putInt(MAGIC).putFloat(GUEST).array();
        for (int attempt = 0; boot == Kernel.generation(); ++attempt) {
            long after = SystemClock.elapsedRealtime() - since;
            try (LocalSocket s = new LocalSocket()) {
                s.connect(new LocalSocketAddress(socket.getPath(), LocalSocketAddress.Namespace.FILESYSTEM));
                s.getOutputStream().write(record);
                Log.i(TAG, "visionOS's volume " + GUEST + ", sent after " + after + " ms");
                return;
            } catch (IOException e) {
                // Its audio server is not up yet.
            }
            if (after > GIVE_UP_MS) {
                Log.w(TAG, "visionOS's audio server never answered");
                return;
            }
            SystemClock.sleep(BootWait.retryDelayMs(attempt, RETRY_MS));
        }
    }

    private VisionVolume() {}
}
