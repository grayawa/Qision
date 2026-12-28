// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.util.HashMap;
import java.util.Map;

/**
 * Pision: the installer's reasons (guest/vision/installer and the upstream headers it uses) in the wearer's words. It
 * writes them as English sentences into its results; one that is not known here is shown as it is.
 */
final class VisionReasons {
    private static final Map<String, Integer> WORDS = new HashMap<>();

    private static void put(int words, String... sentences) {
        for (String s : sentences) WORDS.put(s, words);
    }

    static {
        put(R.string.apps_why_not_one, "The IPA file does not have one app in it.");
        put(R.string.apps_why_damaged, "The IPA file is damaged or is not an IPA file.");
        put(R.string.apps_why_info, "Its Info.plist cannot be read (it is not a property list).",
                "Its Info.plist has no bundle identifier or executable.");
        put(R.string.apps_why_apple, "It has the name of one of Apple's own apps, and would damage that app's data.");
        put(R.string.apps_why_program, "Its executable is missing.");
        put(R.string.apps_why_arm64, "It has no 64-bit ARM code.");
        put(R.string.apps_why_encrypted, "It is encrypted by the App Store. Only decrypted IPA files can be installed.");
        put(R.string.apps_why_system, "It is made for another system, not for visionOS, iPhone or iPad.");
        put(R.string.apps_why_older, "A newer version is installed. To install this version, remove the newer app first. This deletes its data.");
        put(R.string.apps_why_newer, "It needs a newer system than this one.");
        put(R.string.apps_why_outside, "It has files or links that lead outside the app.");
        put(R.string.apps_why_extension, "It has an extension that does not belong to it.");
        put(R.string.apps_why_group, "It wants to share data with Apple's own apps.");
        put(R.string.apps_why_room, "There is not enough free space.");
        put(R.string.apps_why_setup, "The list of visionOS's own apps is missing. Set up visionOS again.");
        put(R.string.apps_why_not_ready, "visionOS was not ready to install apps. Try again.");
        put(R.string.apps_why_sign, "A part of the app could not be signed.");
        put(R.string.apps_why_gave_up, "The installer failed on it more than once.");
        put(R.string.apps_why_own, "It belongs to visionOS and is not removed here.");
        put(R.string.apps_why_not_there, "It is not installed.");
        put(R.string.apps_why_left_over, "Some of it could not be removed. Try again.");
        put(R.string.apps_why_register, "LaunchServices did not register the app.");
        put(R.string.apps_why_interrupted, "Installation was interrupted.",
                "Installation was interrupted. The previous app was restored.",
                "Installation was interrupted. Putting things back is tried again at the next start.");
        put(R.string.apps_why_place, "visionOS gave the app no place.", "Cannot inspect the bundle container.",
                "Unexpected contents in the bundle container.", "Cannot save the installation journal.",
                "Cannot preserve the previous app.", "Cannot move the new app into its container.",
                "Cannot record installation completion.", "Cannot read the installation journal.",
                "Cannot recover the previous app without a journal.");
    }

    /** The string's id, or 0. */
    static int words(String sentence) {
        Integer id = WORDS.get(sentence);
        return id == null ? 0 : id;
    }

    private VisionReasons() { }
}
