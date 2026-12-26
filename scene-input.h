#pragma once
#include <cstdint>

namespace scene_feed {
using Millis=std::uint64_t;
constexpr Millis maxAge=120;
constexpr Millis timeout=1500;
constexpr Millis holdLimit=10000;

constexpr bool recent(Millis now,Millis stamp,Millis age) {
    return stamp && now>=stamp && now-stamp<=age;
}

// Some direct-mode drivers normally skip drawing the scene in SteamVR.
// Measure *unanswered requests*, not time between scans (idle scans run
// about once per second). Never request extra rendering on a healthy feed.
struct RenderDemand {
    static constexpr Millis delay=300, retry=5000, recheck=30000;
    Millis waiting{},started{},retryAt{};
    bool active() const {return started!=0;}
    void failed(Millis now) {
        waiting=started=0;
        retryAt=now+retry;
    }
    bool update(Millis now,bool received,bool idle) {
        if(received) {
            waiting=0;
            // Release between idle scans and periodically test whether
            // the driver has resumed drawing without our request.
            if(idle || !recent(now,started,recheck)) started=0;
        } else if(now>=retryAt) {
            if(!waiting) waiting=now;
            if(active()) {
                if(!recent(now,waiting,timeout)) failed(now);
            } else if(!recent(now,waiting,delay)) {
                started=waiting=now;
            }
        }
        return active();
    }
};

// A missing pair says nothing about the presence of the board. Keep only
// an already visible anchor, and only for the current scene and live sender.
// The caller resets immediately on a change of scene or an explicit rescan.
enum class InputState { waiting, live, holding, lost };
constexpr InputState inputState(Millis now,Millis last,bool attached,bool shown,Millis hold=holdLimit) {
    if(!last) return InputState::waiting;
    if(recent(now,last,timeout)) return InputState::live;
    if(attached && shown && recent(now,last,hold)) return InputState::holding;
    return InputState::lost;
}
}
