#include "head_pose.h"

#include <deque>
#include <mutex>

namespace {
std::mutex g_mtx;
HeadPose g_pose;
EyeSample g_eyes;
EyeSample g_current;              // sample the eye cameras were last set from
std::deque<RenderPose> g_pending; // latched by Lua, not yet presented
constexpr size_t kMaxPending = 2; // the threaded renderer lags at most a frame
Bubble g_bubbles[kMaxBubbles];
int g_bubbleCount = 0;

// Rotate v by unit quaternion q.
void Rotate(const Pose& q, const float v[3], float out[3])
{
    // t = 2 * cross(q.xyz, v); out = v + w * t + cross(q.xyz, t)
    float tx = 2 * (q.qy * v[2] - q.qz * v[1]);
    float ty = 2 * (q.qz * v[0] - q.qx * v[2]);
    float tz = 2 * (q.qx * v[1] - q.qy * v[0]);
    out[0] = v[0] + q.qw * tx + (q.qy * tz - q.qz * ty);
    out[1] = v[1] + q.qw * ty + (q.qz * tx - q.qx * tz);
    out[2] = v[2] + q.qw * tz + (q.qx * ty - q.qy * tx);
}
} // namespace

void HeadPose_Publish(const HeadPose& pose)
{
    std::lock_guard<std::mutex> lock(g_mtx);
    g_pose = pose;
}

HeadPose HeadPose_Get()
{
    std::lock_guard<std::mutex> lock(g_mtx);
    return g_pose;
}

void EyeSample_Publish(const EyeSample& sample)
{
    std::lock_guard<std::mutex> lock(g_mtx);
    g_eyes = sample;
}

EyeSample EyeSample_Get()
{
    std::lock_guard<std::mutex> lock(g_mtx);
    return g_eyes;
}

void RenderPose_SetCurrent(const EyeSample& sample)
{
    std::lock_guard<std::mutex> lock(g_mtx);
    g_current = sample;
}

void RenderPose_Latch(bool stereo, float tanHalfH, float tanHalfV, float fade)
{
    RenderPose rp;
    rp.fade = fade < 0 ? 0 : fade > 1 ? 1 : fade;
    std::lock_guard<std::mutex> lock(g_mtx);
    if (stereo && g_current.valid && tanHalfH > 0 && tanHalfV > 0) {
        const Pose& h = g_current.headLocal;
        for (int e = 0; e < 2; ++e) {
            float off[3];
            Rotate(h, g_current.offset[e], off);
            rp.eyeLocal[e] = h;
            rp.eyeLocal[e].px = h.px + off[0];
            rp.eyeLocal[e].py = h.py + off[1];
            rp.eyeLocal[e].pz = h.pz + off[2];
        }
        rp.tanHalfH = tanHalfH;
        rp.tanHalfV = tanHalfV;
        rp.valid = true;
        rp.bubbleCount = g_bubbleCount;
        for (int i = 0; i < g_bubbleCount; ++i) rp.bubbles[i] = g_bubbles[i];
    }
    g_bubbleCount = 0;
    g_pending.push_back(rp);
    while (g_pending.size() > kMaxPending) g_pending.pop_front();
}

void RenderPose_SetBubbles(const Bubble* bubbles, int count)
{
    std::lock_guard<std::mutex> lock(g_mtx);
    g_bubbleCount = count < 0 ? 0 : count > kMaxBubbles ? kMaxBubbles : count;
    for (int i = 0; i < g_bubbleCount; ++i) g_bubbles[i] = bubbles[i];
}

RenderPose RenderPose_TakeForPresent()
{
    static RenderPose last;
    static int reuse = 0;
    std::lock_guard<std::mutex> lock(g_mtx);
    if (g_pending.empty()) {
        // A present without a new latch (e.g. the engine presenting twice for one
        // update): keep the last poses briefly instead of flickering to the screen.
        if (last.valid && reuse < 3) {
            ++reuse;
            return last;
        }
        return RenderPose{};
    }
    last = g_pending.front();
    g_pending.pop_front();
    reuse = 0;
    return last;
}
