// barry_capture: records the AYN Thor's top screen to an MP4, for the
// Record button on Barry Launcher's quick settings (barry_quick.py starts
// it and stops it with SIGINT).
//
// The picture is gamescope's own PipeWire stream (the node Steam records
// from too: the game, or Steam while it is in front), taken as NV12 in shared
// memory; the sound is everything playing (the default output's monitor, a
// PipeWire capture of the default sink). gamescope sends a frame only when
// something on screen changed, so a timer makes a steady 30 frames a second
// of it (the encoder's most at 1080p), repeating the last picture, for the
// Iris hardware encoder (FFmpeg's h264_v4l2m2m); Opus sound (libopus). The
// MP4 is fragmented, so a recording cut off by a crash or power loss still
// plays.
//
// Usage: barry_capture <node serial> <out.mp4> [--no-audio]
// Exit: 0 saved; 1 bad use or no stream; 2 encoder or file error; 3 stopped
// as the disk filled (less than MIN_FREE left); 4 no frame came at all.
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>

#define FPS 30
#define BITRATE 16000000
#define PEAK_BITRATE 24000000
#define RATE 48000
#define CHANNELS 2
#define MIN_FREE (1024ull * 1024 * 1024)
#define CHECK_EVERY 150  // frames between free-space checks
#ifndef VIDEO_ENCODER
#define VIDEO_ENCODER "h264_v4l2m2m"  // the Iris hardware encoder
#endif

struct capture {
    struct pw_main_loop *loop;
    struct pw_stream *stream;
    struct spa_hook listener;
    struct spa_video_info_raw format;
    bool have_format;
    struct pw_stream *astream;
    struct spa_hook alistener;
    struct spa_source *tick;

    const char *out;
    bool audio;
    bool started;      // encoders and file open (the first frame came)
    bool header;       // the MP4 header is written
    uint64_t t0;       // when the first frame came (CLOCK_MONOTONIC, ns)
    AVFormatContext *fmt;
    AVCodecContext *venc, *aenc;
    AVStream *vst, *ast;
    AVFrame *picture;  // the newest picture, sent again until a new one comes
    AVFrame *sound;    // Opus frame being filled
    AVPacket *pkt;
    AVPacket **pending;  // packets that came before the header
    int npending;
    bool have_picture;
    int64_t next_vpts;   // next video frame, in 1/FPS
    int64_t apts;        // next sound sample, in 1/RATE; -1 before the first
    uint64_t frames;
    bool stopping;
    int status;
    pid_t parent;
};

static void log_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "barry_capture: ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static const char *averr(int err)
{
    static char buf[AV_ERROR_MAX_STRING_SIZE];
    return av_make_error_string(buf, sizeof(buf), err);
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static void quit(struct capture *c, int status)
{
    if (!c->status)
        c->status = status;
    pw_main_loop_quit(c->loop);
}

// The encoders are drained and the file finished after the main loop.
static void stop(struct capture *c, int status)
{
    if (c->stopping)
        return;
    c->stopping = true;
    c->status = status;
    if (!c->started) {
        quit(c, c->status ? c->status : 4);
        return;
    }
    pw_main_loop_quit(c->loop);
}

// The MP4's avcC needs the SPS and PPS before the header; the V4L2 encoder
// sends them in band with the first frame, so they are taken from there.
static void extradata_from(AVCodecParameters *par, const AVPacket *pkt)
{
    if (par->extradata_size > 0)
        return;
    const uint8_t *d = pkt->data, *end = pkt->data + pkt->size;
    const uint8_t *first = NULL, *last = NULL;
    for (const uint8_t *p = d; p + 4 <= end; p++) {
        if (p[0] || p[1] || !(p[2] == 1 || (!p[2] && p[3] == 1)))
            continue;
        const uint8_t *nal = p + (p[2] == 1 ? 3 : 4);
        if (nal >= end)
            break;
        const int type = nal[0] & 0x1f;
        if (type == 7 || type == 8) {
            if (!first)
                first = p;
            last = NULL;
        } else if (first && !last) {
            last = p;  // the first NAL after the parameter sets
            break;
        }
        p = nal;
    }
    if (!first)
        return;
    if (!last)
        last = end;
    const int size = last - first;
    par->extradata = av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!par->extradata)
        return;
    memcpy(par->extradata, first, size);
    par->extradata_size = size;
}

// Whether a packet holds a picture (a slice NAL), not only parameter sets:
// FFmpeg asks the V4L2 encoder for its SPS and PPS as a packet of their own.
static bool has_picture(const AVPacket *pkt)
{
    const uint8_t *end = pkt->data + pkt->size;
    for (const uint8_t *p = pkt->data; p + 4 <= end; p++) {
        if (p[0] || p[1] || !(p[2] == 1 || (!p[2] && p[3] == 1)))
            continue;
        const uint8_t *nal = p + (p[2] == 1 ? 3 : 4);
        if (nal >= end)
            break;
        const int type = nal[0] & 0x1f;
        if (type >= 1 && type <= 5)
            return true;
        p = nal;
    }
    return false;
}

static bool write_now(struct capture *c, AVPacket *pkt, AVCodecContext *enc, AVStream *st)
{
    av_packet_rescale_ts(pkt, enc->time_base, st->time_base);
    pkt->stream_index = st->index;
    const int err = av_interleaved_write_frame(c->fmt, pkt);
    if (err < 0) {
        log_msg("write: %s", averr(err));
        return false;
    }
    return true;
}

static bool write_header(struct capture *c)
{
    AVDictionary *opts = NULL;
    av_dict_set(&opts, "movflags", "empty_moov+default_base_moof", 0);
    av_dict_set(&opts, "frag_duration", "1000000", 0);  // 1 s fragments
    const int err = avformat_write_header(c->fmt, &opts);
    av_dict_free(&opts);
    if (err < 0) {
        log_msg("header: %s", averr(err));
        return false;
    }
    c->header = true;
    log_msg("recording %dx%d to %s", c->venc->width, c->venc->height, c->out);
    for (int i = 0; i < c->npending; i++) {
        AVPacket *p = c->pending[i];
        bool video = p->stream_index == c->vst->index;
        bool ok = write_now(c, p, video ? c->venc : c->aenc, video ? c->vst : c->ast);
        av_packet_free(&c->pending[i]);
        if (!ok)
            return false;
    }
    c->npending = 0;
    return true;
}

// A packet from an encoder: to the file, or held until the first video
// packet has given the header its parameter sets.
static bool write_packet(struct capture *c, AVPacket *pkt, bool video)
{
    if (pkt->dts == AV_NOPTS_VALUE)
        pkt->dts = pkt->pts;  // no B-frames
    if (video && pkt->duration <= 0)
        pkt->duration = 1;  // one frame time
    if (video && !has_picture(pkt)) {
        // Parameter sets alone: they go into the MP4 header (avcC).
        if (!c->header)
            extradata_from(c->vst->codecpar, pkt);
        return true;
    }
    if (!c->header) {
        if (video) {
            extradata_from(c->vst->codecpar, pkt);
            if (!write_header(c))
                return false;
        } else {
            AVPacket **more = realloc(c->pending, (c->npending + 1) * sizeof(*more));
            if (!more)
                return false;
            c->pending = more;
            AVPacket *copy = av_packet_clone(pkt);
            if (!copy)
                return false;
            copy->stream_index = c->ast->index;
            c->pending[c->npending++] = copy;
            return true;
        }
    }
    return write_now(c, pkt, video ? c->venc : c->aenc, video ? c->vst : c->ast);
}

// frame NULL drains the encoder.
static bool encode(struct capture *c, AVCodecContext *enc, AVFrame *frame)
{
    const bool video = enc == c->venc;
    int err = avcodec_send_frame(enc, frame);
    while (err == AVERROR(EAGAIN)) {
        // The encoder is full: take a packet out, then try again.
        err = avcodec_receive_packet(enc, c->pkt);
        if (err < 0)
            break;
        bool ok = write_packet(c, c->pkt, video);
        av_packet_unref(c->pkt);
        if (!ok)
            return false;
        err = avcodec_send_frame(enc, frame);
    }
    if (err < 0 && err != AVERROR_EOF) {
        log_msg("%s encoder: %s", video ? "video" : "sound", averr(err));
        return false;
    }
    for (;;) {
        err = avcodec_receive_packet(enc, c->pkt);
        if (err == AVERROR(EAGAIN) || err == AVERROR_EOF)
            return true;
        if (err < 0) {
            log_msg("%s encoder: %s", video ? "video" : "sound", averr(err));
            return false;
        }
        bool ok = write_packet(c, c->pkt, video);
        av_packet_unref(c->pkt);
        if (!ok)
            return false;
    }
}

static AVCodecContext *open_video(struct capture *c, int w, int h)
{
    const AVCodec *codec = avcodec_find_encoder_by_name(VIDEO_ENCODER);
    if (!codec) {
        log_msg("no %s encoder in FFmpeg", VIDEO_ENCODER);
        return NULL;
    }
    AVCodecContext *e = avcodec_alloc_context3(codec);
    if (!e)
        return NULL;
    e->width = w;
    e->height = h;
    e->pix_fmt = AV_PIX_FMT_NV12;
    e->time_base = (AVRational){ 1, FPS };
    e->framerate = (AVRational){ FPS, 1 };
    e->bit_rate = BITRATE;
    e->rc_max_rate = PEAK_BITRATE;
    e->gop_size = 2 * FPS;
    e->max_b_frames = 0;
    e->profile = AV_PROFILE_H264_HIGH;
    e->color_primaries = AVCOL_PRI_BT709;
    e->color_trc = AVCOL_TRC_BT709;
    e->colorspace = AVCOL_SPC_BT709;
    e->color_range = AVCOL_RANGE_MPEG;
    const int err = avcodec_open2(e, codec, NULL);
    if (err < 0) {
        log_msg("cannot open the hardware encoder: %s", averr(err));
        avcodec_free_context(&e);
        return NULL;
    }
    (void)c;
    return e;
}

static AVCodecContext *open_sound(struct capture *c)
{
    const AVCodec *codec = avcodec_find_encoder_by_name("libopus");
    if (!codec) {
        log_msg("no libopus encoder in FFmpeg");
        return NULL;
    }
    AVCodecContext *e = avcodec_alloc_context3(codec);
    if (!e)
        return NULL;
    e->sample_fmt = AV_SAMPLE_FMT_FLT;
    e->sample_rate = RATE;
    av_channel_layout_default(&e->ch_layout, CHANNELS);
    e->bit_rate = 128000;
    e->time_base = (AVRational){ 1, RATE };
    if (c->fmt->oformat->flags & AVFMT_GLOBALHEADER)
        e->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    const int err = avcodec_open2(e, codec, NULL);
    if (err < 0) {
        log_msg("cannot open the Opus encoder: %s", averr(err));
        avcodec_free_context(&e);
        return NULL;
    }
    return e;
}

static void on_tick(void *data, uint64_t expirations);

// The first frame: the encoders, the file and the frame clock.
static bool start(struct capture *c)
{
    const int w = c->format.size.width, h = c->format.size.height;
    int err = avformat_alloc_output_context2(&c->fmt, NULL, "mp4", c->out);
    if (err < 0 || !c->fmt) {
        log_msg("mp4: %s", averr(err));
        return false;
    }
    if (!(c->venc = open_video(c, w, h)))
        return false;
    c->vst = avformat_new_stream(c->fmt, NULL);
    if (!c->vst || avcodec_parameters_from_context(c->vst->codecpar, c->venc) < 0)
        return false;
    c->vst->time_base = c->venc->time_base;
    if (c->audio) {
        if (!(c->aenc = open_sound(c)))
            return false;
        c->ast = avformat_new_stream(c->fmt, NULL);
        if (!c->ast || avcodec_parameters_from_context(c->ast->codecpar, c->aenc) < 0)
            return false;
        c->ast->time_base = c->aenc->time_base;
        c->sound = av_frame_alloc();
        if (!c->sound)
            return false;
        c->sound->format = c->aenc->sample_fmt;
        c->sound->sample_rate = RATE;
        av_channel_layout_copy(&c->sound->ch_layout, &c->aenc->ch_layout);
        c->sound->nb_samples = c->aenc->frame_size > 0 ? c->aenc->frame_size : 960;
        if (av_frame_get_buffer(c->sound, 0) < 0)
            return false;
        c->sound->nb_samples = 0;  // filled so far
    }
    c->picture = av_frame_alloc();
    c->pkt = av_packet_alloc();
    if (!c->picture || !c->pkt)
        return false;
    c->picture->format = AV_PIX_FMT_NV12;
    c->picture->width = w;
    c->picture->height = h;
    if (av_frame_get_buffer(c->picture, 0) < 0)
        return false;
    if ((err = avio_open(&c->fmt->pb, c->out, AVIO_FLAG_WRITE)) < 0) {
        log_msg("%s: %s", c->out, averr(err));
        return false;
    }
    c->started = true;
    c->t0 = now_ns();
    struct pw_loop *loop = pw_main_loop_get_loop(c->loop);
    c->tick = pw_loop_add_timer(loop, on_tick, c);
    struct timespec every = { .tv_nsec = 1000000000 / FPS };
    pw_loop_update_timer(loop, c->tick, &every, &every, false);
    return true;
}

// Every 1/FPS s: the newest picture for each frame time that has passed
// (a picture that did not change is sent again, as GStreamer's videorate
// did).
static void on_tick(void *data, uint64_t expirations)
{
    (void)expirations;
    struct capture *c = data;
    if (c->stopping || !c->have_picture)
        return;
    const int64_t due = (int64_t)((now_ns() - c->t0) * FPS / 1000000000ull);
    if (due - c->next_vpts > FPS)
        c->next_vpts = due - FPS;  // stalled: no long burst of copies
    while (c->next_vpts <= due) {
        c->picture->pts = c->next_vpts++;
        if (!encode(c, c->venc, c->picture)) {
            stop(c, 2);
            return;
        }
    }
}

static bool disk_full(const char *path)
{
    char *copy = strdup(path), *slash = copy ? strrchr(copy, '/') : NULL;
    const char *dir = !copy ? "." : !slash ? "." : slash == copy ? "/" : (*slash = 0, copy);
    struct statvfs st;
    const bool full = statvfs(dir, &st) == 0 && (unsigned long long)st.f_bavail * st.f_frsize < MIN_FREE;
    free(copy);
    return full;
}

static void on_process(void *data)
{
    struct capture *c = data;
    struct pw_buffer *b = pw_stream_dequeue_buffer(c->stream);
    if (!b)
        return;
    struct spa_data *d = &b->buffer->datas[0];
    if (c->have_format && !c->stopping && d->data && d->chunk && d->chunk->size > 0) {
        if (!c->started && !start(c)) {
            pw_stream_queue_buffer(c->stream, b);
            stop(c, 2);
            quit(c, 2);
            return;
        }
        // gamescope: the luma rows, then the chroma rows, each `stride` apart.
        const int w = c->format.size.width, h = c->format.size.height;
        const int stride = d->chunk->stride > 0 ? d->chunk->stride : w;
        const uint8_t *src = (const uint8_t *)d->data + d->chunk->offset;
        // The encoder may still hold the last picture: then a new buffer.
        if ((size_t)stride * (h + (h + 1) / 2) <= d->maxsize - d->chunk->offset
            && av_frame_make_writable(c->picture) >= 0) {
            uint8_t *y = c->picture->data[0], *uv = c->picture->data[1];
            const int ys = c->picture->linesize[0], uvs = c->picture->linesize[1];
            for (int r = 0; r < h; r++)
                memcpy(y + (size_t)r * ys, src + (size_t)r * stride, w);
            const uint8_t *srcuv = src + (size_t)stride * h;
            for (int r = 0; r < (h + 1) / 2; r++)
                memcpy(uv + (size_t)r * uvs, srcuv + (size_t)r * stride, w);
            c->have_picture = true;
            if (++c->frames % CHECK_EVERY == 0 && disk_full(c->out)) {
                log_msg("less than 1 GB free: stopping");
                stop(c, 3);
            }
        }
    }
    pw_stream_queue_buffer(c->stream, b);
}

// Sound from the default output's monitor, from the first picture on: the
// samples' time starts where they came, counted from the first picture.
static void on_audio_process(void *data)
{
    struct capture *c = data;
    struct pw_buffer *b = pw_stream_dequeue_buffer(c->astream);
    if (!b)
        return;
    struct spa_data *d = &b->buffer->datas[0];
    if (c->started && !c->stopping && c->aenc && d->data && d->chunk) {
        const int frame = CHANNELS * sizeof(float);
        const uint32_t offset = SPA_MIN(d->chunk->offset, d->maxsize);
        const uint32_t size = SPA_MIN(d->chunk->size, d->maxsize - offset);
        const float *src = (const float *)((const uint8_t *)d->data + offset);
        int n = size / frame;
        if (c->apts < 0)
            c->apts = (int64_t)((now_ns() - c->t0) * RATE / 1000000000ull);
        const int want = c->aenc->frame_size > 0 ? c->aenc->frame_size : 960;
        while (n > 0) {
            if (c->sound->nb_samples == 0) {
                c->sound->nb_samples = want;  // make_writable keeps this size
                if (av_frame_make_writable(c->sound) < 0) {
                    stop(c, 2);
                    break;
                }
                c->sound->nb_samples = 0;
            }
            const int take = SPA_MIN(n, want - c->sound->nb_samples);
            memcpy((float *)c->sound->data[0] + (size_t)c->sound->nb_samples * CHANNELS, src,
                   (size_t)take * frame);
            c->sound->nb_samples += take;
            src += (size_t)take * CHANNELS;
            n -= take;
            if (c->sound->nb_samples == want) {
                c->sound->pts = c->apts;
                c->apts += want;
                const bool ok = encode(c, c->aenc, c->sound);
                c->sound->nb_samples = 0;
                if (!ok) {
                    stop(c, 2);
                    break;
                }
            }
        }
    }
    pw_stream_queue_buffer(c->astream, b);
}

static void on_param_changed(void *data, uint32_t id, const struct spa_pod *param)
{
    struct capture *c = data;
    if (!param || id != SPA_PARAM_Format)
        return;
    struct spa_video_info_raw f;
    if (spa_format_video_raw_parse(param, &f) < 0 || f.format != SPA_VIDEO_FORMAT_NV12)
        return;
    if (c->started && (f.size.width != c->format.size.width || f.size.height != c->format.size.height)) {
        // The MP4's picture size is fixed: a new size ends this recording.
        log_msg("the stream changed size: stopping");
        stop(c, 0);
        return;
    }
    c->format = f;
    c->have_format = true;

    uint8_t buf[256];
    struct spa_pod_builder pb = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    const struct spa_pod *params[1];
    params[0] = spa_pod_builder_add_object(&pb, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 16),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr)));
    pw_stream_update_params(c->stream, params, 1);
}

static void on_state_changed(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{
    (void)old;
    struct capture *c = data;
    if (state == PW_STREAM_STATE_ERROR) {
        log_msg("stream: %s", error ? error : "error");
        stop(c, 1);
    } else if (state == PW_STREAM_STATE_UNCONNECTED && !c->stopping) {
        log_msg("the stream went away");
        stop(c, 0);
    }
}

static void on_audio_state_changed(void *data, enum pw_stream_state old, enum pw_stream_state state,
                                   const char *error)
{
    (void)data;
    (void)old;
    if (state == PW_STREAM_STATE_ERROR)
        log_msg("sound: %s (recording without it)", error ? error : "error");
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state_changed,
    .param_changed = on_param_changed,
    .process = on_process,
};

static const struct pw_stream_events audio_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_audio_state_changed,
    .process = on_audio_process,
};

static void on_signal(void *data, int sig)
{
    (void)sig;
    stop(data, 0);
}

// The recording ends with the one who started it (barry_launcher_statsd):
// checked every second. Not PR_SET_PDEATHSIG, which fires when the starting
// *thread* ends: statsd starts it from the thread of one HTTP request, and
// every recording stopped a second in.
static void on_parent_check(void *data, uint64_t expirations)
{
    (void)expirations;
    struct capture *c = data;
    if (getppid() != c->parent) {
        log_msg("barry_launcher_statsd went away: stopping");
        stop(c, 0);
    }
}

// After the main loop: the last sound, the encoders drained, the file's end.
static void finish(struct capture *c)
{
    bool ok = c->status != 2;
    if (ok && c->sound && c->sound->nb_samples > 0) {
        c->sound->pts = c->apts;  // libopus takes a short last frame
        ok = encode(c, c->aenc, c->sound);
    }
    if (ok)
        ok = encode(c, c->venc, NULL);
    if (ok && c->aenc)
        ok = encode(c, c->aenc, NULL);
    if (!c->header) {
        if (ok)
            log_msg("the encoder gave no picture");
        ok = false;
    } else {
        const int err = av_write_trailer(c->fmt);
        if (err < 0) {
            log_msg("finish: %s", averr(err));
            ok = false;
        }
    }
    if (!ok)
        c->status = 2;
}

int main(int argc, char **argv)
{
    if (argc < 3 || argc > 4 || (argc == 4 && strcmp(argv[3], "--no-audio") != 0)) {
        fprintf(stderr, "usage: barry_capture <node serial> <out.mp4> [--no-audio]\n");
        return 1;
    }
    struct capture c = { .out = argv[2], .audio = argc < 4, .parent = getppid(), .apts = -1 };
    av_log_set_level(AV_LOG_WARNING);
    pw_init(&argc, &argv);
    c.loop = pw_main_loop_new(NULL);
    struct pw_loop *loop = pw_main_loop_get_loop(c.loop);
    pw_loop_add_signal(loop, SIGINT, on_signal, &c);
    pw_loop_add_signal(loop, SIGTERM, on_signal, &c);
    struct spa_source *parent_check = pw_loop_add_timer(loop, on_parent_check, &c);
    struct timespec every = { .tv_sec = 1 };
    pw_loop_update_timer(loop, parent_check, &every, &every, false);

    c.stream = pw_stream_new_simple(loop, "Barry Launcher recording",
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                          PW_KEY_MEDIA_ROLE, "Screen", PW_KEY_TARGET_OBJECT, argv[1], NULL),
        &stream_events, &c);

    uint8_t buf[1024];
    struct spa_pod_builder pb = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    const struct spa_pod *params[1];
    params[0] = spa_pod_builder_add_object(&pb, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_Id(SPA_VIDEO_FORMAT_NV12),
        SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(
            &SPA_RECTANGLE(1920, 1080), &SPA_RECTANGLE(2, 2), &SPA_RECTANGLE(8192, 8192)),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(
            &SPA_FRACTION(0, 1), &SPA_FRACTION(0, 1), &SPA_FRACTION(1000, 1)),
        SPA_FORMAT_VIDEO_colorMatrix, SPA_POD_Id(SPA_VIDEO_COLOR_MATRIX_BT709),
        SPA_FORMAT_VIDEO_colorRange, SPA_POD_Id(SPA_VIDEO_COLOR_RANGE_16_235));

    if (pw_stream_connect(c.stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                          PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, params, 1) < 0) {
        log_msg("cannot connect to node %s", argv[1]);
        return 1;
    }

    if (c.audio) {
        // Everything playing: a capture of the default output (its monitor).
        c.astream = pw_stream_new_simple(loop, "Barry Launcher recording sound",
            pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
                              PW_KEY_MEDIA_ROLE, "Screen", PW_KEY_STREAM_CAPTURE_SINK, "true", NULL),
            &audio_events, &c);
        uint8_t abuf[512];
        struct spa_pod_builder apb = SPA_POD_BUILDER_INIT(abuf, sizeof(abuf));
        const struct spa_pod *aparams[1];
        aparams[0] = spa_format_audio_raw_build(&apb, SPA_PARAM_EnumFormat,
            &SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_F32, .rate = RATE, .channels = CHANNELS,
                                     .position = { SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR }));
        if (!c.astream || pw_stream_connect(c.astream, PW_DIRECTION_INPUT, PW_ID_ANY,
                PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, aparams, 1) < 0)
            log_msg("cannot capture the sound: recording without it");
    }
    pw_main_loop_run(c.loop);

    if (c.started)
        finish(&c);
    else if (!c.status)
        c.status = 4;
    if (c.fmt) {
        if (c.fmt->pb)
            avio_closep(&c.fmt->pb);
        avformat_free_context(c.fmt);
    }
    for (int i = 0; i < c.npending; i++)
        av_packet_free(&c.pending[i]);
    free(c.pending);
    avcodec_free_context(&c.venc);
    avcodec_free_context(&c.aenc);
    av_frame_free(&c.picture);
    av_frame_free(&c.sound);
    av_packet_free(&c.pkt);
    if (c.astream)
        pw_stream_destroy(c.astream);
    pw_stream_destroy(c.stream);
    pw_main_loop_destroy(c.loop);
    pw_deinit();
    if (c.status == 4)
        log_msg("no frame came from the stream");
    else if (c.status == 0 || c.status == 3)
        log_msg("saved %s (%llu frames in)", c.out, (unsigned long long)c.frames);
    return c.status;
}
