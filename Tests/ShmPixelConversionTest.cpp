/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The Screenshot and ScreenCast portals convert whatever wl_shm layout the
// compositor advertises into BGRA. The screenshot used to wrap every frame as
// BGRA, so a GLES2 compositor's XBGR8888 frames came out with red and blue
// swapped, and 24-bit BGR888 frames were rejected for their stride. Each
// supported layout must decode an orange pixel (255, 128, 0) as orange.

#include "../Tools/portal/shm-pixels.h"

#include <AK/Format.h>
#include <LibMain/Main.h>

namespace {

int s_failures = 0;

void check(bool condition, StringView what)
{
    if (condition) {
        outln("ok: {}", what);
    } else {
        outln("FAIL: {}", what);
        ++s_failures;
    }
}

struct Case {
    u32 format;
    StringView name;
    Vector<u8> orange_pixel; // one pixel, in memory order
};

}

ErrorOr<int> serenity_main(Main::Arguments)
{
    using namespace Portal::ShmPixels;

    Vector<Case> cases {
        { WL_SHM_FORMAT_XRGB8888, "XRGB8888"sv, { 0x00, 0x80, 0xff, 0x00 } },
        { WL_SHM_FORMAT_ARGB8888, "ARGB8888"sv, { 0x00, 0x80, 0xff, 0xff } },
        { WL_SHM_FORMAT_XBGR8888, "XBGR8888"sv, { 0xff, 0x80, 0x00, 0x00 } },
        { WL_SHM_FORMAT_ABGR8888, "ABGR8888"sv, { 0xff, 0x80, 0x00, 0xff } },
        { WL_SHM_FORMAT_BGR888, "BGR888"sv, { 0xff, 0x80, 0x00 } },
        { WL_SHM_FORMAT_RGB888, "RGB888"sv, { 0x00, 0x80, 0xff } },
    };

    for (auto const& test_case : cases) {
        int const bpp = bytes_per_pixel(test_case.format);
        check(bpp == static_cast<int>(test_case.orange_pixel.size()),
            ByteString::formatted("{} is {} bytes per pixel", test_case.name, test_case.orange_pixel.size()));

        // A 3x2 frame with row padding, to exercise the stride.
        int const width = 3;
        int const height = 2;
        int const stride = width * bpp + 4;
        Vector<u8> frame;
        frame.resize(static_cast<size_t>(stride) * height);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                for (int i = 0; i < bpp; ++i)
                    frame[static_cast<size_t>(y) * stride + x * bpp + i] = test_case.orange_pixel[i];
            }
        }

        auto bitmap = convert_to_bgra(test_case.format, frame.data(), width, height, stride);
        if (bitmap.is_error()) {
            check(false, ByteString::formatted("{} converts ({})", test_case.name, bitmap.error()));
            continue;
        }
        bool all_orange = true;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                auto color = bitmap.value()->get_pixel(x, y);
                if (color.red() != 0xff || color.green() != 0x80 || color.blue() != 0x00 || color.alpha() != 0xff)
                    all_orange = false;
            }
        }
        check(all_orange, ByteString::formatted("{} decodes orange as orange", test_case.name));
    }

    // The ScreenCast portal converts a 24-bit capture into BGRx video in place,
    // into a destination whose stride need not equal width * 4.
    {
        u8 const src[] = { 0xff, 0x80, 0x00, 0x11, 0x22, 0x33 }; // BGR888: R,G,B per pixel
        u8 dst[2 * 12] = {};
        bool converted = convert_rows_to_bgra(WL_SHM_FORMAT_BGR888, src, 3, dst, 12, 1, 2);
        check(converted && dst[0] == 0x00 && dst[1] == 0x80 && dst[2] == 0xff && dst[3] == 0xff,
            "a 24-bit row converts to B,G,R,X for BGRx video"sv);
        check(converted && dst[12] == 0x33 && dst[13] == 0x22 && dst[14] == 0x11 && dst[4] == 0 && dst[11] == 0,
            "conversion honours the destination stride and leaves the padding alone"sv);
        check(!convert_rows_to_bgra(WL_SHM_FORMAT_BGR888, src, 3, dst, 3, 1, 1), "a destination row too short for BGRx is rejected"sv);
    }
    check(is_bgra_layout(WL_SHM_FORMAT_XRGB8888) && !is_bgra_layout(WL_SHM_FORMAT_XBGR8888), "XRGB8888 is the BGRA memory layout"sv);
    check(is_rgba_layout(WL_SHM_FORMAT_ABGR8888) && !is_rgba_layout(WL_SHM_FORMAT_BGR888), "ABGR8888 is the RGBA memory layout"sv);

    check(!is_supported(WL_SHM_FORMAT_RGB565), "RGB565 is not claimed as supported"sv);
    check(convert_to_bgra(WL_SHM_FORMAT_XRGB8888, nullptr, 4, 1, 8).is_error(), "a stride shorter than a row is rejected"sv);
    check(is_preferred_over(WL_SHM_FORMAT_XRGB8888, WL_SHM_FORMAT_XBGR8888), "the native BGRA layout is preferred"sv);
    check(is_preferred_over(WL_SHM_FORMAT_BGR888, WL_SHM_FORMAT_RGB565), "a convertible layout beats an unsupported one"sv);
    check(!is_preferred_over(WL_SHM_FORMAT_XBGR8888, WL_SHM_FORMAT_ARGB8888), "BGRA is not displaced by an RGB layout"sv);

    if (s_failures != 0) {
        outln("{} check(s) failed", s_failures);
        return 1;
    }
    outln("ok: every wl_shm layout keeps its channel order");
    return 0;
}
