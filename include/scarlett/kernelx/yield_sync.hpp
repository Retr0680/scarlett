#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "scarlett/kernelx/sync_primitives.hpp"

namespace scarlett::kernelx {

class YieldSync {
public:
    // Performs a high-precision yielding wait loop for thread timing (microsecond resolution)
    static void PreciseSleep(uint32_t microseconds) noexcept {
        LARGE_INTEGER frequency;
        LARGE_INTEGER start;
        LARGE_INTEGER current;

        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&start);

        const double target_ticks = (static_cast<double>(microseconds) * frequency.QuadPart) / 1000000.0;
        
        while (true) {
            QueryPerformanceCounter(&current);
            const double elapsed_ticks = static_cast<double>(current.QuadPart - start.QuadPart);
            
            if (elapsed_ticks >= target_ticks) {
                break;
            }

            // Yield SMT cycles if we are far from the target threshold, otherwise spin with PAUSE
            const double remaining_ticks = target_ticks - elapsed_ticks;
            const double yield_threshold = static_cast<double>(frequency.QuadPart) / 1000.0; // 1 ms

            if (remaining_ticks > yield_threshold) {
                Sleep(1); // Yield execution slot to OS scheduler
            } else {
                CpuYield(); // Fast pipeline execution barrier
            }
        }
    }
};

}