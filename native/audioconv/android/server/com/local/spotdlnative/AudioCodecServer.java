package com.local.spotdlnative;

import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Process;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.Closeable;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Lends Android's audio decoders and AAC encoder to audioconv, the converter program that spotDL starts.
 *
 * <p>The program cannot use MediaCodec itself on every Android version, so it connects here. One
 * connection is one codec. The messages are described in native/audioconv/src/codec_client.hpp.
 * The server never opens files: it only sees the packets and samples it is sent. It listens on a
 * socket file in the app's private storage and refuses other users of the device.
 */
public final class AudioCodecServer implements Closeable {
    private static final String TAG = "AudioCodecServer";
    private static final int PROTOCOL_VERSION = 1;
    private static final int MAX_MESSAGE = 16 << 20;
    private static final int MAX_SESSIONS = 8;
    private static final int SOCKET_TIMEOUT_MS = 60_000;
    private static final int CODEC_STALL_S = 30;
    private static final int PCM_16BIT = 2; // AudioFormat.ENCODING_PCM_16BIT

    /**
     * Samples that Android's own AAC encoder puts before the track. MediaCodec does not report it;
     * the emulator tests measure it on every version they run.
     */
    private static final int AAC_ENCODER_DELAY = 2048;

    private final File path;
    private final LocalSocket bound = new LocalSocket();
    private final LocalServerSocket server;
    private final AtomicInteger sessions = new AtomicInteger();
    private volatile boolean closed;

    /** Listens on {@code path}, replacing a socket left there by an earlier process. */
    public AudioCodecServer(File path) throws IOException {
        this.path = path;
        if (path.exists() && !path.delete()) {
            throw new IOException("Unable to replace " + path);
        }
        bound.bind(new LocalSocketAddress(path.getPath(), LocalSocketAddress.Namespace.FILESYSTEM));
        server = new LocalServerSocket(bound.getFileDescriptor());
        Thread thread = new Thread(this::accept, "audio-codec-server");
        thread.setDaemon(true);
        thread.start();
    }

    /** The value for audioconv's AUDIOCONV_CODEC_SOCKET. */
    public String socketPath() {
        return path.getPath();
    }

    /** Codecs in use now. */
    public int activeSessions() {
        return sessions.get();
    }

    @Override
    public void close() throws IOException {
        closed = true;
        try {
            Os.shutdown(bound.getFileDescriptor(), OsConstants.SHUT_RDWR); // wakes accept()
        } catch (Exception ignored) {
        }
        bound.close();
        path.delete();
    }

    private void accept() {
        while (!closed) {
            final LocalSocket socket;
            try {
                socket = server.accept();
            } catch (IOException exc) {
                if (!closed) {
                    Log.e(TAG, "Stopped listening", exc);
                }
                return;
            }
            Thread thread = new Thread(() -> serve(socket), "audio-codec-session");
            thread.setDaemon(true);
            thread.start();
        }
    }

    private void serve(LocalSocket socket) {
        int active = sessions.incrementAndGet();
        try (LocalSocket closing = socket) {
            if (socket.getPeerCredentials().getUid() != Process.myUid()) {
                return;
            }
            socket.setSoTimeout(SOCKET_TIMEOUT_MS);
            DataInputStream in = new DataInputStream(new BufferedInputStream(socket.getInputStream(), 1 << 16));
            DataOutputStream out = new DataOutputStream(new BufferedOutputStream(socket.getOutputStream(), 1 << 16));
            try {
                if (active > MAX_SESSIONS) {
                    throw new IllegalStateException("too many conversions at once");
                }
                new Session(in, out).run();
            } catch (IOException exc) {
                throw exc; // the program is gone; there is nobody to tell
            } catch (Exception exc) {
                Log.w(TAG, "Codec failed", exc);
                send(out, 'X', String.valueOf(exc).getBytes(StandardCharsets.UTF_8));
                out.flush();
            }
        } catch (IOException exc) {
            Log.i(TAG, "Connection ended early: " + exc);
        } finally {
            sessions.decrementAndGet();
        }
    }

    private static void send(DataOutputStream out, char type, byte[] payload) throws IOException {
        out.writeByte(type);
        out.writeInt(payload.length);
        out.write(payload);
    }

    private static final class Event {
        final int index;
        final MediaCodec.BufferInfo output; // null: an input buffer is free
        final MediaCodec.CodecException error;

        Event(int index, MediaCodec.BufferInfo output, MediaCodec.CodecException error) {
            this.index = index;
            this.output = output;
            this.error = error;
        }
    }

    private static final class Session {
        private final HandlerThread callbacks = new HandlerThread("audio-codec-callbacks");
        private final LinkedBlockingQueue<Event> events = new LinkedBlockingQueue<>();
        private final DataInputStream in;
        private final DataOutputStream out;
        private boolean encoding;
        private MediaCodec codec;
        private byte[] message = new byte[0]; // input not yet handed to the codec
        private int messageAt;
        private boolean inputEnded;
        private long framesIn;
        private int rate;
        private int channels;
        private byte[] configFromStream = new byte[0];
        private MediaFormat sentFormat;

        Session(DataInputStream in, DataOutputStream out) {
            this.in = in;
            this.out = out;
        }

        void run() throws Exception {
            int type = in.readUnsignedByte();
            int size = in.readInt();
            if ((type != 'D' && type != 'E') || size < 0 || size > MAX_MESSAGE) {
                throw new IllegalArgumentException("not an audioconv request");
            }
            int version = in.readInt();
            if (version != PROTOCOL_VERSION) {
                throw new IllegalArgumentException("protocol version " + version + ", expected " + PROTOCOL_VERSION);
            }
            encoding = type == 'E';
            callbacks.start();
            try {
                codec = encoding ? openEncoder() : openDecoder();
                codec.start();
                convert();
                codec.stop();
            } finally {
                if (codec != null) {
                    codec.release();
                }
                callbacks.quit();
            }
        }

        private MediaCodec openDecoder() throws IOException {
            rate = in.readInt();
            channels = in.readInt();
            int largestPacket = in.readInt();
            String mime = readText();
            MediaFormat format = MediaFormat.createAudioFormat(mime, rate, channels);
            format.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, Math.max(largestPacket, 1024));
            for (int i = 0; i < 3; i++) {
                byte[] config = readBytes(in.readInt());
                if (config.length > 0) {
                    format.setByteBuffer("csd-" + i, ByteBuffer.wrap(config));
                }
            }
            return configured(mime, format, false);
        }

        private MediaCodec openEncoder() throws IOException {
            rate = in.readInt();
            channels = in.readInt();
            int bitrate = in.readInt();
            String mime = readText();
            MediaFormat format = MediaFormat.createAudioFormat(mime, rate, channels);
            format.setInteger(MediaFormat.KEY_BIT_RATE, bitrate);
            format.setInteger(MediaFormat.KEY_AAC_PROFILE, MediaCodecInfo.CodecProfileLevel.AACObjectLC);
            format.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 1 << 16);
            return configured(mime, format, true);
        }

        private MediaCodec configured(String mime, MediaFormat format, boolean encoder) throws IOException {
            String name = androidsOwn(mime, encoder);
            MediaCodec codec = name != null ? MediaCodec.createByCodecName(name)
                    : encoder ? MediaCodec.createEncoderByType(mime) : MediaCodec.createDecoderByType(mime);
            try {
                codec.setCallback(new Events(), new Handler(callbacks.getLooper()));
                codec.configure(format, null, null, encoder ? MediaCodec.CONFIGURE_FLAG_ENCODE : 0);
                return codec;
            } catch (RuntimeException exc) {
                codec.release();
                throw exc;
            }
        }

        /** Android's software codec, which behaves alike on every phone, or null if the phone lacks it. */
        private static String androidsOwn(String mime, boolean encoder) {
            String old = null;
            for (MediaCodecInfo info : new MediaCodecList(MediaCodecList.REGULAR_CODECS).getCodecInfos()) {
                if (info.isEncoder() != encoder) {
                    continue;
                }
                for (String type : info.getSupportedTypes()) {
                    if (type.equalsIgnoreCase(mime)) {
                        if (info.getName().startsWith("c2.android.")) {
                            return info.getName();
                        }
                        if (info.getName().startsWith("OMX.google.")) {
                            old = info.getName();
                        }
                    }
                }
            }
            return old;
        }

        /** Passes the codec's buffers on to the session's thread as they become free. */
        private final class Events extends MediaCodec.Callback {
            @Override
            public void onInputBufferAvailable(MediaCodec codec, int index) {
                events.add(new Event(index, null, null));
            }

            @Override
            public void onOutputBufferAvailable(MediaCodec codec, int index, MediaCodec.BufferInfo info) {
                events.add(new Event(index, info, null));
            }

            @Override
            public void onError(MediaCodec codec, MediaCodec.CodecException error) {
                events.add(new Event(-1, null, error));
            }

            @Override
            public void onOutputFormatChanged(MediaCodec codec, MediaFormat format) {
                // Read per buffer in take().
            }
        }

        private void convert() throws Exception {
            boolean endQueued = false;
            while (true) {
                Event event = events.poll(CODEC_STALL_S, TimeUnit.SECONDS);
                if (event == null) {
                    throw new IllegalStateException(codec.getName() + " stopped responding");
                }
                if (event.error != null) {
                    throw event.error;
                }
                if (event.output == null) {
                    if (!endQueued) {
                        out.flush(); // reading may wait for the program, and it may wait for this
                        endQueued = fill(event.index);
                    }
                    continue;
                }
                take(event.index, event.output);
                codec.releaseOutputBuffer(event.index, false);
                if ((event.output.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) {
                    send(out, 'Z', new byte[0]);
                    out.flush();
                    return;
                }
            }
        }

        /** Puts the next packet or samples into an input buffer. Returns true at the end of the input. */
        private boolean fill(int index) throws IOException {
            if (messageAt == message.length && !inputEnded) {
                readInput();
            }
            ByteBuffer buffer = codec.getInputBuffer(index);
            buffer.clear();
            int size = message.length - messageAt;
            long timeUs = framesIn * 1_000_000L / rate;
            if (encoding) {
                int frame = 2 * channels;
                size = Math.min(size, buffer.remaining() / frame * frame);
                framesIn += size / frame;
            } else {
                if (size > buffer.remaining()) {
                    throw new IllegalArgumentException("packet too large for " + codec.getName());
                }
                framesIn += 1024; // only the order of the times matters to a decoder
            }
            buffer.put(message, messageAt, size);
            messageAt += size;
            boolean end = inputEnded && messageAt == message.length;
            codec.queueInputBuffer(index, 0, size, timeUs, end ? MediaCodec.BUFFER_FLAG_END_OF_STREAM : 0);
            return end;
        }

        private void readInput() throws IOException {
            int type = in.readUnsignedByte();
            message = readBytes(in.readInt());
            messageAt = 0;
            if (type == 'Z') {
                inputEnded = true;
            } else if (type != 'P') {
                throw new IllegalArgumentException("unexpected message " + type);
            } else if (encoding && message.length % (2 * channels) != 0) {
                throw new IllegalArgumentException("half a sample");
            }
        }

        private void take(int index, MediaCodec.BufferInfo info) throws IOException {
            if (info.size == 0) {
                return;
            }
            ByteBuffer buffer = codec.getOutputBuffer(index);
            buffer.position(info.offset);
            buffer.limit(info.offset + info.size);
            byte[] data = new byte[info.size];
            buffer.get(data);
            if ((info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                configFromStream = data;
                return;
            }
            sendFormat(codec.getOutputFormat(index));
            send(out, 'P', data);
        }

        private void sendFormat(MediaFormat format) throws IOException {
            int outRate = format.getInteger(MediaFormat.KEY_SAMPLE_RATE);
            int outChannels = format.getInteger(MediaFormat.KEY_CHANNEL_COUNT);
            if (sentFormat != null) {
                if (outRate != sentFormat.getInteger(MediaFormat.KEY_SAMPLE_RATE)
                        || outChannels != sentFormat.getInteger(MediaFormat.KEY_CHANNEL_COUNT)) {
                    throw new IllegalStateException("the sample rate or channels change inside the track");
                }
                return;
            }
            if (!encoding && format.containsKey("pcm-encoding") && format.getInteger("pcm-encoding") != PCM_16BIT) {
                throw new IllegalStateException(codec.getName() + " does not give 16-bit samples");
            }
            byte[] config = encoding ? encoderConfig(format, outRate, outChannels) : new byte[0];
            byte[] name = codec.getName().getBytes(StandardCharsets.UTF_8);
            out.writeByte('F');
            out.writeInt(4 * 4 + config.length + 2 + name.length);
            out.writeInt(outRate);
            out.writeInt(outChannels);
            out.writeInt(encoding ? AAC_ENCODER_DELAY : 0);
            out.writeInt(config.length);
            out.write(config);
            out.writeShort(name.length);
            out.write(name);
            sentFormat = format;
        }

        /** The AudioSpecificConfig: from the stream, from the format, or worked out from what was asked for. */
        private byte[] encoderConfig(MediaFormat format, int outRate, int outChannels) {
            if (configFromStream.length > 0) {
                return configFromStream;
            }
            ByteBuffer csd = format.getByteBuffer("csd-0");
            if (csd != null && csd.capacity() > 0) {
                csd = csd.duplicate();
                csd.clear();
                byte[] config = new byte[csd.remaining()];
                csd.get(config);
                return config;
            }
            // Android 7 sometimes gives neither. For AAC-LC, the rate and channels settle it.
            int[] rates = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
            for (int i = 0; i < rates.length; i++) {
                if (rates[i] == outRate) {
                    Log.i(TAG, codec.getName() + " gave no configuration; using AAC-LC " + outRate + "/" + outChannels);
                    int bits = 2 << 11 | i << 7 | outChannels << 3;
                    return new byte[] {(byte) (bits >> 8), (byte) bits};
                }
            }
            throw new IllegalStateException(codec.getName() + " gave no configuration");
        }

        private String readText() throws IOException {
            return new String(readBytes(in.readUnsignedShort()), StandardCharsets.UTF_8);
        }

        private byte[] readBytes(int size) throws IOException {
            if (size < 0 || size > MAX_MESSAGE) {
                throw new IllegalArgumentException("message of " + size + " bytes");
            }
            byte[] data = new byte[size];
            in.readFully(data);
            return data;
        }
    }
}
