#pragma once
#include <algorithm>
#include <utility>

// Portable Win32-independent menu input. PengVIn supplies held/edge state,
// XInput-compatible buttons and host UTF-8 text. Gameplay never reaches this
// helper unless the upstream native Settings pane is active.
namespace fm::menu {

inline bool NativePane::move(int delta)
{
    if (!active() || !delta || current_tab < 0) return false;
    const auto title = upper(std::string(stock::tabs[current_tab].title));
    int selected = -1, total = 0;
    for (const auto& row : rows) {
        const bool child = (row.flags & NativeRow::child) != 0;
        const bool visible = page == Page::root
            ? !child && row.tab == title
            : child && row.tab == title;
        if (!visible) continue;
        if (row.flags & NativeRow::focus) selected = total;
        ++total;
    }
    if (selected < 0 || total == 0) return false;
    const int target = std::clamp(selected + delta, 0, total - 1);
    if (target == selected) return false;
    int current = 0;
    for (auto& row : rows) {
        const bool child = (row.flags & NativeRow::child) != 0;
        const bool visible = page == Page::root
            ? !child && row.tab == title
            : child && row.tab == title;
        if (!visible) continue;
        row.flags &= ~NativeRow::focus;
        if (current == target) {
            row.flags |= NativeRow::focus;
            focus_id = row.id;
        }
        ++current;
    }
    return true;
}

inline bool NativePane::focus_index(unsigned pane_index)
{
    if (!active() || current_tab < 0 || pane_index >= rows.size()) return false;
    const auto title = upper(std::string(stock::tabs[current_tab].title));
    const auto& target = rows[pane_index];
    const bool target_child = (target.flags & NativeRow::child) != 0;
    const bool target_visible = page == Page::root
        ? !target_child && target.tab == title
        : target_child && target.tab == title;
    if (!target_visible) return false;
    for (auto& row : rows) row.flags &= ~NativeRow::focus;
    rows[pane_index].flags |= NativeRow::focus;
    focus_id = rows[pane_index].id;
    return true;
}

namespace {
int selected_row(const NativePane& pane)
{
    const auto& rows = pane.items();
    for (int index = 0; index < static_cast<int>(rows.size()); ++index) {
        if (rows[index].flags & NativeRow::focus) return index;
    }
    return -1;
}

bool activate_row(NativePane& pane, int direction)
{
    const int index = selected_row(pane);
    if (index < 0) return false;
    const auto& rows = pane.items();
    const auto& row = rows[index];
    if (!row.enabled) return false;
    if (row.kind == NativeRow::action) {
        return direction == 0 && pane.apply(index, 1, row.token);
    }
    if (row.kind == NativeRow::toggle) {
        const int value = direction > 0 ? 1 : direction < 0 ? 0 : !row.current;
        return value != row.current && pane.apply(index, value, row.token);
    }
    if (row.kind == NativeRow::slider) {
        if (direction == 0) return pane.command(6, index, row.token);
        const int value = std::clamp(row.current + direction * std::max(row.step, 1), 0, row.maximum);
        return value != row.current && pane.apply(index, value, row.token);
    }
    if (row.maximum <= 0) return false;
    const int value = (row.current + (direction == 0 ? 1 : direction) + row.maximum + 1)
        % (row.maximum + 1);
    return value != row.current && pane.apply(index, value, row.token);
}

bool back_row(NativePane& pane)
{
    const int index = selected_row(pane);
    const auto& rows = pane.items();
    const unsigned row = index < 0 ? 0 : static_cast<unsigned>(index);
    const auto token = rows.empty() ? 0 : rows.front().token;
    if (pane.command(7, row, token)) return true;
    pane.close();
    return true;
}
}

struct NativeEditorInput {
    input::Keys old_keys{};
    std::uint16_t old_pad = 0, collected_pad = 0;
    bool waiting_release = true;

    void reset() { old_keys = {}; old_pad = collected_pad = 0; waiting_release = true; }

    bool recording(NativePane& pane, const input::Frame& frame) {
        const auto kind = pane.recording();
        const bool held = std::any_of(frame.keys.begin(), frame.keys.end(), [](std::uint8_t key) { return key != 0; });
        if (waiting_release) {
            old_keys = frame.keys;
            old_pad = frame.pad;
            collected_pad |= frame.pad;
            if (held || frame.pad) return false;
            waiting_release = false;
        }
        auto edge = [&](int vk) { return input::down(frame.keys, vk) && !old_keys[static_cast<size_t>(vk)]; };
        if (input::down(frame.keys, VK_MENU) || input::down(frame.keys, VK_LWIN) ||
            input::down(frame.keys, VK_RWIN)) {
            old_keys = frame.keys;
            old_pad = frame.pad;
            return false;
        }
        const bool cancel = edge(VK_ESCAPE) ||
            (pane.typing() && (frame.pad & XI_B) && !(old_pad & XI_B));
        bool changed = false;
        if (cancel || (pane.typing() && edge(VK_RETURN))) {
            const auto& rows = pane.items();
            if (cancel) {
                if (!rows.empty()) changed = pane.command(7, 0, rows.back().token);
            } else {
                for (unsigned i = 0; i < rows.size(); ++i) if (rows[i].id == "save") {
                    changed = pane.apply(i, 1, rows[i].token);
                    break;
                }
            }
            reset();
            return changed;
        }
        if (kind == "pad") {
            collected_pad |= frame.pad;
            if (!frame.pad && collected_pad) {
                static const std::pair<std::uint16_t, const char*> names[] = {
                    {XI_LEFT_SHOULDER,"L1"},{XI_RIGHT_SHOULDER,"R1"},{XI_BACK,"CREATE"},
                    {XI_START,"OPTIONS"},{XI_LEFT_THUMB,"L3"},{XI_RIGHT_THUMB,"R3"},
                    {XI_DPAD_UP,"UP"},{XI_DPAD_DOWN,"DOWN"},{XI_DPAD_LEFT,"LEFT"},
                    {XI_DPAD_RIGHT,"RIGHT"},{XI_A,"CROSS"},{XI_B,"CIRCLE"},{XI_X,"SQUARE"},{XI_Y,"TRIANGLE"}
                };
                std::string captured;
                for (const auto& [bit, name] : names) if (collected_pad & bit) {
                    if (!captured.empty()) captured += '+';
                    captured += name;
                }
                changed = pane.input(std::move(captured), false, true);
                reset();
            }
        } else if (kind == "key") {
            for (int vk = VK_BACK; vk < 255; ++vk) if (edge(vk)) {
                changed = pane.input(fm::input_key_name(vk), false, true);
                reset();
                break;
            }
        } else if (pane.typing()) {
            if (edge(VK_BACK)) changed = pane.input({}, true);
            if (!frame.text.empty()) changed |= pane.input(frame.text);
        }
        old_keys = frame.keys;
        old_pad = frame.pad;
        return changed;
    }

    bool feed(NativePane& pane, const input::Frame& frame) {
        if (!pane.active()) {
            reset();
            old_keys = frame.keys;
            old_pad = frame.pad;
            waiting_release = false;
            return false;
        }
        if (!pane.recording().empty() || pane.typing()) return recording(pane, frame);
        if (waiting_release || input::down(frame.keys, VK_MENU) ||
            input::down(frame.keys, VK_LWIN) || input::down(frame.keys, VK_RWIN)) {
            old_keys = frame.keys;
            old_pad = frame.pad;
            waiting_release = std::any_of(frame.keys.begin(), frame.keys.end(), [](std::uint8_t key) { return key != 0; }) || frame.pad;
            return false;
        }

        auto edge = [&](int vk) { return input::down(frame.keys, vk) && !old_keys[static_cast<size_t>(vk)]; };
        auto button = [&](std::uint16_t mask) { return (frame.pad & mask) && !(old_pad & mask); };
        bool changed = false;
        const int selected = selected_row(pane);
        const auto& rows = pane.items();
        const unsigned row = selected < 0 ? 0 : static_cast<unsigned>(selected);
        const auto token = selected < 0 ? 0 : rows[row].token;

        if (edge(VK_ESCAPE) || button(XI_B)) changed = back_row(pane);
        else if (edge(VK_RETURN) || button(XI_A)) changed = activate_row(pane, 0);
        else if (edge(VK_UP) || edge('W') || button(XI_DPAD_UP)) changed = pane.move(-1);
        else if (edge(VK_DOWN) || edge('S') || button(XI_DPAD_DOWN)) changed = pane.move(1);
        else if (edge(VK_LEFT) || edge('A') || button(XI_DPAD_LEFT)) changed = activate_row(pane, -1);
        else if (edge(VK_RIGHT) || edge('D') || button(XI_DPAD_RIGHT)) changed = activate_row(pane, 1);
        else if (edge('R') && selected >= 0) {
            changed = pane.command(input::down(frame.keys, VK_CONTROL) ? 9 : 8, row, token);
        } else if (edge(VK_TAB) || button(XI_LEFT_SHOULDER) || button(XI_RIGHT_SHOULDER)) {
            const int count = static_cast<int>(std::size(stock::tabs));
            int direction = edge(VK_TAB) && input::down(frame.keys, VK_SHIFT) ? -1 : 1;
            if (button(XI_LEFT_SHOULDER)) direction = -1;
            const int next = (pane.tab_index() + direction + count) % count;
            pane.tab(next);
            changed = true;
        }
        if (changed) reset();
        else {
            old_keys = frame.keys;
            old_pad = frame.pad;
        }
        return changed;
    }
};
} // namespace fm::menu
