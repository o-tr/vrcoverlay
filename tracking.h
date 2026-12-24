#pragma once
#include <windows.h>
#include <d3d11.h>
#include "anchor.h"
#include "playback-clock.h"
#include <memory>
#include <functional>

namespace anchor {

struct AnchorTracker {
    // Borrowed client-area texture and age in the capture queue.
    struct SceneFrame { ID3D11Texture2D* texture{}; ULONGLONG ageMs{}; };
    using SceneReader=std::function<SceneFrame(unsigned)>;
    AnchorTracker(ID3D11Device* dev,vr::VROverlayHandle_t handle,double fallbackWidth);
    ~AnchorTracker();
    // Called independently of browser frame delivery, including when paused.
    bool tick(ID3D11DeviceContext* ctx,bool shown,const SceneReader& scene);
    void reset();
    bool hasLocked() const;
    // No board for a while. Only a slow single-eye scan is running.
    bool idle() const;
    const std::string& url() const;
    PlaybackTarget playback() const;
    std::wstring status() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace anchor
