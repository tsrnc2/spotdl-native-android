package com.local.audioconvtest;

import android.app.Activity;
import android.media.MediaPlayer;
import android.os.Build;
import android.os.Bundle;

import com.local.spotdlnative.AudioCodecServer;

import java.io.BufferedReader;
import java.io.DataInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.PrintWriter;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.CountDownLatch;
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
    private static final String[][] KINDS = {
            {"128k.mp3", "-codec:a", "libmp3lame", "-b:a", "128k"},
            {"vbr5.mp3", "-codec:a", "libmp3lame", "-q:a", "5"},
            {"aac.m4a", "-codec:a", "aac", "-b:a", "128k"},
            {"copy.m4a", "-vn", "-c:a", "copy"},
            {"pcm.wav", "-codec:a", "pcm_s16le", "-b:a", "128k"},
            {"opus.opus", "-c:a", "libopus", "-b:a", "128k"},
            {"stream.opus", "-vn", "-c:a", "copy", "-b:a", "128k"},
            {"vorbis.ogg", "-codec:a", "libvorbis", "-b:a", "128k"},
            {"vorbis5.ogg", "-codec:a", "libvorbis", "-q:a", "5"},
            {"flac.flac", "-codec:a", "flac", "-sample_fmt", "s16", "-b:a", "128k"},
    };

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
            copyAsset("samples/" + name, input);
            for (String[] kind : KINDS) {
                // spotDL's rules, as in compare.py: webm is copied to opus and never encoded.
                boolean webm = name.endsWith(".webm");
                if (webm ? kind[0].startsWith("copy") || kind[0].startsWith("opus") : kind[0].startsWith("stream")) {
                    continue;
                }
                long start = System.nanoTime();
                Result result = run(server.socketPath(), input, new File(converted, name + "__" + kind[0]), kind);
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
        Process killed = start(server.socketPath(), song, broken, KINDS[0]);
        Thread.sleep(1500);
        int during = server.activeSessions();
        killed.destroy();
        killed.waitFor();
        good &= report(out, "killed program frees its codec", during == 1 && idle(server) && !broken.exists(),
                "active " + during + ", then " + server.activeSessions());
        new File(converted, "broken.mp3.part").delete();

        // The longest file name Android allows: 255 bytes.
        char[] letters = new char[251];
        Arrays.fill(letters, 'a');
        File aac = new File(samples, "1-aac-44100-stereo.m4a");
        File longest = new File(getFilesDir(), new String(letters) + ".mp3");
        Result result = run(server.socketPath(), aac, longest, KINDS[0]);
        good &= report(out, "longest file name", result.code == 0 && longest.delete(), "exit " + result.code);

        // A file that claims far more audio than it holds.
        File damaged = new File(getFilesDir(), "damaged.m4a");
        claimLength(new File(samples, "6-aac-44100-no-edit-list.m4a"), damaged);
        for (String[] kind : KINDS) {
            if (kind[0].startsWith("stream")) {
                continue;
            }
            File target = new File(converted, "damaged-" + kind[0]);
            result = run(server.socketPath(), damaged, target, kind);
            good &= report(out, "damaged length, " + kind[0],
                    result.code == 1 && result.output.contains("100 hours") && !target.exists(), result.output.trim());
        }

        server.close();
        result = run(server.socketPath(), song, broken, KINDS[0]);
        good &= report(out, "no server", result.code == 3 && !broken.exists(), result.output.trim());
        // The app's process can be replaced while its old socket file is still there.
        try (AudioCodecServer first = new AudioCodecServer(new File(getFilesDir(), "codec.sock"));
             AudioCodecServer second = new AudioCodecServer(new File(getFilesDir(), "codec.sock"))) {
            File small = new File(samples, "5-opus-24000-mono.webm");
            result = run(second.socketPath(), small, broken, KINDS[0]);
            good &= report(out, "socket file is replaced", result.code == 0 && broken.delete(), "exit " + result.code);
        }
        return good;
    }

    /** Copies an m4a file with its packet duration ('stts' box) set to 2^31. */
    private static void claimLength(File source, File target) throws IOException {
        byte[] data = new byte[(int) source.length()];
        try (DataInputStream in = new DataInputStream(new FileInputStream(source))) {
            in.readFully(data);
        }
        int at = new String(data, StandardCharsets.ISO_8859_1).indexOf("stts");
        if (at < 0) {
            throw new IOException("no 'stts' box");
        }
        data[at + 16] = (byte) 0x80;
        try (OutputStream out = new FileOutputStream(target)) {
            out.write(data);
        }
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

    private static final class Result {
        int code;
        String output;
    }

    private Process start(String socket, File input, File output, String[] kind) throws IOException {
        String libraries = getApplicationInfo().nativeLibraryDir;
        List<String> command = new ArrayList<>(Arrays.asList(libraries + "/libaudioconv.so", "-nostdin", "-y", "-i",
                input.getPath(), "-movflags", "+faststart", "-v", "debug", "-progress", "-", "-nostats"));
        command.addAll(Arrays.asList(kind).subList(1, kind.length));
        command.add(output.getPath());
        ProcessBuilder builder = new ProcessBuilder(command);
        builder.environment().put("LD_LIBRARY_PATH", libraries);
        builder.environment().put("AUDIOCONV_CODEC_SOCKET", socket);
        return builder.redirectErrorStream(true).start();
    }

    private Result run(String socket, File input, File output, String[] kind) throws Exception {
        Process process = start(socket, input, output, kind);
        Result result = new Result();
        StringBuilder text = new StringBuilder();
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(process.getInputStream()))) {
            for (String line; (line = reader.readLine()) != null; ) {
                text.append(line).append('\n');
            }
        }
        result.code = process.waitFor();
        result.output = text.toString();
        return result;
    }

    private void copyAsset(String name, File target) throws IOException {
        try (InputStream in = getAssets().open(name); OutputStream out = new FileOutputStream(target)) {
            byte[] buffer = new byte[65536];
            for (int n; (n = in.read(buffer)) > 0; ) {
                out.write(buffer, 0, n);
            }
        }
    }

    // --- play

    private boolean play(PrintWriter out) throws Exception {
        List<String> lines = Collections.synchronizedList(new ArrayList<>());
        ExecutorService pool = Executors.newFixedThreadPool(4);
        File[] files = new File(getFilesDir(), "tagged").listFiles();
        Arrays.sort(files);
        for (File file : files) {
            pool.execute(() -> lines.add(play(file)));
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

    /** Plays the last three seconds, to the end. */
    private static String play(File file) {
        MediaPlayer player = new MediaPlayer();
        CountDownLatch sought = new CountDownLatch(1);
        CountDownLatch completed = new CountDownLatch(1);
        String[] error = {null};
        try {
            player.setOnSeekCompleteListener(p -> sought.countDown());
            player.setOnCompletionListener(p -> completed.countDown());
            player.setOnErrorListener((p, what, extra) -> {
                error[0] = "error " + what + "/" + extra;
                return false;
            });
            player.setDataSource(file.getPath());
            player.prepare();
            int duration = player.getDuration();
            player.setVolume(0, 0);
            player.seekTo(Math.max(0, duration - 3000));
            if (!sought.await(20, TimeUnit.SECONDS)) {
                return "FAIL " + file.getName() + ": seek";
            }
            player.start();
            boolean done = completed.await(40, TimeUnit.SECONDS) && error[0] == null;
            int position = player.getCurrentPosition();
            // Seeking in an MP3 goes by a table in steps of 1 percent, so the position is that
            // rough in long files. The files named ffmpeg-* are FFmpeg's own, for comparison.
            int tolerance = file.getName().endsWith(".mp3") ? Math.max(400, duration / 100) : 400;
            boolean atEnd = Math.abs(position - duration) < tolerance;
            return (done && atEnd ? "ok " : "FAIL ") + file.getName() + ": length " + duration + " ms, stopped at "
                    + position + " ms" + (error[0] == null ? "" : ", " + error[0]);
        } catch (Exception exc) {
            return "FAIL " + file.getName() + ": " + exc;
        } finally {
            player.release();
        }
    }
}
