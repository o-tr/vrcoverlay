#pragma once
#include <windows.h>
#include <d3d11.h>
#include "anchor.h"
#include "playback-clock.h"
#include <memory>

namespace anchor {

struct AnchorTracker {
    AnchorTracker(ID3D11Device* dev,vr::VROverlayHandle_t handle,double fallbackWidth,bool fixed=false);
    ~AnchorTracker();
    // Called independently of browser frame delivery, including when paused.
    bool tick(ID3D11DeviceContext* ctx,bool shown);
    void reset();
    bool hasLocked() const;
    uint64_t lastSeen() const;
    // No board for a while. Only a slow single-eye scan is running.
    bool idle() const;
    DWORD pollDelay() const;
    const std::string& url() const;
    PlaybackTarget playback() const;
    const wchar_t* waiting() const;
    std::wstring status() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace anchor
