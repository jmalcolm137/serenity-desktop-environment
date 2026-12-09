/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

// wl_shm pixel layouts the Screenshot portal can be handed by
// ext-image-copy-capture-v1, and their conversion to a BGRA8888 Gfx::Bitmap.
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

// Copy a wl_shm frame into a new opaque BGRA8888 bitmap.
inline ErrorOr<NonnullRefPtr<Gfx::Bitmap>> convert_to_bgra(u32 format, u8 const* pixels, int width, int height, int stride)
{
    int const bpp = bytes_per_pixel(format);
    if (bpp == 0)
        return Error::from_string_literal("unsupported wl_shm format");
    if (width <= 0 || height <= 0 || stride < width * bpp)
        return Error::from_string_literal("invalid wl_shm frame geometry");

    // In memory: XRGB/ARGB and RGB888 are B,G,R; XBGR/ABGR and BGR888 are R,G,B.
    bool const blue_first = format == WL_SHM_FORMAT_XRGB8888
        || format == WL_SHM_FORMAT_ARGB8888
        || format == WL_SHM_FORMAT_RGB888;

    auto bitmap = TRY(Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, { width, height }));
    for (int y = 0; y < height; ++y) {
        u8 const* src = pixels + static_cast<size_t>(y) * stride;
        u8* dst = bitmap->scanline_u8(y);
        for (int x = 0; x < width; ++x, src += bpp, dst += 4) {
            dst[0] = blue_first ? src[0] : src[2];
            dst[1] = src[1];
            dst[2] = blue_first ? src[2] : src[0];
            dst[3] = 0xff;
        }
    }
    return bitmap;
}

}
