// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Bundle;
import android.provider.Settings;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * Pision: the hands or the eyes were refused as visionOS was opened. This plain page says what will not work, and leads to
 * the headset's settings, for Android does not ask a third time, or on to visionOS as it is. Allowed there meanwhile,
 * it goes on by itself. It stands in XrActivity's place, as VisionFailedActivity does.
 */
public final class VisionAllowActivity extends Activity {
    /** The wearer has seen the page and wants visionOS as it is: the next XrActivity neither asks nor shows it. */
    private static volatile boolean goesOn;

    static void show(Context c) {
        c.startActivity(new Intent(c, VisionAllowActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TOP));
    }

    /** XrActivity's: whether the page has just sent the wearer on. Once. */
    static boolean goesOn() {
        boolean on = goesOn;
        goesOn = false;
        return on;
    }

    /** What the page says for what is missing; nothing: it is not shown. */
    static int[] says(boolean noHands, boolean noEyes) {
        return noHands && noEyes ? new int[] {R.string.allow_hands, R.string.allow_eyes}
                : noHands ? new int[] {R.string.allow_hands} : noEyes ? new int[] {R.string.allow_eyes} : new int[0];
    }

    static int[] says(Context c) {
        java.util.List<String> refused = XrActivity.refused(c);
        Headset headset = Headset.current();
        return says(refused.contains(headset.handPermission()),
                headset.eyeTracking && refused.contains(headset.eyePermission()));
    }

    @Override
    protected void attachBaseContext(Context base) {
        super.attachBaseContext(AppLanguage.wrap(base));
    }

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        goesOn = false;
    }

    /** Also back from the settings. */
    @Override
    protected void onResume() {
        super.onResume();
        int[] says = says(this);
        if (says.length == 0) {
            goOn();
            return;
        }
        Ui ui = new Ui(this);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(ui.dp(24), ui.dp(24), ui.dp(24), ui.dp(16));
        TextView title = ui.label(root, getString(R.string.allow_title), 28, ui.textPrimary);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        for (int line : says) ui.text(root, getString(line), 17, ui.textPrimary, ui.dp(16));
        ui.text(root, getString(R.string.allow_how), 15, ui.textSecondary, ui.dp(16));
        ui.primary(ui.button(root, getString(R.string.allow_settings), v -> settings()));
        ui.button(root, getString(R.string.allow_go_on), v -> goOn());
        setContentView(VisionAppsActivity.inWindow(ui, root));
    }

    private void settings() {
        try {
            startActivity(new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.fromParts("package", getPackageName(), null)));
        } catch (ActivityNotFoundException e) {
            startActivity(new Intent(Settings.ACTION_SETTINGS));
        }
    }

    private void goOn() {
        goesOn = true;
        startActivity(new Intent(this, XrActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        finishAndRemoveTask();
    }
}
