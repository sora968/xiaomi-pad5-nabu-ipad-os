// Host test for display-urgent priority inheritance in NativeAdrenoScheduler::advance().
//
// SPDX-License-Identifier: MIT
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

struct SimJob {
    uint64_t completion = 0;
    uint32_t queue = 0;
    uint64_t producers = 0;
    bool accepted = false;
    bool issued = false;
};

struct SimRead {
    uint64_t writers = 0;
    bool cancelled = false;
};

int selectNextJob(const std::vector<SimJob>& jobs, const std::vector<SimRead>& reads) {
    // Same priority-inheritance selection logic as NativeAdrenoScheduler::advance().
    uint64_t displayUrgent = 0;
    for (const SimRead& r : reads) {
        if (!r.cancelled) {
            displayUrgent |= r.writers;
        }
    }
    for (uint32_t hop = 0; hop < 2 && displayUrgent; ++hop) {
        uint64_t expanded = displayUrgent;
        uint64_t scan = displayUrgent;
        while (scan) {
            uint32_t idx = 0;
            uint64_t tmp = scan;
            while ((tmp & 1u) == 0) {
                tmp >>= 1;
                ++idx;
            }
            scan &= scan - 1;
            if (idx < jobs.size() && jobs[idx].accepted) {
                expanded |= jobs[idx].producers;
            }
        }
        if (expanded == displayUrgent) {
            break;
        }
        displayUrgent = expanded;
    }

    int selected = -1;
    bool selectedUrgent = false;
    for (size_t i = 0; i < jobs.size(); ++i) {
        const SimJob& job = jobs[i];
        if (!job.accepted || job.issued) {
            continue;
        }
        // Per-queue FIFO head check: no earlier unissued job on same queue
        bool isHead = true;
        for (size_t j = 0; j < jobs.size(); ++j) {
            if (jobs[j].accepted && !jobs[j].issued && jobs[j].queue == job.queue &&
                jobs[j].completion < job.completion) {
                isHead = false;
                break;
            }
        }
        if (!isHead) {
            continue;
        }
        // Dependency check: every producer must already be issued
        bool depsReady = true;
        for (size_t p = 0; p < jobs.size(); ++p) {
            if (((job.producers >> p) & 1u) != 0 && jobs[p].accepted && !jobs[p].issued) {
                depsReady = false;
                break;
            }
        }
        if (!depsReady) {
            continue;
        }
        const bool urgent = ((displayUrgent >> i) & 1u) != 0;
        if (selected < 0 || (urgent && !selectedUrgent) ||
            (urgent == selectedUrgent && job.completion < jobs[size_t(selected)].completion)) {
            selected = int(i);
            selectedUrgent = urgent;
        }
    }
    return selected;
}

int gFailures = 0;
void checkImpl(bool ok, const char* expr, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL scheduler_priority_test.cpp:%d: %s\n", line, expr);
        ++gFailures;
    }
}
#define CHECK(x) checkImpl((x), #x, __LINE__)

}  // namespace

int main() {
    // Scenario 1: Background heavy queue (queue 0, completions 1 & 2) submitted BEFORE
    // app frame (queue 1, completion 3) and compositor (queue 2, completion 4, depends on 3).
    // Display scanout is waiting on compositor job 3 (index 3, bit 3).
    std::vector<SimJob> jobs(4);
    jobs[0] = {1, 0, 0, true, false};                 // bg job A
    jobs[1] = {2, 0, 0, true, false};                 // bg job B
    jobs[2] = {3, 1, 0, true, false};                 // app frame (producer for compositor)
    jobs[3] = {4, 2, (UINT64_C(1) << 2), true, false}; // compositor (blocked on app frame)

    std::vector<SimRead> reads = {{UINT64_C(1) << 3, false}};

    std::vector<uint64_t> order;
    for (int step = 0; step < 4; ++step) {
        const int pick = selectNextJob(jobs, reads);
        CHECK(pick >= 0);
        if (pick < 0) break;
        jobs[size_t(pick)].issued = true;
        order.push_back(jobs[size_t(pick)].completion);
    }
    // App frame (3) inherits urgency from compositor (4), so 3 -> 4 run BEFORE background 1 -> 2!
    CHECK(order.size() == 4);
    if (order.size() == 4) {
        CHECK(order[0] == 3);
        CHECK(order[1] == 4);
        CHECK(order[2] == 1);
        CHECK(order[3] == 2);
    }

    // Scenario 2: Cancelled display read reverts to strict FIFO (1, 2, 3, 4).
    for (SimJob& j : jobs) j.issued = false;
    reads[0].cancelled = true;
    order.clear();
    for (int step = 0; step < 4; ++step) {
        const int pick = selectNextJob(jobs, reads);
        CHECK(pick >= 0);
        if (pick < 0) break;
        jobs[size_t(pick)].issued = true;
        order.push_back(jobs[size_t(pick)].completion);
    }
    CHECK(order.size() == 4);
    if (order.size() == 4) {
        CHECK(order[0] == 1 && order[1] == 2 && order[2] == 3 && order[3] == 4);
    }

    // Scenario 3: Same-queue FIFO is NEVER violated even if second job on queue 0 is urgent.
    std::vector<SimJob> qjobs(2);
    qjobs[0] = {10, 0, 0, true, false};
    qjobs[1] = {11, 0, 0, true, false};
    std::vector<SimRead> qreads = {{UINT64_C(1) << 1, false}};
    CHECK(selectNextJob(qjobs, qreads) == 0);
    qjobs[0].issued = true;
    CHECK(selectNextJob(qjobs, qreads) == 1);

    if (gFailures != 0) {
        std::fprintf(stderr, "scheduler_priority_test: %d failure(s)\n", gFailures);
        return 1;
    }
    std::printf("{\"passed\":true,\"scenarios\":3}\n");
    return 0;
}
