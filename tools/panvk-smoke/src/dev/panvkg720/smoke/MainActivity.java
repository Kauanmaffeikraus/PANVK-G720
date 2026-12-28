package dev.panvkg720.smoke;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Bundle;
import android.view.Gravity;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;

public class MainActivity extends Activity implements SurfaceHolder.Callback {
    static {
        System.loadLibrary("panvk_smoke_jni");
    }

    private native String runVulkanSmoke(
            String nativeLibDir, String sourceDir, String javaLoadStatus, Surface surface);

    private native void releaseSurfaceControl();

    private SurfaceView surfaceView;
    private volatile Surface activeSurface = null;
    private volatile boolean running = false;
    private boolean autoStarted = false;
    private TextView outputView;
    private String lastReport = "";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        float density = getResources().getDisplayMetrics().density;
        int pad = (int) (14 * density);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.parseColor("#0F1117"));
        root.setPadding(pad, pad * 2, pad, pad);
        root.setFitsSystemWindows(true);

        TextView title = new TextView(this);
        title.setText("PANVK-G720 Perf & Wrapper Suite (Fase 6.1)");
        title.setTextColor(Color.parseColor("#F1F5F9"));
        title.setTextSize(18f);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        root.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText("Mali-G720 DMA-BUF + Placed Maps + L2 Cache + KCPU Wait + ACE-Lite Probe");
        subtitle.setTextColor(Color.parseColor("#94A3B8"));
        subtitle.setTextSize(12f);
        subtitle.setPadding(0, (int) (2 * density), 0, (int) (8 * density));
        root.addView(subtitle);

        LinearLayout btnRow = new LinearLayout(this);
        btnRow.setOrientation(LinearLayout.HORIZONTAL);
        btnRow.setGravity(Gravity.CENTER_VERTICAL);
        btnRow.setPadding(0, 0, 0, (int) (8 * density));

        Button rerunBtn = makeButton("Re-run", "#2563EB");
        Button copyBtn = makeButton("Copiar", "#059669");
        Button shareBtn = makeButton("Compartilhar", "#7C3AED");

        rerunBtn.setOnClickListener(v -> executeSmoke());
        copyBtn.setOnClickListener(v -> copyReport());
        shareBtn.setOnClickListener(v -> shareReport());

        LinearLayout.LayoutParams btnLp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f);
        btnLp.setMargins(0, 0, (int) (6 * density), 0);
        btnRow.addView(rerunBtn, btnLp);
        btnRow.addView(copyBtn, btnLp);

        LinearLayout.LayoutParams lastBtnLp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f);
        btnRow.addView(shareBtn, lastBtnLp);
        root.addView(btnRow);

        FrameLayout surfaceFrame = new FrameLayout(this);
        surfaceFrame.setBackgroundColor(Color.parseColor("#1E293B"));
        int border = (int) (2 * density);
        surfaceFrame.setPadding(border, border, border, border);

        surfaceView = new SurfaceView(this);
        surfaceView.getHolder().addCallback(this);
        surfaceFrame.addView(surfaceView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        LinearLayout.LayoutParams surfLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, (int) (185 * density));
        surfLp.setMargins(0, 0, 0, (int) (8 * density));
        root.addView(surfaceFrame, surfLp);

        ScrollView vScroll = new ScrollView(this);
        vScroll.setBackgroundColor(Color.parseColor("#161B22"));
        vScroll.setPadding((int) (10 * density), (int) (10 * density),
                (int) (10 * density), (int) (10 * density));

        HorizontalScrollView hScroll = new HorizontalScrollView(this);
        hScroll.setFillViewport(true);

        outputView = new TextView(this);
        outputView.setTypeface(Typeface.MONOSPACE);
        outputView.setTextSize(11f);
        outputView.setTextColor(Color.parseColor("#E2E8F0"));
        outputView.setTextIsSelectable(true);
        outputView.setText("Aguardando SurfaceView para executar suíte Fase 6.1 (DMA-BUF + Placed + L2 + ACE-Lite)...");

        hScroll.addView(outputView);
        vScroll.addView(hScroll);

        LinearLayout.LayoutParams scrollLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1.0f);
        root.addView(vScroll, scrollLp);

        setContentView(root);
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        activeSurface = holder.getSurface();
        if (!autoStarted) {
            autoStarted = true;
            executeSmoke();
        }
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        activeSurface = holder.getSurface();
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        activeSurface = null;
        releaseSurfaceControl();
    }

    @Override
    protected void onDestroy() {
        releaseSurfaceControl();
        super.onDestroy();
    }

    private Button makeButton(String label, String hexColor) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextColor(Color.WHITE);
        b.setBackgroundColor(Color.parseColor(hexColor));
        return b;
    }

    private void executeSmoke() {
        if (running) {
            Toast.makeText(this, "Teste já em execução...", Toast.LENGTH_SHORT).show();
            return;
        }
        running = true;
        final String libDir = getApplicationInfo().nativeLibraryDir;
        final String sourceDir = getApplicationInfo().sourceDir;
        final Surface surface = activeSurface;
        outputView.setText("Executando suíte Fase 6.1 PanVK-G720 (DMA-BUF + Placed Maps + L2 + KCPU + ACE-Lite)...\n");
        new Thread(() -> {
            try {
                String javaLoadStatus;
                try {
                    System.loadLibrary("vulkan_panfrost");
                    javaLoadStatus = "OK";
                } catch (Throwable t) {
                    javaLoadStatus = t.toString();
                }
                String report;
                try {
                    report = runVulkanSmoke(libDir, sourceDir, javaLoadStatus, surface);
                } catch (Throwable t) {
                    report = "Smoke test crashed with exception: " + t.toString();
                }
                String savedNote = saveReportToAppStorage(report);
                final String full = report + "\n" + savedNote;
                runOnUiThread(() -> {
                    lastReport = full;
                    outputView.setText(full);
                });
            } finally {
                running = false;
            }
        }).start();
    }

    private String saveReportToAppStorage(String report) {
        try {
            File dir = getExternalFilesDir(null);
            if (dir == null) dir = getFilesDir();
            File out = new File(dir, "panvk-g720-smoke-phase6.txt");
            try (FileOutputStream fos = new FileOutputStream(out)) {
                fos.write(report.getBytes(StandardCharsets.UTF_8));
            }
            return "[saved to: " + out.getAbsolutePath() + "]";
        } catch (Exception e) {
            return "[could not save file: " + e.getMessage() + "]";
        }
    }

    private void copyReport() {
        if (lastReport.isEmpty()) {
            Toast.makeText(this, "Aguarde o teste finalizar.", Toast.LENGTH_SHORT).show();
            return;
        }
        ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
        if (cm != null) {
            cm.setPrimaryClip(ClipData.newPlainText("PANVK-G720 Smoke Phase 6.1", lastReport));
            Toast.makeText(this, "Relatório copiado! Cole no chat.", Toast.LENGTH_SHORT).show();
        }
    }

    private void shareReport() {
        if (lastReport.isEmpty()) {
            Toast.makeText(this, "Aguarde o teste finalizar.", Toast.LENGTH_SHORT).show();
            return;
        }
        Intent send = new Intent(Intent.ACTION_SEND);
        send.setType("text/plain");
        send.putExtra(Intent.EXTRA_SUBJECT, "PANVK-G720 Phase 6.1 Perf & Wrapper Test");
        send.putExtra(Intent.EXTRA_TEXT, lastReport);
        startActivity(Intent.createChooser(send, "Compartilhar relatório do smoke test"));
    }
}
