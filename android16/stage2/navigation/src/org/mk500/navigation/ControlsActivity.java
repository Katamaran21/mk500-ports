package org.mk500.navigation;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.view.Window;
import android.view.WindowManager;
import android.view.KeyEvent;
import android.view.View;
import android.util.Log;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;

public final class ControlsActivity extends Activity {
    public void onCreate(Bundle state) {
        super.onCreate(state);
        startService(new Intent(this, ControlsService.class));
        if (getIntent().getBooleanExtra("overlay_only", false)) { finish(); return; }
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_HIDDEN);
        LinearLayout content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        final TextView help = new TextView(this);
        help.setText("Touch the box to type.\nM opens Back / Home / Menu.");
        help.setTextSize(14);
        content.addView(help, new LinearLayout.LayoutParams(-1, 48));
        EditText input = new EditText(this);
        input.setSingleLine(true);
        input.setHint("Touch here for the keyboard");
        input.setId(1);
        input.setOnKeyListener(new View.OnKeyListener() {
            public boolean onKey(View view, int code, KeyEvent event) {
                if (code == KeyEvent.KEYCODE_ENTER) {
                    Log.i("MK500Controls", event.getAction() == KeyEvent.ACTION_DOWN ? "Enter DOWN" : "Enter UP");
                    if (event.getAction() == KeyEvent.ACTION_DOWN)
                        help.setText("Enter received.\nM opens Back / Home / Menu.");
                }
                return false; // Keep normal Android Enter/editor behavior.
            }
        });
        content.addView(input, new LinearLayout.LayoutParams(-1, 48));
        setContentView(content);
    }
}
