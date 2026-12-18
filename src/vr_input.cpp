#include "vr_input.h"

#include <algorithm>
#include <cstring>
#include <xinput.h>

#include "config.h"
#include "log.h"
#include "xinput_hook.h"

namespace {

SHORT ToAxis(float v)
{
    return static_cast<SHORT>(std::clamp(v, -1.0f, 1.0f) * 32767.0f);
}

BYTE ToTrigger(float v)
{
    return static_cast<BYTE>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

} // namespace

XrPath VrInput::Path(const char* str)
{
    XrPath p = XR_NULL_PATH;
    xrStringToPath(m_instance, str, &p);
    return p;
}

XrAction VrInput::MakeAction(const char* name, const char* localized, XrActionType type)
{
    XrActionCreateInfo ci{XR_TYPE_ACTION_CREATE_INFO};
    strcpy_s(ci.actionName, name);
    strcpy_s(ci.localizedActionName, localized);
    ci.actionType = type;
    XrAction action = XR_NULL_HANDLE;
    XrResult r = xrCreateAction(m_set, &ci, &action);
    if (XR_FAILED(r)) Log("input: xrCreateAction(%s) failed %d", name, r);
    return action;
}

bool VrInput::Init(XrInstance instance)
{
    m_instance = instance;
    m_ok = false;

    XrActionSetCreateInfo si{XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy_s(si.actionSetName, "gameplay");
    strcpy_s(si.localizedActionSetName, "Gameplay");
    if (XR_FAILED(xrCreateActionSet(instance, &si, &m_set))) {
        Log("input: xrCreateActionSet failed");
        return false;
    }

    m_move = MakeAction("move", "Move (left stick)", XR_ACTION_TYPE_VECTOR2F_INPUT);
    m_look = MakeAction("right_stick", "Right stick", XR_ACTION_TYPE_VECTOR2F_INPUT);
    m_triggerL = MakeAction("left_trigger", "Left trigger", XR_ACTION_TYPE_FLOAT_INPUT);
    m_triggerR = MakeAction("right_trigger", "Right trigger", XR_ACTION_TYPE_FLOAT_INPUT);
    m_gripL = MakeAction("left_shoulder", "Left shoulder (grip)", XR_ACTION_TYPE_FLOAT_INPUT);
    m_gripR = MakeAction("right_shoulder", "Right shoulder (grip)", XR_ACTION_TYPE_FLOAT_INPUT);
    m_a = MakeAction("button_a", "A", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_b = MakeAction("button_b", "B", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_x = MakeAction("button_x", "X", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_y = MakeAction("button_y", "Y", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_stickClickL = MakeAction("back", "Back (left stick click)", XR_ACTION_TYPE_BOOLEAN_INPUT);
    // The left menu button opens the SteamVR dashboard, so Start is on the right stick click.
    m_menu = MakeAction("start", "Start (right stick click)", XR_ACTION_TYPE_BOOLEAN_INPUT);
    m_hapticL = MakeAction("rumble_left", "Rumble left", XR_ACTION_TYPE_VIBRATION_OUTPUT);
    m_hapticR = MakeAction("rumble_right", "Rumble right", XR_ACTION_TYPE_VIBRATION_OUTPUT);

    const XrActionSuggestedBinding touch[] = {
        {m_move, Path("/user/hand/left/input/thumbstick")},
        {m_look, Path("/user/hand/right/input/thumbstick")},
        {m_triggerL, Path("/user/hand/left/input/trigger/value")},
        {m_triggerR, Path("/user/hand/right/input/trigger/value")},
        {m_gripL, Path("/user/hand/left/input/squeeze/value")},
        {m_gripR, Path("/user/hand/right/input/squeeze/value")},
        {m_a, Path("/user/hand/right/input/a/click")},
        {m_b, Path("/user/hand/right/input/b/click")},
        {m_x, Path("/user/hand/left/input/x/click")},
        {m_y, Path("/user/hand/left/input/y/click")},
        {m_stickClickL, Path("/user/hand/left/input/thumbstick/click")},
        {m_menu, Path("/user/hand/right/input/thumbstick/click")},
        {m_hapticL, Path("/user/hand/left/output/haptic")},
        {m_hapticR, Path("/user/hand/right/output/haptic")},
    };
    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = Path("/interaction_profiles/oculus/touch_controller");
    sb.suggestedBindings = touch;
    sb.countSuggestedBindings = static_cast<uint32_t>(std::size(touch));
    XrResult r = xrSuggestInteractionProfileBindings(instance, &sb);
    if (XR_FAILED(r)) {
        Log("input: Touch bindings rejected (%d)", r);
        return false;
    }
    m_ok = true;
    Log("input: actions created, Touch bindings suggested");
    return true;
}

bool VrInput::Attach(XrSession session)
{
    m_attached = false;
    if (!m_ok) return false;
    XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    ai.countActionSets = 1;
    ai.actionSets = &m_set;
    XrResult r = xrAttachSessionActionSets(session, &ai);
    if (XR_FAILED(r)) {
        Log("input: xrAttachSessionActionSets failed (%d)", r);
        return false;
    }
    m_attached = true;
    m_loggedInput = false;
    return true;
}

bool VrInput::GetBool(XrSession s, XrAction a)
{
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = a;
    XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
    return XR_SUCCEEDED(xrGetActionStateBoolean(s, &gi, &st)) && st.isActive && st.currentState;
}

float VrInput::GetFloat(XrSession s, XrAction a)
{
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = a;
    XrActionStateFloat st{XR_TYPE_ACTION_STATE_FLOAT};
    return XR_SUCCEEDED(xrGetActionStateFloat(s, &gi, &st)) && st.isActive ? st.currentState : 0.0f;
}

XrVector2f VrInput::GetVec2(XrSession s, XrAction a)
{
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = a;
    XrActionStateVector2f st{XR_TYPE_ACTION_STATE_VECTOR2F};
    if (XR_SUCCEEDED(xrGetActionStateVector2f(s, &gi, &st)) && st.isActive) return st.currentState;
    return {0, 0};
}

void VrInput::Update(XrSession session, bool focused)
{
    if (!m_attached || !focused) {
        Clear();
        UpdateHaptics(session, false);
        return;
    }

    const XrActiveActionSet active = {m_set, XR_NULL_PATH};
    XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
    si.countActiveActionSets = 1;
    si.activeActionSets = &active;
    XrResult r = xrSyncActions(session, &si);
    if (XR_FAILED(r)) {
        Clear();
        return;
    }
    if (r == XR_SESSION_NOT_FOCUSED) {
        Clear();
        return;
    }

    XINPUT_GAMEPAD pad = {};
    XrVector2f move = GetVec2(session, m_move);
    XrVector2f look = GetVec2(session, m_look);
    pad.sThumbLX = ToAxis(move.x);
    pad.sThumbLY = ToAxis(move.y);
    pad.sThumbRX = ToAxis(look.x);
    pad.sThumbRY = ToAxis(look.y);
    pad.bLeftTrigger = ToTrigger(GetFloat(session, m_triggerL));
    pad.bRightTrigger = ToTrigger(GetFloat(session, m_triggerR));

    // Grips are analog: press at 0.5, release at 0.35 so they don't chatter.
    float grip[2] = {GetFloat(session, m_gripL), GetFloat(session, m_gripR)};
    for (int h = 0; h < 2; ++h) m_gripDown[h] = grip[h] > (m_gripDown[h] ? 0.35f : 0.5f);
    if (m_gripDown[0]) pad.wButtons |= XINPUT_GAMEPAD_LEFT_SHOULDER;
    if (m_gripDown[1]) pad.wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;

    if (GetBool(session, m_a)) pad.wButtons |= XINPUT_GAMEPAD_A;
    if (GetBool(session, m_b)) pad.wButtons |= XINPUT_GAMEPAD_B;
    if (GetBool(session, m_x)) pad.wButtons |= XINPUT_GAMEPAD_X;
    if (GetBool(session, m_y)) pad.wButtons |= XINPUT_GAMEPAD_Y;
    if (GetBool(session, m_menu)) pad.wButtons |= XINPUT_GAMEPAD_START;
    if (GetBool(session, m_stickClickL)) pad.wButtons |= XINPUT_GAMEPAD_BACK;

    if (!m_loggedInput && (pad.wButtons || pad.bLeftTrigger || pad.bRightTrigger || pad.sThumbLX || pad.sThumbLY)) {
        m_loggedInput = true;
        Log("input: first controller input received (buttons 0x%04X)", pad.wButtons);
    }
    VrPad_Set(pad, true);
    UpdateHaptics(session, true);
}

void VrInput::UpdateHaptics(XrSession session, bool focused)
{
    if (!m_attached) return;
    WORD motor[2] = {};
    if (focused) VrPad_GetRumble(&motor[0], &motor[1]);
    XrAction actions[2] = {m_hapticL, m_hapticR};

    for (int h = 0; h < 2; ++h) {
        float amp = std::clamp(motor[h] / 65535.0f * g_config.rumbleStrength, 0.0f, 1.0f);
        XrHapticActionInfo hi{XR_TYPE_HAPTIC_ACTION_INFO};
        hi.action = actions[h];
        if (amp > 0.01f) {
            // Re-armed every frame while the game keeps the motor running.
            XrHapticVibration vib{XR_TYPE_HAPTIC_VIBRATION};
            vib.duration = 100'000'000; // 100 ms
            vib.frequency = XR_FREQUENCY_UNSPECIFIED;
            vib.amplitude = amp;
            xrApplyHapticFeedback(session, &hi, reinterpret_cast<XrHapticBaseHeader*>(&vib));
        } else if (m_hapticAmp[h] > 0.01f) {
            xrStopHapticFeedback(session, &hi);
        }
        m_hapticAmp[h] = amp;
    }
}

void VrInput::Clear()
{
    VrPad_Set(XINPUT_GAMEPAD{}, false);
    m_gripDown[0] = m_gripDown[1] = false;
}

void VrInput::Destroy()
{
    Clear();
    if (m_set) xrDestroyActionSet(m_set); // also destroys its actions
    m_set = XR_NULL_HANDLE;
    m_ok = m_attached = false;
    m_hapticAmp[0] = m_hapticAmp[1] = 0;
}
