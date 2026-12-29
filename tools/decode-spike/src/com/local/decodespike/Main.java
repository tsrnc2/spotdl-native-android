package com.local.decodespike;

import android.app.Activity;
import android.media.MediaCodec;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import android.os.Build;
import android.os.Bundle;
import java.io.*;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** Throwaway: runs libdecspike.so the way spotDL runs libffmpeg.so, then the Java fallback on the same files. */
public class Main extends Activity {
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        new Thread(this::work).start();
    }

    private void work() {
        File dir = getFilesDir();
        try (PrintWriter log = new PrintWriter(new FileWriter(new File(dir, "result.txt")), true)) {
            log.println("api=" + Build.VERSION.SDK_INT + " release=" + Build.VERSION.RELEASE
                    + " abi=" + Build.SUPPORTED_ABIS[0] + " build=" + Build.FINGERPRINT);
            String lib = getApplicationInfo().nativeLibraryDir;
            for (String name : getAssets().list("samples")) {
                File in = new File(dir, name);
                try (InputStream i = getAssets().open("samples/" + name); OutputStream o = new FileOutputStream(in)) {
                    byte[] buf = new byte[65536];
                    for (int n; (n = i.read(buf)) > 0; ) o.write(buf, 0, n);
                }
                run(log, lib, in, "native");
                run(log, lib, in, "pool");
                log.println("== java " + name);
                try { log.println(java(in, new File(dir, name + ".java.wav"))); }
                catch (Exception e) { log.println("FAIL java " + e); }
            }
            log.println("DONE");
        } catch (Exception e) { android.util.Log.e("decodespike", "failed", e); }
    }

    private static void run(PrintWriter log, String lib, File in, String route) {
        java.util.List<String> cmd = new java.util.ArrayList<>(java.util.Arrays.asList(
                lib + "/libdecspike.so", in.getPath(), in.getPath() + "." + route + ".wav"));
        if (route.equals("pool")) cmd.add("pool");
        log.println("== " + route + " " + in.getName() + ": " + cmd);
        try {
            ProcessBuilder pb = new ProcessBuilder(cmd);
            pb.environment().put("LD_LIBRARY_PATH", lib);
            pb.redirectErrorStream(true);
            Process p = pb.start();
            BufferedReader r = new BufferedReader(new InputStreamReader(p.getInputStream()));
            for (String l; (l = r.readLine()) != null; ) log.println(l);
            log.println("exit=" + p.waitFor());
        } catch (Exception e) { log.println("FAIL spawn " + e); }
    }

    private static String java(File in, File out) throws Exception {
        MediaExtractor ex = new MediaExtractor();
        ex.setDataSource(in.getPath());
        MediaFormat f = ex.getTrackFormat(0);
        ex.selectTrack(0);
        MediaCodec c = MediaCodec.createDecoderByType(f.getString(MediaFormat.KEY_MIME));
        c.configure(f, null, null, 0);
        c.start();
        ByteArrayOutputStream pcm = new ByteArrayOutputStream();
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        boolean inDone = false, outDone = false;
        long t0 = System.currentTimeMillis();
        while (!outDone) {
            if (System.currentTimeMillis() - t0 > 60000) throw new IOException("timeout");
            if (!inDone) {
                int i = c.dequeueInputBuffer(5000);
                if (i >= 0) {
                    int n = ex.readSampleData(c.getInputBuffer(i), 0);
                    inDone = n < 0;
                    c.queueInputBuffer(i, 0, Math.max(n, 0), inDone ? 0 : ex.getSampleTime(),
                            inDone ? MediaCodec.BUFFER_FLAG_END_OF_STREAM : 0);
                    ex.advance();
                }
            }
            int o = c.dequeueOutputBuffer(info, 5000);
            if (o >= 0) {
                byte[] b = new byte[info.size];
                ByteBuffer bb = c.getOutputBuffer(o);
                bb.position(info.offset);
                bb.get(b);
                pcm.write(b);
                outDone = (info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0;
                c.releaseOutputBuffer(o, false);
            } else if (o == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) f = c.getOutputFormat();
        }
        int rate = f.getInteger(MediaFormat.KEY_SAMPLE_RATE), ch = f.getInteger(MediaFormat.KEY_CHANNEL_COUNT);
        c.release();
        ex.release();
        ByteBuffer h = ByteBuffer.allocate(44).order(ByteOrder.LITTLE_ENDIAN);
        h.put("RIFF".getBytes()).putInt(36 + pcm.size()).put("WAVEfmt ".getBytes()).putInt(16)
                .putShort((short) 1).putShort((short) ch).putInt(rate).putInt(rate * ch * 2)
                .putShort((short) (ch * 2)).putShort((short) 16).put("data".getBytes()).putInt(pcm.size());
        try (FileOutputStream w = new FileOutputStream(out)) { w.write(h.array()); pcm.writeTo(w); }
        return "OK rate=" + rate + " channels=" + ch + " frames=" + pcm.size() / 2 / ch;
    }
}
