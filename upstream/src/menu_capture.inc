// Raw menu navigation is independent of the title's player control and frontend actions.
#include "menu_larp_input.inc"
struct MenuRelease {
    WORD pad = 0;
    std::bitset<256> keys;

    template<class Down>
    bool frame(bool focused, bool visible, bool used, WORD buttons, Down down) {
        if (!focused) {
            pad = 0;
            keys.reset();
            return false;
        }
        const bool was_draining = pad || keys.any();
        pad &= buttons;
        if (keys.any())
            for (int vk = 1; vk < 256; ++vk)
                if (keys.test(vk) && !down(vk)) keys.reset(vk);

        if (!visible && used) {
            // Remember only dismissal/navigation inputs. A resting stick or held accelerator
            // must not leave the player locked out after the menu closes.
            pad |= buttons & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B |
                XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER | 0x000f);
            for (int vk : {VK_ESCAPE, VK_RETURN, VK_LBUTTON, VK_PRIOR, VK_NEXT, VK_TAB,
                           int{'W'}, int{'A'}, int{'S'}, int{'D'}})
                if (vk > 0 && vk < 256 && down(vk)) keys.set(vk);
        }
        return visible || used || was_draining;
    }
};

MenuRelease g_menu_release;

// The PAD action list alone cannot cover title/mission-specific aliases. Use the
// local player's master control switch for gameplay; keep the frame mask for UI
// (a map, cellphone or wheel can be reading input independently of the player).
// Don't enable controls that were already disabled by the title before we arrived.
struct MenuPlayerControl {
    std::vector<int32_t> owned;

    void update(const vise::game::NativeInvoker& inv, bool want) {
        if (!want && owned.empty()) return;
        int32_t target = -1;
        if (want) {
            const auto id = inv.try_call<int32_t>(N::PLAYER::PLAYER_ID);
            if (!id || *id < 0) return; // transient loading: don't discard an outstanding restore
            target = *id;
        }
        for (auto i=owned.begin(); i!=owned.end();) {
            if (*i==target) { ++i; continue; }
            const auto enabled=inv.try_call<bool>(N::PLAYER::IS_PLAYER_CONTROL_ON,*i);
            if (enabled && (*enabled || inv.invoke_void(N::PLAYER::SET_PLAYER_CONTROL,*i,int32_t{1},int32_t{0})))
                i=owned.erase(i);
            else ++i; // retry on a later script tick, including when the menu has closed
        }
        if (!want) return;
        const auto enabled=inv.try_call<bool>(N::PLAYER::IS_PLAYER_CONTROL_ON,target);
        if (enabled && *enabled && inv.invoke_void(N::PLAYER::SET_PLAYER_CONTROL,target,int32_t{0},int32_t{0})) {
            if (std::find(owned.begin(),owned.end(),target)==owned.end()) owned.push_back(target);
        }
    }
} g_menu_player_control;
template<class Disable>
void mask_menu_actions(Disable disable) {
    // These are action hashes (not GTA V's integer control indexes). The local player's
    // gameplay and frontend mappings include separate actions for the same physical button.
    using vise::game::joaat32;
#define ACTION(x) joaat32("INPUT_" #x)
    static constexpr uint32_t actions[] = {
        ACTION(FRONTEND_NAV_UP), ACTION(FRONTEND_NAV_DOWN), ACTION(FRONTEND_NAV_LEFT), ACTION(FRONTEND_NAV_RIGHT),
        ACTION(FRONTEND_ACCEPT), ACTION(FRONTEND_CANCEL), ACTION(FRONTEND_SELECT), ACTION(FRONTEND_PAUSE),
        ACTION(FRONTEND_AXIS_X), ACTION(FRONTEND_AXIS_Y), ACTION(FRONTEND_SCROLL_AXIS_X), ACTION(FRONTEND_SCROLL_AXIS_Y),
        ACTION(FRONTEND_DELETE), ACTION(FRONTEND_LB), ACTION(FRONTEND_RB), ACTION(FRONTEND_LS), ACTION(FRONTEND_RS),
        ACTION(FRONTEND_LT), ACTION(FRONTEND_RT), ACTION(FRONTEND_X), ACTION(FRONTEND_Y),
        ACTION(GAME_MENU_UP), ACTION(GAME_MENU_DOWN), ACTION(GAME_MENU_LEFT), ACTION(GAME_MENU_RIGHT),
        ACTION(GAME_MENU_ACCEPT), ACTION(GAME_MENU_CANCEL), ACTION(GAME_MENU_OPTION), ACTION(GAME_MENU_EXTRA_OPTION),
        ACTION(GAME_MENU_LEFT_AXIS_X), ACTION(GAME_MENU_LEFT_AXIS_Y), ACTION(GAME_MENU_RIGHT_AXIS_Y),
        ACTION(GAME_MENU_STICK_UP), ACTION(GAME_MENU_STICK_DOWN), ACTION(GAME_MENU_STICK_LEFT), ACTION(GAME_MENU_STICK_RIGHT),
        ACTION(GAME_MENU_RS), ACTION(GAME_MENU_TAB_LEFT), ACTION(GAME_MENU_TAB_RIGHT),
        ACTION(GAME_MENU_TAB_LEFT_SECONDARY), ACTION(GAME_MENU_TAB_RIGHT_SECONDARY),
        ACTION(PHONE), ACTION(CELLPHONE_UP), ACTION(MAP), ACTION(MAP_MENU_LEFT), ACTION(MAP_MENU_RIGHT),
        ACTION(SELECT_RADAR_MODE), ACTION(REVEAL_HUD), ACTION(OPEN_WHEEL_MENU), ACTION(SELECT_NEXT_WHEEL),
        ACTION(SHOW_SWITCH_CHARACTER), ACTION(SWITCH_CHARACTER), ACTION(SPECIAL_ABILITY),
        ACTION(HUD_QUICK_SELECT_AUDIO_SELECTION_NEXT), ACTION(HUD_QUICK_SELECT_AUDIO_SELECTION_PREV),
        ACTION(HUD_QUICK_SELECT_AUDIO_TRACK_REVERSE), ACTION(HUD_QUICK_SELECT_AUDIO_TRACK_SKIP),
        ACTION(HUD_QUICK_SELECT_AUDIO_VOLUME_CYCLE), ACTION(HUD_QUICK_SELECT_NEXT_ITEM), ACTION(HUD_QUICK_SELECT_PREV_ITEM),
        ACTION(HUD_QUICK_SELECT_NEXT_WHEEL), ACTION(HUD_QUICK_SELECT_QUICK_USE_PRIMARY), ACTION(HUD_QUICK_SELECT_QUICK_USE_SECONDARY),
        ACTION(HUD_QUICK_SELECT_QUICK_USE_RDOWN), ACTION(HUD_QUICK_SELECT_QUICK_USE_RRIGHT), ACTION(HUD_QUICK_SELECT_TOGGLE_STATS_ALT),
        ACTION(MOVE_LR), ACTION(MOVE_UD), ACTION(LOOK_LR), ACTION(LOOK_UD), ACTION(LOOK_BEHIND), ACTION(FOCUS_CAM),
        ACTION(CINEMATIC_CAM), ACTION(NEXT_CAMERA), ACTION(SPRINT), ACTION(JUMP), ACTION(DUCK), ACTION(COVER), ACTION(ENTER),
        ACTION(AIM), ACTION(ACCURATE_AIM), ACTION(ATTACK), ACTION(RELOAD), ACTION(DRAW_WEAPON), ACTION(MELEE_ATTACK),
        ACTION(MELEE_BLOCK), ACTION(CONTEXT_A), ACTION(CONTEXT_B), ACTION(CONTEXT_Y), ACTION(CONTEXT_LT), ACTION(CONTEXT_RT),
        ACTION(INTERACT_LOCKON), ACTION(INTERACT_LOCKON_A), ACTION(INTERACT_LOCKON_POS), ACTION(INTERACT_LOCKON_NEG),
        ACTION(FEED_INTERACT), ACTION(VEH_ACCELERATE), ACTION(VEH_CAR_ACCELERATE), ACTION(VEH_BRAKE), ACTION(VEH_HANDBRAKE),
        ACTION(VEH_HORN), ACTION(VEH_MOVE_LR), ACTION(VEH_MOVE_UD), ACTION(VEH_EXIT), ACTION(VEH_HEADLIGHT),
        ACTION(VEH_ATTACK), ACTION(VEHICLE_MELEE), ACTION(VEH_OPEN_VEHICLE_MENU), ACTION(VEH_QUICK_ABILITY_TAP),
        ACTION(VEH_PLANE_ATTACK), ACTION(VEH_PLANE_PITCH_UD), ACTION(VEH_PLANE_YAW_LEFT), ACTION(VEH_PLANE_YAW_RIGHT),
        ACTION(VEH_PLANE_ROLL_LR), ACTION(VEH_PLANE_THROTTLE_UP), ACTION(VEH_PLANE_THROTTLE_DOWN)
    };
#undef ACTION
    for (auto action : actions) disable(action);
}

using MenuKeyDown = bool(*)(int);
struct LarpSourceDrain {
    bool previous_focus=false;
    WORD pending=0;
    bool frame(bool focused, bool owns_hold, WORD buttons) {
        constexpr WORD held_by_runner=XINPUT_GAMEPAD_LEFT_SHOULDER|XINPUT_GAMEPAD_RIGHT_SHOULDER|
            XINPUT_GAMEPAD_A|XINPUT_GAMEPAD_B|0x000f;
        if (!focused && previous_focus && owns_hold) pending=buttons & held_by_runner;
        previous_focus=focused;
        const bool drain=pending!=0;
        pending &= buttons;
        return drain;
    }
} g_larp_source_drain;

bool capture_menu_frame(bool focused, bool used, const vise::game::NativeInvoker& inv,
                        MenuKeyDown down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }) {
    const bool capture = g_menu_release.frame(focused, g_menu.visible(), used, g_pad_now, down);
    // RC4 can poll a physical pad even when its window is no longer foreground.
    // Drain an already-held shoulder on Alt-Tab too; do not capture new presses.
    const bool draining_source = g_larp_source_drain.frame(focused, g_larp_menu_hold.owned!=nullptr, g_pad_now);
    const bool held_at_source = g_larp_menu_hold.tick(capture || draining_source);
    static bool logged_larp_hold = false;
    if (held_at_source && !logged_larp_hold) {
        logf("menu: LarpCity input channel active (includes weapon wheel / holster button)");
        logged_larp_hold = true;
    }
    g_menu_player_control.update(inv, capture &&
                                (g_menu.visible() || used || !g_menu_player_control.owned.empty()));
    if (capture) mask_menu_actions([&](uint32_t action) {
        inv.call<void>(N::PAD::DISABLE_CONTROL_ACTION, 0, action, true);
    });
    return used || capture;
}
