#pragma once
#include "../common.h"

#include <cstdint>
#include <string>
#include <vector>

namespace pc {

// One running process, as reported to the client.
struct TaskInfo {
    uint32_t pid = 0;
    std::string name;      // short name
    std::string path;      // full path, may be empty
    uint32_t cpuPercent = 0;
    uint64_t memoryBytes = 0;
    bool    responsive = true;
};

// Snapshot of the process table. [cpuPercent] is measured against the window
// since the previous call, so the first call reports zero for everything.
std::vector<TaskInfo> snapshotTasks();

// Ask a process to close. Returns true when the request was accepted.
bool endTask(uint32_t pid);

} // namespace pc
