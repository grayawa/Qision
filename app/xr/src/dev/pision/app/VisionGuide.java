// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

/**
 * Pision: where the guide (SetupActivity) goes on. Nothing remembers how far somebody came: at each opening this looks at
 * what is there, so that a guide that was closed, a headset that was restarted and a setting that was changed back all
 * lead to the first step that is still open. The permissions for the eyes and the hands come after it, asked by XrActivity
 * at each opening of visionOS for as long as they are missing.
 */
final class VisionGuide {
    enum Open {
        /** Android's limit of child processes is on. Before all else, also with a visionOS that is installed. */
        LIMIT,
        /** The limit is lifted and nothing is downloaded: the same page, which asks for the battery as well. */
        BATTERY,
        /** visionOS is not installed, or a download or an installation runs. */
        FIRMWARE,
        /** Nothing: visionOS can start. */
        NOTHING
    }

    /** running: a download or an installation. begun: some of it is there, or the wearer has gone on from the first page. */
    static Open first(boolean limit, boolean installed, boolean running, boolean begun, boolean batteryAllowed) {
        if (running) return Open.FIRMWARE;
        if (limit) return Open.LIMIT;
        if (installed) return Open.NOTHING;
        return begun || batteryAllowed ? Open.FIRMWARE : Open.BATTERY;
    }

    private VisionGuide() {}
}
