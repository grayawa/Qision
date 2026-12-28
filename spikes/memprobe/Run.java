// SPDX-License-Identifier: GPL-3.0-or-later
package dev.pision.memprobe;

import android.app.Instrumentation;
import android.os.Bundle;

/** Runs the native probe in this package's process and gives its text back to "am instrument -w". */
public final class Run extends Instrumentation {
    private static native String probe(String directory, String what);

    private String what;

    @Override
    public void onCreate(Bundle arguments) {
        super.onCreate(arguments);
        what = arguments == null ? null : arguments.getString("what");
        start();
    }

    @Override
    public void onStart() {
        Bundle result = new Bundle();
        try {
            System.loadLibrary("memprobe");
            String text = probe(getTargetContext().getFilesDir().getAbsolutePath(), what == null ? "all" : what);
            result.putString(REPORT_KEY_STREAMRESULT, text);
        } catch (Throwable t) {
            result.putString(REPORT_KEY_STREAMRESULT, "memprobe: " + t);
        }
        finish(0, result);
    }
}
