#pragma once
#include "../common.h"

namespace pc {

void logInit(const char* path);
void logf(const char* fmt, ...);
void logHex(const char* tag, const void* data, size_t n);

} // namespace pc
