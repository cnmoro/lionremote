// End-to-end LCEVC + H.264 decoder / benchmark tool.
// Base H.264 decode: system FFmpeg libavformat/libavcodec.
// Enhancement data: extracted from SEI/H.264 NAL units with the LCEVC extractor.
// Enhancement decode: LCEVCdec 3.3.9 (the SDK version matching FFmpeg 7.1's integration).
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>

#include <LCEVC/lcevc_dec.h>
#include <LCEVC/utility/extract.h>

#define CHECK(expr) do { LCEVC_ReturnCode _r = (expr); if (_r != LCEVC_Success) { \
    fprintf(stderr, "LCEVC error %d at %s:%d: %s\n", (int)_r, __FILE__, __LINE__, #expr); exit(1); } } while (0)

static double now_s(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

typedef struct EnhEntry { int64_t pts; uint8_t* data; uint32_t size; } EnhEntry;

typedef struct State {
    LCEVC_DecoderHandle dec;
    LCEVC_PictureHandle outPic;
    LCEVC_PictureDesc outDesc;
    FILE* out;
    int write_out;
    int base_only;
    EnhEntry enh[64];
    int enhCount;
    int frames_in, frames_out;
    double t_base, t_lcevc, t_write;
} State;

static void copy_avframe_to_picture(LCEVC_DecoderHandle dec, LCEVC_PictureHandle pic, const AVFrame* frame) {
    LCEVC_PictureLockHandle lock;
    CHECK(LCEVC_LockPicture(dec, pic, LCEVC_Access_Write, &lock));
    uint32_t planes = 0;
    CHECK(LCEVC_GetPicturePlaneCount(dec, pic, &planes));
    for (uint32_t p = 0; p < planes; p++) {
        LCEVC_PicturePlaneDesc pd;
        CHECK(LCEVC_GetPictureLockPlaneDesc(dec, lock, p, &pd));
        int w = p == 0 ? frame->width : frame->width / 2;
        int h = p == 0 ? frame->height : frame->height / 2;
        for (int y = 0; y < h; y++) {
            memcpy(pd.firstSample + (size_t)y * pd.rowByteStride,
                   frame->data[p] + (size_t)y * frame->linesize[p], w);
        }
    }
    CHECK(LCEVC_UnlockPicture(dec, lock));
}

static void write_picture(State* st, LCEVC_PictureHandle pic) {
    LCEVC_PictureDesc desc;
    CHECK(LCEVC_GetPictureDesc(st->dec, pic, &desc));
    if (!st->write_out) return;
    uint32_t planes = 0;
    CHECK(LCEVC_GetPicturePlaneCount(st->dec, pic, &planes));
    LCEVC_PictureLockHandle lock;
    CHECK(LCEVC_LockPicture(st->dec, pic, LCEVC_Access_Read, &lock));
    for (uint32_t p = 0; p < planes; p++) {
        LCEVC_PicturePlaneDesc pd;
        CHECK(LCEVC_GetPictureLockPlaneDesc(st->dec, lock, p, &pd));
        int w = p == 0 ? desc.width : desc.width / 2;
        int h = p == 0 ? desc.height : desc.height / 2;
        for (int y = 0; y < h; y++) {
            fwrite(pd.firstSample + (size_t)y * pd.rowByteStride, 1, w, st->out);
        }
    }
    CHECK(LCEVC_UnlockPicture(st->dec, lock));
}

static void pump_outputs(State* st) {
    LCEVC_PictureHandle doneBase;
    while (LCEVC_ReceiveDecoderBase(st->dec, &doneBase) == LCEVC_Success)
        CHECK(LCEVC_FreePicture(st->dec, doneBase));
    LCEVC_PictureHandle decodedPicture = {0};
    LCEVC_DecodeInformation info;
    memset(&info, 0, sizeof(info));
    LCEVC_ReturnCode rr = LCEVC_ReceiveDecoderPicture(st->dec, &decodedPicture, &info);
    if (rr == LCEVC_Success) {
        double tw0 = now_s();
        write_picture(st, decodedPicture);
        CHECK(LCEVC_FreePicture(st->dec, decodedPicture));
        st->frames_out++;
        st->t_write += now_s() - tw0;
    } else if (rr != LCEVC_Again) {
        fprintf(stderr, "ReceiveDecoderPicture error %d\n", (int)rr);
        exit(1);
    }
    if (st->outPic.hdl == 0) {
        LCEVC_PictureHandle newPic = {0};
        CHECK(LCEVC_AllocPicture(st->dec, &st->outDesc, &newPic));
        st->outPic = newPic;
    }
}

static void handle_frame(State* st, const AVFrame* frame) {
    st->frames_in++;
    double tl0 = now_s();
    int64_t ts = frame->pts;
    const EnhEntry* e = NULL;
    for (int i = 0; i < st->enhCount; i++) {
        if (st->enh[i].pts == ts) { e = &st->enh[i]; break; }
    }
    if (e) {
        LCEVC_ReturnCode r;
        while ((r = LCEVC_SendDecoderEnhancementData(st->dec, ts, false, e->data, e->size)) == LCEVC_Again)
            pump_outputs(st);
        CHECK(r);
    }
    LCEVC_PictureDesc bdesc;
    LCEVC_DefaultPictureDesc(&bdesc, LCEVC_I420_8, frame->width, frame->height);
    LCEVC_PictureHandle basePic = {0};
    CHECK(LCEVC_AllocPicture(st->dec, &bdesc, &basePic));
    copy_avframe_to_picture(st->dec, basePic, frame);
    LCEVC_ReturnCode r;
    while ((r = LCEVC_SendDecoderBase(st->dec, ts, false, basePic, 1000000, NULL)) == LCEVC_Again)
        pump_outputs(st);
    CHECK(r);
    LCEVC_PictureHandle doneBase;
    while (LCEVC_ReceiveDecoderBase(st->dec, &doneBase) == LCEVC_Success)
        CHECK(LCEVC_FreePicture(st->dec, doneBase));

    if (st->outPic.hdl == 0) CHECK(LCEVC_AllocPicture(st->dec, &st->outDesc, &st->outPic));
    while ((r = LCEVC_SendDecoderPicture(st->dec, st->outPic)) == LCEVC_Again)
        pump_outputs(st);
    CHECK(r);
    st->outPic = (LCEVC_PictureHandle){0};

    int spins = 0;
    while (st->frames_out < st->frames_in) {
        pump_outputs(st);
        if (st->frames_out < st->frames_in) {
            if (++spins > 100000) { fprintf(stderr, "output timeout\n"); exit(1); }
            struct timespec sl = {0, 1000}; nanosleep(&sl, NULL);
        }
    }
    st->t_lcevc += now_s() - tl0;
}

typedef struct RunResult { int ok; int frames; double wall_ms, base_ms, lcevc_ms, write_ms; } RunResult;

static RunResult run_decode(const char* inpath, FILE* out, int write_out, int threads,
                            int base_only, int annexb) {
    RunResult res; memset(&res, 0, sizeof(res));
    double t_wall0 = now_s();
    char ext[16] = {0};
    const char* dot = strrchr(inpath, '.');
    if (dot) snprintf(ext, sizeof(ext), "%s", dot);

    AVFormatContext* fmt = NULL;
    if (avformat_open_input(&fmt, inpath, NULL, NULL) < 0) { fprintf(stderr, "open failed\n"); return res; }
    if (avformat_find_stream_info(fmt, NULL) < 0) { fprintf(stderr, "find stream info failed\n"); return res; }
    int vidx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (vidx < 0) { fprintf(stderr, "no video stream\n"); return res; }
    AVStream* stream = fmt->streams[vidx];
    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) { fprintf(stderr, "no decoder\n"); return res; }
    AVCodecContext* cc = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(cc, stream->codecpar);
    cc->thread_count = 1;
    if (avcodec_open2(cc, codec, NULL) < 0) { fprintf(stderr, "open codec failed\n"); return res; }

    State st;
    memset(&st, 0, sizeof(st));
    st.out = out;
    st.write_out = write_out;
    st.base_only = base_only;
    if (!base_only) {
        CHECK(LCEVC_CreateDecoder(&st.dec, (LCEVC_AccelContextHandle){0}));
        if (threads > 0) CHECK(LCEVC_ConfigureDecoderInt(st.dec, "core_threads", threads));
        CHECK(LCEVC_ConfigureDecoderInt(st.dec, "log_level", 0));
        CHECK(LCEVC_InitializeDecoder(st.dec));
        LCEVC_DefaultPictureDesc(&st.outDesc, LCEVC_I420_8, 2, 2);
        CHECK(LCEVC_AllocPicture(st.dec, &st.outDesc, &st.outPic));
    }

    uint8_t* enh = malloc(4 * 1024 * 1024);
    uint32_t enhCap = 4 * 1024 * 1024;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    int draining = 0;
    int got_eof = 0;
    while (!got_eof) {
        if (!draining) {
            int r = av_read_frame(fmt, pkt);
            if (r >= 0) {
                if (pkt->stream_index == vidx) {
                    if (!base_only) {
                        int nb_fmt = annexb || (strcmp(ext, ".ts") == 0) || (strcmp(ext, ".h264") == 0)
                            ? LCEVC_NALFormat_AnnexB : LCEVC_NALFormat_LengthPrefix;
                        if (pkt->size >= 4 && pkt->data[0] == 0 && pkt->data[1] == 0 && pkt->data[2] == 1)
                            nb_fmt = LCEVC_NALFormat_AnnexB;
                        uint32_t enhSize = 0;
                        int ex = LCEVC_extractEnhancementFromNAL(pkt->data, (uint32_t)pkt->size,
                            (LCEVC_NALFormat)nb_fmt, LCEVC_CodecType_H264, enh, enhCap, &enhSize);
                        if (ex < 0) { fprintf(stderr, "extract failed\n"); return res; }
                        if (ex == 1 && enhSize > 0 && st.enhCount < 64) {
                            st.enh[st.enhCount].pts = pkt->pts;
                            st.enh[st.enhCount].data = malloc(enhSize);
                            memcpy(st.enh[st.enhCount].data, enh, enhSize);
                            st.enh[st.enhCount].size = enhSize;
                            st.enhCount++;
                        }
                    }
                    double tb0 = now_s();
                    int send = avcodec_send_packet(cc, pkt);
                    st.t_base += now_s() - tb0;
                    if (send < 0) { fprintf(stderr, "send packet failed %d\n", send); return res; }
                }
                av_packet_unref(pkt);
            } else if (r == AVERROR_EOF) {
                draining = 1;
                double tb0 = now_s();
                avcodec_send_packet(cc, NULL);
                st.t_base += now_s() - tb0;
            } else {
                fprintf(stderr, "av_read_frame failed %d\n", r); return res;
            }
        }
        while (1) {
            double tb0 = now_s();
            int rr = avcodec_receive_frame(cc, frame);
            st.t_base += now_s() - tb0;
            if (rr == AVERROR(EAGAIN)) break;
            if (rr == AVERROR_EOF) { got_eof = 1; break; }
            if (rr < 0) { fprintf(stderr, "receive frame failed %d\n", rr); return res; }
            if (base_only) st.frames_in++;
            else handle_frame(&st, frame);
        }
    }
    if (!base_only) {
        for (int i = 0; i < 100 && st.frames_out < st.frames_in; i++) pump_outputs(&st);
        if (out) fflush(out);
    }
    double wall = (now_s() - t_wall0) * 1000.0;
    res.ok = base_only ? 1 : (st.frames_out == st.frames_in);
    res.frames = base_only ? st.frames_in : st.frames_out;
    res.wall_ms = wall; res.base_ms = st.t_base * 1000; res.lcevc_ms = st.t_lcevc * 1000; res.write_ms = st.t_write * 1000;
    if (!base_only) LCEVC_DestroyDecoder(st.dec);
    avcodec_free_context(&cc);
    avformat_close_input(&fmt);
    free(enh);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    return res;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s in.mp4 [out.yuv|-] [--repeat N] [--base-only] [--threads N] [--annexb]\n", argv[0]);
        return 2;
    }
    const char* inpath = argv[1];
    const char* outpath = argc > 2 && argv[2][0] != '-' ? argv[2] : NULL;
    int repeat = 1, base_only = 0, threads = 0, annexb = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--repeat") && i + 1 < argc) repeat = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--base-only")) base_only = 1;
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) threads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--annexb")) annexb = 1;
    }
    FILE* out = NULL;
    if (outpath && repeat == 1) {
        out = fopen(outpath, "wb");
        if (!out) { perror("out"); return 1; }
    }
    double best_wall = 1e9, sum_wall = 0, sum_base = 0, sum_lcevc = 0;
    int frames = 0, ok = 1;
    for (int r = 0; r < repeat; r++) {
        RunResult rr = run_decode(inpath, (r == 0 ? out : NULL), (r == 0 && out), threads, base_only, annexb);
        if (!rr.ok) ok = 0;
        frames = rr.frames;
        if (rr.wall_ms < best_wall) best_wall = rr.wall_ms;
        sum_wall += rr.wall_ms; sum_base += rr.base_ms; sum_lcevc += rr.lcevc_ms;
    }
    if (out) fclose(out);
    if (repeat > 1) {
        printf("%s frames=%d repeat=%d avg=%.3f ms/frame_%.3f ms (best %.3f) base=%.3f lcevc=%.3f per_frame\n",
               base_only ? "base-only" : "lcevc", frames, repeat,
               sum_wall / repeat / frames, sum_wall / repeat / frames,
               best_wall / frames, sum_base / repeat / frames, sum_lcevc / repeat / frames);
    } else {
        printf("%s frames=%d wall=%.3f ms base=%.3f ms lcevc=%.3f ms\n",
               base_only ? "base-only" : "lcevc", frames, best_wall, sum_base, sum_lcevc);
    }
    return ok ? 0 : 1;
}
