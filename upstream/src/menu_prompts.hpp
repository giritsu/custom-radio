#pragma once
#include "menu_ui.hpp"
#include <string_view>

namespace fm::menu {
constexpr bool prompt_face(Face f) { return f==Face::prompt_key || f==Face::prompt_ps || f==Face::prompt_xbox; }
// Only real, unambiguous inputs get artwork. "Create" is not a touchpad;
// unsupported/custom bindings retain the player's actual key name.
inline const char *prompt_file(Face f,std::string_view name) {
    if (f==Face::prompt_key) {
        for (auto [label,file]: {std::pair{"WASD","keys-wasd"}, {"Enter","keys-enter"}, {"Esc","keys-esc"},
             {"ENTER","keys-enter"}, {"ESC","keys-esc"}, {"TAB","keys-tab"}, {"Tab","keys-tab"}, {"RMB","keys-rmb"}, {"F2","kbd-f2"}, {"F8","kbd-f8"}, {"PGUP","kbd-pgup"},
             {"PGDN","kbd-pgdn"}, {"HOME","kbd-home"}, {"END","kbd-end"}})
            if (name==label) return file;
    } else if (f==Face::prompt_ps || f==Face::prompt_xbox) {
        struct Button { const char *ps,*xb,*psfile,*xbfile; };
        static constexpr Button buttons[]{
            {"L2","LT","ps-lt","xbox-lt"},{"R2","RT","ps-rt","xbox-rt"},
            {"L1","LB","ps-lb","xbox-lb"},{"R1","RB","ps-rb","xbox-rb"},
            {"Cross","A","ps-a","xbox-a"},{"Circle","B","ps-b","xbox-b"},
            {"Square","X","ps-x","xbox-x"},{"Triangle","Y","ps-y","xbox-y"},
            {"D-pad","D-pad","ps-dpad","xbox-dpad"},{"D-pad Up","D-pad Up","ps-up","xbox-up"},
            {"D-pad Down","D-pad Down","ps-down","xbox-down"},{"D-pad Left","D-pad Left","ps-left","xbox-left"},
            {"D-pad Right","D-pad Right","ps-right","xbox-right"},{"L3","LS","ps-ls","xbox-ls"},
            {"R3","RS","ps-rs","xbox-rs"},{"Options","Menu","ps-menu","xbox-menu"},{nullptr,"View",nullptr,"xbox-view"}
        };
        for (auto &b:buttons) {
            if (f==Face::prompt_ps && b.ps && name==b.ps) return b.psfile;
            if (f==Face::prompt_xbox && name==b.xb) return b.xbfile;
        }
    }
    return nullptr;
}
constexpr float prompt_scale(float y) { return y<.15f ? stock::prompt/2160 : y>=footer_y ? .027f : .029f; }
}
