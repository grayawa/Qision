// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.graphics.Typeface;
import android.os.Bundle;
import android.widget.LinearLayout;
import android.widget.TextView;

/** Pision: the plain page in place of a visionOS that did not start: why, once more, and the way to the logs. */
public final class VisionFailedActivity extends Activity {
    private static final String WHY = "why";

    static void show(Context c, CharSequence why) {
        c.startActivity(new Intent(c, VisionFailedActivity.class).putExtra(WHY, why.toString())
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TOP));
    }

    @Override
    protected void attachBaseContext(Context base) {
        super.attachBaseContext(AppLanguage.wrap(base));
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        recreate();
    }

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        Ui ui = new Ui(this);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(ui.dp(24), ui.dp(24), ui.dp(24), ui.dp(16));
        TextView title = ui.label(root, getString(R.string.failed_title), 28, ui.textPrimary);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        ui.text(root, getIntent().getStringExtra(WHY), 17, ui.textPrimary, ui.dp(16));
        ui.text(root, getString(R.string.failed_logs), 15, ui.textSecondary, ui.dp(16));
        ui.primary(ui.button(root, getString(R.string.failed_again), v -> {
            startActivity(new Intent(this, XrActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            finishAndRemoveTask();
        }));
        ui.button(root, getString(R.string.failed_open_logs), v -> startActivity(SettingsActivity.logs(this)));
        ui.button(root, getString(R.string.settings_title), v -> startActivity(SettingsActivity.wearers(this)));
        setContentView(VisionAppsActivity.inWindow(ui, root));
    }
}
