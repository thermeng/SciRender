#pragma once

#include <atomic>
#include <chrono>
#include <thread>

namespace fvm {

// Pause/Step take effect at an iteration boundary so Save is a valid restart point.
struct Cancellable {
    void requestCancel() {
        cancelRequested_.store(true, std::memory_order_release);
        paused_.store(false, std::memory_order_release);
        stepBudget_.store(0, std::memory_order_release);
    }
    void resetCancel() { cancelRequested_.store(false, std::memory_order_release); }
    bool isCancelRequested() const { return cancelRequested_.load(std::memory_order_acquire); }

    void requestPause() { paused_.store(true, std::memory_order_release); }
    void requestResume() {
        stepBudget_.store(0, std::memory_order_release);
        pausedAck_.store(false, std::memory_order_release);
        paused_.store(false, std::memory_order_release);
    }
    void requestStep() {
        stepBudget_.store(1, std::memory_order_release);
        pausedAck_.store(false, std::memory_order_release);
        paused_.store(true, std::memory_order_release);
    }
    bool isPaused() const { return paused_.load(std::memory_order_acquire); }
    // Parked at a step boundary: only then is state a valid restart point.
    bool isPauseSettled() const { return pausedAck_.load(std::memory_order_acquire); }
    bool hasStepBudget() const { return stepBudget_.load(std::memory_order_acquire) > 0; }

    // Returns false on cancel; public so base-only drivers can park at a step boundary.
    bool waitIfPaused() {
        for (;;) {
            if (cancelRequested_.load(std::memory_order_acquire)) {
                pausedAck_.store(false, std::memory_order_release);
                return false;
            }
            if (!paused_.load(std::memory_order_acquire)) {
                pausedAck_.store(false, std::memory_order_release);
                return true;
            }
            const int budget = stepBudget_.load(std::memory_order_acquire);
            if (budget > 0) {
                stepBudget_.store(budget - 1, std::memory_order_release);
                pausedAck_.store(false, std::memory_order_release);
                return true;
            }
            pausedAck_.store(true, std::memory_order_release);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    std::atomic<bool> cancelRequested_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> pausedAck_{false};
    std::atomic<int> stepBudget_{0};
};

} // namespace fvm
