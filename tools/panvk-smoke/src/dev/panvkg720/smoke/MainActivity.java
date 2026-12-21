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
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;

public class MainActivity extends Activity {
    static {
        System.loadLibrary("panvk_smoke_jni");
    }

    private native String runVulkanSmoke(String nativeLibDir, String sourceDir, String javaLoadStatus);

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
        title.setText("PANVK-G720 Vulkan Smoke Test (Fase 3)");
        title.setTextColor(Color.parseColor("#F1F5F9"));
        title.setTextSize(18f);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        root.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText("Execução real na GPU Mali-G720 (Compute + Triângulo + Textura/MSAA + Sync)");
        subtitle.setTextColor(Color.parseColor("#94A3B8"));
        subtitle.setTextSize(12f);
        subtitle.setPadding(0, (int) (2 * density), 0, (int) (10 * density));
        root.addView(subtitle);

        LinearLayout btnRow = new LinearLayout(this);
        btnRow.setOrientation(LinearLayout.HORIZONTAL);
        btnRow.setGravity(Gravity.CENTER_VERTICAL);
        btnRow.setPadding(0, 0, 0, (int) (10 * density));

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
        outputView.setText("Carregando libvulkan_panfrost.so e executando suite GPU Fase 3...");

        hScroll.addView(outputView);
        vScroll.addView(hScroll);

        LinearLayout.LayoutParams scrollLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1.0f);
        root.addView(vScroll, scrollLp);

        setContentView(root);
        executeSmoke();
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
        final String libDir = getApplicationInfo().nativeLibraryDir;
        final String sourceDir = getApplicationInfo().sourceDir;
        outputView.setText("Executando suite GPU PanVK kbase (Fase 3)...\n");
        new Thread(() -> {
            String javaLoadStatus;
            try {
                System.loadLibrary("vulkan_panfrost");
                javaLoadStatus = "OK";
            } catch (Throwable t) {
                javaLoadStatus = t.toString();
            }
            String report;
            try {
                report = runVulkanSmoke(libDir, sourceDir, javaLoadStatus);
            } catch (Throwable t) {
                report = "Smoke test crashed with exception: " + t.toString();
            }
            String savedNote = saveReportToAppStorage(report);
            final String full = report + "\n" + savedNote;
            runOnUiThread(() -> {
                lastReport = full;
                outputView.setText(full);
            });
        }).start();
    }

    private String saveReportToAppStorage(String report) {
        try {
            File dir = getExternalFilesDir(null);
            if (dir == null) dir = getFilesDir();
            File out = new File(dir, "panvk-g720-smoke-phase3.txt");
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
            cm.setPrimaryClip(ClipData.newPlainText("PANVK-G720 Smoke Phase 3", lastReport));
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
        send.putExtra(Intent.EXTRA_SUBJECT, "PANVK-G720 Phase 3 GPU Smoke Test");
        send.putExtra(Intent.EXTRA_TEXT, lastReport);
        startActivity(Intent.createChooser(send, "Compartilhar relatório do smoke test"));
    }
}
