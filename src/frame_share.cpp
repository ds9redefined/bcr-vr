#include "frame_share.h"

FrameShare g_frames;

int FrameShare_BeginWrite()
{
    std::lock_guard<std::mutex> lock(g_frames.mtx);
    for (int i = 0; i < FrameShare::kCount; ++i) {
        if (i != g_frames.latest && i != g_frames.reading) return i;
    }
    return 0; // unreachable with 3 buffers
}

void FrameShare_Publish(int index, const RenderPose& pose, bool hud)
{
    std::lock_guard<std::mutex> lock(g_frames.mtx);
    g_frames.pose[index] = pose;
    g_frames.hud[index] = hud && g_frames.hudHandles[index];
    g_frames.latest = index;
    ++g_frames.frameId;
}

bool FrameShare_BeginRead(uint64_t lastFrameId, FrameSnapshot* out)
{
    std::lock_guard<std::mutex> lock(g_frames.mtx);
    if (g_frames.latest < 0 || g_frames.frameId == lastFrameId) return false;
    g_frames.reading = g_frames.latest;
    out->index = g_frames.latest;
    out->handle = g_frames.handles[g_frames.latest];
    out->hudHandle = g_frames.hudHandles[g_frames.latest];
    out->hud = g_frames.hud[g_frames.latest];
    out->width = g_frames.width;
    out->height = g_frames.height;
    out->generation = g_frames.generation;
    out->frameId = g_frames.frameId;
    out->pose = g_frames.pose[g_frames.latest];
    return true;
}

void FrameShare_EndRead()
{
    std::lock_guard<std::mutex> lock(g_frames.mtx);
    g_frames.reading = -1;
}
