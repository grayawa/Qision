// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/**
 * Pision: fwprep's steps before a start of visionOS. Each brings the root up to what this version of the app wants of
 * it, and changes nothing where it is that already. Its exit says whether visionOS may start; what is only less good
 * than it should be is a line that begins with "fwprep:" (docs/vision/starting.md, "When a start fails").
 */
final class VisionPrep {
    /** A step takes a second or two, and the first one after an update longer. Ended halfway it would have to begin again. */
    static final int SECONDS = 120;

    /** Runs it to its end. Null: done. Otherwise what went wrong, for the log. */
    static String run(List<String> command, File log, int seconds) {
        Process p = null;
        try {
            p = new ProcessBuilder(command).redirectErrorStream(true).redirectOutput(log).start();
            if (BootWait.exited(p, seconds))
                return p.exitValue() == 0 ? null : "exit " + p.exitValue() + ": " + String.join(" | ", lines(log));
            end(p);
            return "not done after " + seconds + " s: " + String.join(" | ", lines(log));
        } catch (IOException e) {
            return e.toString();
        } catch (InterruptedException e) {
            if (p != null) p.destroyForcibly();
            Thread.currentThread().interrupt();
            return "interrupted";
        }
    }

    /** Gone before this returns: the next try must not meet it at the same files. */
    private static void end(Process p) throws InterruptedException {
        p.destroyForcibly();
        BootWait.exited(p, 5);
    }

    /** What a step that is done could not do all the same. */
    static List<String> warnings(File log) {
        List<String> said = new ArrayList<>();
        for (String line : lines(log)) if (line.startsWith("fwprep:")) said.add(line);
        return said;
    }

    private static List<String> lines(File log) {
        List<String> lines = new ArrayList<>();
        try {
            for (String line : new String(Files.readAllBytes(log.toPath()), StandardCharsets.UTF_8).split("\n"))
                if (!line.trim().isEmpty()) lines.add(line.trim());
        } catch (IOException e) {
            lines.add("no " + log.getName());
        }
        return lines;
    }

    private VisionPrep() {}
}
