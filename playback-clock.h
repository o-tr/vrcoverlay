#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace anchor {

enum class Motion { sample, running, paused, coast };
struct PlaybackTarget {
    double seconds=-1;
    Motion motion=Motion::sample;
    uint64_t observationAgeMs{};
    int observedSecond=-1;

    // The running estimate may cross a second boundary before the board
    // actually advances. Navigation needs a real rewind, not that estimate.
    double freshQr() const {
        if(motion==Motion::coast || observationAgeMs>600 || seconds<0) return -1;
        return observedSecond>=0 ? observedSecond : seconds;
    }
};

// QR n is visible in [n,n+1). Consecutive observations straddling a
// transition bound the instant when the new second actually began.
class PlaybackClock {
    uint64_t observed{},firstSeen{};
    double edgeMs{};
    Motion motion=Motion::sample;
    bool discontinuity=false;
    int repeats{};
public:
    int second=-1;

    // After a seek, a single integer timestamp has up to a second of
    // uncertainty. Catch the next tick before the center is covered again.
    // A missing center must not cause continuous full-frame QR scans.
    bool pollDue(uint64_t now,uint64_t lastPoll,unsigned interval=900,unsigned afterSeek=120) const {
        const auto rapid=std::min(interval,afterSeek);
        const bool settling=second>=0 && motion==Motion::sample && now>=observed &&
                            now-observed<=std::max(350u,rapid+150) && now-firstSeen<1500;
        const auto delay=settling ? rapid : interval;
        return !lastPoll || (now>=lastPoll && now-lastPoll>=delay);
    }

    void read(int value,uint64_t time,unsigned interval=900) {
        if(value<0 || (second>=0 && time<=observed)) return;
        const auto gap=time-observed;
        // A deliberately slow poll is not an occlusion. Allow time for
        // one more tracking frame and jitter, but never synthesize reads.
        const auto regularGap=std::max(2000u,interval+1000u);
        const int step=value-second;
        // A single glimpse after an occlusion can still agree with a
        // running clock. Preserve its subsecond phase in that case.
        const auto predictedEdge=edgeMs+step*1000.;
        if(motion==Motion::running && gap>regularGap && gap<=20000 && step>0 &&
           time>=predictedEdge && time<predictedEdge+1000) {
            edgeMs=predictedEdge;
            repeats=0;
            firstSeen=time;
            discontinuity=false;
        } else if(second>=0 && step==0 && gap<=regularGap) {
            ++repeats;
            // A QR normally lasts one second. Require three distinct
            // captures spanning that tick plus a quarter-second of jitter.
            // Wall time without another observation cannot signal a pause.
            if(repeats>=2 && time-firstSeen>=1250) motion=Motion::paused;
        } else {
            const bool regular=second>=0 && step>0 && gap<=regularGap &&
                gap>=uint64_t(step-1)*1000 && gap<=uint64_t(step+1)*1000;
            discontinuity=second<0 || (!regular && step!=0 && gap<=20000 && motion==Motion::running);
            if(regular) {
                const double lo=std::max(double(time)-1000, double(observed)+(step-1)*1000);
                const double hi=std::min(double(time), double(observed)+step*1000);
                const double middle=(lo+hi)*.5;
                const double predicted=edgeMs+step*1000;
                // Prefer recent narrow brackets over the midpoint of a dropped
                // frame. Reacquire immediately when timing is discontinuous.
                if(motion==Motion::running && predicted>=lo-100 && predicted<=hi+100) {
                    const double weight=hi-lo<300 ? .35 : .05;
                    edgeMs=std::clamp(std::lerp(predicted,middle,weight),lo,hi);
                } else edgeMs=middle;
                motion=Motion::running;
            } else {
                motion=Motion::sample;
                edgeMs=double(time);
            }
            firstSeen=time;
            repeats=0;
        }
        second=value;
        observed=time;
    }

    PlaybackTarget target(uint64_t now,bool continuous=false) const {
        if(second<0 || now<observed || now-observed>20000) return {};
        const auto ageMs=now-observed;
        // An isolated sample cannot justify repeatedly seeking back to
        // the same whole second while the movie is covering the clock.
        if(motion==Motion::sample && ageMs>3000) return {};
        if(discontinuity && motion==Motion::sample) {
            // A delayed first frame can arrive after most of a second has
            // passed. Wait for a transition or evidence of dwell, allowing
            // a lone marker a full tick before falling back to a still.
            const auto elapsed=now-firstSeen,dwell=observed-firstSeen;
            // Prefer the next transition. After several matching samples
            // span 700 ms, the remaining uncertainty for moving playback
            // is at most 300 ms. Its midpoint can start a large seek now.
            const bool bounded=repeats>=4 && dwell>=700 && dwell<1000;
            if(continuous && !bounded && elapsed<1100 && ageMs<=300) return {};
            if(elapsed<600 || (dwell<300 && elapsed<1000)) return {};
            if(dwell>0 && dwell<1000 && ageMs<=650)
                return {second+.5+dwell*.0005+ageMs*.001,Motion::sample,ageMs,second};
        }
        if(motion!=Motion::running) return {double(second),motion,ageMs,second};
        // Repeated reads of the same number must not restart its fraction.
        // While a frozen code is still being confirmed, stay inside its bin.
        const double age=(double(now)-edgeMs)/1000;
        if(double(observed)-edgeMs>1150) return {double(second),Motion::sample,ageMs,second};
        return {second+age,ageMs>600?Motion::coast:Motion::running,ageMs,second};
    }
};
}
