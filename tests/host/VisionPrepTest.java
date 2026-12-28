// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.io.File;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/** Which end of a step before the start lets visionOS start; a shell stands in for fwprep. */
public final class VisionPrepTest {
    private static List<String> says(String script) {
        return Arrays.asList("/bin/sh", "-c", script);
    }

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) throws Exception {
        File dir = Files.createTempDirectory("vision-prep").toFile(), log = new File(dir, "log");
        // Done, with a step that visionOS can do without left undone: a warning.
        String wrong = VisionPrep.run(says("echo registry: made again; echo 'fwprep: cannot set the frame limit' >&2"), log, 20);
        check(wrong == null, "a step that is done was refused: " + wrong);
        check(VisionPrep.warnings(log).equals(Collections.singletonList("fwprep: cannot set the frame limit")),
                "the warnings: " + VisionPrep.warnings(log));
        // Failed: no start, and the log has why.
        wrong = VisionPrep.run(says("echo 'fwprep: patch at 0x1000: found 0x1, not 0x2' >&2; exit 1"), log, 20);
        check(wrong != null && wrong.contains("exit 1") && wrong.contains("found 0x1, not 0x2"), "a failed step: " + wrong);
        // Not done in its time: no start either, and it is gone, so that the next try has the files to itself.
        File late = new File(dir, "late");
        wrong = VisionPrep.run(says("exec sh -c 'sleep 2; : > \"$0\"' '" + late + "'"), log, 1);
        check(wrong != null && wrong.contains("not done after 1 s"), "a step that hangs: " + wrong);
        Thread.sleep(1500);
        check(!late.exists(), "the step that was given up went on");
        check(VisionPrep.run(Collections.singletonList(new File(dir, "none").getPath()), log, 1) != null, "no fwprep");
        log.delete();
        late.delete();
        dir.delete();
        System.out.println("VisionPrepTest: ok");
    }
}
