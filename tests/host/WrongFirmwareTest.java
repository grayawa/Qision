// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;

/** A picked file that is not the firmware is told in the user's words: the app knows fwprep's. From the repository's top. */
public final class WrongFirmwareTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) throws Exception {
        String go = new String(Files.readAllBytes(Paths.get("tools/fwprep/localipsw.go")), StandardCharsets.UTF_8);
        check(go.contains("errWrongIPSW = errors.New(\"" + FirmwareInstall.WRONG_FILE + "\")"), "fwprep says it in these words");
        check(FirmwareInstall.wrongFile("not this device's IPSW: size 12, expected 34"), "another file");
        check(!FirmwareInstall.wrongFile("no space left on device") && !FirmwareInstall.wrongFile(null), "another fault");
        check(go.contains("errLostIPSW = errors.New(\"" + FirmwareInstall.LOST_FILE + "\")"), "fwprep says this, too");
        check(FirmwareInstall.lostFile(true, true, "system volume: read: the IPSW cannot be read any more: input/output error"), "a drive that was pulled");
        check(FirmwareInstall.lostFile(true, false, null), "a file that cannot be opened, or not in place");
        check(!FirmwareInstall.lostFile(false, false, null) && !FirmwareInstall.lostFile(true, true, "no space left on device"), "another fault");
        System.out.println("WrongFirmwareTest: ok");
    }
}
