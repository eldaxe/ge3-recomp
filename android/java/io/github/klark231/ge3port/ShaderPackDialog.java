package io.github.klark231.ge3port;

import android.app.Activity;
import android.app.Dialog;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.Window;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.File;
import java.util.function.Consumer;

// Making the shader pack from the game files (ShaderPackBuilder) with a progress bar, on top of everything: nothing else
// can be pressed while it runs (the dialog takes every touch and key, Back included). One button: "Skip" on the start
// screen (the game starts without it; shaders are then kept as the game uses them, as without a pack) or "Cancel" in the
// settings. done gets what the build said, or null if it was skipped or cancelled.
final class ShaderPackDialog {
    private ShaderPackDialog() {}

    static void show(Activity activity, File data, boolean chinese, boolean atStart, Consumer<String> done) {
        final float density = activity.getResources().getDisplayMetrics().density;
        java.util.function.IntUnaryOperator dp = v -> Math.round(v * density);

        Dialog dialog = new Dialog(activity);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        dialog.setCancelable(false);
        dialog.setCanceledOnTouchOutside(false);
        // Back does nothing while it runs (the button is the way out)
        dialog.setOnKeyListener((d, key, event) -> key == KeyEvent.KEYCODE_BACK);

        LinearLayout box = new LinearLayout(activity);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp.applyAsInt(22), dp.applyAsInt(18), dp.applyAsInt(22), dp.applyAsInt(16));
        GradientDrawable plate = new GradientDrawable();
        plate.setColor(0xF2201010);
        plate.setStroke(dp.applyAsInt(2), SettingsMenu.EDGE);
        plate.setCornerRadius(dp.applyAsInt(6));
        box.setBackground(plate);

        TextView title = new TextView(activity);
        title.setText(chinese ? "正在生成着色器包" : "Making the shader pack");
        title.setTextColor(SettingsMenu.GOLD);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 19);
        title.setTypeface(Typeface.create(Typeface.SERIF, Typeface.BOLD));
        box.addView(title);

        TextView about = new TextView(activity);
        about.setText(chinese
                ? "从游戏文件中读取全部着色器，之后会预先编译，新区域和特效首次出现时不再卡顿。只需一次，约两分钟。"
                : "Reading every shader from the game files, so they're prepared ahead and new areas and effects don't "
                        + "stutter the first time. Only once, about two minutes.");
        about.setTextColor(SettingsMenu.CREAM);
        about.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        about.setPadding(0, dp.applyAsInt(6), 0, dp.applyAsInt(12));
        box.addView(about);

        ProgressBar bar = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(100);
        bar.setProgress(0);
        bar.setProgressTintList(ColorStateList.valueOf(SettingsMenu.GOLD));
        bar.setProgressBackgroundTintList(ColorStateList.valueOf(0xFF4A2A18));
        box.addView(bar, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp.applyAsInt(14)));

        LinearLayout row = new LinearLayout(activity);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp.applyAsInt(6), 0, dp.applyAsInt(10));
        TextView status = new TextView(activity);
        status.setTextColor(0xFFB8A888);
        status.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        status.setText(chinese ? "准备中…" : "Starting…");
        row.addView(status, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        TextView percent = new TextView(activity);
        percent.setTextColor(SettingsMenu.CREAM);
        percent.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        percent.setTypeface(Typeface.DEFAULT_BOLD);
        percent.setText("0%");
        row.addView(percent);
        box.addView(row);

        Button button = new Button(activity);
        button.setAllCaps(false);
        button.setText(atStart ? (chinese ? "跳过并开始游戏" : "Skip and start the game") : (chinese ? "取消" : "Cancel"));
        button.setTextColor(SettingsMenu.CREAM);
        GradientDrawable look = new GradientDrawable();
        look.setColor(0xFF3E2616);
        look.setStroke(dp.applyAsInt(1), SettingsMenu.EDGE);
        look.setCornerRadius(dp.applyAsInt(6));
        button.setBackground(look);
        button.setMinHeight(dp.applyAsInt(48));
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        blp.gravity = Gravity.END;
        box.addView(button, blp);

        dialog.setContentView(box);
        Window w = dialog.getWindow();
        if (w != null) {
            w.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            w.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            int width = Math.min(activity.getResources().getDisplayMetrics().widthPixels - dp.applyAsInt(32), dp.applyAsInt(560));
            w.setLayout(width, WindowManager.LayoutParams.WRAP_CONTENT);
        }

        final boolean[] stop = {false};
        final boolean[] finished = {false};
        button.setOnClickListener(v -> {
            stop[0] = true;
            button.setEnabled(false);
            button.setText(chinese ? "正在停止…" : "Stopping…");
        });
        dialog.show();
        button.requestFocus();

        Thread t = new Thread(() -> {
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_DEFAULT);
            String result;
            try {
                result = ShaderPackBuilder.build(data, new ShaderPackBuilder.Progress() {
                    @Override
                    public void at(String what, int p) {
                        activity.runOnUiThread(() -> {
                            bar.setProgress(p);
                            percent.setText(p + "%");
                            status.setText(what);
                        });
                    }

                    @Override
                    public boolean cancelled() {
                        return stop[0];
                    }
                });
            } catch (ShaderPackBuilder.Cancelled e) {
                result = null;
            } catch (java.io.IOException | RuntimeException | OutOfMemoryError e) {
                result = (chinese ? "无法生成着色器包：" : "Couldn't make the shader pack: ") + e.getMessage();
            }
            final String said = result;
            activity.runOnUiThread(() -> {
                if (finished[0]) return;
                finished[0] = true;
                if (said != null) {
                    bar.setProgress(100);
                    percent.setText("100%");
                }
                try {
                    dialog.dismiss();
                } catch (RuntimeException ignored) {
                    // (the activity went away)
                }
                done.accept(said);
            });
        }, "ShaderPackBuild");
        t.start();
    }
}
