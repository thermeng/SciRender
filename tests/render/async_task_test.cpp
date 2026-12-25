#include "doctest/doctest.h"
#include "render/settings/async_task.h"

#include <atomic>
#include <chrono>
#include <thread>

using namespace std::chrono_literals;

TEST_CASE("render.async.debounce_expires_by_deadline") {
    async_core::Debounce d;
    const auto t0 = async_core::Clock::time_point{};
    CHECK_FALSE(d.armed());
    CHECK_FALSE(d.expired(t0 + 1000ms));

    d.arm(150ms, t0);
    CHECK(d.armed());
    CHECK_FALSE(d.expired(t0 + 100ms));
    CHECK(d.armed());
    CHECK(d.expired(t0 + 200ms));
    CHECK_FALSE(d.armed()); // one-shot

    d.arm(150ms, t0 + 200ms);
    d.arm(150ms, t0 + 300ms); // re-arm resets deadline
    CHECK_FALSE(d.expired(t0 + 400ms));
    CHECK(d.expired(t0 + 500ms));

    d.arm(150ms, t0);
    d.disarm();
    CHECK_FALSE(d.expired(t0 + 1000ms));
}

TEST_CASE("render.async.completion_queue_drains_in_order") {
    auto q = std::make_shared<async_core::CompletionQueue<int>>();
    CHECK(q->empty());
    q->post(1);
    q->post(2);
    CHECK_FALSE(q->empty());
    const auto drained = q->drain();
    REQUIRE(drained.size() == 2);
    CHECK(drained[0] == 1);
    CHECK(drained[1] == 2);
    CHECK(q->empty());
    CHECK(q->drain().empty());
}

TEST_CASE("render.async.thread_pool_runs_tasks") {
    async_core::ThreadPool pool(2);
    std::atomic<int> counter{0};
    std::atomic<bool> release{false};
    pool.submit([&] {
        while (!release.load())
            std::this_thread::sleep_for(1ms);
        ++counter;
    });
    pool.submit([&] { ++counter; });

    // Wait (bounded) for the free worker's task to run.
    for (int i = 0; i < 500 && counter.load() < 1; ++i)
        std::this_thread::sleep_for(2ms);
    CHECK(counter.load() == 1);

    release.store(true);
    for (int i = 0; i < 500 && counter.load() < 2; ++i)
        std::this_thread::sleep_for(2ms);
    CHECK(counter.load() == 2);
}
