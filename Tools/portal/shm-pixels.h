/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

// wl_shm pixel layouts the Screenshot and ScreenCast portals can be handed by
// ext-image-copy-capture-v1, and their conversion to BGRA.
//
// The compositor advertises the format its renderer reads back most cheaply:
// XRGB8888 under pixman, but XBGR8888/ABGR8888 (GL_RGBA) or the 24-bit
// BGR888/RGB888 under GLES2. Treating every buffer as BGRA swapped red and blue
// in screenshots, and a 24-bit buffer with a 32-bit stride was rejected by the
// compositor.

#include <AK/Types.h>
#include <LibGfx/Bitmap.h>

#include <wayland-client-protocol.h>

namespace Portal::ShmPixels {

// Bytes per pixel for the formats convert_to_bgra() understands, else 0.
inline int bytes_per_pixel(u32 format)
{
    switch (format) {
    case WL_SHM_FORMAT_XRGB8888:
    case WL_SHM_FORMAT_ARGB8888:
    case WL_SHM_FORMAT_XBGR8888:
    case WL_SHM_FORMAT_ABGR8888:
        return 4;
    case WL_SHM_FORMAT_BGR888:
    case WL_SHM_FORMAT_RGB888:
        return 3;
    default:
        return 0;
    }
}

inline bool is_supported(u32 format)
{
    return bytes_per_pixel(format) != 0;
}

// Of two advertised formats, the one to capture into: the native BGRA layout
// first, then any other layout this file can convert.
inline bool is_preferred_over(u32 candidate, u32 current)
{
    auto rank = [](u32 format) {
        switch (format) {
        case WL_SHM_FORMAT_XRGB8888:
        case WL_SHM_FORMAT_ARGB8888:
            return 2;
        default:
            return is_supported(format) ? 1 : 0;
        }
    };
    return rank(candidate) > rank(current);
}

// XRGB8888/ARGB8888: already B,G,R,X in memory, the layout BGRA8888 bitmaps
// and BGRx/BGRA video use.
inline bool is_bgra_layout(u32 format)
{
    return format == WL_SHM_FORMAT_XRGB8888 || format == WL_SHM_FORMAT_ARGB8888;
}

// 32-bit and R,G,B,X in memory (XBGR8888/ABGR8888): RGBx/RGBA video.
inline bool is_rgba_layout(u32 format)
{
    return format == WL_SHM_FORMAT_XBGR8888 || format == WL_SHM_FORMAT_ABGR8888;
}

// Convert rows of a wl_shm frame to opaque B,G,R,0xff pixels. Returns false for
// an unsupported format or impossible geometry.
inline bool convert_rows_to_bgra(u32 format, u8 const* src, int src_stride, u8* dst, int dst_stride, int width, int height)
{
    int const bpp = bytes_per_pixel(format);
    if (bpp == 0 || !src || !dst || width <= 0 || height <= 0 || src_stride < width * bpp || dst_stride < width * 4)
        return false;

    // In memory: XRGB/ARGB and RGB888 are B,G,R; XBGR/ABGR and BGR888 are R,G,B.
    bool const blue_first = is_bgra_layout(format) || format == WL_SHM_FORMAT_RGB888;

    for (int y = 0; y < height; ++y) {
        u8 const* s = src + static_cast<size_t>(y) * src_stride;
        u8* d = dst + static_cast<size_t>(y) * dst_stride;
        for (int x = 0; x < width; ++x, s += bpp, d += 4) {
            d[0] = blue_first ? s[0] : s[2];
            d[1] = s[1];
            d[2] = blue_first ? s[2] : s[0];
            d[3] = 0xff;
        }
    }
    return true;
}

// Copy a wl_shm frame into a new opaque BGRA8888 bitmap.
inline ErrorOr<NonnullRefPtr<Gfx::Bitmap>> convert_to_bgra(u32 format, u8 const* pixels, int width, int height, int stride)
{
    if (!is_supported(format))
        return Error::from_string_literal("unsupported wl_shm format");
    if (width <= 0 || height <= 0 || stride < width * bytes_per_pixel(format))
        return Error::from_string_literal("invalid wl_shm frame geometry");

    auto bitmap = TRY(Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, { width, height }));
    if (!convert_rows_to_bgra(format, pixels, stride, bitmap->scanline_u8(0), static_cast<int>(bitmap->pitch()), width, height))
        return Error::from_string_literal("invalid wl_shm frame geometry");
    return bitmap;
}

}
