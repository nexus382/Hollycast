// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <unistd.h>

namespace ColdTapTrace
{
inline void record(const char *format, ...) __attribute__((format(printf, 1, 2)));

inline void record(const char *format, ...)
{
    static const char *const path = std::getenv("TMPDIR");
    if (path == nullptr || path[0] != '/')
        return;

    static std::mutex lock;
    std::lock_guard<std::mutex> guard(lock);
    static int file = [] (const char *directory) {
        const std::string filename = std::string(directory) + "/hollycast-color-file-"
            + std::to_string(getpid()) + ".trace";
        return open(filename.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    }(path);
    static unsigned sequence = 0;
    constexpr unsigned maxRecords = 128;
    if (file < 0 || sequence == maxRecords)
        return;

    char line[256];
    const int prefix = std::snprintf(line, sizeof(line), "%03u pid=%d ",
        sequence + 1, static_cast<int>(getpid()));
    if (prefix < 0 || prefix >= static_cast<int>(sizeof(line)))
        return;

    va_list arguments;
    va_start(arguments, format);
    const int length = std::vsnprintf(line + prefix, sizeof(line) - prefix, format, arguments);
    va_end(arguments);
    if (length < 0 || length >= static_cast<int>(sizeof(line)) - prefix)
        return;

    const int size = prefix + length + 1;
    line[size - 1] = '\n';
    int written = 0;
    while (written < size)
    {
        const ssize_t count = write(file, line + written, size - written);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
        {
            close(file);
            file = -1;
            return;
        }
        written += static_cast<int>(count);
    }
    ++sequence;
}
}
