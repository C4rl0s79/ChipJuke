package com.chipjuke.app;

import android.Manifest;
import android.app.PendingIntent;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.graphics.Insets;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.util.DisplayMetrics;
import android.view.Display;
import android.view.Surface;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import org.json.JSONArray;
import org.json.JSONObject;
import org.libsdl.app.SDLActivity;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;

public class ChipJukeActivity extends SDLActivity {
    private static final int REQ_STORAGE = 1001;
    private static final String ACTION_INSTALL_RESULT = "com.chipjuke.app.INSTALL_RESULT";
    private static final String RELEASE_API_URL =
        "https://api.github.com/repos/C4rl0s79/ChipJuke/releases/tags/v1.4.0-android";
    private static final String APK_ASSET_NAME = "ChipJuke-1.4.0-android-arm64.apk";

    private volatile String updateStatus = "";
    private volatile boolean updateBusy = false;

    @Override
    protected String[] getLibraries() {
        return new String[] {
            "c++_shared",
            "main"
        };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        applySafeDisplayInsets();
        requestHighRefreshRate();
        enterImmersiveMode();
        requestStoragePermissionIfNeeded();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            requestHighRefreshRate();
            enterImmersiveMode();
        }
    }

    // Wymusza plynny VSync (60/120 Hz) na Xiaomi HyperOS / LTPO, zeby systemowy DFPS
    // nie zrzucal eglSwapBuffers do 5-10 Hz podczas odtwarzania bez dotykania ekranu.
    @SuppressWarnings("deprecation")
    private void requestHighRefreshRate() {
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        Display display = (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R)
            ? getDisplay()
            : getWindowManager().getDefaultDisplay();
        if (display == null) return;
        Display.Mode best = display.getMode();
        for (Display.Mode m : display.getSupportedModes()) {
            if (m.getPhysicalWidth() == best.getPhysicalWidth()
                    && m.getPhysicalHeight() == best.getPhysicalHeight()
                    && m.getRefreshRate() > best.getRefreshRate()) {
                best = m;
            }
        }
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.preferredDisplayModeId = best.getModeId();
        lp.preferredRefreshRate = best.getRefreshRate();
        getWindow().setAttributes(lp);

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            View root = getWindow().getDecorView();
            final float targetHz = best.getRefreshRate();
            root.post(() -> applySurfaceFrameRate(root, targetHz));
        }
    }

    private void applySurfaceFrameRate(View view, float hz) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R || view == null) return;
        if (view instanceof SurfaceView) {
            Surface s = ((SurfaceView) view).getHolder().getSurface();
            if (s != null && s.isValid()) {
                try {
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                        s.setFrameRate(hz, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE,
                            Surface.CHANGE_FRAME_RATE_ALWAYS);
                    } else {
                        s.setFrameRate(hz, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
                    }
                } catch (Exception ignored) {
                }
            }
        } else if (view instanceof ViewGroup) {
            ViewGroup vg = (ViewGroup) view;
            for (int i = 0; i < vg.getChildCount(); ++i) {
                applySurfaceFrameRate(vg.getChildAt(i), hz);
            }
        }
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        if (intent != null && ACTION_INSTALL_RESULT.equals(intent.getAction())) {
            int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
            if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
                @SuppressWarnings("deprecation")
                Intent confirm = intent.getParcelableExtra(Intent.EXTRA_INTENT);
                if (confirm != null) {
                    confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                    updateStatus = "Potwierdz aktualizacje w oknie systemu";
                    startActivity(confirm);
                }
            } else if (status == PackageInstaller.STATUS_SUCCESS) {
                updateStatus = "Zaktualizowano pomyslnie";
                updateBusy = false;
            } else {
                String msg = intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
                updateStatus = (msg != null && !msg.isEmpty())
                    ? ("Instalacja przerwana: " + msg)
                    : "Instalacja anulowana";
                updateBusy = false;
            }
        }
    }

    public String getUpdateStatus() {
        return updateStatus;
    }

    public boolean isUpdateBusy() {
        return updateBusy;
    }

    public void startSelfUpdate() {
        if (updateBusy) return;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && !getPackageManager().canRequestPackageInstalls()) {
            updateStatus = "Zezwol na instalacje APK w ustawieniach i kliknij ponownie";
            try {
                Intent i = new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                    Uri.parse("package:" + getPackageName()));
                startActivity(i);
            } catch (Exception ignored) {
            }
            return;
        }
        updateBusy = true;
        updateStatus = "Sprawdzanie aktualizacji na GitHub...";
        new Thread(this::runSelfUpdate, "ChipJukeUpdater").start();
    }

    private void runSelfUpdate() {
        try {
            HttpURLConnection apiConn = (HttpURLConnection) new URL(RELEASE_API_URL).openConnection();
            apiConn.setConnectTimeout(15000);
            apiConn.setReadTimeout(15000);
            apiConn.setRequestProperty("User-Agent", "ChipJuke-Android");
            apiConn.setRequestProperty("Accept", "application/vnd.github+json");
            int code = apiConn.getResponseCode();
            if (code != 200) {
                updateStatus = "Blad polaczenia z GitHub (HTTP " + code + ")";
                updateBusy = false;
                return;
            }
            StringBuilder sb = new StringBuilder();
            try (BufferedReader br = new BufferedReader(
                    new InputStreamReader(apiConn.getInputStream(), StandardCharsets.UTF_8))) {
                String line;
                while ((line = br.readLine()) != null) sb.append(line);
            }
            apiConn.disconnect();

            JSONObject rel = new JSONObject(sb.toString());
            JSONArray assets = rel.optJSONArray("assets");
            String downloadUrl = null;
            long expectedSize = -1;
            if (assets != null) {
                for (int i = 0; i < assets.length(); ++i) {
                    JSONObject a = assets.getJSONObject(i);
                    if (APK_ASSET_NAME.equals(a.optString("name"))) {
                        downloadUrl = a.optString("browser_download_url", null);
                        expectedSize = a.optLong("size", -1);
                        break;
                    }
                }
            }
            if (downloadUrl == null || downloadUrl.isEmpty()) {
                updateStatus = "Nie znaleziono pliku APK w wydaniu";
                updateBusy = false;
                return;
            }

            // Otworz polaczenie pobierania (z obsluga przekierowan GitHub -> S3).
            HttpURLConnection dlConn = null;
            String curUrl = downloadUrl;
            for (int hop = 0; hop < 5; ++hop) {
                dlConn = (HttpURLConnection) new URL(curUrl).openConnection();
                dlConn.setInstanceFollowRedirects(false);
                dlConn.setConnectTimeout(15000);
                dlConn.setReadTimeout(30000);
                dlConn.setRequestProperty("User-Agent", "ChipJuke-Android");
                int rc = dlConn.getResponseCode();
                if (rc == 301 || rc == 302 || rc == 303 || rc == 307 || rc == 308) {
                    String loc = dlConn.getHeaderField("Location");
                    dlConn.disconnect();
                    if (loc == null || loc.isEmpty()) break;
                    curUrl = loc;
                    continue;
                }
                if (rc != 200) {
                    dlConn.disconnect();
                    updateStatus = "Blad pobierania APK (HTTP " + rc + ")";
                    updateBusy = false;
                    return;
                }
                break;
            }
            if (dlConn == null) {
                updateStatus = "Blad pobierania APK";
                updateBusy = false;
                return;
            }
            long totalBytes = dlConn.getContentLengthLong();
            if (totalBytes <= 0) totalBytes = expectedSize;

            File outFile = new File(getCacheDir(), ApkFileProvider.FILE_NAME);
            File tmpFile = new File(getCacheDir(), ApkFileProvider.FILE_NAME + ".part");
            try (InputStream in = dlConn.getInputStream();
                 OutputStream out = new FileOutputStream(tmpFile)) {
                byte[] buf = new byte[32768];
                long done = 0;
                int lastPct = -1;
                int n;
                while ((n = in.read(buf)) > 0) {
                    out.write(buf, 0, n);
                    done += n;
                    if (totalBytes > 0) {
                        int pct = (int) ((done * 100L) / totalBytes);
                        if (pct != lastPct) {
                            lastPct = pct;
                            updateStatus = String.format("Pobieranie: %d%% (%.1f / %.1f MB)",
                                pct, done / 1048576.0, totalBytes / 1048576.0);
                        }
                    } else {
                        updateStatus = String.format("Pobieranie: %.1f MB", done / 1048576.0);
                    }
                }
                out.flush();
            }
            dlConn.disconnect();
            if (outFile.exists()) outFile.delete();
            if (!tmpFile.renameTo(outFile)) {
                updateStatus = "Blad zapisu pliku aktualizacji";
                updateBusy = false;
                return;
            }

            updateStatus = "Uruchamianie instalatora...";
            updateBusy = false;
            runOnUiThread(() -> {
                try {
                    Intent install = new Intent(Intent.ACTION_VIEW);
                    install.setDataAndType(ApkFileProvider.getUpdateUri(),
                        "application/vnd.android.package-archive");
                    install.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_ACTIVITY_NEW_TASK);
                    startActivity(install);
                    updateStatus = "Potwierdz aktualizacje w oknie systemu";
                } catch (Exception e) {
                    updateStatus = "Blad uruchomienia instalatora: " + e.getMessage();
                }
            });
        } catch (Exception e) {
            updateStatus = "Blad aktualizacji: " + (e.getMessage() != null ? e.getMessage() : e.getClass().getSimpleName());
            updateBusy = false;
        }
    }

    // Zwraca fizyczna przekatna ekranu w calach (np. ~6.9" dla telefonu, ~11.5" dla tabletu).
    @SuppressWarnings("deprecation")
    public float getScreenDiagonalInches() {
        DisplayMetrics dm = new DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(dm);
        double xdpi = dm.xdpi > 40.0f ? dm.xdpi : dm.densityDpi;
        double ydpi = dm.ydpi > 40.0f ? dm.ydpi : dm.densityDpi;
        if (xdpi <= 0.0 || ydpi <= 0.0) return 0.0f;
        double wIn = dm.widthPixels / xdpi;
        double hIn = dm.heightPixels / ydpi;
        return (float) Math.hypot(wIn, hIn);
    }

    // Android 15 (targetSdk 35) wymusza edge-to-edge: dopasowujemy obszar renderowania SDL do
    // bezpiecznego prostokata (omija pasek statusu, pasek nawigacji i wyciecie aparatu), zeby nic nie bylo uciete.
    private void applySafeDisplayInsets() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }
        View content = findViewById(android.R.id.content);
        if (content != null) {
            content.setBackgroundColor(0xFF0B0D12);
            content.setOnApplyWindowInsetsListener((v, windowInsets) -> {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    Insets ins = windowInsets.getInsets(
                        WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                    v.setPadding(ins.left, ins.top, ins.right, ins.bottom);
                } else {
                    v.setPadding(
                        windowInsets.getSystemWindowInsetLeft(),
                        windowInsets.getSystemWindowInsetTop(),
                        windowInsets.getSystemWindowInsetRight(),
                        windowInsets.getSystemWindowInsetBottom());
                }
                return windowInsets;
            });
            content.requestApplyInsets();
        }
    }

    @SuppressWarnings("deprecation")
    private void enterImmersiveMode() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            WindowInsetsController ctrl = getWindow().getInsetsController();
            if (ctrl != null) {
                ctrl.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                ctrl.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            View decor = getWindow().getDecorView();
            decor.setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
        }
    }

    private void requestStoragePermissionIfNeeded() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            if (!Environment.isExternalStorageManager()) {
                try {
                    Intent intent = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
                    intent.setData(Uri.parse("package:" + getPackageName()));
                    startActivity(intent);
                } catch (Exception e) {
                    Intent intent = new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION);
                    startActivity(intent);
                }
            }
        } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
            if (checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE)
                    != PackageManager.PERMISSION_GRANTED) {
                requestPermissions(new String[] { Manifest.permission.READ_EXTERNAL_STORAGE }, REQ_STORAGE);
            }
        }
    }
}
