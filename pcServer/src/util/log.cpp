#include "log.h"

namespace pc {

static FILE*      g_file = nullptr;
static std::mutex g_mtx;

static void stamp() {
    SYSTEMTIME st; GetLocalTime(&st);
    printf("[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    if (g_file) fprintf(g_file, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
}

void logInit(const char* path) {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (!g_file) g_file = fopen(path ? path : "pc_remote.log", "a");
}

void logf(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_mtx);
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    stamp();
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    if (g_file) { vfprintf(g_file, fmt, ap2); fputc('\n', g_file); fflush(g_file); }
    va_end(ap2);
    va_end(ap);
}

void logHex(const char* tag, const void* data, size_t n) {
    const uint8_t* p = (const uint8_t*)data;
    std::string s;
    char b[4];
    for (size_t i = 0; i < n && i < 32; i++) { snprintf(b, sizeof(b), "%02x", p[i]); s += b; }
    logf("%s [%zu] %s", tag, n, s.c_str());
}

} // namespace pc
