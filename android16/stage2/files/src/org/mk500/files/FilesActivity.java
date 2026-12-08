package org.mk500.files;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.os.StatFs;
import android.view.KeyEvent;
import android.view.View;
import android.webkit.MimeTypeMap;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.util.Arrays;
import java.util.Comparator;
import java.util.Locale;

/** Small, read-only SD browser for API 4. No daemon or hardware keyboard. */
public final class FilesActivity extends Activity {
    private static final int TEXT_LIMIT = 8192;
    private static final int ENTRY_LIMIT = 512;
    private File root;
    private File current;
    private File[] entries = new File[0];
    private TextView pathView;
    private TextView statusView;
    private ListView list;

    public void onCreate(Bundle state) {
        super.onCreate(state);
        root = Environment.getExternalStorageDirectory();
        current = root;
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        LinearLayout bar = new LinearLayout(this);
        Button up = new Button(this);
        up.setText("Вверх");
        up.setOnClickListener(new View.OnClickListener() {
            public void onClick(View view) { goUp(); }
        });
        Button refresh = new Button(this);
        refresh.setText("Обновить");
        refresh.setOnClickListener(new View.OnClickListener() {
            public void onClick(View view) { showDirectory(current); }
        });
        bar.addView(up, new LinearLayout.LayoutParams(0, 42, 1));
        bar.addView(refresh, new LinearLayout.LayoutParams(0, 42, 1));
        layout.addView(bar);
        pathView = new TextView(this);
        pathView.setTextSize(14);
        pathView.setSingleLine(true);
        layout.addView(pathView);
        statusView = new TextView(this);
        statusView.setTextSize(12);
        layout.addView(statusView);
        list = new ListView(this);
        list.setOnItemClickListener(new AdapterView.OnItemClickListener() {
            public void onItemClick(AdapterView<?> parent, View view, int position, long id) {
                if (position < 0 || position >= entries.length) return;
                File item = entries[position];
                if (item.isDirectory()) showDirectory(item);
                else openFile(item);
            }
        });
        layout.addView(list, new LinearLayout.LayoutParams(-1, 0, 1));
        setContentView(layout);
        if (state != null) {
            String saved = state.getString("directory");
            if (saved != null) current = new File(saved);
        }
        showDirectory(current);
    }

    protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        if (current != null) out.putString("directory", current.getPath());
    }

    private boolean insideCard(File item) {
        try {
            String base = root.getCanonicalPath();
            String path = item.getCanonicalPath();
            return path.equals(base) || path.startsWith(base + File.separator);
        } catch (IOException error) { return false; }
    }

    private void showDirectory(File directory) {
        if (!insideCard(directory)) directory = root;
        File[] found = directory.listFiles();
        current = directory;
        pathView.setText("SD" + current.getPath().substring(root.getPath().length()));
        if (found == null) {
            entries = new File[0];
            list.setAdapter(new ArrayAdapter<String>(this,
                android.R.layout.simple_list_item_1, new String[0]));
            statusView.setText("Не удалось прочитать папку SD");
            return;
        }
        Arrays.sort(found, new Comparator<File>() {
            public int compare(File a, File b) {
                if (a.isDirectory() != b.isDirectory()) return a.isDirectory() ? -1 : 1;
                return a.getName().compareToIgnoreCase(b.getName());
            }
        });
        int count = Math.min(found.length, ENTRY_LIMIT);
        entries = new File[count];
        String[] labels = new String[count];
        for (int i = 0; i < count; i++) {
            entries[i] = found[i];
            labels[i] = found[i].isDirectory() ? "[+] " + found[i].getName()
                : found[i].getName() + "  (" + size(found[i].length()) + ")";
        }
        list.setAdapter(new ArrayAdapter<String>(this,
            android.R.layout.simple_list_item_1, labels));
        String status = "Чтение SD";
        try {
            StatFs fs = new StatFs(root.getPath());
            long available = (long) fs.getAvailableBlocks() * fs.getBlockSize();
            status += " · свободно " + size(available);
        } catch (IllegalArgumentException error) { /* The directory result remains usable. */ }
        if (found.length > ENTRY_LIMIT) status += " · первые " + ENTRY_LIMIT;
        if (found.length == 0) status += " · пустая папка";
        statusView.setText(status);
    }

    private static String size(long bytes) {
        if (bytes < 1024) return bytes + " B";
        if (bytes < 1048576) return (bytes / 1024) + " KiB";
        return (bytes / 1048576) + " MiB";
    }

    private void goUp() {
        if (current.equals(root)) return;
        File parent = current.getParentFile();
        if (parent != null && insideCard(parent)) showDirectory(parent);
    }

    public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_BACK && !current.equals(root)) {
            goUp();
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }

    private void openFile(File item) {
        if (!insideCard(item) || !item.canRead()) {
            Toast.makeText(this, "Файл недоступен", Toast.LENGTH_SHORT).show();
            return;
        }
        String name = item.getName().toLowerCase(Locale.US);
        if (name.endsWith(".txt") || name.endsWith(".log") || name.endsWith(".json")
                || name.endsWith(".xml") || name.endsWith(".ini") || name.endsWith(".cfg")) {
            showText(item);
            return;
        }
        String type;
        if (name.endsWith(".apk")) type = "application/vnd.android.package-archive";
        else {
            int dot = name.lastIndexOf('.');
            type = dot < 0 ? null : MimeTypeMap.getSingleton()
                .getMimeTypeFromExtension(name.substring(dot + 1));
            if (type == null) type = "application/octet-stream";
        }
        try {
            Intent intent = new Intent(Intent.ACTION_VIEW);
            intent.setDataAndType(Uri.fromFile(item), type);
            startActivity(intent);
        } catch (ActivityNotFoundException error) {
            Toast.makeText(this, "Нет программы для этого типа файла", Toast.LENGTH_LONG).show();
        } catch (SecurityException error) {
            Toast.makeText(this, "Android не разрешил открыть файл", Toast.LENGTH_LONG).show();
        }
    }

    private void showText(File item) {
        byte[] buffer = new byte[TEXT_LIMIT];
        FileInputStream input = null;
        try {
            input = new FileInputStream(item);
            int total = 0;
            while (total < buffer.length) {
                int count = input.read(buffer, total, buffer.length - total);
                if (count < 0) break;
                if (count == 0) break;
                total += count;
            }
            String text = new String(buffer, 0, total, "UTF-8");
            if (item.length() > total) text += "\n\n[Показаны первые 8 KiB]";
            TextView content = new TextView(this);
            content.setTextSize(12);
            content.setText(text);
            ScrollView scroll = new ScrollView(this);
            scroll.addView(content);
            new AlertDialog.Builder(this).setTitle(item.getName()).setView(scroll)
                .setPositiveButton("Закрыть", null).show();
        } catch (IOException error) {
            Toast.makeText(this, "Ошибка чтения файла", Toast.LENGTH_LONG).show();
        } finally {
            if (input != null) {
                try { input.close(); } catch (IOException error) { /* No writes to flush. */ }
            }
        }
    }
}
