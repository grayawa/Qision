// SPDX-License-Identifier: GPL-3.0-or-later

package android.content.pm;

/** For UpdateTest (android.content.Context, beside this). */
public class PackageManager {
    public static class NameNotFoundException extends Exception {}

    private final PackageInfo info;

    public PackageManager(PackageInfo info) {
        this.info = info;
    }

    public PackageInfo getPackageInfo(String name, int flags) throws NameNotFoundException {
        return info;
    }
}
