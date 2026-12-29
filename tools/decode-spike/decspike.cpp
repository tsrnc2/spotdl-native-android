// Throwaway test: decode one audio file to a 16-bit WAV with Android's own
// extractor and codec, as a plain executable. usage: decspike IN OUT.wav [pool]
#include <dlfcn.h>
#include <fcntl.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// Some Android versions send decoder callbacks over binder. An app process has
// threads listening for them; a plain executable has none and waits forever.
// "pool" starts those threads. Neither entry point is part of the public NDK.
struct Sp { void *p; ~Sp() {} };
static void startBinderPool() {
    if (void *ndk = dlopen("libbinder_ndk.so", RTLD_NOW)) {
        if (auto start = (void (*)())dlsym(ndk, "ABinderProcess_startThreadPool")) {
            start();
            printf("pool via libbinder_ndk\n");
            return;
        }
    }
    void *lib = dlopen("libbinder.so", RTLD_NOW);
    if (!lib) { printf("pool unavailable: %s\n", dlerror()); return; }
    auto self = (Sp (*)())dlsym(lib, "_ZN7android12ProcessState4selfEv");
    auto start = (void (*)(void *))dlsym(lib, "_ZN7android12ProcessState15startThreadPoolEv");
    if (!self || !start) { printf("pool unavailable: no symbols\n"); return; }
    static Sp ps = self();
    start(ps.p);
    printf("pool via libbinder\n");
}

static int fail(const char *what, long code) {
    printf("FAIL %s code=%ld\n", what, code);
    return 1;
}

static void header(FILE *f, int32_t rate, int32_t ch, uint32_t bytes) {
    uint32_t riff = 36 + bytes, sixteen = 16, byteRate = rate * ch * 2, r = rate;
    uint16_t pcm = 1, c = ch, align = ch * 2, bits = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&sixteen, 4, 1, f); fwrite(&pcm, 2, 1, f); fwrite(&c, 2, 1, f);
    fwrite(&r, 4, 1, f); fwrite(&byteRate, 4, 1, f); fwrite(&align, 2, 1, f);
    fwrite(&bits, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 3) return fail("usage", argc);
    if (argc > 3) startBinderPool();
    char ctx[128] = {0};
    if (FILE *a = fopen("/proc/self/attr/current", "r")) { fread(ctx, 1, 127, a); fclose(a); }
    printf("uid=%d context=%s\n", getuid(), ctx);

    int fd = open(argv[1], O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) return fail("open", fd);
    AMediaExtractor *ex = AMediaExtractor_new();
    media_status_t s = AMediaExtractor_setDataSourceFd(ex, fd, 0, st.st_size);
    if (s) return fail("setDataSourceFd", s);

    AMediaFormat *fmt = nullptr;
    const char *mime = nullptr;
    for (size_t i = 0; i < AMediaExtractor_getTrackCount(ex); i++) {
        fmt = AMediaExtractor_getTrackFormat(ex, i);
        if (AMediaFormat_getString(fmt, AMEDIAFORMAT_KEY_MIME, &mime) && !strncmp(mime, "audio/", 6)) {
            AMediaExtractor_selectTrack(ex, i);
            break;
        }
        AMediaFormat_delete(fmt);
        fmt = nullptr;
    }
    if (!fmt) return fail("no audio track", 0);
    printf("track %s\n", AMediaFormat_toString(fmt));
    int32_t rate = 0, ch = 0, enc = 2;
    AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate);
    AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &ch);

    AMediaCodec *codec = AMediaCodec_createDecoderByType(mime);
    if (!codec) return fail("createDecoderByType", 0);
    if ((s = AMediaCodec_configure(codec, fmt, nullptr, nullptr, 0))) return fail("configure", s);
    if ((s = AMediaCodec_start(codec))) return fail("start", s);

    FILE *out = fopen(argv[2], "wb");
    if (!out) return fail("output", 0);
    header(out, rate, ch, 0);
    uint32_t bytes = 0;
    bool inDone = false, outDone = false;
    time_t t0 = time(nullptr);
    while (!outDone) {
        if (time(nullptr) - t0 > 12) return fail("timeout", bytes);
        if (!inDone) {
            ssize_t i = AMediaCodec_dequeueInputBuffer(codec, 5000);
            if (i >= 0) {
                size_t cap;
                uint8_t *b = AMediaCodec_getInputBuffer(codec, i, &cap);
                ssize_t n = AMediaExtractor_readSampleData(ex, b, cap);
                inDone = n < 0;
                s = AMediaCodec_queueInputBuffer(codec, i, 0, inDone ? 0 : n,
                        inDone ? 0 : AMediaExtractor_getSampleTime(ex),
                        inDone ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
                if (s) return fail("queueInputBuffer", s);
                AMediaExtractor_advance(ex);
            }
        }
        AMediaCodecBufferInfo info;
        ssize_t o = AMediaCodec_dequeueOutputBuffer(codec, &info, 5000);
        if (o >= 0) {
            size_t cap;
            uint8_t *b = AMediaCodec_getOutputBuffer(codec, o, &cap);
            if (info.size > 0) {
                if (fwrite(b + info.offset, 1, info.size, out) != (size_t)info.size) return fail("write", bytes);
                bytes += info.size;
            }
            outDone = info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
            AMediaCodec_releaseOutputBuffer(codec, o, false);
        } else if (o == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat *of = AMediaCodec_getOutputFormat(codec);
            printf("output %s\n", AMediaFormat_toString(of));
            AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate);
            AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &ch);
            AMediaFormat_getInt32(of, "pcm-encoding", &enc);
            AMediaFormat_delete(of);
        } else if (o != AMEDIACODEC_INFO_TRY_AGAIN_LATER && o != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
            return fail("dequeueOutputBuffer", o);
        }
    }
    if (enc != 2) return fail("pcm-encoding", enc);
    rewind(out);
    header(out, rate, ch, bytes);
    if (fclose(out)) return fail("close", 0);
    AMediaCodec_stop(codec);
    AMediaCodec_delete(codec);
    AMediaExtractor_delete(ex);
    printf("OK rate=%d channels=%d frames=%u\n", rate, ch, bytes / 2 / ch);
    return 0;
}
