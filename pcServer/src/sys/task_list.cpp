#include "task_list.h"
#include "../util/log.h"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <map>

namespace pc {

namespace {

struct ProcTimes {
    uint64_t kernel = 0;
    uint64_t user = 0;
};

std::map<uint32_t, ProcTimes> g_prev;
uint64_t g_prevTick = 0;

uint64_t nowTicks() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

std::string narrow(const wchar_t* w) {
    if (!w || !*w) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr);
    return out;
}

} // namespace

std::vector<TaskInfo> snapshotTasks() {
    std::vector<TaskInfo> out;

    DWORD bytes = 0;
    DWORD count = 0;
    std::vector<DWORD> pids(1024);
    for (;;) {
        if (!EnumProcesses(pids.data(), static_cast<DWORD>(pids.size() * sizeof(DWORD)), &bytes)) break;
        count = bytes / sizeof(DWORD);
        if (count <= pids.size()) break;
        pids.resize(count + 256);
    }
    if (count == 0) return out;

    const uint64_t tick = nowTicks();
    const uint64_t span = (tick > g_prevTick) ? (tick - g_prevTick) : 0;

    // Processor count, for the per process cpu percentage.
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const double ticksPerSecond = static_cast<double>(si.dwNumberOfProcessors) * 10000000.0;

    for (DWORD i = 0; i < count; i++) {
        const DWORD pid = pids[i];
        if (pid == 0) continue;

        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
        if (!h) continue;

        TaskInfo t;
        t.pid = pid;

        wchar_t nameBuf[MAX_PATH] = {0};
        DWORD nameLen = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, nameBuf, &nameLen) && nameLen > 0) {
            std::string full = narrow(nameBuf);
            size_t slash = full.find_last_of("/\\");
            t.name = (slash == std::string::npos) ? full : full.substr(slash + 1);
            t.path = full;
        } else {
            t.name = "pid-" + std::to_string(pid);
        }

        PROCESS_MEMORY_COUNTERS pmc{};
        if (GetProcessMemoryInfo(h, &pmc, sizeof(pmc))) {
            t.memoryBytes = pmc.WorkingSetSize;
        }

        FILETIME ct, ex, kt, ut;
        if (GetProcessTimes(h, &ct, &ex, &kt, &ut)) {
            ProcTimes now;
            now.kernel = (static_cast<uint64_t>(kt.dwHighDateTime) << 32) | kt.dwLowDateTime;
            now.user = (static_cast<uint64_t>(ut.dwHighDateTime) << 32) | ut.dwLowDateTime;

            auto it = g_prev.find(pid);
            if (it != g_prev.end() && span > 0) {
                uint64_t dk = now.kernel > it->second.kernel ? now.kernel - it->second.kernel : 0;
                uint64_t du = now.user > it->second.user ? now.user - it->second.user : 0;
                double used = static_cast<double>(dk + du);
                double pct = used / (static_cast<double>(span) * ticksPerSecond) * 100.0;
                if (pct < 0) pct = 0;
                if (pct > 999) pct = 999;
                t.cpuPercent = static_cast<uint32_t>(pct + 0.5);
            }
            g_prev[pid] = now;
        }

        DWORD status = 0;
        if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) {
            t.responsive = false;   // the main window is not pumping messages
        }
        (void)status;

        CloseHandle(h);
        out.push_back(std::move(t));
    }

    // Drop the bookkeeping for processes that are gone.
    for (auto it = g_prev.begin(); it != g_prev.end();) {
        bool alive = false;
        for (const auto& t : out) if (t.pid == it->first) { alive = true; break; }
        if (!alive) it = g_prev.erase(it); else ++it;
    }
    g_prevTick = tick;

    std::sort(out.begin(), out.end(), [](const TaskInfo& a, const TaskInfo& b) {
        if (a.cpuPercent != b.cpuPercent) return a.cpuPercent > b.cpuPercent;
        return a.memoryBytes > b.memoryBytes;
    });
    return out;
}

bool endTask(uint32_t pid) {
    HANDLE h = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    BOOL ok = TerminateProcess(h, 0);
    CloseHandle(h);
    return ok != FALSE;
}

} // namespace pc
