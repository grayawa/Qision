// SPDX-License-Identifier: GPL-3.0-or-later

package android.content;

import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;

import java.io.File;
import java.lang.reflect.Proxy;
import java.util.HashMap;
import java.util.Map;

/**
 * For UpdateTest on a computer, in place of Android's: a version of an app over a directory. What a later version is
 * given with the same directory and the same preferences is what Android gives it after an update.
 */
public class Context {
    public static final int MODE_PRIVATE = 0;
    private final File files;
    private final Map<String, Map<String, Object>> stored;
    private final PackageInfo us = new PackageInfo();

    public Context(File files, Map<String, Map<String, Object>> stored, int code, String name, long installed) {
        this.files = files;
        this.stored = stored;
        us.versionCode = code;
        us.versionName = name;
        us.lastUpdateTime = installed;
    }

    public File getFilesDir() {
        return files;
    }

    public Context getApplicationContext() {
        return this;
    }

    public String getPackageName() {
        return "test.pision";
    }

    public ApplicationInfo getApplicationInfo() {
        return new ApplicationInfo();
    }

    public PackageManager getPackageManager() {
        return new PackageManager(us);
    }

    public SharedPreferences getSharedPreferences(String name, int mode) {
        Map<String, Object> values = stored.computeIfAbsent(name, n -> new HashMap<>());
        SharedPreferences.Editor[] editor = {null};
        editor[0] = (SharedPreferences.Editor) Proxy.newProxyInstance(Context.class.getClassLoader(),
                new Class<?>[] {SharedPreferences.Editor.class}, (p, method, a) -> {
                    if (method.getName().startsWith("put")) values.put((String) a[0], a[1]);
                    else if (method.getName().equals("remove")) values.remove(a[0]);
                    else return method.getName().equals("commit") ? true : null;
                    return editor[0];
                });
        return (SharedPreferences) Proxy.newProxyInstance(Context.class.getClassLoader(),
                new Class<?>[] {SharedPreferences.class}, (p, method, a) -> {
                    switch (method.getName()) {
                        case "edit": return editor[0];
                        case "contains": return values.containsKey(a[0]);
                        case "getAll": return values;
                        default: return values.getOrDefault(a[0], a[1]);
                    }
                });
    }
}
