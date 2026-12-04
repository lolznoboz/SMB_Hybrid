#pragma once

#include <stdio.h>
#include <stdarg.h>

// printf logging. On PS3 stdout only reaches a debug console, so the PS3
// build also appends every line to smb_log.txt in the game's USRDIR (fetch
// it over FTP). The file is truncated at the first line of each run.
namespace smb {

inline void logLine(const char* prefix, const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    printf("%s%s\n", prefix, buf);
#ifdef SMB_PLATFORM_PS3
    static FILE* s_file = NULL;
    static bool s_tried = false;
    if (!s_tried) {
        s_tried = true;
        s_file = fopen("/dev_hdd0/game/" SMB_TITLE_ID "/USRDIR/smb_log.txt", "w");
    }
    if (s_file) {
        fprintf(s_file, "%s%s\n", prefix, buf);
        fflush(s_file);
    }
#endif
}

} // namespace smb

#define SMB_LOG(...)   ::smb::logLine("[smb] ", __VA_ARGS__)
#define SMB_WARN(...)  ::smb::logLine("[smb][warn] ", __VA_ARGS__)
#define SMB_ERROR(...) ::smb::logLine("[smb][error] ", __VA_ARGS__)
