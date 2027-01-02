package com.local.audioconvtest;

import android.app.Activity;
import android.os.Build;
import android.os.Bundle;

import com.local.spotdlnative.AudioCodecServer;

import java.io.File;
import java.io.FileWriter;
import java.io.IOException;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Test only, never part of the app. "convert" starts libaudioconv.so the way spotDL starts FFmpeg,
 * with the real codec server in this process. "play" plays files with the system's MediaPlayer.
 */
public class Main extends Activity {
    private static final AtomicBoolean STARTED = new AtomicBoolean();

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        // Android may create the screen again, for example when a setting changes during
        // start-up. A second run would write the same files as the first.
        if (!STARTED.compareAndSet(false, true)) {
            return;
        }
        String mode = getIntent().getStringExtra("mode");
        new Thread(() -> work(mode)).start();
    }

    private void work(String mode) {
        File log = new File(getFilesDir(), mode + ".txt");
        try (PrintWriter out = new PrintWriter(new FileWriter(log), true)) {
            try {
                out.println("Android " + Build.VERSION.RELEASE + ", API " + Build.VERSION.SDK_INT + ", "
                        + Build.SUPPORTED_ABIS[0]);
                boolean good = mode.equals("play") ? play(out) : convert(out);
                out.println(good ? "DONE PASS" : "DONE FAIL");
            } catch (Throwable exc) {
                exc.printStackTrace(out);
                out.println("DONE FAIL");
            }
        } catch (IOException exc) {
            android.util.Log.e("audioconvtest", "no log", exc);
        }
    }

    // --- convert

    private boolean convert(PrintWriter out) throws Exception {
        File samples = new File(getFilesDir(), "samples");
        File converted = new File(getFilesDir(), "converted");
        samples.mkdirs();
        converted.mkdirs();
        boolean good = true;
        AudioCodecServer server = new AudioCodecServer(new File(getFilesDir(), "codec.sock"));
        for (String name : getAssets().list("samples")) {
            File input = new File(samples, name);
            Tools.copyAsset(this, "samples/" + name, input);
            for (String[] kind : Tools.KINDS) {
                if (kind[0].startsWith("copy") && !name.endsWith(".m4a")) {
                    continue;
                }
                long start = System.nanoTime();
                File output = new File(converted, name + "__" + kind[0]);
                Tools.Result result = Tools.run(this, server.socketPath(), input, output, kind);
                boolean ok = result.code == 0 && result.output.contains("out_time=");
                good &= ok;
                out.printf("%s %s %s: exit %d, %d ms%n", ok ? "ok" : "FAIL", name, kind[0], result.code,
                        (System.nanoTime() - start) / 1_000_000);
                if (!ok) {
                    out.println(result.output);
                }
            }
        }
        good &= report(out, "sessions closed", idle(server), "active " + server.activeSessions());

        File song = new File(samples, "7-opus-song-length.webm");
        File broken = new File(converted, "broken.mp3");
        Process killed = Tools.start(this, server.socketPath(), song, broken, Tools.KINDS[0]);
        Thread.sleep(1500);
        int during = server.activeSessions();
        killed.destroy();
        killed.waitFor();
        good &= report(out, "killed program frees its codec", during == 1 && idle(server) && !broken.exists(),
                "active " + during + ", then " + server.activeSessions());
        new File(converted, "broken.mp3.part").delete();

        server.close();
        Tools.Result result = Tools.run(this, server.socketPath(), song, broken, Tools.KINDS[0]);
        good &= report(out, "no server", result.code == 3 && !broken.exists(), result.output.trim());
        // The app's process can be replaced while its old socket file is still there.
        try (AudioCodecServer first = new AudioCodecServer(new File(getFilesDir(), "codec.sock"));
             AudioCodecServer second = new AudioCodecServer(new File(getFilesDir(), "codec.sock"))) {
            File small = new File(samples, "5-opus-24000-mono.webm");
            result = Tools.run(this, second.socketPath(), small, broken, Tools.KINDS[0]);
            good &= report(out, "socket file is replaced", result.code == 0 && broken.delete(), "exit " + result.code);
        }
        return good;
    }

    private static boolean report(PrintWriter out, String what, boolean ok, String detail) {
        out.println((ok ? "ok " : "FAIL ") + what + ": " + detail);
        return ok;
    }

    private static boolean idle(AudioCodecServer server) throws InterruptedException {
        for (int i = 0; i < 100 && server.activeSessions() > 0; i++) {
            Thread.sleep(50);
        }
        return server.activeSessions() == 0;
    }

    // --- play

    private boolean play(PrintWriter out) throws Exception {
        List<String> lines = Collections.synchronizedList(new ArrayList<>());
        ExecutorService pool = Executors.newFixedThreadPool(4);
        File[] files = new File(getFilesDir(), "tagged").listFiles();
        Arrays.sort(files);
        for (File file : files) {
            pool.execute(() -> lines.add(Tools.play(file)));
        }
        pool.shutdown();
        boolean finished = pool.awaitTermination(5, TimeUnit.MINUTES);
        boolean good = finished && files.length > 0 && lines.size() == files.length;
        Collections.sort(lines);
        for (String line : lines) {
            out.println(line);
            good &= line.startsWith("ok");
        }
        return good;
    }
}
