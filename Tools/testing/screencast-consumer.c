/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// R5 ScreenCast consumer probe.
//
// Connects to the SDE ScreenCast PipeWire node and reports what the producer
// actually delivers: the SPA buffer data type (SPA_DATA_DmaBuf vs
// SPA_DATA_MemFd) and whether SPA_META_Cursor is present. This is the
// verification the portal docs ask for (§6.2/§6.3) — "the consumer receives
// SPA_DATA_DmaBuf, not MemFd" and "the metadata arrives as SPA_META_Cursor".
//
// Usage: screencast-consumer [target] [buffer-count]
//   target       node name, or a numeric node id / serial (default: sde-screencast)
//   buffer-count how many buffers to inspect before exiting (default: 5)
//
// CONSUMER_SAMPLE=x,y also decodes the pixel at (x, y) of every buffer according
// to the negotiated video format and prints it as "CONSUMER pixel ... #rrggbb",
// so a test can check that the stream's colours match the screen (a producer
// that describes its buffers with the wrong format swaps the channels).
// CONSUMER_UNTIL=#rrggbb stops as soon as a sampled pixel has that colour (the
// buffer count is then only an upper bound).

#ifndef _GNU_SOURCE
#    define _GNU_SOURCE
#endif

#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/raw.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>

#include <drm_fourcc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

struct consumer {
    struct pw_main_loop* loop;
    struct pw_stream* stream;
    char const* target;
    int wanted;
    int seen;
    int dmabuf;
    int memfd;
    int cursor_meta;
    int cursor_bitmap;
    int quit;
    // The negotiated format, for CONSUMER_SAMPLE.
    uint32_t format;
    uint64_t modifier;
    int has_modifier;
    int sample;
    int sample_x;
    int sample_y;
    char const* until;
    int until_seen;
};

static struct consumer g = { 0 };

// Decode one pixel of a raw video buffer to R, G, B. Returns 0 for a format this
// probe does not know.
static int decode_pixel(uint32_t format, uint8_t const* p, uint8_t* r, uint8_t* gr, uint8_t* b)
{
    switch (format) {
    case SPA_VIDEO_FORMAT_BGRA:
    case SPA_VIDEO_FORMAT_BGRx:
    case SPA_VIDEO_FORMAT_BGR:
        *b = p[0], *gr = p[1], *r = p[2];
        return 1;
    case SPA_VIDEO_FORMAT_RGBA:
    case SPA_VIDEO_FORMAT_RGBx:
    case SPA_VIDEO_FORMAT_RGB:
        *r = p[0], *gr = p[1], *b = p[2];
        return 1;
    case SPA_VIDEO_FORMAT_ARGB:
    case SPA_VIDEO_FORMAT_xRGB:
        *r = p[1], *gr = p[2], *b = p[3];
        return 1;
    case SPA_VIDEO_FORMAT_ABGR:
    case SPA_VIDEO_FORMAT_xBGR:
        *b = p[1], *gr = p[2], *r = p[3];
        return 1;
    default:
        return 0;
    }
}

static int bytes_per_pixel(uint32_t format)
{
    return (format == SPA_VIDEO_FORMAT_RGB || format == SPA_VIDEO_FORMAT_BGR) ? 3 : 4;
}

static void sample_buffer(struct consumer* c, struct spa_buffer* spa_buffer, char const* kind)
{
    if (!c->sample || spa_buffer->n_datas < 1)
        return;
    struct spa_data* d = &spa_buffer->datas[0];
    if (!d->chunk || d->chunk->size == 0 || d->chunk->stride <= 0) {
        fprintf(stderr, "CONSUMER pixel %d,%d: empty chunk\n", c->sample_x, c->sample_y);
        return;
    }
    uint8_t const* base = d->data;
    void* mapped = NULL;
    size_t mapped_size = 0;
    // A linear DMA-BUF can be mapped and read directly; a tiled one cannot.
    if (!base && d->type == SPA_DATA_DmaBuf && d->fd >= 0
        && (!c->has_modifier || c->modifier == DRM_FORMAT_MOD_LINEAR)) {
        mapped_size = d->mapoffset + d->maxsize;
        mapped = mmap(NULL, mapped_size, PROT_READ, MAP_SHARED, (int)d->fd, 0);
        if (mapped == MAP_FAILED)
            mapped = NULL;
        else
            base = (uint8_t const*)mapped + d->mapoffset;
    }
    if (!base) {
        fprintf(stderr, "CONSUMER pixel %d,%d: %s buffer is not mappable\n", c->sample_x, c->sample_y, kind);
        return;
    }
    size_t offset = (size_t)d->chunk->offset + (size_t)c->sample_y * (size_t)d->chunk->stride
        + (size_t)c->sample_x * (size_t)bytes_per_pixel(c->format);
    uint8_t r, gr, b;
    if (offset + 4 <= d->maxsize && decode_pixel(c->format, base + offset, &r, &gr, &b)) {
        char hex[8];
        snprintf(hex, sizeof(hex), "#%02x%02x%02x", r, gr, b);
        printf("CONSUMER pixel %d,%d %s spa-format=%u %s\n", c->sample_x, c->sample_y, kind, c->format, hex);
        if (c->until && strcmp(hex, c->until) == 0)
            c->until_seen = 1;
    } else
        fprintf(stderr, "CONSUMER pixel %d,%d: cannot decode spa-format %u\n", c->sample_x, c->sample_y, c->format);
    fflush(stdout);
    if (mapped)
        munmap(mapped, mapped_size);
}

static void on_process(void* data)
{
    struct consumer* c = data;
    struct pw_buffer* buffer = pw_stream_dequeue_buffer(c->stream);
    if (!buffer)
        return;
    struct spa_buffer* spa_buffer = buffer->buffer;
    char const* kind = "?";
    if (spa_buffer->n_datas > 0) {
        if (spa_buffer->datas[0].type == SPA_DATA_DmaBuf) {
            c->dmabuf++;
            kind = "DMA-BUF";
        } else if (spa_buffer->datas[0].type == SPA_DATA_MemFd) {
            c->memfd++;
            kind = "memfd";
        }
    }
    struct spa_meta_cursor* cursor = spa_buffer_find_meta_data(spa_buffer, SPA_META_Cursor, sizeof(struct spa_meta_cursor));
    if (cursor && cursor->id != 0) {
        c->cursor_meta++;
        if (cursor->bitmap_offset >= sizeof(struct spa_meta_cursor))
            c->cursor_bitmap++;
    }
    sample_buffer(c, spa_buffer, kind);
    pw_stream_queue_buffer(c->stream, buffer);
    c->seen++;
    fprintf(stderr, "CONSUMER buffer %d: %s%s\n", c->seen, kind,
        (cursor && cursor->id != 0) ? " +cursor-meta" : "");
    if (c->seen >= c->wanted || c->until_seen) {
        c->quit = 1;
        pw_main_loop_quit(c->loop);
    }
}

static void on_param_changed(void* data, uint32_t id, const struct spa_pod* param)
{
    (void)data;
    if (id != SPA_PARAM_Format || !param)
        return;
    struct spa_video_info_raw info;
    if (spa_format_video_raw_parse(param, &info) < 0)
        return;
    printf("CONSUMER format %dx%d spa-format=%d%s\n", info.size.width, info.size.height, info.format,
        (info.flags & SPA_VIDEO_FLAG_MODIFIER) ? " modifier" : "");
    g.format = info.format;
    g.has_modifier = (info.flags & SPA_VIDEO_FLAG_MODIFIER) != 0;
    g.modifier = info.modifier;

    // Tell the producer we can consume DMA-BUF and memfd buffers, so a DMA-BUF
    // producer/consumer pair can be negotiated (docs' DMA-BUF procedure).
    uint8_t buffer[1024];
    struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    int stride = (int)info.size.width * 4;
    int buffertypes = (1 << SPA_DATA_DmaBuf) | (1 << SPA_DATA_MemFd);
    struct spa_pod* params[4];
    int n = 0;
    params[n++] = spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 1, 8),
        SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
        SPA_PARAM_BUFFERS_size, SPA_POD_Int(stride * (int)info.size.height),
        SPA_PARAM_BUFFERS_stride, SPA_POD_Int(stride),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(buffertypes));
    params[n++] = spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
        SPA_PARAM_META_size, SPA_POD_Int((int)sizeof(struct spa_meta_header)));
    params[n++] = spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_VideoDamage),
        SPA_PARAM_META_size, SPA_POD_CHOICE_RANGE_Int((int)sizeof(struct spa_meta_region) * 16,
            (int)sizeof(struct spa_meta_region), (int)sizeof(struct spa_meta_region) * 16));
    params[n++] = spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Cursor),
        SPA_PARAM_META_size, SPA_POD_CHOICE_RANGE_Int((int)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 256 * 256 * 4),
            (int)sizeof(struct spa_meta_cursor), (int)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 256 * 256 * 4)));
    pw_stream_update_params(g.stream, (const struct spa_pod**)params, n);
}

static void on_state_changed(void* data, enum pw_stream_state old, enum pw_stream_state state, char const* error)
{
    (void)data;
    (void)old;
    fprintf(stderr, "CONSUMER state %s%s%s\n", pw_stream_state_as_string(state), error ? " " : "", error ? error : "");
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state_changed,
    .param_changed = on_param_changed,
    .process = on_process,
};

int main(int argc, char** argv)
{
    pw_init(&argc, &argv);
    g.target = argc > 1 ? argv[1] : "sde-screencast";
    g.wanted = argc > 2 ? atoi(argv[2]) : 5;
    if (getenv("CONSUMER_SAMPLE") && sscanf(getenv("CONSUMER_SAMPLE"), "%d,%d", &g.sample_x, &g.sample_y) == 2)
        g.sample = 1;
    g.until = getenv("CONSUMER_UNTIL");

    g.loop = pw_main_loop_new(NULL);
    if (!g.loop) {
        fprintf(stderr, "screencast-consumer: pw_main_loop_new failed\n");
        return 2;
    }

    struct pw_properties* props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Screen",
        NULL);
    // Prefer the serial (v6) when given a number, else the node name.
    pw_properties_set(props, PW_KEY_TARGET_OBJECT, g.target);

    g.stream = pw_stream_new_simple(pw_main_loop_get_loop(g.loop), "sde-screencast-consumer", props,
        &stream_events, &g);
    if (!g.stream) {
        fprintf(stderr, "screencast-consumer: pw_stream_new_simple failed\n");
        return 2;
    }

    uint8_t buffer[4096];
    struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    struct spa_rectangle min_size = SPA_RECTANGLE(1, 1);
    struct spa_rectangle max_size = SPA_RECTANGLE(16384, 16384);
    struct spa_fraction min_rate = SPA_FRACTION(0, 1);
    struct spa_fraction max_rate = SPA_FRACTION(1000, 1);
    struct spa_pod* params[5];
    int n_params = 0;
    // With CONSUMER_DMABUF set, first advertise a DMA-BUF format (modifier,
    // DONT_FIXATE) so a DMA-BUF producer can be negotiated; else SHM only.
    if (getenv("CONSUMER_DMABUF")) {
        struct spa_pod_frame frame;
        spa_pod_builder_push_object(&builder, &frame, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
        spa_pod_builder_add(&builder, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), 0);
        spa_pod_builder_add(&builder, SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), 0);
        spa_pod_builder_add(&builder, SPA_FORMAT_VIDEO_format,
            SPA_POD_CHOICE_ENUM_Id(7, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_RGBA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_ARGB, SPA_VIDEO_FORMAT_xRGB), 0);
        spa_pod_builder_add(&builder, SPA_FORMAT_VIDEO_size,
            SPA_POD_CHOICE_RANGE_Rectangle(SPA_POD_Rectangle(&max_size), SPA_POD_Rectangle(&min_size), SPA_POD_Rectangle(&max_size)), 0);
        spa_pod_builder_add(&builder, SPA_FORMAT_VIDEO_framerate,
            SPA_POD_CHOICE_RANGE_Fraction(SPA_POD_Fraction(&max_rate), SPA_POD_Fraction(&min_rate), SPA_POD_Fraction(&max_rate)), 0);
        spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY);
        spa_pod_builder_long(&builder, DRM_FORMAT_MOD_LINEAR);
        params[n_params++] = spa_pod_builder_pop(&builder, &frame);
    }
    {
        struct spa_pod_frame frame;
        spa_pod_builder_push_object(&builder, &frame, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
        spa_pod_builder_add(&builder, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), 0);
        spa_pod_builder_add(&builder, SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), 0);
        spa_pod_builder_add(&builder, SPA_FORMAT_VIDEO_format,
            SPA_POD_CHOICE_ENUM_Id(7, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_RGBA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_ARGB, SPA_VIDEO_FORMAT_xRGB), 0);
        spa_pod_builder_add(&builder, SPA_FORMAT_VIDEO_size,
            SPA_POD_CHOICE_RANGE_Rectangle(SPA_POD_Rectangle(&max_size), SPA_POD_Rectangle(&min_size), SPA_POD_Rectangle(&max_size)), 0);
        spa_pod_builder_add(&builder, SPA_FORMAT_VIDEO_framerate,
            SPA_POD_CHOICE_RANGE_Fraction(SPA_POD_Fraction(&max_rate), SPA_POD_Fraction(&min_rate), SPA_POD_Fraction(&max_rate)), 0);
        params[n_params++] = spa_pod_builder_pop(&builder, &frame);
    }
    // Accept DMA-BUF or memfd buffers, and the metadata a producer may attach.
    params[n_params++] = spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 1, 8),
        SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_DmaBuf) | (1 << SPA_DATA_MemFd)));
    params[n_params++] = spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
        SPA_PARAM_META_size, SPA_POD_Int((int)sizeof(struct spa_meta_header)));
    params[n_params++] = spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Cursor),
        SPA_PARAM_META_size, SPA_POD_CHOICE_RANGE_Int((int)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 256 * 256 * 4),
            (int)sizeof(struct spa_meta_cursor), (int)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 256 * 256 * 4)));

    if (pw_stream_connect(g.stream, PW_DIRECTION_INPUT, PW_ID_ANY,
            PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, (const struct spa_pod**)params, n_params) < 0) {
        fprintf(stderr, "screencast-consumer: pw_stream_connect failed\n");
        return 2;
    }

    pw_main_loop_run(g.loop);

    printf("CONSUMER buffers=%d dmabuf=%d memfd=%d cursor_meta=%d cursor_bitmap=%d\n",
        g.seen, g.dmabuf, g.memfd, g.cursor_meta, g.cursor_bitmap);
    if (g.dmabuf > 0)
        printf("CONSUMER verdict: zero-copy DMA-BUF buffers\n");
    else if (g.memfd > 0)
        printf("CONSUMER verdict: memfd buffers (no DMA-BUF negotiated)\n");
    else
        printf("CONSUMER verdict: no buffers seen\n");
    if (g.cursor_meta > 0)
        printf("CONSUMER verdict: SPA_META_Cursor present (%d with bitmap)\n", g.cursor_bitmap);

    pw_stream_destroy(g.stream);
    pw_main_loop_destroy(g.loop);
    pw_deinit();
    return g.seen > 0 ? 0 : 1;
}
