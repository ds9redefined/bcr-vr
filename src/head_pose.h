#pragma once
#include <cstdint>

// Head pose relative to the recentred anchor, published by the OpenXR thread.
struct HeadPose {
    bool valid = false;
    float yaw = 0, pitch = 0, roll = 0; // degrees; yaw+ = turn left, pitch+ = look up, roll+ = tilt left
    float x = 0, y = 0, z = 0;          // metres; x right, y up, z backwards (OpenXR convention)
};

void HeadPose_Publish(const HeadPose& pose);
HeadPose HeadPose_Get();

// Plain copy of XrPosef so this header doesn't need OpenXR.
struct Pose {
    float qx = 0, qy = 0, qz = 0, qw = 1;
    float px = 0, py = 0, pz = 0;
};

// Everything needed to render one stereo frame, sampled at one predicted display time.
struct EyeSample {
    bool valid = false;
    HeadPose head;            // relative to the anchor (drives the game camera)
    Pose headLocal;           // head pose in the LOCAL space
    float offset[2][3] = {};  // eye positions in head space (metres)
    float tanHalfH = 1.0f;    // symmetric frustum covering both eyes' FOV
    float tanHalfV = 1.0f;
};

void EyeSample_Publish(const EyeSample& sample);
EyeSample EyeSample_Get();

// What one game frame was rendered with: eye poses in LOCAL (both with the head's
// orientation, as the game cameras are) and the frustum the engine really used.
// An NPC speech bubble: its rectangle in the HUD image (0..1), the distance
// (metres, along the anchor's forward axis) it is shown at and how far (0..1 of
// the image) it was moved to stay inside the image (its layer is moved back).
struct Bubble {
    float x0, y0, x1, y1;
    float depth;
    float shiftX, shiftY;
};
constexpr int kMaxBubbles = 8;

struct RenderPose {
    bool valid = false;
    Pose eyeLocal[2];
    float tanHalfH = 1.0f, tanHalfV = 1.0f;
    float fade = 0.0f; // 0..1: the game's fade to black, applied to the whole view (stereo)
    int bubbleCount = 0;
    Bubble bubbles[kMaxBubbles] = {};
};

// Game thread (Lua): SetCurrent records the sample the eye cameras were set from;
// Latch queues the poses for the next presented frame.
void RenderPose_SetCurrent(const EyeSample& sample);
void RenderPose_Latch(bool stereo, float tanHalfH, float tanHalfV, float fade);
// Game thread (Lua): the bubbles of the frame latched next.
void RenderPose_SetBubbles(const Bubble* bubbles, int count);
// Render thread (D3D9 Present): poses for the frame being presented, in order.
RenderPose RenderPose_TakeForPresent(); // valid=false for a flat (non-stereo) frame
