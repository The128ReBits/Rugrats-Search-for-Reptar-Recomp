package recomp.rugrats;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.res.ColorStateList;
import android.database.Cursor;
import android.graphics.Typeface;
import android.graphics.drawable.ClipDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.LayerDrawable;
import android.graphics.drawable.RippleDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.text.SimpleDateFormat;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

/* The installer app (recomp/tools/make_installer.py packs it): builds the game on the phone from the user's own disc,
   so the APK carries no game code. First start: asks for the disc image (system file picker), copies it to
   rugrats.bin in the app's folder (Android/data/recomp.rugrats/files, where the game reads it too), then
     1. unpacks our sources (assets/src.zip: runtime, compiled shaders, SDL headers, tagsites.txt) to files/src
        and the C headers + crt objects (assets/sys.zip) to files/sys, when the APK is newer than the last unpack;
     2. recompiles the disc to files/src/gen with librecomp_exe.so (= recomp/tools/recomp.c, checks the SHA1);
     3. compiles gen (-O1) + runtime (-O2) with the carried clang (libclang_exe.so, Termux's clang) on every core;
        clang's two big libraries (libLLVM.so, libclang-cpp.so: ~200 MB) ship compressed in assets/llvm.zip (APK
        ~85 MB instead of ~210 MB), are unpacked to files/llvm for the build and removed after it;
     4. links files/libmain.so with lld and starts the game (Game = SDL's activity loading that library).
   Later starts go straight to the game (after an app update: built again first); --ez rebuild true builds
   again. A disc that fails a check is kept (never deleted); the app asks for another. Test: extra "env" is
   passed on to the game (see Game.java).
   One build at a time per process (busy): reopening the app during a build shows that build (log and status are
   kept in statics and drawn by whichever Builder is on screen, ui). Android freezes the app while it is in the
   background, so a copy or build also runs BuildService (a foreground service; no notification permission is
   asked for, so Android lists it under the quick settings' active apps), which keeps it going while the user is in
   another app. A build that ends while the app is in the background does not jump in front: the game starts
   when the user comes back to the app (onResume).
   Saves screen (launcher shortcut "Saves" = action recomp.rugrats.SAVES; also "Import saves" on the disc screen):
   export = the app folder's saves/ files (memory card card1.mcd, quick saves rugrats_slotN.state) + rugrats.ini
   into one .zip the user places with the system picker; import = such a .zip, or a bare 128 KB memory card .mcd
   (PC build, emulators). Before an import overwrites anything, the current files are copied to
   saves/before-import-<date>/ (never deleted). The game runs in this process, so after an import while it ran
   the app restarts it (its memory card would otherwise be written back over the imported one). */
public class Builder extends Activity {
    static final long DISC_BYTES = 608424768L;   /* Rugrats: Search for Reptar (USA), SLUS-00650, .bin */
    static final int PICK = 1, EXPORT = 2, IMPORT = 3;
    static final String SAVES_ACTION = "recomp.rugrats.SAVES";
    /* look: the PC launcher's dark theme with its purple accent (launcher.py C = {...}) */
    static final int BG = 0xff17151c, CARD = 0xff1d1a24, FIELD = 0xff25222d, LINE = 0xff322e3b, TEXT = 0xfff0edf6,
        MUTED = 0xffaba5b8, LOGTXT = 0xffb9b3c6, ACCENT = 0xff7a48e6, ACCENT_HI = 0xff8655ee, OFF = 0xff777085,
        SOFT = 0xffbda6ff, ERR = 0xffff9aa8;
    static final String[] STEPS = { "Disc", "Translate", "Compile", "Play" };

    TextView tv, title, detail, pct, hint;
    TextView[] stepLabel = new TextView[STEPS.length];
    View[] stepDot = new View[STEPS.length];
    ScrollView sv;
    Button action, action2, action3;
    TextView logHead;
    View stepsRow;
    ProgressBar bar;
    String nld, ldpath;
    File files;
    static final AtomicBoolean busy = new AtomicBoolean();   /* a copy or build is running */
    static Context app;                                       /* application context, for the service */
    static volatile Builder ui;                               /* the Builder on screen */
    static PrintWriter logf;
    static final StringBuffer logText = new StringBuffer();
    /* what the screen shows (kept here so a reopened Builder shows the same): step 0-3 (STEPS), title, detail,
       progress 0-1000 or -1, its label, the button (BTN_*), failed */
    static final int BTN_NONE = 0, BTN_PICK = 1, BTN_RETRY = 2, BTN_SAVES = 3;
    static int stStep, stProg = -1, stBtn;
    static String stTitle = "", stDetail = "", stPct = "";
    static boolean stFail;

    void log(final String s) {
        Log.i("phonebuild", s);
        synchronized (Builder.class) {
            if (logf != null) { logf.println(s); logf.flush(); }
            logText.append(shortPaths(s)).append('\n');
        }
        final Builder u = ui;
        if (u != null) u.runOnUiThread(new Runnable() { public void run() { u.tv.setTextColor(LOGTXT); u.tv.setText(logText); u.scrollDown(); } });
    }

    /* on screen, the app's own folders are shortened (build.log keeps them in full) */
    static String appDir = "";
    static String shortPaths(String s) {
        return appDir.isEmpty() ? s : s.replace(appDir + "/", "").replace(appDir, "");
    }

    /* keep the newest log line in view */
    void scrollDown() {
        sv.post(new Runnable() { public void run() { sv.fullScroll(View.FOCUS_DOWN); } });
    }

    @Override protected void onDestroy() {
        if (ui == this) ui = null;
        super.onDestroy();
    }

    int dp(float v) { return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics())); }

    static GradientDrawable shape(int fill, float radius, int stroke, int strokeW) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(radius);
        if (strokeW > 0) g.setStroke(strokeW, stroke);
        return g;
    }

    TextView text(float sp, int color, Typeface tf) {
        TextView v = new TextView(this);
        v.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        v.setTextColor(color);
        v.setTypeface(tf);
        v.setIncludeFontPadding(false);
        return v;
    }

    static LinearLayout.LayoutParams lp(int w, int h, int top) {
        LinearLayout.LayoutParams l = new LinearLayout.LayoutParams(w, h);
        l.topMargin = top;
        return l;
    }

    void buildScreen() {
        final int W = ViewGroup.LayoutParams.WRAP_CONTENT, M = ViewGroup.LayoutParams.MATCH_PARENT;
        Typeface regular = Typeface.create("sans-serif", Typeface.NORMAL), medium = Typeface.create("sans-serif-medium", Typeface.NORMAL);
        getWindow().getDecorView().setBackgroundColor(BG);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.HORIZONTAL);
        root.setBackgroundColor(BG);
        root.setPadding(dp(48), dp(24), dp(40), dp(32));

        /* left: where the install is and what to do */
        LinearLayout left = new LinearLayout(this);
        left.setOrientation(LinearLayout.VERTICAL);
        /* top-aligned: the heading stays put between screens */
        LinearLayout head = new LinearLayout(this);   /* the Babygames logo + name (tools/brand.py), then the game */
        head.setGravity(Gravity.CENTER_VERTICAL);
        ImageView logo = new ImageView(this);
        logo.setImageResource(getResources().getIdentifier("babygames", "drawable", getPackageName()));
        logo.setScaleType(ImageView.ScaleType.FIT_CENTER);
        logo.setContentDescription("Babygames: Rugrats Recomps");
        head.addView(logo, new LinearLayout.LayoutParams(dp(155), dp(40)));
        View bar0 = new View(this);
        bar0.setBackgroundColor(LINE);
        LinearLayout.LayoutParams hl = new LinearLayout.LayoutParams(dp(1), dp(28));
        hl.leftMargin = hl.rightMargin = dp(16);
        head.addView(bar0, hl);
        TextView over = text(14, SOFT, medium);
        over.setText("Search for Reptar");
        over.setSingleLine(true);
        over.setEllipsize(android.text.TextUtils.TruncateAt.END);
        head.addView(over);
        left.addView(head);
        title = text(30, TEXT, medium);
        title.setLetterSpacing(-0.01f);
        left.addView(title, lp(M, W, dp(14)));
        detail = text(15, MUTED, regular);
        detail.setLineSpacing(dp(5), 1f);
        detail.setMaxWidth(dp(440));
        left.addView(detail, lp(M, W, dp(12)));

        LinearLayout prow = new LinearLayout(this);
        prow.setGravity(Gravity.CENTER_VERTICAL);
        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        LayerDrawable track = new LayerDrawable(new Drawable[] { shape(FIELD, dp(3), 0, 0),
            new ClipDrawable(shape(ACCENT, dp(3), 0, 0), Gravity.START, ClipDrawable.HORIZONTAL) });
        track.setId(0, android.R.id.background);
        track.setId(1, android.R.id.progress);
        bar.setProgressDrawable(track);
        prow.addView(bar, new LinearLayout.LayoutParams(0, dp(6), 1f));
        pct = text(13, MUTED, medium);
        pct.setFontFeatureSettings("tnum");
        LinearLayout.LayoutParams pl = new LinearLayout.LayoutParams(W, W);
        pl.leftMargin = dp(16);
        prow.addView(pct, pl);
        prow.setTag("prow");
        LinearLayout.LayoutParams prl = lp(M, W, dp(26));
        prl.rightMargin = dp(8);
        left.addView(prow, prl);

        action = new Button(this);
        action.setAllCaps(false);
        action.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        action.setTypeface(medium);
        action.setTextColor(0xffffffff);
        action.setStateListAnimator(null);
        action.setMinHeight(0);
        action.setMinimumHeight(0);
        action.setPadding(dp(28), 0, dp(28), 0);
        action.setBackground(new RippleDrawable(ColorStateList.valueOf(0x40ffffff), shape(ACCENT, dp(14), 0, 0), null));
        action.setOnClickListener(new View.OnClickListener() { public void onClick(View v) {
            if (stBtn == BTN_RETRY) { startBuild(); return; }
            if (stBtn == BTN_SAVES) { play(); return; }
            pickFile(PICK);
        } });
        action2 = secondary(medium);
        action2.setOnClickListener(new View.OnClickListener() { public void onClick(View v) {
            if (stBtn == BTN_SAVES) exportSaves(); else pickFile(IMPORT);
        } });
        action3 = secondary(medium);
        action3.setText("Import saves");
        action3.setOnClickListener(new View.OnClickListener() { public void onClick(View v) { pickFile(IMPORT); } });
        LinearLayout brow = new LinearLayout(this);
        brow.setGravity(Gravity.CENTER_VERTICAL);
        brow.addView(action, new LinearLayout.LayoutParams(W, dp(52)));
        LinearLayout.LayoutParams b2 = new LinearLayout.LayoutParams(W, dp(52));
        b2.leftMargin = dp(12);
        brow.addView(action2, b2);
        LinearLayout.LayoutParams b3 = new LinearLayout.LayoutParams(W, dp(52));
        b3.leftMargin = dp(12);
        brow.addView(action3, b3);
        left.addView(brow, lp(W, W, dp(28)));
        hint = text(12, MUTED, regular);
        hint.setText("USA version, SLUS-00650  \u00b7  .bin file, 608 MB");
        left.addView(hint, lp(W, W, dp(12)));

        LinearLayout steps = new LinearLayout(this);
        steps.setGravity(Gravity.CENTER_VERTICAL);
        for (int i = 0; i < STEPS.length; i++) {
            if (i > 0) {
                View ln = new View(this);
                ln.setBackgroundColor(LINE);
                LinearLayout.LayoutParams ll = new LinearLayout.LayoutParams(dp(22), dp(1));
                ll.leftMargin = dp(12);
                ll.rightMargin = dp(12);
                steps.addView(ln, ll);
            }
            stepDot[i] = new View(this);
            steps.addView(stepDot[i], new LinearLayout.LayoutParams(dp(10), dp(10)));
            stepLabel[i] = text(13, OFF, medium);
            stepLabel[i].setText(STEPS[i]);
            LinearLayout.LayoutParams sl = new LinearLayout.LayoutParams(W, W);
            sl.leftMargin = dp(8);
            steps.addView(stepLabel[i], sl);
        }
        left.addView(new View(this), new LinearLayout.LayoutParams(0, 0, 1f));   /* steps at the bottom, level with the log */
        LinearLayout.LayoutParams stl = lp(W, W, dp(24));
        stl.bottomMargin = dp(8);
        left.addView(steps, stl);
        stepsRow = steps;
        root.addView(left, new LinearLayout.LayoutParams(0, M, 1.1f));

        /* right: the build log, quiet */
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(shape(CARD, dp(18), LINE, dp(1)));
        card.setPadding(dp(20), dp(18), dp(8), dp(12));
        TextView lh = text(11, MUTED, medium);
        logHead = lh;
        lh.setText("BUILD LOG");
        lh.setLetterSpacing(0.14f);
        card.addView(lh);
        sv = new ScrollView(this);
        sv.setVerticalScrollBarEnabled(false);
        sv.setOverScrollMode(View.OVER_SCROLL_NEVER);
        tv = text(11.5f, LOGTXT, Typeface.MONOSPACE);
        tv.setLineSpacing(dp(3), 1f);
        tv.setPadding(0, 0, dp(12), dp(8));
        sv.addView(tv);
        card.addView(sv, lp(M, 0, dp(14)));
        ((LinearLayout.LayoutParams) sv.getLayoutParams()).weight = 1f;
        LinearLayout.LayoutParams cl = new LinearLayout.LayoutParams(0, M, 1f);
        cl.leftMargin = dp(36);
        root.addView(card, cl);
        setContentView(root);
    }

    Button secondary(Typeface tf) {
        Button b = new Button(this);
        b.setAllCaps(false);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        b.setTypeface(tf);
        b.setTextColor(TEXT);
        b.setStateListAnimator(null);
        b.setMinHeight(0);
        b.setMinimumHeight(0);
        b.setPadding(dp(24), 0, dp(24), 0);
        b.setBackground(new RippleDrawable(ColorStateList.valueOf(0x30ffffff), shape(FIELD, dp(14), LINE, dp(1)), null));
        return b;
    }

    void pickFile(int req) {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, req);
    }

    /* draw the st* state */
    void render() {
        title.setText(stTitle);
        detail.setText(stDetail);
        View prow = ((View) bar.getParent());
        prow.setVisibility(stProg >= 0 ? View.VISIBLE : View.GONE);
        if (stProg >= 0) bar.setProgress(stProg, true);
        pct.setText(stPct);
        action.setVisibility(stBtn == BTN_NONE ? View.GONE : View.VISIBLE);
        action.setText(stBtn == BTN_RETRY ? "Try again" : stBtn == BTN_SAVES ? "Play" : "Choose disc image");
        action2.setVisibility(stBtn == BTN_PICK || stBtn == BTN_SAVES ? View.VISIBLE : View.GONE);
        action2.setText(stBtn == BTN_SAVES ? "Export saves" : "Import saves");
        action3.setVisibility(stBtn == BTN_SAVES ? View.VISIBLE : View.GONE);
        hint.setVisibility(stBtn == BTN_PICK ? View.VISIBLE : View.GONE);
        stepsRow.setVisibility(stBtn == BTN_SAVES ? View.INVISIBLE : View.VISIBLE);
        if (stBtn == BTN_SAVES) {   /* the card lists the saves instead of the build log */
            logHead.setText("SAVES IN THIS APP");
            tv.setTextColor(LOGTXT);
            tv.setText(savesList());
            return;
        }
        logHead.setText("BUILD LOG");
        for (int i = 0; i < STEPS.length; i++) {
            boolean done = i < stStep, cur = i == stStep;
            int c = cur ? (stFail ? ERR : ACCENT) : done ? ACCENT : 0;
            stepDot[i].setBackground(c != 0 ? shape(c, dp(5), cur ? (stFail ? 0x55ff9aa8 : 0x557a48e6) : 0, cur ? dp(3) : 0)
                                            : shape(0, dp(5), OFF, dp(1)));
            stepLabel[i].setTextColor(cur ? (stFail ? ERR : TEXT) : done ? MUTED : OFF);
        }
        if (logText.length() == 0) {
            tv.setTextColor(OFF);
            tv.setText("Each step of the build is listed here.");
        } else { tv.setTextColor(LOGTXT); tv.setText(logText); scrollDown(); }
    }

    /* any thread: change what the screen shows */
    void show(int step, String ttl, String det, int btn, int prog, String pctText, boolean fail) {
        stStep = step; stTitle = ttl; stDetail = det; stBtn = btn; stProg = prog; stPct = pctText == null ? "" : pctText; stFail = fail;
        if (busy.get()) BuildService.update(det, prog);
        final Builder u = ui;
        if (u != null) u.runOnUiThread(new Runnable() { public void run() { u.render(); } });
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        buildScreen();
        files = getFilesDir();
        appDir = files.getParent();   /* /data/user/0/recomp.rugrats */
        ui = this;
        app = getApplicationContext();
        if (busy.get()) { render(); return; }   /* opened again during a copy or build: show that one */
        synchronized (Builder.class) {
            if (logf != null) logf.close();
            logText.setLength(0);
            try { logf = new PrintWriter(new FileWriter(new File(getExternalFilesDir(null), "build.log"))); } catch (IOException e) { logf = null; }
        }
        if (SAVES_ACTION.equals(getIntent().getAction())) { savesScreen(null); render(); return; }
        if (built() && !getIntent().getBooleanExtra("rebuild", false)) { startGame(); return; }
        if (!disc().exists()) askDisc("Choose your disc image", "The game is built on this phone from your own copy of the "
            + "disc. Choose its .bin file; it is copied into the app's folder, and your file is left as it is.");
        else startBuild();
        render();
    }

    File disc() { return new File(getExternalFilesDir(null), "rugrats.bin"); }

    /* the game is built and not older than this APK (an app update brings new runtime code: build again, when the
       disc is there to build from) */
    boolean built() {
        File so = new File(files, "libmain.so");
        if (!so.exists()) return false;
        return so.lastModified() >= new File(getApplicationInfo().sourceDir).lastModified() || !disc().exists();
    }

    void askDisc(String ttl, String why) { show(0, ttl, why, BTN_PICK, -1, null, false); }

    void startGame() {
        Intent g = new Intent(this, Game.class);
        if (getIntent().getExtras() != null) g.putExtras(getIntent().getExtras());   /* test: env */
        startActivity(g);
        finish();
    }

    /* UI thread, app on screen (Android allows starting a foreground service only then) */
    void beginWork() { BuildService.begin(this); }

    boolean resumed;
    static volatile boolean builtWaiting;   /* built while in the background: start the game on return */

    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        if (builtWaiting && !busy.get()) { builtWaiting = false; startGame(); }
    }

    @Override protected void onPause() {
        resumed = false;
        super.onPause();
    }

    void startBuild() {
        if (!busy.compareAndSet(false, true)) return;
        beginWork();
        new Thread(new Runnable() { public void run() { runBuild(); } }).start();
    }

    static final String BUILDING = "Your disc is translated to C and compiled on this phone. This takes about a minute; "
        + "you can use other apps in the meantime.";

    /* on a worker thread, with busy set; clears it */
    void runBuild() {
        show(1, "Building the game", BUILDING, BTN_NONE, -1, null, false);
        boolean ok = false;
        try { ok = build(); } catch (Throwable t) { log("CRASH " + t); }
        busy.set(false);
        log(ok ? "BUILD OK" : "BUILD FAILED");
        final Builder u = ui;
        BuildService.end(app);
        if (ok && u != null && u.resumed) u.runOnUiThread(new Runnable() { public void run() { u.startGame(); } });
        else if (ok) {   /* in the background: never jump in front of another app */
            builtWaiting = true;
            show(3, "Ready to play", "The game starts as soon as you come back to this app.", BTN_NONE, -1, null, false);
            if (u != null) u.runOnUiThread(new Runnable() { public void run() {
                if (u.resumed && builtWaiting) { builtWaiting = false; u.startGame(); } } });
        }
        else if (badDisc) askDisc("This disc image doesn't match", "It is not the USA version (SLUS-00650), or the "
            + "image is damaged. It was kept in the app's folder; choose another .bin file to replace it.");
        else show(stStep, "The build didn't finish", "The log shows what went wrong. Nothing was lost: you can try again.",
            BTN_RETRY, -1, null, true);
    }

    @Override protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (res != RESULT_OK || data == null || data.getData() == null) return;
        if (req == EXPORT) { writeExport(data.getData()); return; }
        if (req == IMPORT) { importSaves(data.getData()); return; }
        if (req != PICK) return;
        final Uri u = data.getData();
        String name = "";
        long size = -1;
        try (Cursor c = getContentResolver().query(u, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int ni = c.getColumnIndex(OpenableColumns.DISPLAY_NAME), si = c.getColumnIndex(OpenableColumns.SIZE);
                if (ni >= 0 && !c.isNull(ni)) name = c.getString(ni);
                if (si >= 0 && !c.isNull(si)) size = c.getLong(si);
            }
        } catch (Exception e) { }
        log("picked " + name + " (" + size + " bytes)");
        if (name.toLowerCase(Locale.ROOT).endsWith(".cue")) { askDisc("Choose the .bin file", "That is the .cue file. The disc image is the .bin file next to it."); return; }
        if (size >= 0 && size != DISC_BYTES) {
            askDisc("This file doesn't match", "It is " + size / 1048576 + " MB; the disc image is " + DISC_BYTES / 1048576
                + " MB. Choose the .bin file of the USA version (SLUS-00650).");
            return;
        }
        if (!busy.compareAndSet(false, true)) return;
        beginWork();
        show(0, "Copying your disc", "The disc image is copied into the app's folder.", BTN_NONE, 0, "0%", false);
        new Thread(new Runnable() { public void run() {
            File part = new File(getExternalFilesDir(null), "rugrats.bin.part");
            long n = 0, t0 = System.nanoTime();
            try (InputStream in = getContentResolver().openInputStream(u); OutputStream o = new FileOutputStream(part)) {
                byte[] buf = new byte[1 << 20];
                int k, last = -1;
                while ((k = in.read(buf)) > 0) {
                    o.write(buf, 0, k);
                    n += k;
                    int p = (int) (n * 1000 / DISC_BYTES);
                    if (p != last) { last = p; show(0, "Copying your disc", "The disc image is copied into the app's folder.", BTN_NONE, p, p / 10 + "%", false); }
                }
            } catch (Exception e) {
                part.delete();
                busy.set(false);
                BuildService.end(app);
                log("copy failed: " + e);
                askDisc("Couldn't read that file", "Android reported: " + e.getMessage() + ". Choose it again.");
                return;
            }
            log("copied " + n + " bytes in " + (System.nanoTime() - t0) / 1000000 + " ms");
            if (n != DISC_BYTES) { busy.set(false); BuildService.end(app); askDisc("This file doesn't match", "It is not the size of the disc image. Choose the .bin file."); return; }
            if (!part.renameTo(disc())) { busy.set(false); BuildService.end(app); askDisc("Couldn't save the disc image", "The copy could not be put in the app's folder. Check the free space and try again."); return; }
            runBuild();   /* busy stays set: no second build can start in between */
        } }).start();
    }

    volatile boolean badDisc;

    /* ---- saves: export / import ---- */
    File savesDir() { File d = new File(getExternalFilesDir(null), "saves"); d.mkdirs(); return d; }
    File iniFile() { return new File(getExternalFilesDir(null), "rugrats.ini"); }

    static boolean saveName(String n) {
        return n.matches("[A-Za-z0-9_.\\-]{1,64}") && (n.endsWith(".mcd") || n.endsWith(".state"));
    }

    List<File> saveFiles() {
        List<File> l = new ArrayList<>();
        File[] k = savesDir().listFiles();
        if (k != null) for (File f : k) if (f.isFile() && saveName(f.getName())) l.add(f);
        Collections.sort(l);
        return l;
    }

    String savesList() {
        SimpleDateFormat df = new SimpleDateFormat("d MMM yyyy, HH:mm", Locale.getDefault());
        StringBuilder sb = new StringBuilder();
        for (File f : saveFiles()) {
            String n = f.getName();
            String what = n.endsWith(".mcd") ? "Memory card" : n.matches("rugrats_slot\\d+\\.state")
                ? "Quick save " + n.replaceAll("\\D", "") : n;
            sb.append(String.format(Locale.ROOT, "%-14s %s%n", what, df.format(new Date(f.lastModified()))));
        }
        if (iniFile().exists()) sb.append(String.format(Locale.ROOT, "%-14s %s%n", "Settings", df.format(new Date(iniFile().lastModified()))));
        return sb.length() == 0 ? "No saves yet." : sb.toString();
    }

    void savesScreen(String note) {
        String d = "Export puts your memory card, quick saves and settings in one .zip file wherever you choose. "
            + "Import reads such a file, or a memory card (.mcd) from the PC version or an emulator.";
        show(0, "Your saves", note != null ? note : d, BTN_SAVES, -1, null, false);
    }

    /* Play from the saves screen: after an import while the game ran in this process, restart the process */
    void play() {
        if (Game.started && importedSinceStart) {
            Intent i = new Intent(this, Builder.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
            startActivity(i);
            android.os.Process.killProcess(android.os.Process.myPid());
            return;
        }
        if (built()) startGame();
        else if (!disc().exists()) askDisc("Choose your disc image", "The game is built on this phone from your own copy "
            + "of the disc. Choose its .bin file; it is copied into the app's folder, and your file is left as it is.");
        else startBuild();
    }
    static volatile boolean importedSinceStart;

    void exportSaves() {
        Intent i = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("application/zip");
        i.putExtra(Intent.EXTRA_TITLE, "Rugrats saves " + new SimpleDateFormat("yyyy-MM-dd", Locale.ROOT).format(new Date()) + ".zip");
        startActivityForResult(i, EXPORT);
    }

    void writeExport(final Uri u) {
        new Thread(new Runnable() { public void run() {
            int n = 0;
            try (ZipOutputStream z = new ZipOutputStream(new BufferedOutputStream(getContentResolver().openOutputStream(u)))) {
                for (File f : saveFiles()) { zipFile(z, f, "saves/" + f.getName()); n++; }
                if (iniFile().exists()) zipFile(z, iniFile(), "rugrats.ini");
            } catch (Exception e) {
                log("export failed: " + e);
                savesScreen("Couldn't write the file (" + e.getMessage() + "). Try another place.");
                return;
            }
            log("exported " + n + " save files");
            savesScreen("Exported " + n + (n == 1 ? " save file" : " save files") + " and your settings. Keep the .zip "
                + "somewhere safe; Import reads it back, on this phone or another.");
        } }).start();
    }

    static void zipFile(ZipOutputStream z, File f, String name) throws IOException {
        ZipEntry e = new ZipEntry(name);
        e.setTime(f.lastModified());
        z.putNextEntry(e);
        try (InputStream in = new FileInputStream(f)) { copy(in, z, Long.MAX_VALUE); }
        z.closeEntry();
    }

    static long copy(InputStream in, OutputStream o, long max) throws IOException {
        byte[] buf = new byte[1 << 16];
        long n = 0;
        int k;
        while ((k = in.read(buf)) > 0) {
            n += k;
            if (n > max) throw new IOException("file too large");
            o.write(buf, 0, k);
        }
        return n;
    }

    /* the current saves + settings, copied aside before an import replaces any of them (never deleted) */
    File backupCurrent() throws IOException {
        File d = new File(savesDir(), "before-import-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()));
        List<File> l = saveFiles();
        if (iniFile().exists()) l.add(iniFile());
        if (l.isEmpty()) return null;
        d.mkdirs();
        for (File f : l) try (InputStream in = new FileInputStream(f); OutputStream o = new FileOutputStream(new File(d, f.getName()))) { copy(in, o, Long.MAX_VALUE); }
        return d;
    }

    void importSaves(final Uri u) {
        String name = "";
        long size = -1;
        try (Cursor c = getContentResolver().query(u, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int ni = c.getColumnIndex(OpenableColumns.DISPLAY_NAME), si = c.getColumnIndex(OpenableColumns.SIZE);
                if (ni >= 0 && !c.isNull(ni)) name = c.getString(ni);
                if (si >= 0 && !c.isNull(si)) size = c.getLong(si);
            }
        } catch (Exception e) { }
        final String nm = name;
        final long sz = size;
        final boolean fromSaves = stBtn == BTN_SAVES;
        new Thread(new Runnable() { public void run() {
            String msg;
            try { msg = doImport(u, nm, sz); }
            catch (Exception e) { msg = "Couldn't read that file (" + e.getMessage() + ")."; }
            log("import " + nm + ": " + msg);
            if (fromSaves) savesScreen(msg);
            else askDisc("Choose your disc image", msg + " Now choose the .bin file of your disc.");
        } }).start();
    }

    static final int CARD_BYTES = 131072;

    String doImport(Uri u, String name, long size) throws IOException {
        String low = name.toLowerCase(Locale.ROOT);
        if (low.endsWith(".mcd") || low.endsWith(".mcr") || size == CARD_BYTES) {   /* a bare memory card */
            if (size != CARD_BYTES) return "That isn't a memory card: a card is 128 KB.";
            ByteArrayOutputStream bo = new ByteArrayOutputStream();
            try (InputStream in = getContentResolver().openInputStream(u)) { copy(in, bo, CARD_BYTES); }
            if (bo.size() != CARD_BYTES) return "That isn't a memory card: a card is 128 KB.";
            File back = backupCurrent();
            try (OutputStream o = new FileOutputStream(new File(savesDir(), "card1.mcd"))) { bo.writeTo(o); }
            importedSinceStart = true;
            return "Memory card imported." + (back != null ? " Your previous saves were kept in saves/" + back.getName() + "." : "");
        }
        /* a .zip from Export: only saves/<card or state> and rugrats.ini are taken */
        Map<String, byte[]> got = new LinkedHashMap<>();
        try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(getContentResolver().openInputStream(u)))) {
            ZipEntry e;
            while ((e = z.getNextEntry()) != null) {
                String n = e.getName();
                boolean ok = n.equals("rugrats.ini") || (n.startsWith("saves/") && saveName(n.substring(6)));
                if (!ok || e.isDirectory()) continue;
                ByteArrayOutputStream bo = new ByteArrayOutputStream();
                copy(z, bo, 64L << 20);
                got.put(n, bo.toByteArray());
            }
        } catch (IOException e) { return "That file isn't a saves .zip from Export, or a memory card (.mcd)."; }
        if (got.isEmpty()) return "That file has no saves in it. Choose a .zip made by Export, or a memory card (.mcd).";
        File back = backupCurrent();
        int n = 0;
        for (Map.Entry<String, byte[]> en : got.entrySet()) {
            String k = en.getKey();
            File dst = k.equals("rugrats.ini") ? iniFile() : new File(savesDir(), k.substring(6));
            try (OutputStream o = new FileOutputStream(dst)) { o.write(en.getValue()); }
            if (!k.equals("rugrats.ini")) n++;
        }
        importedSinceStart = true;
        return "Imported " + n + (n == 1 ? " save file" : " save files") + (got.containsKey("rugrats.ini") ? " and your settings." : ".")
            + (back != null ? " Your previous saves were kept in saves/" + back.getName() + "." : "");
    }

    @Override protected void onNewIntent(Intent i) {   /* singleTask: the "Saves" shortcut while the app is open */
        super.onNewIntent(i);
        setIntent(i);
        if (SAVES_ACTION.equals(i.getAction()) && !busy.get()) savesScreen(null);
    }

    Object[] run(List<String> cmd) throws Exception {
        ProcessBuilder pb = new ProcessBuilder(cmd).directory(files).redirectErrorStream(true);
        Map<String, String> e = pb.environment();
        e.put("LD_LIBRARY_PATH", ldpath);
        e.put("TMPDIR", getCacheDir().toString());
        Process p = pb.start();
        p.getOutputStream().close();
        ByteArrayOutputStream bo = new ByteArrayOutputStream();
        InputStream in = p.getInputStream();
        byte[] buf = new byte[8192];
        int n;
        while ((n = in.read(buf)) > 0) bo.write(buf, 0, n);
        return new Object[] { p.waitFor(), bo.toString("UTF-8") };
    }

    void unzipAsset(String name, File dst) throws IOException {
        try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(getAssets().open(name), 1 << 16))) {
            ZipEntry e;
            byte[] buf = new byte[1 << 16];
            while ((e = z.getNextEntry()) != null) {
                File f = new File(dst, e.getName());
                if (!f.getCanonicalPath().startsWith(dst.getCanonicalPath())) continue;
                if (e.isDirectory()) { f.mkdirs(); continue; }
                f.getParentFile().mkdirs();
                try (OutputStream o = new FileOutputStream(f)) { int k; while ((k = z.read(buf)) > 0) o.write(buf, 0, k); }
            }
        }
    }

    boolean build() throws Exception {
        nld = getApplicationInfo().nativeLibraryDir;
        File ext = getExternalFilesDir(null);
        File so = new File(files, "libmain.so");
        log("device " + Build.MANUFACTURER + " " + Build.MODEL + ", Android " + Build.VERSION.RELEASE + ", "
            + Runtime.getRuntime().availableProcessors() + " cores");

        final File sys = new File(files, "sys");
        File stamp = new File(sys, "stamp");
        long apkTime = new File(getApplicationInfo().sourceDir).lastModified();
        if (!stamp.exists() || stamp.lastModified() < apkTime) {
            long t0 = System.nanoTime();
            unzipAsset("sys.zip", sys);
            new FileOutputStream(stamp).close();
            log("headers unpacked in " + (System.nanoTime() - t0) / 1000000 + " ms");
        }
        /* the compiler's big libraries: unpacked for this build only (removed below; the APK keeps them) */
        final File llvm = new File(files, "llvm");
        delTree(llvm);
        long tl = System.nanoTime();
        unzipAsset("llvm.zip", llvm);
        ldpath = llvm + ":" + nld;
        log("compiler unpacked in " + (System.nanoTime() - tl) / 1000000 + " ms");
        try { return buildWith(sys, apkTime); } finally { delTree(llvm); }
    }

    static void delTree(File f) {
        File[] k = f.listFiles();
        if (k != null) for (File c : k) delTree(c);
        f.delete();
    }

    boolean buildWith(File sys, long apkTime) throws Exception {
        File ext = getExternalFilesDir(null);
        File so = new File(files, "libmain.so");
        final File src = new File(files, "src");
        File sstamp = new File(src, "stamp");
        if (!sstamp.exists() || sstamp.lastModified() < apkTime) {
            long t0 = System.nanoTime();
            unzipAsset("src.zip", src);
            new FileOutputStream(sstamp).close();
            log("sources unpacked in " + (System.nanoTime() - t0) / 1000000 + " ms");
        }

        /* the game's code: recompiled from the user's disc, never shipped */
        File disc = disc();
        File gen = new File(src, "gen");
        if (gen.isDirectory()) for (File f : gen.listFiles()) f.delete();
        gen.mkdirs();
        long tr = System.nanoTime();
        Object[] rr = run(Arrays.asList(nld + "/librecomp_exe.so", disc.toString(), gen.toString(), src + "/tagsites.txt"));
        log(((String) rr[1]).trim());
        log("recompile rc=" + rr[0] + " in " + (System.nanoTime() - tr) / 1000000 + " ms");
        if ((int) rr[0] != 0) { badDisc = ((String) rr[1]).contains("SHA1 mismatch"); return false; }

        /* compile list (build.py): generated files at -O1 (huge functions), runtime at -O2 */
        List<String[]> js = new ArrayList<>();
        String[] gl = gen.list(); Arrays.sort(gl);
        for (String n : gl) if (n.endsWith(".c")) js.add(new String[] { "-O1", "gen/" + n });
        String[] rl = new File(src, "runtime").list(); Arrays.sort(rl);
        for (String n : rl) if (n.endsWith(".c")) js.add(new String[] { "-O2", "runtime/" + n });
        /* RetroAchievements: rcheevos (src.zip rcheevos/, MIT), as build.py compiles it */
        final boolean ra = new File(src, "rcheevos/include/rc_client.h").isFile();
        if (ra) for (String d : new String[] { "src/api", "src/client", "src/hash", "src/runtime", "src/util" }) {
            String[] cl = new File(src, "rcheevos/" + d).list();
            if (cl == null) continue;
            Arrays.sort(cl);
            for (String n : cl)
                if (n.endsWith(".c")) js.add(new String[] { "-O2", "rcheevos/" + d + "/" + n });
        }
        /* the Recomp Achievements library + cJSON, on top of rcheevos, as build.py: runtime/rla.c (RecompLauncher's
           achievements) and runtime/ra.c (RetroAchievements through its RetroAchievements part) */
        final boolean rla = ra && new File(src, "rl_achievements/include/rl_achievements.h").isFile()
            && new File(src, "cjson/cJSON.c").isFile();
        if (rla) for (String n : new String[] { "rl_achievements/src/rl_achievements.c", "rl_achievements/src/rl_ra.c",
                                                "rl_achievements/src/rl_ra_http.c", "cjson/cJSON.c" })
            js.add(new String[] { "-O2", n });
        show(2, "Building the game", BUILDING, BTN_NONE, 0, "0 / " + js.size(), false);
        final File obj = new File(getCacheDir(), "obj");
        if (obj.isDirectory()) for (File f : obj.listFiles()) f.delete();
        obj.mkdirs();
        int nt = Runtime.getRuntime().availableProcessors();
        log("compiling " + js.size() + " files with " + nt + " threads");
        ExecutorService ex = Executors.newFixedThreadPool(nt);
        final AtomicInteger fails = new AtomicInteger(), done = new AtomicInteger();
        final int njobs = js.size();
        final List<String> objs = Collections.synchronizedList(new ArrayList<String>());
        long T0 = System.nanoTime();
        List<Future<?>> fs = new ArrayList<>();
        for (final String[] j : js) {
            fs.add(ex.submit(new Runnable() { public void run() {
                long s = System.nanoTime();
                File f = new File(src, j[1]);
                File o = new File(obj, (j[1].startsWith("rcheevos/") ? "rcv_" : "") + f.getName() + ".o");
                List<String> cmd = new ArrayList<>(Arrays.asList(nld + "/libclang_exe.so",
                    "--target=aarch64-linux-android24", "--sysroot=" + sys, "-resource-dir=" + sys + "/res", "-fPIC",
                    "-std=c11", "-I", src + "/runtime", "-I", src + "/gen", "-I", src + "/shaders", "-I", src + "/sdlinc",
                    "-w", "-fwrapv", "-fno-strict-aliasing", j[0], "-DPLAT_POSIX", "-pthread", "-DPLAT_NO_D3D11",
                    "-DPLAT_SDLGPU"));
                if (ra) cmd.addAll(Arrays.asList("-DRA_ENABLED", "-DRC_CLIENT_SUPPORTS_HASH", "-DRC_HASH_NO_ENCRYPTED",
                    "-DRC_HASH_NO_ZIP", "-DRA_SDL_HOST", "-I", src + "/rcheevos/include"));
                if (rla) cmd.addAll(Arrays.asList("-DRLA_ENABLED", "-DRL_ACH_WITH_RA", "-I", src + "/rl_achievements/include",
                    "-I", src + "/cjson"));
                cmd.addAll(Arrays.asList("-c", f.toString(), "-o", o.toString()));
                try {
                    Object[] rr = Builder.this.run(cmd);
                    if ((int) rr[0] != 0) { fails.incrementAndGet(); log("  " + f.getName() + " FAILED\n" + rr[1]); }
                    else { objs.add(o.toString()); log("  " + f.getName() + " " + (System.nanoTime() - s) / 1000000 + " ms"); }
                } catch (Exception e) { fails.incrementAndGet(); log("  " + f.getName() + " " + e); }
                int k = done.incrementAndGet();
                show(2, "Building the game", BUILDING, BTN_NONE, k * 1000 / njobs, k + " / " + njobs, false);
            } }));
        }
        for (Future<?> f : fs) f.get();
        ex.shutdown();
        log("compile " + (System.nanoTime() - T0) / 1000000 + " ms, " + fails.get() + " failed");
        if (fails.get() > 0) return false;

        long t1 = System.nanoTime();
        Collections.sort(objs);
        File tmp = new File(files, "libmain.so.tmp");
        List<String> ld = new ArrayList<>(Arrays.asList(nld + "/liblld_exe.so", "-flavor", "gnu", "-shared",
            "-soname", "libmain.so", "-z", "max-page-size=16384", "-z", "noexecstack", "--hash-style=gnu",
            "--eh-frame-hdr", "--build-id", "-s", "--no-undefined", "-o", tmp.toString(), sys + "/lib/crtbegin_so.o"));
        ld.addAll(objs);
        ld.addAll(Arrays.asList(nld + "/libSDL3.so", "/system/lib64/libandroid.so", "/system/lib64/liblog.so",
            "/system/lib64/libm.so", "/system/lib64/libdl.so", "/system/lib64/libc.so",
            sys + "/lib/libclang_rt.builtins-aarch64-android.a", sys + "/lib/crtend_so.o"));
        Object[] r = run(ld);
        log("link rc=" + r[0] + " in " + (System.nanoTime() - t1) / 1000000 + " ms" + (((String) r[1]).isEmpty() ? "" : "\n" + r[1]));
        if ((int) r[0] != 0) return false;
        if (!tmp.renameTo(so)) { log("rename failed"); return false; }
        log("libmain.so " + so.length() / 1024 + " KB, total " + (System.nanoTime() - T0) / 1000000 + " ms");
        return true;
    }
}
