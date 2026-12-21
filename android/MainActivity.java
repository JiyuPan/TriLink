package io.trilink.usb;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Bundle;
import android.os.SystemClock;
import android.util.Base64;
import android.view.Gravity;
import android.view.View;
import android.widget.*;
import org.json.JSONObject;
import java.util.ArrayList;

public class MainActivity extends Activity {
    private TextView state, detail;
    private Button stop;
    private CheckBox keepScreen;
    private BridgeService.Screen displayedScreen;
    private final Runnable releaseScreen = () -> state.setKeepScreenOn(false);
    private JSONObject request;
    private boolean asking, asked, resumed;
    private final Runnable redraw = () -> render();

    private int dp(int n) { return Math.round(n * getResources().getDisplayMetrics().density); }
    private TextView label(LinearLayout parent, String text, int size, int color, int top) {
        TextView v = new TextView(this);
        v.setText(text);
        v.setTextSize(size);
        v.setTextColor(color);
        v.setPadding(0, dp(top), 0, 0);
        v.setLineSpacing(dp(4), 1);
        parent.addView(v);
        return v;
    }
    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        ScrollView root = new ScrollView(this);
        root.setBackgroundColor(0xff0b171e);
        root.setFillViewport(true);
        root.setFitsSystemWindows(true);
        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setGravity(Gravity.CENTER_VERTICAL);
        panel.setPadding(dp(30),dp(40),dp(30),dp(40));
        root.addView(panel);
        label(panel,"TriLink    /    USB",18,0xff65e4c7,0).setTypeface(Typeface.DEFAULT_BOLD);
        state = label(panel,"",29,0xfff0f7f9,28);
        state.setTypeface(Typeface.DEFAULT_BOLD);
        state.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        detail = label(panel,"",16,0xffb0c6cf,12);
        keepScreen = new CheckBox(this);
        keepScreen.setText("本次连接保持亮屏");
        keepScreen.setTextSize(16);
        keepScreen.setTextColor(0xffe0f0f3);
        keepScreen.setButtonTintList(android.content.res.ColorStateList.valueOf(0xff65e4c7));
        keepScreen.setVisibility(View.GONE);
        keepScreen.setSaveEnabled(false);
        keepScreen.setOnClickListener(v -> {
            if (displayedScreen != null && displayedScreen == BridgeService.screen())
                displayedScreen.keep = keepScreen.isChecked();
            updateScreen();
        });
        LinearLayout.LayoutParams keepParams = new LinearLayout.LayoutParams(-1,-2);
        keepParams.topMargin = dp(16);
        panel.addView(keepScreen,keepParams);
        stop = new Button(this);
        stop.setText("断开连接");
        stop.setTextSize(16);
        stop.setTextColor(0xffffc2bf);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xff422830);
        bg.setCornerRadius(dp(12));
        stop.setBackground(bg);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1,dp(52));
        lp.topMargin = dp(32);
        panel.addView(stop,lp);
        stop.setOnClickListener(v -> {
            request = null;
            BridgeService.stopCurrent();
            render();
        });
        label(panel,"音量和画质由电脑控制。传输仅通过本机 USB 转发，断开后停止采集。",13,0xff8ea6b0,24);
        setContentView(root);
        if (saved == null) accept(getIntent());
    }
    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        accept(intent);
        begin();
    }
    private void accept(Intent intent) {
        if (!(this instanceof ConnectActivity) || BridgeService.active() || asking
                || (intent.getFlags() & Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY) != 0) return;
        try {
            String cfg = intent.getStringExtra("config");
            intent.removeExtra("config");
            if (cfg == null || cfg.length() > 2048) return;
            JSONObject data = new JSONObject(new String(Base64.decode(cfg,Base64.URL_SAFE),"UTF-8"));
            if (data.getInt("port") < 1024 || data.getInt("port") > 65535
                    || !data.getString("token").matches("[A-Za-z0-9_-]{32,64}")) return;
            request = data;
            asked = false;
        } catch (Exception ignored) { request = null; }
    }
    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        BridgeService.listener = redraw;
        begin();
        render();
    }
    @Override protected void onPause() {
        resumed = false;
        updateScreen();
        if (BridgeService.listener == redraw) BridgeService.listener = null;
        super.onPause();
    }
    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (resumed) {
            if (focused) BridgeService.listener = redraw;
            updateScreen();
        }
    }
    private void updateScreen() {
        state.removeCallbacks(releaseScreen);
        displayedScreen = resumed ? BridgeService.screen() : null;
        boolean connected = displayedScreen != null && displayedScreen.pairingUntil == 0;
        keepScreen.setVisibility(connected ? View.VISIBLE : View.GONE);
        keepScreen.setChecked(connected && displayedScreen.keep);
        long remaining = displayedScreen == null ? 0 : displayedScreen.pairingUntil - SystemClock.elapsedRealtime();
        boolean foreground = resumed && hasWindowFocus() && !asking;
        state.setKeepScreenOn(foreground && (remaining > 0 || keepScreen.isChecked()));
        if (foreground && remaining > 0) state.postDelayed(releaseScreen, remaining);
    }
    private boolean needs(String name) {
        return checkSelfPermission(name) != PackageManager.PERMISSION_GRANTED;
    }
    private void begin() {
        if (!resumed || asking || request == null || BridgeService.active()) return;
        JSONObject data = request;
        boolean probe = data.optBoolean("probe");
        if (!probe && !asked) {
            ArrayList<String> needed = new ArrayList<>();
            if (data.optBoolean("camera") && needs(Manifest.permission.CAMERA)) needed.add(Manifest.permission.CAMERA);
            if (data.optBoolean("mic") && needs(Manifest.permission.RECORD_AUDIO)) needed.add(Manifest.permission.RECORD_AUDIO);
            if (Build.VERSION.SDK_INT >= 33 && needs(Manifest.permission.POST_NOTIFICATIONS))
                needed.add(Manifest.permission.POST_NOTIFICATIONS);
            if (!needed.isEmpty()) {
                asking = true;
                render();
                requestPermissions(needed.toArray(new String[0]),1);
                return;
            }
        }
        request = null;
        try {
            boolean denied = false;
            if (probe || needs(Manifest.permission.CAMERA)) {
                denied |= data.optBoolean("camera");
                data.put("camera", false);
            }
            if (probe || needs(Manifest.permission.RECORD_AUDIO)) {
                denied |= data.optBoolean("mic");
                data.put("mic", false);
            }
            if (probe) data.put("speaker", false);
            if (!probe && !(data.optBoolean("camera") || data.optBoolean("mic") || data.optBoolean("speaker"))) {
                BridgeService.show("没有可用通道","请在系统设置中允许所选权限，或在电脑仅选择播放声音。");
                return;
            }
            data.put("denied",denied);
            BridgeService.show("正在连接","请在电脑控制台确认连接。");
            Intent service = new Intent(this, BridgeService.class).putExtra("data",data.toString());
            if (probe) startService(service);
            else startForegroundService(service);
        } catch (Exception e) { BridgeService.show("无法启动","请解锁手机并从电脑重新连接。"); }
    }
    @Override public void onRequestPermissionsResult(int code, String[] names, int[] grants) {
        super.onRequestPermissionsResult(code,names,grants);
        if (code==2) {
            asking=false;
            BridgeService.granted();
            return;
        }
        if (code == 1) {
            asked = true;
            asking = false;
            begin();
        }
    }
    private void render() {
        if(resumed && !asking && BridgeService.active()){
            String[] needed=BridgeService.needed();
            if(needed!=null && needed.length>0) {
                asking=true;
                requestPermissions(needed,2);
            }
        }
        state.setText(asking ? "等待系统授权" : BridgeService.title);
        detail.setText(asking ? "仅为电脑所选通道申请权限。允许后由电脑确认连接。" : BridgeService.detail);
        stop.setVisibility(BridgeService.active() ? View.VISIBLE : View.GONE);
        updateScreen();
    }
}
