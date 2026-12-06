#pragma once

#include "gx_gl.hpp"

namespace swa::input {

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

const char* action_label(int action);
int key_code(int action);
int pad_code(int action);  // >= 0: SDL GameController button; -1: LT (axis 4); -2: RT (axis 5)
void set_key(int action, int scancode);
void set_pad(int action, int pad_code);
void reset_defaults();

const char* scancode_name(int scancode);
const char* pad_btn_name(int pad_code, gxgl::PadType pt);

}  // namespace swa::input
