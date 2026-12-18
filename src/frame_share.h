#pragma once
#include <windows.h>
#include <cstdint>
#include <mutex>

#include "head_pose.h"

// Hand-off of finished game frames from the D3D9 render thread (writer)
// to the OpenXR thread (reader) through D3D9Ex shared render targets.
// Triple-buffered: the writer never touches the newest published buffer or
// the one the reader is copying from.
struct FrameShare {
    static constexpr int kCount = 3;

    std::mutex mtx;
    HANDLE handles[kCount] = {};
    HANDLE hudHandles[kCount] = {}; // HUD panel images (null = no HUD panel)
    UINT width = 0, height = 0;
    uint32_t generation = 0; // bumped whenever the shared textures are recreated
    int latest = -1;         // newest complete frame, -1 = none
    int reading = -1;        // buffer the reader is using, -1 = none
    uint64_t frameId = 0;    // increments on every publish
    RenderPose pose[kCount]; // eye poses each buffer was rendered with
    bool hud[kCount] = {};   // the buffer's HUD image is valid (its HUD isn't in the eye views)
};

extern FrameShare g_frames;

// Writer side
int FrameShare_BeginWrite();          // picks a free buffer index
void FrameShare_Publish(int index, const RenderPose& pose, bool hud); // marks it as the newest frame

// Reader side
struct FrameSnapshot {
    int index = -1;
    HANDLE handle = nullptr;
    HANDLE hudHandle = nullptr; // valid when hud
    bool hud = false;
    UINT width = 0, height = 0;
    uint32_t generation = 0;
    uint64_t frameId = 0;
    RenderPose pose;
};
bool FrameShare_BeginRead(uint64_t lastFrameId, FrameSnapshot* out); // false if no new frame
void FrameShare_EndRead();
