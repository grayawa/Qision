// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.app.ActivityManager;
import android.content.Context;

/**
 * Pision: why visionOS did not start, in the wearer's words, as far as the app can tell (VisionFailedActivity shows it).
 * The cause that they can do something about comes first. The logs have the rest.
 */
final class VisionFailure {
    enum Reason { NO_PICTURE, PROCESS_LIMIT, NO_ROOM, LITTLE_MEMORY, UNPREPARED, GPU, ENDED, NOT_STARTED }

    /** With less than this free nothing in visionOS can write its files. */
    static final long ROOM = 500_000_000L;

    /** deaf: nothing was started, for no picture could have come. limited: Android's limit of child processes is on, or has just ended them. unprepared: a step before the start failed. ended: ikernel ran, and is gone. */
    static Reason reason(boolean deaf, boolean limited, long free, boolean lowMemory, boolean unprepared, boolean noGpu, boolean ended) {
        if (deaf) return Reason.NO_PICTURE;
        if (limited) return Reason.PROCESS_LIMIT;
        if (free < ROOM) return Reason.NO_ROOM;
        if (unprepared) return Reason.UNPREPARED;  // the GPU's part was not asked then
        if (noGpu) return Reason.GPU;  // before the memory: gpu-host has said so itself
        if (lowMemory) return Reason.LITTLE_MEMORY;
        return ended ? Reason.ENDED : Reason.NOT_STARTED;
    }

    /** Not on the main thread, and before anything ends or starts the kernel again. */
    static String of(Context c) {
        boolean ended = Kernel.ended();
        boolean limited = Setup.phantom(c) == Setup.Phantom.ON || ended && Kernel.awaitPhantomKill(Kernel.generation(), 1000);
        long free = Setup.freeStorage(c);
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        c.getSystemService(ActivityManager.class).getMemoryInfo(memory);
        switch (reason(DisplayLink.cannotListen(), limited, free, memory.lowMemory, Kernel.unprepared(), Kernel.gpuRequired(), ended)) {
            case NO_PICTURE: return c.getString(R.string.failed_no_picture);
            case PROCESS_LIMIT: return c.getString(R.string.failed_process_limit);
            case NO_ROOM: return c.getString(R.string.failed_no_room, Setup.bytes(free));
            case LITTLE_MEMORY: return c.getString(R.string.failed_memory);
            case UNPREPARED: return c.getString(R.string.failed_unprepared);
            case GPU: return c.getString(R.string.failed_gpu);
            case ENDED: return c.getString(R.string.failed_ended);
            default: return c.getString(R.string.failed_not_started);
        }
    }

    private VisionFailure() {}
}
