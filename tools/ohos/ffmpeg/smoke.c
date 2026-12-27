// SPDX-License-Identifier: GPL-3.0-or-later

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libswscale/swscale.h>

static const char h264[] =
    "\x00\x00\x00\x01\x67\x42\xc0\x0c\x8c\x69\xc9\xa8\x08\x08\x08\x3c"
    "\x22\x11\xa8\x00\x00\x00\x01\x68\xce\x3c\x80\x00\x00\x00\x01\x65"
    "\xb8\x00\x04\x09\xff\xff\xf8\x7a\x28\x00\x08\x0f\xfc";
static const char vp8[] =
    "\x10\x02\x00\x9d\x01\x2a\x10\x00\x10\x00\x00\x07\x08\x85\x85\x88"
    "\x99\x84\x88\x01\x24\x10\x00\x60\x6b\x00\xfe\xfe\xa5\x36\x00";
static const char vp9[] =
    "\x82\x49\x83\x42\x40\x00\xf0\x00\xf6\x06\x38\x24\x1c\x18\x3a\x00"
    "\x00\x20\x40\x00\x22\x9b\xff\xff\x5c\xfc\x3d\xa6\x54\x07\xcf\x5a"
    "\xbf\x6b\x62\x54\xb8\x7b\x64\xde\x78\x7c\xe5\x71\x7b\xf2\x49\xc4"
    "\x88\x57\x12\xaa\x20\xf4\x00";
static const char av1[] =
    "\x12\x00\x0a\x0c\x00\x00\x00\x01\x9f\xf8\x03\x44\x04\x04\x04\x10"
    "\x32\x0f\x10\x4a\x00\x08\x20\x82\x10\x00\x24\x39\x50\x54\x2f\xb3"
    "\x90";

static void check(int status, const char* stage) {
    if (status < 0) {
        fprintf(stderr, "%s: %s (%d)\n", stage, av_err2str(status), status);
        exit(EXIT_FAILURE);
    }
}

static void check_gray(const AVFrame* frame, int side) {
    if (frame->width != side || frame->height != side || frame->format != AV_PIX_FMT_YUV420P) {
        fprintf(stderr, "Unexpected frame %dx%d (format %d)\n", frame->width, frame->height,
                frame->format);
        exit(EXIT_FAILURE);
    }
    for (int plane = 0; plane < 3; ++plane) {
        int target = plane ? 128 : 64;
        int size = plane ? side / 2 : side;
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                int sample = frame->data[plane][y * frame->linesize[plane] + x];
                if (abs(sample - target) > 2) {
                    fprintf(stderr, "Unexpected plane %d at (%d,%d): %d\n", plane, x, y, sample);
                    exit(EXIT_FAILURE);
                }
            }
        }
    }
}

static void filter(AVFrame* frame) {
    AVFilterGraph* graph = avfilter_graph_alloc();
    AVFrame* out = av_frame_alloc();
    if (!graph || !out) {
        exit(EXIT_FAILURE);
    }
    graph->nb_threads = 2;
    AVFilterContext* chain[4];
    const char* names[] = {"buffer", "yadif", "scale", "buffersink"};
    const char* args[] = {
        "video_size=16x16:pix_fmt=yuv420p:time_base=1/25:pixel_aspect=1/1:colorspace=bt709:range=tv",
        "mode=send_frame:parity=tff:deint=all", "w=8:h=8", NULL,
    };
    for (int i = 0; i < 4; ++i) {
        const AVFilter* f = avfilter_get_by_name(names[i]);
        if (!f) {
            fprintf(stderr, "Missing filter %s\n", names[i]);
            exit(EXIT_FAILURE);
        }
        check(avfilter_graph_create_filter(&chain[i], f, names[i], args[i], NULL, graph), names[i]);
        if (i) {
            check(avfilter_link(chain[i - 1], 0, chain[i], 0), "link");
        }
    }
    check(avfilter_graph_config(graph, NULL), "configure graph");
    for (int i = 0; i < 3; ++i) {
        frame->pts = i;
        check(av_buffersrc_write_frame(chain[0], frame), "input");
    }
    check(av_buffersrc_close(chain[0], 3, 0), "drain");
    for (int i = 0; i < 3; ++i) {
        check(av_buffersink_get_frame(chain[3], out), "output");
        check_gray(out, 8);
        av_frame_unref(out);
    }
    if (av_buffersink_get_frame(chain[3], out) != AVERROR_EOF) {
        fprintf(stderr, "Expected EOF after three filtered frames\n");
        exit(EXIT_FAILURE);
    }
    av_frame_free(&out);
    avfilter_graph_free(&graph);
    puts("PASS yadif and scale: three 8x8 frames");
}

static void decode(enum AVCodecID id, const char* data, int length) {
    const AVCodec* codec = avcodec_find_decoder(id);
    if (!codec || (id == AV_CODEC_ID_AV1 && strcmp(codec->name, "libdav1d"))) {
        fprintf(stderr, "Missing decoder %s\n", avcodec_get_name(id));
        exit(EXIT_FAILURE);
    }
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    if (!ctx || !packet || !frame) {
        exit(EXIT_FAILURE);
    }
    ctx->thread_count = 2;
    ctx->thread_type &= ~FF_THREAD_FRAME;
    check(avcodec_open2(ctx, codec, NULL), "open");
    check(av_new_packet(packet, length), "packet");
    memcpy(packet->data, data, length);
    check(avcodec_send_packet(ctx, packet), "send");
    int status = avcodec_receive_frame(ctx, frame);
    if (status == AVERROR(EAGAIN)) {
        check(avcodec_send_packet(ctx, NULL), "flush");
        status = avcodec_receive_frame(ctx, frame);
    }
    check(status, codec->name);
    check_gray(frame, 16);
    printf("PASS %s: 16x16 4:2:0\n", codec->name);
    if (id == AV_CODEC_ID_H264) {
        filter(frame);
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&ctx);
}

int main(void) {
    printf("avcodec=%u avfilter=%u avutil=%u swscale=%u\n", avcodec_version(), avfilter_version(),
           avutil_version(), swscale_version());
    decode(AV_CODEC_ID_H264, h264, sizeof(h264) - 1);
    decode(AV_CODEC_ID_VP8, vp8, sizeof(vp8) - 1);
    decode(AV_CODEC_ID_VP9, vp9, sizeof(vp9) - 1);
    decode(AV_CODEC_ID_AV1, av1, sizeof(av1) - 1);
    return 0;
}
