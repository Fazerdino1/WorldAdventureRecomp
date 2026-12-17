#pragma once

#include "gx_gl.hpp"

namespace swa::input {

enum class Profile {
    kDay = 0,
    kNight = 1,
};

enum Action {
    kActJump = 0,
    kActAttack,
    kActBoost,
    kActAction,
    kActLeftPunch,
    kActRightPunch,
    kActDriftL,
    kActDriftR,
    kActPause,
    kActSelect,
    kActCount
};

// Profile-aware API (Day = Sonic, Night = Werehog).
const char* action_label(Profile prof, int action);
int key_code(Profile prof, int action);
int pad_code(Profile prof, int action);  // >= 0: SDL GameController button; -1: LT (axis 4); -2: RT (axis 5)
void set_key(Profile prof, int action, int scancode);
void set_pad(Profile prof, int action, int pad_code);
void reset_defaults(Profile prof);

// Backward-compatible 1-arg wrappers delegating to Profile::kDay.
inline const char* action_label(int action) { return action_label(Profile::kDay, action); }
inline int key_code(int action) { return key_code(Profile::kDay, action); }
inline int pad_code(int action) { return pad_code(Profile::kDay, action); }
inline void set_key(int action, int scancode) { set_key(Profile::kDay, action, scancode); }
inline void set_pad(int action, int code) { set_pad(Profile::kDay, action, code); }
void reset_defaults();

const char* scancode_name(int scancode);
const char* pad_btn_name(int pad_code, gxgl::PadType pt);

}  // namespace swa::input
