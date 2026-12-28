# SPDX-License-Identifier: GPL-3.0-or-later

# Pision's tests that take the app's own classes: scripts/build-apk.sh reads this file in (". scripts/…")
# once it has compiled them, and before it packs anything. It is no program of its own: $O is the build's
# directory, with the classes in $O/classes, and $JAVAC_CP the class path they were compiled with. A test
# that fails ends the build, as build-apk.sh runs under "set -e".
#
# A new test of this kind is a line here, and nothing in build-apk.sh, which is iDroid's.

# gpu-host's buffers have the size visionOS draws (VisionStartTest). It takes the app's own classes, so it
# runs here, where they are; the others likewise.
mkdir -p "$O/test-classes"
python3 tests/host/release_parts_test.py
python3 tests/host/package_res_test.py
javac -Xlint:-options -nowarn -cp "$O/classes:$JAVAC_CP" -d "$O/test-classes" tests/host/VisionStartTest.java tests/host/PipelinesAheadTest.java tests/host/VisionEndedTest.java tests/host/VisionRestoreTest.java tests/host/VisionHangTest.java tests/host/AudioQuietStartTest.java tests/host/VisionAppsTest.java tests/host/HeadsetCheckTest.java tests/host/VisionFailureTest.java tests/host/VisionPrepTest.java tests/host/SlowStartTest.java tests/host/VisionGuideTest.java tests/host/LogShareTest.java tests/host/WrongFirmwareTest.java tests/host/VisionAllowTest.java tests/host/ServiceHoldTest.java tests/host/XrHostTest.java tests/android/StartLogsTest.java tests/android/BootStatsTest.java
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.VisionStartTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.PipelinesAheadTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.VisionEndedTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.VisionRestoreTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.VisionHangTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.AudioQuietStartTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.VisionAppsTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.HeadsetCheckTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.VisionFailureTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.VisionPrepTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.SlowStartTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.VisionGuideTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.StartLogsTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.BootStatsTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.LogShareTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.WrongFirmwareTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.VisionAllowTest
java -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.ServiceHoldTest
# An update over an earlier version's store, with a small Android of its own before the SDK's.
mkdir -p "$O/update-classes"
javac -Xlint:-options -nowarn -cp "$O/classes:$JAVAC_CP" -d "$O/update-classes" $(find tests/host/android -name '*.java') tests/host/UpdateTest.java
java -cp "$O/update-classes:$O/classes:$JAVAC_CP" dev.pision.app.UpdateTest
# This one wants a library in place of the headset's: this computer's compiler makes it.
if command -v cc >/dev/null; then
  case "$(uname)" in Darwin) SO=dylib ;; *) SO=so ;; esac
  mkdir -p "$O/test-lib"
  cc -shared -fPIC -o "$O/test-lib/libpisionxr.$SO" tests/host/xrhoststub.c
  cp "$O/test-lib/libpisionxr.$SO" "$O/test-lib/libidroidpanel.$SO"
  cp "$O/test-lib/libpisionxr.$SO" "$O/test-lib/libopenxr_loader.$SO"
  java -Djava.library.path="$O/test-lib" -cp "$O/test-classes:$O/classes:$JAVAC_CP" dev.pision.app.XrHostTest
fi
