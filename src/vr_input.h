#pragma once
#include <windows.h>
#include <openxr/openxr.h>

// OpenXR controller actions -> virtual Xbox pad, and game rumble -> haptics.
class VrInput {
public:
    bool Init(XrInstance instance); // once per instance: actions + suggested bindings
    bool Attach(XrSession session); // once per session
    void Update(XrSession session, bool focused); // every frame, after xrWaitFrame
    void Clear();                   // publish a neutral pad (session not running)
    void Destroy();                 // before destroying the instance

private:
    XrAction MakeAction(const char* name, const char* localized, XrActionType type);
    XrPath Path(const char* str);
    bool GetBool(XrSession s, XrAction a);
    float GetFloat(XrSession s, XrAction a);
    XrVector2f GetVec2(XrSession s, XrAction a);
    void UpdateHaptics(XrSession s, bool focused);

    XrInstance m_instance = XR_NULL_HANDLE;
    XrActionSet m_set = XR_NULL_HANDLE;
    bool m_ok = false;
    bool m_attached = false;

    XrAction m_move = XR_NULL_HANDLE, m_look = XR_NULL_HANDLE;
    XrAction m_triggerL = XR_NULL_HANDLE, m_triggerR = XR_NULL_HANDLE;
    XrAction m_gripL = XR_NULL_HANDLE, m_gripR = XR_NULL_HANDLE;
    XrAction m_a = XR_NULL_HANDLE, m_b = XR_NULL_HANDLE, m_x = XR_NULL_HANDLE, m_y = XR_NULL_HANDLE;
    XrAction m_stickClickL = XR_NULL_HANDLE;
    XrAction m_menu = XR_NULL_HANDLE;
    XrAction m_hapticL = XR_NULL_HANDLE, m_hapticR = XR_NULL_HANDLE;

    bool m_gripDown[2] = {};
    float m_hapticAmp[2] = {};
    bool m_loggedInput = false;
};
