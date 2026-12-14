package recomp.rugrats;

import android.os.Bundle;
import android.system.Os;
import org.libsdl.app.SDLActivity;

/* SDL's activity, running SDL_main from the libmain.so the Builder made in the app's private files folder.
   Test: extra "env" = "NAME=value;NAME=value" sets environment variables first (RUGRATS_TEST and such). */
public class Game extends SDLActivity {
    static volatile boolean started;   /* the game ran in this process (Builder restarts it after a save import) */
    @Override protected void onCreate(Bundle b) {
        started = true;
        String env = getIntent().getStringExtra("env");
        if (env != null) for (String kv : env.split(";")) {
            int i = kv.indexOf('=');
            if (i > 0) try { Os.setenv(kv.substring(0, i), kv.substring(i + 1), true); } catch (Exception e) { }
        }
        super.onCreate(b);
    }
    @Override protected String[] getLibraries() { return new String[] { "SDL3" }; }
    @Override protected String getMainSharedObject() { return getFilesDir() + "/libmain.so"; }
}
