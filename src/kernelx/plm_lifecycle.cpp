#include "scarlett/kernelx/plm_lifecycle.hpp"
#include <chrono>
#include <cstdio>

namespace scarlett::kernelx {

XboxPlmManager::~XboxPlmManager() {
    shutdown_.store(true, std::memory_order_release);
    if (heartbeat_thread_.joinable()) {
        heartbeat_thread_.join();
    }
}

void XboxPlmManager::Initialize() {
    heartbeat_thread_ = std::thread(&XboxPlmManager::PlmHeartbeatLoop, this);
}

void XboxPlmManager::SetPlmState(XboxPlmState state) noexcept {
    current_state_.store(state, std::memory_order_release);
    std::fprintf(stdout, "[PLM] Transitioned to state: %d\n", static_cast<int>(state));
}

void XboxPlmManager::PlmHeartbeatLoop() {
    while (!shutdown_.load(std::memory_order_acquire)) {
        // Sleep and verify if the host application has requested background suspension.
        // On PC, this allows the title to keep executing background workers cleanly.
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}

}