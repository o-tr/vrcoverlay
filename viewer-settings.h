#pragma once
#include <algorithm>
#include <cstdint>

// Preferences used by the viewer's UI thread. No service URLs, WebView data
// or per-video command line arguments are part of the saved configuration.
struct ViewerSettings {
    unsigned trackMs=16, hideSeconds=10, closeSeconds=60;
    unsigned maxFps=0, clockMs=900;
    unsigned movingMs=0, boostMs=600, unstableMs=60, seekClockMs=120;
    unsigned searchMs=95, idleMs=1000, searchSeconds=10;
    unsigned confirmMs=45, acquireMs=65, widthCm=0;
    unsigned predictMotion=1, fixedAnchor=0, exitWithScene=0;

    bool operator==(const ViewerSettings&) const = default;
    std::uint64_t hideMs() const {return 1000ULL*hideSeconds;}
    bool closeDue(std::uint64_t now,std::uint64_t lastSeen) const {
        return closeSeconds && now>=lastSeen && now-lastSeen>=1000ULL*closeSeconds;
    }
    bool idleDue(std::uint64_t now,std::uint64_t started) const {
        return searchSeconds && now>=started && now-started>=1000ULL*searchSeconds;
    }
    // A movement burst may override the usual interval, never the FPS cap.
    double trackingDelay(bool moving,bool unstable) const {
        const auto interval=unstable ? unstableMs : moving ? movingMs : trackMs;
        return std::max(double(interval),maxFps ? 1000./maxFps : 0.);
    }
};
