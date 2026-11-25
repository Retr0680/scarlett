#pragma once
#include <atomic>
#include <thread>

namespace scarlett::kernelx {

enum class XboxPlmState : uint32_t {
    FullConstrained = 0, // Suspended, memory released
    Constrained     = 1, // Background mode, rendering paused
    Full            = 2  // Active rendering, foreground spec
};

class XboxPlmManager {
public:
    XboxPlmManager() = default;
    ~XboxPlmManager();

    void Initialize();
    void SetPlmState(XboxPlmState state) noexcept;
    [[nodiscard]] XboxPlmState GetPlmState() const noexcept { return current_state_.load(); }

private:
    void PlmHeartbeatLoop();

    std::atomic<XboxPlmState> current_state_{XboxPlmState::Full};
    std::thread               heartbeat_thread_;
    std::atomic<bool>         shutdown_{false};
};

}