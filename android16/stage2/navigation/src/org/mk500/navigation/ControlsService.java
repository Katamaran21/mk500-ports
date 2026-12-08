package org.mk500.navigation;

import java.io.FileOutputStream;
import java.io.IOException;
import android.app.Service;
import android.app.KeyguardManager;
import android.content.Intent;
import android.graphics.PixelFormat;
import android.os.IBinder;
import android.os.PowerManager;
import android.provider.Settings;
import android.util.Log;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewTreeObserver;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.Toast;

/** Small movable controls for a touch-only device; input is emitted by stage0. */
public final class ControlsService extends Service {
    private WindowManager windows;
    private Button bubble;
    private FrameLayout bubbleRoot;
    private LinearLayout panel;
    private WindowManager.LayoutParams bubbleLayout;
    private int panelGeneration;
    private KeyguardManager keyguard;
    private KeyguardManager.KeyguardLock keyguardLock;
    private PowerManager.WakeLock screenLock;

    public void onCreate() {
        super.onCreate();
        setForeground(true); // Android 1.6 service API.
        boolean windowAnimation = Settings.System.putFloat(getContentResolver(),
            Settings.System.WINDOW_ANIMATION_SCALE, 0.0f);
        boolean transitionAnimation = Settings.System.putFloat(getContentResolver(),
            Settings.System.TRANSITION_ANIMATION_SCALE, 0.0f);
        Log.i("MK500Controls", "Animations_disabled=" + (windowAnimation && transitionAnimation));
        // The MK500 is externally powered and has touch plus one Enter key.
        // Donut's lock screen consumes their events before the overlay sees
        // them. Keep this RAM/SD session interactive while controls run.
        PowerManager power = (PowerManager) getSystemService(POWER_SERVICE);
        screenLock = power.newWakeLock(PowerManager.SCREEN_BRIGHT_WAKE_LOCK
            | PowerManager.ACQUIRE_CAUSES_WAKEUP, "MK500 controls screen");
        screenLock.setReferenceCounted(false);
        screenLock.acquire();
        keyguard = (KeyguardManager) getSystemService(KEYGUARD_SERVICE);
        Log.i("MK500Controls", "Keyguard_restricted_before=" + keyguard.inKeyguardRestrictedInputMode());
        keyguardLock = keyguard.newKeyguardLock("MK500 controls");
        keyguardLock.disableKeyguard();
        Log.i("MK500Controls", "Keyguard disable requested; screen wake lock acquired");
        windows = (WindowManager) getSystemService(WINDOW_SERVICE);
        bubble = new Button(this);
        bubble.setText("M");
        bubble.setTextSize(14);
        bubble.setPadding(0, 0, 0, 0);
        // Donut ViewRoot assumes that the top-level window view is a ViewGroup.
        bubbleRoot = new FrameLayout(this);
        bubbleRoot.addView(bubble, new FrameLayout.LayoutParams(-1, -1));
        bubbleLayout = layout(40, 36);
        bubbleLayout.x = 2;
        bubbleLayout.y = 0;
        bubble.setOnClickListener(new View.OnClickListener() {
            public void onClick(View view) { togglePanel(); }
        });
        bubble.setOnTouchListener(new View.OnTouchListener() {
            private float firstX, firstY;
            private int startX, startY;
            private boolean moved;
            private long pressedAt;
            public boolean onTouch(View view, MotionEvent event) {
                if (event.getAction() == MotionEvent.ACTION_DOWN) {
                    firstX = event.getRawX(); firstY = event.getRawY();
                    startX = bubbleLayout.x; startY = bubbleLayout.y; moved = false;
                    pressedAt = event.getEventTime();
                    Log.i("MK500Controls", "M DOWN x=" + firstX + " y=" + firstY);
                    return true;
                }
                if (event.getAction() == MotionEvent.ACTION_MOVE) {
                    long held = event.getEventTime() - pressedAt;
                    // The real WM9713 can move >8px while contact first settles.
                    if (!moved && held < 120) {
                        firstX = event.getRawX(); firstY = event.getRawY();
                        return true;
                    }
                    // Drag is deliberate: hold M, then move it. Ordinary taps
                    // remain clicks despite the initial ADC coordinate jump.
                    if (!moved && held < 600) return true;
                    float dx = event.getRawX() - firstX, dy = event.getRawY() - firstY;
                    if (!moved && (Math.abs(dx) > 16 || Math.abs(dy) > 16)) {
                        moved = true;
                        Log.i("MK500Controls", "M drag started after hold");
                    }
                    if (moved) {
                        hidePanel();
                        bubbleLayout.x = Math.max(0, Math.min(windows.getDefaultDisplay().getWidth() - 40, startX - (int) dx));
                        bubbleLayout.y = Math.max(0, Math.min(windows.getDefaultDisplay().getHeight() - 36, startY + (int) dy));
                        windows.updateViewLayout(bubbleRoot, bubbleLayout);
                    }
                    return true;
                }
                if (event.getAction() == MotionEvent.ACTION_UP) {
                    Log.i("MK500Controls", "M UP held=" + (event.getEventTime() - pressedAt) + " moved=" + moved);
                    if (!moved) { Log.i("MK500Controls", "M tap"); bubble.performClick(); }
                    return true;
                }
                if (event.getAction() == MotionEvent.ACTION_CANCEL) {
                    Log.i("MK500Controls", "M touch cancelled"); moved = false; return true;
                }
                return true;
            }
        });
        reportAfterDraw(bubbleRoot, "Touch-only navigation overlay ready");
        windows.addView(bubbleRoot, bubbleLayout);
    }

    private void reportAfterDraw(final View root, final String message) {
        root.getViewTreeObserver().addOnGlobalLayoutListener(new ViewTreeObserver.OnGlobalLayoutListener() {
            public void onGlobalLayout() {
                if (root.getWidth() == 0 || root.getHeight() == 0) return;
                root.getViewTreeObserver().removeGlobalOnLayoutListener(this);
                // This runs after performTraversals has drawn the window and
                // notified WindowManager, so its touch region is available.
                root.post(new Runnable() {
                    public void run() {
                        if (root.getWindowToken() == null) return;
                        int[] position = new int[2]; root.getLocationOnScreen(position);
                        Log.i("MK500Controls", message + " x=" + position[0] + " y=" + position[1]
                            + " width=" + root.getWidth() + " height=" + root.getHeight());
                        Log.i("MK500Controls", "Keyguard_restricted_after=" + keyguard.inKeyguardRestrictedInputMode());
                    }
                });
            }
        });
    }

    private WindowManager.LayoutParams layout(int width, int height) {
        WindowManager.LayoutParams result = new WindowManager.LayoutParams(width, height,
            WindowManager.LayoutParams.TYPE_SYSTEM_ERROR,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE | WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN,
            PixelFormat.TRANSLUCENT);
        result.gravity = Gravity.TOP | Gravity.RIGHT;
        result.setTitle("MK500 touch controls");
        return result;
    }

    private void togglePanel() {
        if (panel != null) { hidePanel(); return; }
        panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.HORIZONTAL);
        addControl("Back", 'B'); addControl("Home", 'H'); addControl("Menu", 'M');
        addControl("Type", 'T'); addControl("Logs", 'L'); addControl("CE5", 'Q');
        WindowManager.LayoutParams position = layout(windows.getDefaultDisplay().getWidth() - 4, 42);
        position.x = 2;
        position.y = Math.min(windows.getDefaultDisplay().getHeight() - 42, bubbleLayout.y + 36);
        reportAfterDraw(panel, "M panel shown " + (++panelGeneration));
        windows.addView(panel, position);
    }

    private void addControl(String title, final char command) {
        Button button = new Button(this);
        button.setText(title); button.setTextSize(12); button.setPadding(0, 0, 0, 0);
        panel.addView(button, new LinearLayout.LayoutParams(0, 42, 1));
        if (command == 'Q') {
            button.setOnClickListener(new View.OnClickListener() {
                public void onClick(View view) { Toast.makeText(ControlsService.this, "Hold CE5 to save SD and return", Toast.LENGTH_SHORT).show(); }
            });
            button.setOnLongClickListener(new View.OnLongClickListener() {
                public boolean onLongClick(View view) { send(command); return true; }
            });
        } else {
            button.setOnClickListener(new View.OnClickListener() {
                public void onClick(View view) { send(command); }
            });
        }
    }

    private void send(final char command) {
        hidePanel();
        if (command == 'T') {
            Intent input = new Intent(this, ControlsActivity.class);
            input.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            startActivity(input);
            Log.i("MK500Controls", "Opened text input from touch controls");
            return;
        }
        new Thread(new Runnable() {
            public void run() {
                try {
                    FileOutputStream output = new FileOutputStream("/data/mk500/nav-command");
                    try { output.write((int) command); } finally { output.close(); }
                    Log.i("MK500Controls", "Sent navigation " + command);
                } catch (IOException error) { Log.e("MK500Controls", "Navigation channel failed", error); }
            }
        }, "MK500 navigation").start();
    }

    private void hidePanel() {
        if (panel != null) { windows.removeView(panel); panel = null; }
    }

    public IBinder onBind(Intent intent) { return null; }

    public void onDestroy() {
        hidePanel();
        if (bubbleRoot != null) windows.removeView(bubbleRoot);
        if (screenLock != null && screenLock.isHeld()) screenLock.release();
        if (keyguardLock != null) keyguardLock.reenableKeyguard();
        setForeground(false);
        super.onDestroy();
    }
}
