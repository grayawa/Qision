// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

/**
 * The Android application id the package is installed under, which can differ from this Java
 * package. scripts/build-apk.sh writes its own copy of this class from IDROID_APP_ID and
 * compiles that one instead; this copy is the default, for builds and tests that compile the
 * sources directly. The provider authorities are named after it, so that two packages built
 * with different ids can be installed side by side.
 */
final class AppId {
    static final String ID = "dev.idroid.panel";
    /** Pision: a package for others, without what is a developer's (PISION_RELEASE). */
    static final boolean RELEASE = false;

    private AppId() {}
}
