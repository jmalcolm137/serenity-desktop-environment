/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "StartupCommand.h"

namespace StartupCommand {

Vector<ByteString> split(StringView command)
{
    Vector<ByteString> pieces;
    size_t start = 0;
    while (start <= command.length()) {
        size_t end = command.length();
        for (size_t i = start; i + 3 <= command.length(); ++i) {
            if (command[i] == ' ' && command[i + 1] == '&' && command[i + 2] == ' ') {
                end = i;
                break;
            }
        }
        auto piece = command.substring_view(start, end - start).trim_whitespace();
        if (!piece.is_empty())
            pieces.append(piece.to_byte_string());
        if (end >= command.length())
            break;
        start = end + 3;
    }
    return pieces;
}

}
