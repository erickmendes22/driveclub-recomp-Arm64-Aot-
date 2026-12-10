#include <cassert>

#include "../gpu/shim/bbport_android_draw_affinity.h"

int main() {
    cpu_set_t allowed{}, fast{};
    BbThreads::CpuScores scores{};
    for (int cpu : {0, 1, 2, 4, 6, 7}) {
        CPU_SET(cpu, &allowed);
        scores[cpu] = 700;
    }
    scores[4] = scores[6] = 1024;
    scores[5] = 2048; // Outside Android's allowed mask.
    assert(BbThreads::SelectFastRecordingCores(allowed, scores, fast));
    assert(CPU_COUNT(&fast) == 2 && CPU_ISSET(4, &fast) && CPU_ISSET(6, &fast));

    scores[6] = 0; // Incomplete topology data.
    assert(!BbThreads::SelectFastRecordingCores(allowed, scores, fast));
    scores[6] = scores[4] = 700; // Homogeneous CPUs.
    assert(!BbThreads::SelectFastRecordingCores(allowed, scores, fast));
    scores[4] = 1024; // Only one prime CPU.
    assert(!BbThreads::SelectFastRecordingCores(allowed, scores, fast));
    scores[6] = 1024;
    CPU_CLR(7, &allowed); // A narrow foreground cpuset.
    assert(!BbThreads::SelectFastRecordingCores(allowed, scores, fast));
}
