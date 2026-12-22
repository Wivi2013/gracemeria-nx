#pragma once
#include <cstdio>
#define REXLOG_ERROR(fmt_text, ...) std::fprintf(stderr, "[lz4b error] %s\n", fmt_text)
#define REXLOG_INFO(fmt_text, ...) std::fprintf(stderr, "[lz4b info] %s\n", fmt_text)
