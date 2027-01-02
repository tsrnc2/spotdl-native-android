package com.local.audioconvtest;

import android.content.Context;
import android.media.MediaPlayer;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** What the emulator checks (Main) and the phone test (PhoneTest) share. */
final class Tools {
    static final String[][] KINDS = {
            {"128k.mp3", "-codec:a", "libmp3lame", "-b:a", "128k"},
            {"vbr5.mp3", "-codec:a", "libmp3lame", "-q:a", "5"},
            {"aac.m4a", "-codec:a", "aac", "-b:a", "128k"},
            {"copy.m4a", "-vn", "-c:a", "copy"},
            {"pcm.wav", "-codec:a", "pcm_s16le", "-b:a", "128k"},
    };

    private Tools() {
    }

    static final class Result {
        int code;
        String output;
    }

    static Process start(Context context, String socket, File input, File output, String[] kind) throws IOException {
        String libraries = context.getApplicationInfo().nativeLibraryDir;
        List<String> command = new ArrayList<>(Arrays.asList(libraries + "/libaudioconv.so", "-nostdin", "-y", "-i",
                input.getPath(), "-movflags", "+faststart", "-v", "debug", "-progress", "-", "-nostats"));
        command.addAll(Arrays.asList(kind).subList(1, kind.length));
        command.add(output.getPath());
        ProcessBuilder builder = new ProcessBuilder(command);
        builder.environment().put("LD_LIBRARY_PATH", libraries);
        builder.environment().put("AUDIOCONV_CODEC_SOCKET", socket);
        return builder.redirectErrorStream(true).start();
    }

    static Result run(Context context, String socket, File input, File output, String[] kind) throws Exception {
        Process process = start(context, socket, input, output, kind);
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

    static void copyAsset(Context context, String name, File target) throws IOException {
        try (InputStream in = context.getAssets().open(name); OutputStream out = new FileOutputStream(target)) {
            byte[] buffer = new byte[65536];
            for (int n; (n = in.read(buffer)) > 0; ) {
                out.write(buffer, 0, n);
            }
        }
    }

    /** Plays the last three seconds, to the end. */
    static String play(File file) {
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
