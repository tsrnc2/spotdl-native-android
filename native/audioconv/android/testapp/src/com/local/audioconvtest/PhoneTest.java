package com.local.audioconvtest;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.media.MediaPlayer;
import android.os.Build;
import android.os.Bundle;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import com.local.spotdlnative.AudioCodecServer;

import java.io.File;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;

/**
 * The same conversions on a real phone, with the result on the screen. It is a separate app and
 * touches nothing of spotDL's. It needs no permission and no network.
 */
public class PhoneTest extends Activity {
    private static final double MAX_LENGTH_DIFFERENCE_MS = 50;
    private static final double MIN_LIKENESS = 0.9;
    private static final List<String> LISTEN = Arrays.asList("mp3", "m4a", "wav");

    private static final int GREEN = Color.rgb(20, 120, 50);
    private static final int RED = Color.rgb(180, 30, 30);

    private final StringBuilder details = new StringBuilder();
    private TextView verdict;
    private TextView log;
    private Button copy;
    private Button again;
    private LinearLayout listen;
    private MediaPlayer player;
    private int passed;
    private int failed;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        int space = Math.round(16 * getResources().getDisplayMetrics().density);
        LinearLayout column = new LinearLayout(this);
        column.setOrientation(LinearLayout.VERTICAL);
        column.setPadding(space, space, space, space);
        verdict = text(column, "Testing. Please keep this screen open.", 22);
        verdict.setTypeface(Typeface.DEFAULT_BOLD);
        listen = new LinearLayout(this);
        listen.setVisibility(View.GONE);
        column.addView(listen);
        for (String format : LISTEN) {
            button(listen, "Play " + format, () -> playTune(format));
        }
        LinearLayout actions = new LinearLayout(this);
        column.addView(actions);
        copy = button(actions, "Copy results", this::copyResults);
        again = button(actions, "Run again", this::start);
        log = text(column, "", 13);
        log.setTextIsSelectable(true);
        ScrollView scroll = new ScrollView(this);
        scroll.addView(column);
        scroll.setFitsSystemWindows(true);
        setContentView(scroll);
        start();
    }

    @Override
    protected void onDestroy() {
        stopTune();
        super.onDestroy();
        // The next start begins a new test instead of meeting a half-finished one.
        if (isFinishing()) {
            System.exit(0);
        }
    }

    private TextView text(LinearLayout parent, String value, int size) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextSize(size);
        parent.addView(view);
        return view;
    }

    private Button button(LinearLayout parent, String label, Runnable action) {
        Button view = new Button(this);
        view.setText(label);
        view.setAllCaps(false);
        view.setOnClickListener(v -> action.run());
        parent.addView(view);
        return view;
    }

    // --- the test, on its own thread

    private void start() {
        stopTune();
        details.setLength(0);
        passed = 0;
        failed = 0;
        log.setText("");
        verdict.setText("Testing. Please keep this screen open.");
        verdict.setTextColor(log.getCurrentTextColor());
        listen.setVisibility(View.GONE);
        copy.setEnabled(false);
        again.setEnabled(false);
        new Thread(() -> {
            try {
                test();
            } catch (Throwable exc) {
                line(false, "The test itself stopped: " + exc);
            }
            runOnUiThread(this::finished);
        }).start();
    }

    private void finished() {
        boolean good = failed == 0 && passed > 0;
        verdict.setText(good ? "All " + passed + " checks passed" : failed + " of " + (passed + failed) + " checks failed");
        verdict.setTextColor(good ? GREEN : RED);
        boolean all = true;
        for (String format : LISTEN) {
            all &= tune(format).isFile();
        }
        listen.setVisibility(all ? View.VISIBLE : View.GONE);
        copy.setEnabled(true);
        again.setEnabled(true);
    }

    private void note(String text) {
        runOnUiThread(() -> {
            details.append(text).append('\n');
            log.setText(details);
        });
    }

    private void line(boolean ok, String text) {
        runOnUiThread(() -> {
            if (ok) {
                passed++;
            } else {
                failed++;
            }
        });
        note((ok ? "ok: " : "FAILED: ") + text);
    }

    private void test() throws Exception {
        note(Build.MANUFACTURER + " " + Build.MODEL + ", Android " + Build.VERSION.RELEASE + " (API "
                + Build.VERSION.SDK_INT + "), " + Build.SUPPORTED_ABIS[0]);
        File work = new File(getFilesDir(), "phone");
        deleteAll(work);
        if (!work.mkdirs()) {
            throw new IllegalStateException("no room for the test files");
        }
        try (AudioCodecServer server = new AudioCodecServer(new File(getFilesDir(), "codec.sock"))) {
            for (String name : getAssets().list("samples")) {
                File input = new File(work, name);
                Tools.copyAsset(this, "samples/" + name, input);
                if (name.startsWith("7-")) {
                    song(server, work, input);
                } else {
                    compare(server, work, input);
                }
            }
            File source = new File(work, "tune-source.m4a");
            Tools.copyAsset(this, "listen/tune.m4a", source);
            for (String format : LISTEN) {
                String[] kind = Tools.KINDS[format.equals("mp3") ? 0 : format.equals("m4a") ? 2 : 4];
                Tools.Result result = Tools.run(this, server.socketPath(), source, tune(format), kind);
                line(result.code == 0, "tune to " + format + problem(result));
            }
        }
    }

    private static String problem(Tools.Result result) {
        if (result.code == 0) {
            return "";
        }
        int at = result.output.indexOf("audioconv: error:");
        return ", exit " + result.code + ": " + (at < 0 ? result.output : result.output.substring(at)).trim();
    }

    /** Converts one short sample to every format and holds each file against FFmpeg's. */
    private void compare(AudioCodecServer server, File work, File input) throws Exception {
        String name = input.getName();
        File wav = new File(work, name + "__pcm.wav");
        Tools.Result result = Tools.run(this, server.socketPath(), input, wav, Tools.KINDS[4]);
        if (result.code != 0) {
            line(false, name + " to wav" + problem(result));
            return;
        }
        Sound source = Sound.decode(wav);
        String played = Tools.play(wav);
        line(played.startsWith("ok"), name + " to wav, " + (played.startsWith("ok") ? "plays to the end" : played));

        for (String[] kind : Tools.KINDS) {
            if (kind[0].equals("pcm.wav") || (kind[0].startsWith("copy") && !name.endsWith(".m4a"))) {
                continue;
            }
            String what = name + " to " + kind[0];
            File ours = new File(work, name + "__" + kind[0]);
            File ffmpegs = new File(work, "ffmpeg-" + ours.getName());
            Tools.copyAsset(this, "ffmpeg/" + ours.getName(), ffmpegs);
            result = Tools.run(this, server.socketPath(), input, ours, kind);
            if (result.code != 0) {
                line(false, what + problem(result));
                continue;
            }
            int difference = length(ours) - length(ffmpegs);
            Sound.Match match = source.compare(Sound.decode(ours));
            Sound.Match reference = source.compare(Sound.decode(ffmpegs));
            // Some Android versions play the encoder's start samples of any m4a, FFmpeg's included.
            boolean startPlayed = reference.late >= 1000;
            boolean placed = Math.abs(match.late) <= 2 || (startPlayed && match.late > 0 && match.late <= 2050);
            played = Tools.play(ours);
            StringBuilder problems = new StringBuilder();
            if (Math.abs(difference) > MAX_LENGTH_DIFFERENCE_MS) {
                problems.append(", length");
            }
            if (match.likeness < MIN_LIKENESS || reference.likeness < MIN_LIKENESS) {
                problems.append(", sound");
            }
            if (!placed) {
                problems.append(", start");
            }
            if (match.missing > source.rate / 100) {
                problems.append(", end");
            }
            if (!played.startsWith("ok")) {
                problems.append(", playing: ").append(played);
            }
            line(problems.length() == 0, String.format(Locale.US,
                    "%s, %+d ms to FFmpeg's, likeness %.3f (%.3f), start %+d (%+d)%s", what, difference, match.likeness,
                    reference.likeness, match.late, reference.late, problems.length() == 0 ? "" : ", wrong" + problems));
        }
    }

    /** A track as long as a song, for the speed. */
    private void song(AudioCodecServer server, File work, File input) throws Exception {
        for (String[] kind : Tools.KINDS) {
            if (kind[0].startsWith("copy")) {
                continue;
            }
            File output = new File(work, input.getName() + "__" + kind[0]);
            long start = System.nanoTime();
            Tools.Result result = Tools.run(this, server.socketPath(), input, output, kind);
            double seconds = (System.nanoTime() - start) / 1e9;
            String played = result.code == 0 ? Tools.play(output) : "";
            boolean ok = played.startsWith("ok");
            line(ok, String.format(Locale.US, "4-minute track to %s in %.1f seconds%s", kind[0], seconds,
                    ok ? "" : result.code == 0 ? ", " + played : problem(result)));
            output.delete();
        }
    }

    private static int length(File file) throws Exception {
        MediaPlayer player = new MediaPlayer();
        try {
            player.setDataSource(file.getPath());
            player.prepare();
            return player.getDuration();
        } finally {
            player.release();
        }
    }

    private static void deleteAll(File directory) {
        File[] files = directory.listFiles();
        if (files != null) {
            for (File file : files) {
                file.delete();
            }
        }
        directory.delete();
    }

    // --- buttons

    private File tune(String format) {
        return new File(getFilesDir(), "phone/tune." + format);
    }

    private void playTune(String format) {
        stopTune();
        player = new MediaPlayer();
        try {
            player.setDataSource(tune(format).getPath());
            player.prepare();
            player.start();
        } catch (Exception exc) {
            note("FAILED: playing the tune as " + format + ": " + exc);
        }
    }

    private void stopTune() {
        if (player != null) {
            player.release();
            player = null;
        }
    }

    private void copyResults() {
        ClipboardManager clipboard = (ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
        clipboard.setPrimaryClip(ClipData.newPlainText("spotDL converter test", verdict.getText() + "\n" + details));
        copy.setText("Copied");
    }
}
