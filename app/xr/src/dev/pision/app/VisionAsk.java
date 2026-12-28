// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.util.ArrayList;
import java.util.List;

/**
 * Pision: what the question before adding an app that another app handed over calls it (VisionAppsActivity). The name
 * is the file's, as the sender gives it: on one line, not long, and with nothing in it that would show it otherwise.
 */
final class VisionAsk {
    static final int MOST = 3, LONGEST = 60;

    private VisionAsk() {}

    static String name(String name) {
        StringBuilder s = new StringBuilder();
        int length = 0;
        if (name != null) for (int i = 0; i < name.length(); ) {
            int c = name.codePointAt(i);
            i += Character.charCount(c);
            switch (Character.getType(c)) {
                case Character.CONTROL: case Character.LINE_SEPARATOR: case Character.PARAGRAPH_SEPARATOR: c = ' '; break;
                case Character.FORMAT: case Character.SURROGATE: continue;  // the turn of the writing's direction among them
                default: break;
            }
            if (++length > LONGEST) {
                s.append('…');
                break;
            }
            s.appendCodePoint(c);
        }
        String shown = s.toString().trim();
        return shown.isEmpty() ? "?" : shown;
    }

    /** The first few of several, a line each. */
    static List<String> names(List<String> names) {
        List<String> shown = new ArrayList<>();
        for (int i = 0; i < names.size() && i < MOST; ++i) shown.add(name(names.get(i)));
        return shown;
    }
}
