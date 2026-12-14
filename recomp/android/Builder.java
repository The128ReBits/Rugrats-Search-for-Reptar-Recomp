package recomp.rugrats;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.util.Log;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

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
   Later starts go straight to the game; --ez rebuild true builds again. A disc that fails a check is kept
   (never deleted); the app asks for another. Test: extra "env" is passed on to the game (see Game.java).
   One build at a time per process (busy): reopening the app during a build shows that build (log and status are
   kept in statics and drawn by whichever Builder is on screen, ui). Android freezes the app while it is in the
   background, so a copy or build also runs BuildService (a foreground service; no notification permission is
   asked for, so Android lists it under the quick settings' active apps), which keeps it going while the user is in
   another app. A build that ends while the app is in the background does not jump in front: the game starts
   when the user comes back to the app (onResume). */
public class Builder extends Activity {
    static final long DISC_BYTES = 608424768L;   /* Rugrats: Search for Reptar (USA), SLUS-00650, .bin */
    static final int PICK = 1;
    TextView tv, status;
    ScrollView sv;
    Button pick;
    ProgressBar bar;
    String nld, ldpath;
    File files;
    static final AtomicBoolean busy = new AtomicBoolean();   /* a copy or build is running */
    static Context app;                                       /* application context, for the notification */
    static volatile Builder ui;                               /* the Builder on screen */
    static PrintWriter logf;
    static final StringBuffer logText = new StringBuffer();
    static String stText = "";
    static boolean stPick;
    static int stProg = -1;

    void log(final String s) {
        Log.i("phonebuild", s);
        synchronized (Builder.class) {
            if (logf != null) { logf.println(s); logf.flush(); }
            logText.append(s).append('\n');
        }
        final Builder u = ui;
        if (u != null) u.runOnUiThread(new Runnable() { public void run() { u.tv.append(s + "\n"); u.scrollDown(); } });
    }

    /* keep the newest log line in view */
    void scrollDown() {
        sv.post(new Runnable() { public void run() { sv.fullScroll(View.FOCUS_DOWN); } });
    }

    @Override protected void onDestroy() {
        if (ui == this) ui = null;
        super.onDestroy();
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        int pad = (int) (16 * getResources().getDisplayMetrics().density);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(pad, pad, pad, pad);
        status = new TextView(this);
        status.setTextSize(18);
        col.addView(status);
        pick = new Button(this);
        pick.setText("Choose disc image (.bin)");
        pick.setVisibility(View.GONE);
        pick.setOnClickListener(new View.OnClickListener() { public void onClick(View v) {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            startActivityForResult(i, PICK);
        } });
        col.addView(pick, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        bar.setVisibility(View.GONE);
        col.addView(bar);
        tv = new TextView(this);
        tv.setTextSize(11);
        sv = new ScrollView(this);
        sv.addView(tv);
        col.addView(sv);
        setContentView(col);
        files = getFilesDir();
        ui = this;
        app = getApplicationContext();
        if (busy.get()) {   /* opened again during a copy or build: show that one */
            tv.setText(logText.toString());
            scrollDown();
            setStatus(stText, stPick, stProg);
            return;
        }
        synchronized (Builder.class) {
            if (logf != null) logf.close();
            logText.setLength(0);
            try { logf = new PrintWriter(new FileWriter(new File(getExternalFilesDir(null), "build.log"))); } catch (IOException e) { logf = null; }
        }
        File so = new File(files, "libmain.so");
        if (so.exists() && !getIntent().getBooleanExtra("rebuild", false)) { startGame(); return; }
        if (!disc().exists()) askDisc("Rugrats: Search for Reptar is built on this phone from your own disc image.\n\n"
            + "Choose the .bin file of the USA version (SLUS-00650, 608 MB). It is copied into the app's folder.");
        else startBuild();
    }

    File disc() { return new File(getExternalFilesDir(null), "rugrats.bin"); }

    void setStatus(final String s, final boolean showPick, final int prog) {
        stText = s; stPick = showPick; stProg = prog;
        if (busy.get()) BuildService.update(s, prog);
        final Builder u = ui;
        if (u == null) return;
        u.runOnUiThread(new Runnable() { public void run() {
            u.status.setText(s);
            u.pick.setVisibility(showPick ? View.VISIBLE : View.GONE);
            u.bar.setVisibility(prog >= 0 ? View.VISIBLE : View.GONE);
            if (prog >= 0) u.bar.setProgress(prog);
        } });
    }

    void askDisc(String why) { setStatus(why, true, -1); }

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

    /* on a worker thread, with busy set; clears it */
    void runBuild() {
        setStatus("Building the game from your disc (about a minute)...", false, -1);
        boolean ok = false;
        try { ok = build(); } catch (Throwable t) { log("CRASH " + t); }
        busy.set(false);
        log(ok ? "BUILD OK" : "BUILD FAILED");
        final Builder u = ui;
        BuildService.end(app);
        if (ok && u != null && u.resumed) u.runOnUiThread(new Runnable() { public void run() { u.startGame(); } });
        else if (ok) {   /* in the background: never jump in front of another app */
            builtWaiting = true;
            setStatus("The game is built. It starts when you come back to this app.", false, -1);
            if (u != null) u.runOnUiThread(new Runnable() { public void run() {
                if (u.resumed && builtWaiting) { builtWaiting = false; u.startGame(); } } });
        }
        else if (badDisc) { askDisc("That disc image is not the USA version of Rugrats: Search for Reptar "
                + "(SLUS-00650), or it is damaged. Choose another .bin file."); }
        else setStatus("The build failed. The log below says why.", false, -1);
    }

    @Override protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req != PICK || res != RESULT_OK || data == null || data.getData() == null) return;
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
        if (name.toLowerCase(Locale.ROOT).endsWith(".cue")) { askDisc("That is the .cue file. Choose the .bin file next to it."); return; }
        if (size >= 0 && size != DISC_BYTES) {
            askDisc("That file is " + size / 1048576 + " MB; the disc image is " + DISC_BYTES / 1048576 + " MB (" + DISC_BYTES
                + " bytes). Choose the .bin of the USA version (SLUS-00650).");
            return;
        }
        if (!busy.compareAndSet(false, true)) return;
        beginWork();
        setStatus("Copying the disc image...", false, 0);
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
                    if (p != last) { last = p; setStatus("Copying the disc image... " + p / 10 + "%", false, p); }
                }
            } catch (Exception e) {
                part.delete();
                busy.set(false);
                BuildService.end(app);
                log("copy failed: " + e);
                askDisc("Could not read that file (" + e.getMessage() + "). Choose it again.");
                return;
            }
            log("copied " + n + " bytes in " + (System.nanoTime() - t0) / 1000000 + " ms");
            if (n != DISC_BYTES) { busy.set(false); BuildService.end(app); askDisc("That file is not the disc image (wrong size). Choose the .bin file."); return; }
            if (!part.renameTo(disc())) { busy.set(false); BuildService.end(app); askDisc("Could not save the disc image in the app's folder."); return; }
            runBuild();   /* busy stays set: no second build can start in between */
        } }).start();
    }

    volatile boolean badDisc;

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
        setStatus("Compiling the game (about 30 seconds)...", false, -1);

        /* compile list (build.py): generated files at -O1 (huge functions), runtime at -O2 */
        List<String[]> js = new ArrayList<>();
        String[] gl = gen.list(); Arrays.sort(gl);
        for (String n : gl) if (n.endsWith(".c")) js.add(new String[] { "-O1", "gen/" + n });
        String[] rl = new File(src, "runtime").list(); Arrays.sort(rl);
        for (String n : rl) if (n.endsWith(".c")) js.add(new String[] { "-O2", "runtime/" + n });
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
                File o = new File(obj, f.getName() + ".o");
                List<String> cmd = new ArrayList<>(Arrays.asList(nld + "/libclang_exe.so",
                    "--target=aarch64-linux-android24", "--sysroot=" + sys, "-resource-dir=" + sys + "/res", "-fPIC",
                    "-std=c11", "-I", src + "/runtime", "-I", src + "/gen", "-I", src + "/shaders", "-I", src + "/sdlinc",
                    "-w", "-fwrapv", "-fno-strict-aliasing", j[0], "-DPLAT_POSIX", "-pthread", "-DPLAT_NO_D3D11",
                    "-DPLAT_SDLGPU", "-c", f.toString(), "-o", o.toString()));
                try {
                    Object[] rr = Builder.this.run(cmd);
                    if ((int) rr[0] != 0) { fails.incrementAndGet(); log("  " + f.getName() + " FAILED\n" + rr[1]); }
                    else { objs.add(o.toString()); log("  " + f.getName() + " " + (System.nanoTime() - s) / 1000000 + " ms"); }
                } catch (Exception e) { fails.incrementAndGet(); log("  " + f.getName() + " " + e); }
                int k = done.incrementAndGet();
                setStatus("Compiling the game... " + k + " of " + njobs + " files", false, k * 1000 / njobs);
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
