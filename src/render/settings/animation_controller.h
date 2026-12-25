#pragma once

#include <cstdint>
#include <functional>

#include <atomic>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "io/mesh_loader.h"
#include "io/pvd_parser.h"
#include "render/settings/async_task.h"

// AnimationController — streaming playback engine for .pvd time sequences.
//
// Owns a PvdSequence, a bounded per-frame mesh cache, and a serial async
// loader that prefetches frames ahead of the playhead (worker pool + token
// guard, same stale-result pattern as the other controllers). The host
// thread drives it through play/pause/seek and poll(); each parsed frame is handed to
// the host via onFrameReady as an immutable shared_ptr (zero copy), only from poll().
//
// The controller has NO GL dependencies: workers only run parsers and
// mergeRenderMeshes, so the whole engine is unit-testable headlessly.
class AnimationController {
public:
    AnimationController();

    // Loads (and starts playing) a .pvd collection. An empty sequence or a
    // missing index emits errorOccurred and leaves prior state untouched.
    void loadPvd(const std::string& filePath);
    // Halts playback and cancels queued loads but KEEPS the sequence + cache
    // (used when the user pauses).
    void pause();
    void play();
    void togglePlay();
    // Full teardown: stops playback, drops cache and sequence.
    void clear();

    bool hasSequence() const { return m_sequence.frameCount() > 0; }
    bool isPlaying() const { return m_playing; }
    std::string sequenceName() const;
    const std::string& sourcePath() const { return m_sourcePath; }

    int frameCount() const { return m_sequence.frameCount(); }
    int currentFrame() const { return m_displayFrame; }
    double frameTime(int i) const { return m_sequence.frameTime(i); }
    double currentTime() const {
        return (m_displayFrame >= 0 && m_displayFrame < frameCount())
            ? m_sequence.frameTime(m_displayFrame) : 0.0;
    }

    // Frames per second playback rate.
    double fps() const { return m_fps; }
    void setFps(double v);
    double speedMultiplier() const { return m_speedMultiplier; }
    void setSpeedMultiplier(double v);
    bool loop() const { return m_loop; }
    void setLoop(bool v);
    int loopRangeStart() const { return m_loopStart; }
    int loopRangeEnd() const { return m_loopEnd; }
    void setLoopRange(int start, int end);
    bool loopRangeActive() const { return m_loopRangeActive; }
    void setLoopRangeActive(bool v);
    double effectiveFps() const { return m_fps * m_speedMultiplier; }

    // Seek to the nearest frame for a given physical time.
    void seekToTime(double t);

    // True while loads are queued/in flight for frames ahead of the playhead.
    bool isBuffering() const {
        return !m_inFlights.empty() || !m_loadQueue.empty();
    }
    // 0..1 progress of the prefetch queue (frames loaded / frames needed).
    float bufferingProgress() const;

    void stepForward();
    void stepBackward();
    void seek(int frameIndex);

    // Drains loader completions and advances playback. Call from the host
    // thread at least once per frame while active.
    void poll();

    // Fired on every visible state change. UI syncs by re-reading getters.
    std::function<void()> onStateChanged;
    // A parsed frame is ready to display. mesh is never null here.
    std::function<void(std::shared_ptr<const RenderMesh>, int, double)> onFrameReady;
    std::function<void(const std::string&)> onErrorOccurred;

private:
    using MeshPtr = std::shared_ptr<const RenderMesh>;
    struct FrameLoadResult {
        MeshPtr mesh;
        std::string error;
        int index = -1;
        uint64_t gen = 0;
    };

    void publishFrame(MeshPtr mesh, int index);
    void updatePrefetch();
    void pumpQueue();
    // protectedIndex: a frame that must survive this eviction pass (e.g. the
    // frame that just finished parsing and is about to be published). The
    // keep-window is anchored on BOTH the last displayed frame and the current
    // playhead target, so a loop-wrap / seek to a distant frame never evicts
    // the frame it is about to show.
    void evictOutsideWindow(int protectedIndex = -1);

    PvdSequence m_sequence;
    std::string m_sourcePath;
    std::string m_errorContext;   // sequence name for error messages

    bool m_playing = false;
    bool m_loop = true;
    double m_fps = 8.0;
    double m_speedMultiplier = 1.0;
    int m_loopStart = 0;
    int m_loopEnd = -1;
    bool m_loopRangeActive = false;

    // Continuous playhead in frame units; m_displayFrame is the integer frame
    // actually shown (last successfully published one).
    double m_playhead = 0.0;
    int m_displayFrame = -1;

    async_core::Clock::time_point m_clockStart{};
    int64_t m_lastTickMs = 0;

    // Bounded frame cache keyed by unique-timestep index. Entries are never
    // null: null MeshPtr values are a bug and are dropped defensively on sight.
    // unordered_map gives O(1) lookup vs map's O(log N) — hot on every tick.
    std::unordered_map<int, MeshPtr> m_cache;
    std::unordered_map<int, int64_t> m_lastAccess; // LRU timestamp per frame
    std::unordered_map<int, size_t> m_cacheBytesMap; // per-frame bytes for accurate budget
    int64_t m_accessCounter = 0;
    size_t m_cacheBytes = 0;
    static constexpr int kPrefetchAhead = 8;
    static constexpr int kKeepBehind = 2;
    static constexpr int kCacheCap = 14;
    static_assert(kCacheCap > kPrefetchAhead + kKeepBehind + 1,
                  "kCacheCap must exceed prefetch window (kKeepBehind + 1 + kPrefetchAhead) to avoid hard-cap eviction inside the window");
    static constexpr size_t kCacheBudgetBytes = 512 * 1024 * 1024; // 512 MB

    // Concurrent loader: up to kMaxConcurrent parses in flight on the pool.
    // Generation guard drops stale results after loadPvd/clear.
    static constexpr int kMaxConcurrent = 3;
    struct InFlight {
        int index = -1;
        uint64_t gen = 0;
    };
    std::vector<InFlight> m_inFlights;
    std::shared_ptr<async_core::CompletionQueue<FrameLoadResult>> m_results =
        std::make_shared<async_core::CompletionQueue<FrameLoadResult>>();
    std::unique_ptr<async_core::ThreadPool> m_pool; // created on first load
    void onTick();
    void handleLoaded(const FrameLoadResult& res);
    std::deque<int> m_loadQueue;
    std::unordered_set<int> m_queuedSet;     // dedup mirror of m_loadQueue — O(1) vs set's O(log N)
    // Legacy single-flight compat helpers
    bool m_loadInFlight = false; // mirrors !m_inFlights.empty() for isBuffering
    int m_inFlightIndex = -1;      // for debugging
    uint64_t m_inFlightGen = 0;

    // Generation counter for stale-result guarding across seek()/loadPvd().
    // loadPvd()/clear() bump it and drain the queue; results whose captured
    // generation no longer matches are dropped on arrival.
    uint64_t m_generation = 0;
};
