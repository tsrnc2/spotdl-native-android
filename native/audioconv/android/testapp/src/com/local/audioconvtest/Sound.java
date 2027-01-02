package com.local.audioconvtest;

import android.media.MediaCodec;
import android.media.MediaExtractor;
import android.media.MediaFormat;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.ShortBuffer;
import java.util.Arrays;

/** A file decoded by the phone, mixed to one channel, for comparing two files. Test only. */
final class Sound {
    private static final int SEARCH = 4000; // samples
    private static final int WINDOW = 8192;

    final float[] samples;
    final int rate;

    private Sound(float[] samples, int rate) {
        this.samples = samples;
        this.rate = rate;
    }

    static Sound decode(File file) throws IOException {
        MediaExtractor extractor = new MediaExtractor();
        MediaCodec codec = null;
        try {
            extractor.setDataSource(file.getPath());
            MediaFormat format = extractor.getTrackFormat(0);
            extractor.selectTrack(0);
            codec = MediaCodec.createDecoderByType(format.getString(MediaFormat.KEY_MIME));
            codec.configure(format, null, null, 0);
            codec.start();
            float[] out = new float[1 << 20];
            int count = 0;
            boolean inputDone = false;
            MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
            long lastOutput = System.nanoTime();
            while (true) {
                int in;
                while (!inputDone && (in = codec.dequeueInputBuffer(0)) >= 0) {
                    int size = extractor.readSampleData(codec.getInputBuffer(in), 0);
                    inputDone = size < 0;
                    codec.queueInputBuffer(in, 0, Math.max(size, 0), inputDone ? 0 : extractor.getSampleTime(),
                            inputDone ? MediaCodec.BUFFER_FLAG_END_OF_STREAM : 0);
                    extractor.advance();
                }
                int index = codec.dequeueOutputBuffer(info, 2000);
                if (index < 0) {
                    if (System.nanoTime() - lastOutput > 20_000_000_000L) {
                        throw new IOException("the phone's decoder stopped on " + file.getName());
                    }
                    continue;
                }
                lastOutput = System.nanoTime();
                format = codec.getOutputFormat(index);
                int channels = format.getInteger(MediaFormat.KEY_CHANNEL_COUNT);
                ByteBuffer buffer = codec.getOutputBuffer(index);
                buffer.position(info.offset).limit(info.offset + info.size);
                ShortBuffer pcm = buffer.slice().order(ByteOrder.nativeOrder()).asShortBuffer();
                int frames = pcm.remaining() / channels;
                if (count + frames > out.length) {
                    out = Arrays.copyOf(out, Math.max(2 * out.length, count + frames));
                }
                for (int i = 0; i < frames; i++) {
                    float sum = 0;
                    for (int c = 0; c < channels; c++) {
                        sum += pcm.get();
                    }
                    out[count++] = sum / channels;
                }
                codec.releaseOutputBuffer(index, false);
                if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) {
                    return new Sound(Arrays.copyOf(out, count), format.getInteger(MediaFormat.KEY_SAMPLE_RATE));
                }
            }
        } finally {
            if (codec != null) {
                codec.release();
            }
            extractor.release();
        }
    }

    static final class Match {
        int late;       // samples the other sound starts later than this one
        double likeness; // 1 is identical
        int missing;    // samples of this one that the other does not reach at the end
    }

    /** Compares near the middle and near the end, so a sound that drifts or stops does not pass. */
    Match compare(Sound other) {
        Match match = new Match();
        int middle = samples.length / 2;
        match.likeness = -1;
        for (int shift = -SEARCH; shift <= SEARCH; shift++) {
            double likeness = likeness(other, middle, shift);
            if (likeness > match.likeness) {
                match.likeness = likeness;
                match.late = shift;
            }
        }
        match.missing = Math.max(0, samples.length + match.late - other.samples.length);
        int end = samples.length - WINDOW - Math.max(0, match.missing) - 1;
        match.likeness = Math.min(match.likeness, likeness(other, end, match.late));
        return match;
    }

    private double likeness(Sound other, int start, int shift) {
        if (start < 0 || start + shift < 0 || start + WINDOW > samples.length
                || start + shift + WINDOW > other.samples.length) {
            return -1;
        }
        double product = 0;
        double ours = 0;
        double theirs = 0;
        for (int i = start; i < start + WINDOW; i++) {
            float a = samples[i];
            float b = other.samples[i + shift];
            product += a * b;
            ours += a * a;
            theirs += b * b;
        }
        return product / Math.sqrt(ours * theirs + 1e-9);
    }
}
