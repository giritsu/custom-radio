std::string Runtime::prepare_station_logo(const std::filesystem::path& dir,
                                          const std::vector<std::wstring>& files,
                                          int id, const std::string& name)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path src;
    for (const wchar_t* f : {L"logo.png", L"logo.jpg", L"logo.jpeg", L"logo.bmp"}) {
        const auto p = dir / f;
        if (fs::is_regular_file(p, ec) && fs::file_size(p, ec) > 0 && !ec) { src = p; break; }
    }
    if (src.empty() && !files.empty()) {
        const auto from = dir / "logo-from-songs.jpg";
        if (!fs::is_regular_file(from, ec) || fs::file_size(from, ec) == 0) {
            for (size_t i = 0; i < files.size() && i < 8; ++i) {
                std::vector<std::uint8_t> rgba;
                if (!fm::song_cover_square(files[i], 256, true, rgba)) continue;
                const auto jpeg = fm::encode_square_jpeg(rgba, 256);
                if (jpeg.empty()) break;
                std::ofstream out(from, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size()));
                if (!out.good()) { fs::remove(from, ec); break; }
                log_line("Custom Radio: station \"%s\" logo from its first song's cover", name.c_str());
                break;
            }
        }
        if (fs::is_regular_file(from, ec) && fs::file_size(from, ec) > 0 && !ec) src = from;
    }
    if (src.empty()) return {};
    const std::string target = "station-" + std::to_string(id) + ".logo";
    const auto dst = data / target;
    const auto src_size = fs::file_size(src, ec);
    if (ec) return {};
    const auto dst_size = fs::file_size(dst, ec);
    if (ec || dst_size != src_size) {
        std::ifstream in(src, std::ios::binary);
        std::ofstream out(dst, std::ios::binary | std::ios::trunc);
        if (!in || !out) return {};
        out << in.rdbuf();
        if (!out.good()) return {};
    }
    return target;
}

int Runtime::extra_wheel_for_engine(int engine_index) const
{
    if (engine_index <= 0) return 0;
    for (size_t i = 0; i < extra_stations.size(); ++i) {
        const auto& e = extra_stations[i];
        if (!e.is_group) {
            if (e.engine_index == engine_index) return static_cast<int>(i) + 1;
        } else {
            for (const auto& m : e.members)
                if (m.engine_index == engine_index) return static_cast<int>(i) + 1;
        }
    }
    return 0;
}

int Runtime::extra_target_engine(const ExtraStation& station) const
{
    if (!station.is_group) return station.engine_index;
    if (station.members.empty()) return -1;
    const int at = std::clamp(station.active_member, 0, static_cast<int>(station.members.size()) - 1);
    return station.members[static_cast<size_t>(at)].engine_index;
}

Runtime::ExtraStation* Runtime::extra_for_wheel(std::uint32_t wheel)
{
    if (wheel == 0 || wheel > extra_stations.size()) return nullptr;
    return &extra_stations[wheel - 1];
}

const Runtime::ExtraStation* Runtime::extra_for_wheel(std::uint32_t wheel) const
{
    if (wheel == 0 || wheel > extra_stations.size()) return nullptr;
    return &extra_stations[wheel - 1];
}

std::uint32_t Runtime::double_tap_target_hash() const
{
    if (!g_cfg.double_tap_custom) return 0;
    auto on_wheel = [&](std::uint32_t hash) -> bool {
        if (hash == 0xF60CF1EAu) return show_custom_effective;
        for (const auto& e : extra_stations) if (e.hash == hash) return true;
        return false;
    };
    auto by_id = [&](const std::string& id) -> std::uint32_t {
        if (id.empty()) return 0;
        if (id == "custom") return 0xF60CF1EAu;
        for (const auto& e : extra_stations)
            if (e.id > 0 && std::to_string(e.id) == id) return e.hash;
        for (const auto& e : extra_stations)
            if (!e.folder.empty() && platform::narrow(platform::widen(e.folder)) == id) return e.hash;
        return 0;
    };
    std::uint32_t wanted = 0;
    if (g_cfg.double_tap_station != "previous") {
        wanted = by_id(g_cfg.double_tap_station);
        if (!wanted || !on_wheel(wanted)) {
            for (const auto& e : extra_stations)
                if (e.name == g_cfg.double_tap_station) { wanted = e.hash; break; }
        }
    }
    if (!wanted || !on_wheel(wanted)) {
        const std::uint32_t prev = by_id(station_prev_id);
        if (prev && on_wheel(prev)) wanted = prev;
    }
    if (!wanted || !on_wheel(wanted)) {
        const std::uint32_t cur = by_id(station_cur_id);
        if (cur && on_wheel(cur)) wanted = cur;
    }
    if (!wanted || !on_wheel(wanted)) {
        if (show_custom_effective) return 0xF60CF1EAu;
        if (!extra_stations.empty()) return extra_stations.front().hash;
    }
    return wanted;
}

void Runtime::apply_extra_station_settings()
{
    if (!separate_stations) return;
    for (auto& e : extra_stations) {
        if (!e.is_group) {
            g_engine.set_station_settings(e.engine_index, e.volume, e.shuffle);
        } else {
            for (const auto& m : e.members)
                g_engine.set_station_settings(m.engine_index,
                                              m.volume >= 0 ? m.volume : e.volume,
                                              m.shuffle >= 0 ? m.shuffle : e.shuffle);
        }
    }
}

void Runtime::prepare_stations(std::vector<fm::Station>& stations)
{
    namespace fs = std::filesystem;
    using fm::stations::load_config;
    using fm::stations::lower;
    using fm::stations::sanitize_folder;
    using fm::stations::normalize_source;
    using fm::stations::trim;
    using fm::stations::write_key;
    using StationCfg = fm::stations::Config;
    extra_stations.clear();
    extra_lengths.fill(0.0f);
    separate_stations = g_cfg.separate_stations;
    show_custom_effective = true;
    if (!separate_stations) return;
    std::error_code ec;
    const fs::path root = data / "stations";
    fs::create_directories(root, ec);
    auto list_dirs = [&](const fs::path& dir) {
        std::vector<fs::path> out;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code type_ec;
            if (it->is_directory(type_ec) && !type_ec) out.push_back(it->path());
        }
        std::sort(out.begin(), out.end(), [](const fs::path& a, const fs::path& b) {
            return a.filename().string() < b.filename().string();
        });
        return out;
    };
    // Apply folder rename and move-to-group requests made on the Stations page.
    {
        std::vector<fs::path> top = list_dirs(root);
        for (size_t i = 0; i < top.size(); ++i) {
            fs::path dir = top[i];
            ec.clear();
            if (!fs::is_directory(dir, ec) || fs::is_regular_file(dir / "group.ini", ec)) continue;
            const std::string leaf = dir.filename().string();
            StationCfg cfg = load_config(dir, leaf, false);
            if (cfg.rename_folder) {
                const std::string want = sanitize_folder(trim(cfg.name));
                const auto target = root / want;
                if (want != leaf && !fs::exists(target, ec)) {
                    fs::rename(dir, target, ec);
                    if (!ec) {
                        write_key(target / "station.ini", "rename_folder", "0");
                        log_line("stations: folder %s renamed to %s", leaf.c_str(), want.c_str());
                        dir = target;
                    } else {
                        log_line("stations: could not rename folder %s", leaf.c_str());
                    }
                }
            }
            cfg = load_config(dir, dir.filename().string(), false);
            if (!cfg.move_to_group.empty()) {
                std::string need = trim(cfg.move_to_group);
                if (need == "-") {
                    write_key(dir / "station.ini", "move_to_group", "");
                } else {
                    const std::string group_folder = sanitize_folder(need);
                    const auto group_dir = root / group_folder;
                    if (group_folder != dir.filename().string()) {
                        if (!fs::exists(group_dir, ec)) {
                            fs::create_directories(group_dir, ec);
                            write_key(group_dir / "group.ini", "name", need);
                        }
                        if (fs::is_regular_file(group_dir / "group.ini", ec)) {
                            const auto dst = group_dir / dir.filename();
                            if (!fs::exists(dst, ec)) {
                                fs::rename(dir, dst, ec);
                                if (!ec) {
                                    write_key(dst / "station.ini", "move_to_group", "");
                                    log_line("stations: %s moved into group %s", dir.filename().string().c_str(),
                                             group_folder.c_str());
                                }
                            }
                        }
                    }
                }
            }
        }
        // Group members can ask to move into another group, or out to stations\ (-).
        for (const auto& group_dir : top) {
            ec.clear();
            if (!fs::is_directory(group_dir, ec) || !fs::is_regular_file(group_dir / "group.ini", ec)) continue;
            for (const auto& mdir : list_dirs(group_dir)) {
                const std::string leaf = mdir.filename().string();
                StationCfg member = load_config(mdir, leaf, false);
                if (member.move_to_group.empty()) continue;
                std::string need = trim(member.move_to_group);
                if (need == "-") need.clear();
                if (need == group_dir.filename().string()) {
                    write_key(mdir / "station.ini", "move_to_group", "");
                    continue;
                }
                fs::path dest_parent = need.empty() ? root : root / sanitize_folder(need);
                if (!need.empty() && !fs::is_regular_file(dest_parent / "group.ini", ec)) continue;
                const auto dst = dest_parent / leaf;
                if (fs::exists(dst, ec)) continue;
                fs::rename(mdir, dst, ec);
                if (!ec) {
                    write_key(dst / "station.ini", "move_to_group", "");
                    log_line("stations: folder %s moved%s", leaf.c_str(),
                             need.empty() ? " out of its group" : (" into group " + need).c_str());
                }
            }
        }
    }
    // Read the station folders: top-level stations and group folders with member stations.
    std::vector<StationCfg> groups_cfg, cfgs;
    for (const auto& dir : list_dirs(root)) {
        ec.clear();
        const std::string leaf = dir.filename().string();
        if (fs::is_regular_file(dir / "group.ini", ec)) {
            groups_cfg.push_back(load_config(dir, leaf, true));
            for (const auto& mdir : list_dirs(dir)) {
                StationCfg member = load_config(mdir, mdir.filename().string(), false);
                member.group = lower(leaf);
                cfgs.push_back(std::move(member));
            }
        } else {
            cfgs.push_back(load_config(dir, leaf, false));
        }
    }
    // Map enabled sources to their engine slots.
    std::vector<std::pair<std::string, int>> source_slots;
    std::unordered_map<std::string, int> source_index;
    const int base_count = static_cast<int>(stations.size());
    for (int i = 1; i < base_count && i < static_cast<int>(slot_kinds.size()); ++i) {
        if (slot_removed[i] || !slot_wanted(i)) continue;
        std::string key;
        switch (slot_kinds[i]) {
            case SlotKind::spotify: key = "spotify"; break;
            case SlotKind::apple: key = "apple"; break;
            case SlotKind::tidal: key = "tidal"; break;
            case SlotKind::media_app: key = "mediaapp"; break;
            case SlotKind::stream: key = "stream:" + stations[i].url; break;
            case SlotKind::youtube:
            case SlotKind::plex:
            case SlotKind::subsonic: key = stations[i].url; break;
            default: break;
        }
        if (key.empty()) continue;
        const std::string norm = normalize_source(key);
        if (source_index.count(norm)) continue;
        source_index[norm] = i;
        source_slots.push_back({key, i});
    }
    // Each enabled source gets its own station folder (made the first time; found by its source).
    for (const auto& [key, slot] : source_slots) {
        const std::string norm = normalize_source(key);
        bool found = false;
        for (const auto& c : cfgs)
            if (!normalize_source(c.source).empty() && normalize_source(c.source) == norm) { found = true; break; }
        if (found) continue;
        const std::string name = platform::narrow(stations[static_cast<size_t>(slot)].name);
        std::string folder = sanitize_folder(name);
        fs::path sdir = root / folder;
        for (int n = 2; fs::exists(sdir, ec) && n < 100; ++n) {
            folder = sanitize_folder(name) + " " + std::to_string(n);
            sdir = root / folder;
        }
        fs::create_directories(sdir, ec);
        write_key(sdir / "station.ini", "source", key);
        write_key(sdir / "station.ini", "auto", "1");
        write_key(sdir / "station.ini", "name", name);
        StationCfg c = load_config(sdir, sdir.filename().string(), false);
        cfgs.push_back(c);
        log_line("stations: %s gets a station of its own (folder %s made)", name.c_str(), folder.c_str());
    }
    // Resolve each station's source or its own local folder.
    std::vector<int> cfg_engine(cfgs.size(), -1);
    std::vector<std::vector<std::wstring>> cfg_files(cfgs.size());
    for (size_t ci = 0; ci < cfgs.size(); ++ci) {
        StationCfg& c = cfgs[ci];
        const std::string src_norm = normalize_source(c.source);
        if (!src_norm.empty() && src_norm != "local") {
            const auto it = source_index.find(src_norm);
            if (it != source_index.end()) {
                cfg_engine[ci] = it->second;
                continue;
            }
            if (c.is_auto) {
                log_line("stations: %s is hidden: its source (%s) is turned off", c.name.c_str(), c.source.c_str());
                continue;
            }
            std::string url;
            bool yt = false, live = false;
            if (src_norm == "youtube") {
                if (!c.link.empty()) { url = trim(c.link); yt = true; }
            } else if (src_norm.rfind("stream:", 0) == 0) {
                url = trim(c.source.substr(7));
                live = !url.empty();
            } else if (src_norm.rfind("http://", 0) == 0 || src_norm.rfind("https://", 0) == 0) {
                url = trim(c.source);
                yt = !menu::youtube_identity(url).empty();
                live = !yt;
            }
            if (!url.empty() && static_cast<int>(stations.size()) < static_cast<int>(ids.size())) {
                fm::Station st;
                st.name = platform::widen(c.name);
                st.url = url;
                st.youtube = yt;
                st.live_ffmpeg = live;
                const int slot = static_cast<int>(stations.size());
                stations.push_back(std::move(st));
                if (yt) {
                    const std::string key = native::youtube_key(url);
                    ids[slot] = opaque_id("yt:", key);
                    slot_kinds[slot] = SlotKind::youtube;
                    youtube_slots.push_back(slot);
                    startup_youtube_urls.push_back(url);
                    manual_youtube_slots.insert(slot);
                    youtube_status[key] = g_cfg.youtube ? "Checking" : "Disabled";
                } else {
                    ids[slot] = opaque_id("stream:", url);
                    slot_kinds[slot] = SlotKind::stream;
                }
                slot_removed[slot] = false;
                cfg_engine[ci] = slot;
                source_index[src_norm] = slot;
                log_line("stations: %s uses its own %s source", c.name.c_str(), yt ? "YouTube" : "stream");
                continue;
            }
            if (c.is_auto) continue;
            log_line("stations: %s has an unknown source = %s; it plays its songs", c.name.c_str(), c.source.c_str());
        }
        if (static_cast<int>(stations.size()) >= static_cast<int>(ids.size())) {
            log_line("stations: no free engine slot for station %s", c.name.c_str());
            continue;
        }
        auto files = platform::MusicWatch::scan(platform::path_text(fs::path(c.dir)));
        fm::Station st;
        st.name = platform::widen(c.name);
        st.local_station = true;
        st.local_files = files;
        st.volume = c.volume;
        st.shuffle = c.shuffle;
        const int slot = static_cast<int>(stations.size());
        stations.push_back(std::move(st));
        slot_kinds[slot] = SlotKind::folder;
        slot_removed[slot] = false;
        ids[slot].clear();
        cfg_engine[ci] = slot;
        cfg_files[ci] = std::move(files);
    }
    // Every station and group gets a permanent id (lowest free from 2 on, written to its INI).
    std::set<int> used;
    {
        std::ifstream in(root / "used-ids.txt");
        std::string line;
        while (std::getline(in, line)) {
            const int id = std::atoi(trim(line).c_str());
            if (id >= 2 && id <= 9999) used.insert(id);
        }
    }
    std::set<int> taken;
    auto claim = [&](int id) -> int {
        if (id < 2 || id > 9999 || taken.count(id)) return 0;
        taken.insert(id);
        used.insert(id);
        return id;
    };
    auto alloc = [&]() -> int {
        int id = 2;
        while (id <= 9999 && (used.count(id) || taken.count(id))) ++id;
        if (id > 9999) return 0;
        taken.insert(id);
        used.insert(id);
        return id;
    };
    for (auto& g : groups_cfg) g.id = claim(g.id);
    for (auto& c : cfgs) c.id = claim(c.id);
    for (auto& g : groups_cfg) {
        if (!g.id) g.id = alloc();
        if (g.id) write_key(fs::path(g.dir) / "group.ini", "id", std::to_string(g.id));
    }
    for (auto& c : cfgs) {
        if (!c.id) c.id = alloc();
        if (c.id) write_key(fs::path(c.dir) / "station.ini", "id", std::to_string(c.id));
    }
    {
        std::ofstream out(root / "used-ids.txt", std::ios::binary | std::ios::trunc);
        for (int id : used) out << id << '\n';
    }
    for (size_t ci = 0; ci < cfgs.size(); ++ci) {
        const int slot = cfg_engine[ci];
        if (slot >= 0 && slot < static_cast<int>(slot_kinds.size()) && slot_kinds[slot] == SlotKind::folder)
            ids[slot] = "station:" + std::to_string(cfgs[ci].id);
    }
    // Wheel entries: a group is one row; its member stations are inside it.
    struct Entry {
        StationCfg* cfg = nullptr;
        bool group = false;
        std::vector<size_t> members;
    };
    std::vector<Entry> entries;
    for (auto& g : groups_cfg) {
        Entry e;
        e.cfg = &g;
        e.group = true;
        for (size_t ci = 0; ci < cfgs.size(); ++ci) {
            const auto& c = cfgs[ci];
            if (c.group == lower(g.folder) && c.on_wheel && cfg_engine[ci] >= 0) e.members.push_back(ci);
        }
        if (e.members.empty()) {
            log_line("stations: group folder %s has no station folders in it; not on the wheel", g.folder.c_str());
            continue;
        }
        if (!g.on_wheel) {
            log_line("stations: group \"%s\" is hidden (on_wheel = 0 in its group.ini)", g.name.c_str());
            continue;
        }
        std::sort(e.members.begin(), e.members.end(), [&](size_t a, size_t b) { return cfgs[a].id < cfgs[b].id; });
        entries.push_back(std::move(e));
    }
    for (size_t ci = 0; ci < cfgs.size(); ++ci) {
        StationCfg& c = cfgs[ci];
        if (!c.group.empty()) continue;
        if (cfg_engine[ci] < 0) continue;
        if (!c.on_wheel) {
            log_line("stations: \"%s\" is hidden (on_wheel = 0 in its station.ini)", c.name.c_str());
            continue;
        }
        Entry e;
        e.cfg = &c;
        entries.push_back(e);
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        return a.cfg->id < b.cfg->id;
    });
    // The wheel order: position = N takes the Nth place among yours; the rest fill the gaps by id.
    {
        const size_t n = entries.size();
        std::vector<int> slot(n, -1);
        std::vector<size_t> placed;
        for (size_t k = 0; k < n; ++k) if (entries[k].cfg->position > 0) placed.push_back(k);
        std::stable_sort(placed.begin(), placed.end(), [&](size_t a, size_t b) {
            return entries[a].cfg->position < entries[b].cfg->position;
        });
        for (size_t k : placed) {
            size_t p = std::min<size_t>(static_cast<size_t>(entries[k].cfg->position) - 1, n - 1);
            while (p < n && slot[p] >= 0) ++p;
            if (p == n) { p = 0; while (slot[p] >= 0) ++p; }
            slot[p] = static_cast<int>(k);
        }
        size_t next = 0;
        for (size_t k = 0; k < n; ++k) {
            if (entries[k].cfg->position > 0) continue;
            while (slot[next] >= 0) ++next;
            slot[next] = static_cast<int>(k);
        }
        std::vector<Entry> ordered;
        ordered.reserve(n);
        for (int k : slot) if (k >= 0) ordered.push_back(std::move(entries[static_cast<size_t>(k)]));
        entries = std::move(ordered);
    }
    const size_t max_extras = std::min<size_t>({89, wheel_room,
        static_cast<size_t>(std::clamp(g_cfg.station_limit, 0, 89))});
    if (entries.size() > max_extras) {
        log_line("stations: %zu stations; the wheel takes the first %zu in wheel order (room %u)", entries.size(),
                 max_extras, wheel_room);
        entries.resize(max_extras);
    }
    std::uint32_t next_hash = 0;
    for (const auto& entry : entries) {
        StationCfg& cfg = *entry.cfg;
        ExtraStation ex;
        ex.id = cfg.id;
        ex.dir = cfg.dir;
        ex.folder = cfg.folder;
        ex.name = cfg.name;
        ex.is_group = entry.group;
        ex.on_wheel = cfg.on_wheel;
        ex.position = cfg.position;
        ex.volume = cfg.volume;
        ex.shuffle = cfg.shuffle;
        ex.world_genre = cfg.world_genre;
        ex.world_share = cfg.world_share;
        ex.own_world_mode = cfg.world_genre.empty() ? -1 : static_cast<int>(station_genre_mode(cfg.world_genre));
        ex.source = cfg.source;
        ex.hash = joaat_string("VIP_RADIO_CUSTOM" + std::to_string(cfg.id));
        int salt = 0;
        auto duplicate_hash = [&] {
            if (ex.hash == 0 || ex.hash == 0xF60CF1EAu) return true;
            for (const auto& older : extra_stations) if (older.hash == ex.hash) return true;
            return false;
        };
        while (duplicate_hash()) {
            ex.hash = joaat_string("VIP_RADIO_CUSTOM#" + std::to_string(cfg.id) + "#" + std::to_string(++salt));
        }
        (void)next_hash;
        if (entry.group) {
            ex.logo_file = prepare_station_logo(fs::path(cfg.dir), {}, cfg.id, cfg.name);
            for (size_t mi : entry.members) {
                StationCfg& m = cfgs[mi];
                StationMember sm;
                sm.name = m.name;
                sm.dir = m.dir;
                sm.engine_index = cfg_engine[mi];
                sm.volume = m.volume;
                sm.shuffle = m.shuffle;
                sm.logo_file = prepare_station_logo(fs::path(m.dir), cfg_files[mi], m.id, m.name);
                ex.members.push_back(std::move(sm));
            }
            if (ex.logo_file.empty()) {
                for (const auto& m : ex.members)
                    if (!m.logo_file.empty()) { ex.logo_file = m.logo_file; break; }
            }
            ex.engine_index = ex.members.empty() ? -1 : ex.members.front().engine_index;
            std::string list;
            for (const auto& m : ex.members) list += (list.empty() ? "" : ", ") + m.name;
            log_line("stations: group \"%s\": %zu station(s) in one (%s); the source button switches between them",
                     ex.name.c_str(), ex.members.size(), list.c_str());
        } else {
            size_t ci = static_cast<size_t>(&cfg - cfgs.data());
            ex.engine_index = cfg_engine[ci];
            ex.logo_file = prepare_station_logo(fs::path(cfg.dir), cfg_files[ci], cfg.id, cfg.name);
            if (!ex.logo_file.empty()) log_line("stations: \"%s\" has its own logo", ex.name.c_str());
        }
        if (ex.engine_index < 0) continue;
        extra_stations.push_back(std::move(ex));
    }
    show_custom_effective = g_cfg.show_custom || extra_stations.empty();
    extra_playback_dirty = true;
    log_line("Custom Radio: stations on the radio wheel: %zu (separate stations on, Custom %s)",
             extra_stations.size() + (show_custom_effective ? 1u : 0u),
             show_custom_effective ? "shown" : "hidden");
}


bool Runtime::change_station_source(bool next)
{
    ExtraStation* station = extra_for_wheel(static_cast<std::uint32_t>(std::max(0, current_wheel_station)));
    if (!station || !station->is_group || station->members.size() < 2) return false;
    const int count = static_cast<int>(station->members.size());
    station->active_member = (std::clamp(station->active_member, 0, count - 1) + (next ? 1 : count - 1)) % count;
    const int target = extra_target_engine(*station);
    if (static_cast<std::uint32_t>(std::max(0, current_wheel_station)) == auto_car_wheel) auto_car_source = -1;
    if (target >= 0 && target < static_cast<int>(g_engine.station_count()) && g_engine.select_station(target)) {
        const SlotKind kind = slot_kinds[static_cast<size_t>(target)];
        if (kind == SlotKind::spotify || kind == SlotKind::apple || kind == SlotKind::tidal ||
            kind == SlotKind::media_app)
            g_engine.request_media();
        log_line("stations: %s: source %d/%d: %s", station->name.c_str(), station->active_member + 1, count,
                 station->members[static_cast<size_t>(station->active_member)].name.c_str());
        sync_extra_stations();
        return true;
    }
    return false;
}

std::vector<menu::StationInfo> Runtime::list_station_menu()
{
    namespace fs = std::filesystem;
    using namespace fm::stations;
    std::vector<menu::StationInfo> out;
    std::error_code ec;
    const fs::path root = data / "stations";
    auto dirs = [&](const fs::path& dir) {
        std::vector<fs::path> items;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code type_ec;
            if (it->is_directory(type_ec) && !type_ec) items.push_back(it->path());
        }
        std::sort(items.begin(), items.end(), [](const fs::path& a, const fs::path& b) {
            return a.filename().string() < b.filename().string();
        });
        return items;
    };
    auto fill = [](menu::StationInfo& info, const fm::stations::Config& c, bool group, const std::string& id,
                   const std::string& parent) {
        info.id = id;
        info.name = c.name;
        info.is_group = group;
        info.volume = std::clamp(c.volume, -1, 100);
        info.shuffle = std::clamp(c.shuffle, -1, 1);
        info.on_wheel = c.on_wheel ? 1 : 0;
        info.position = std::clamp(c.position, 0, 999);
        info.world_genre = c.world_genre;
        info.world_share = std::clamp(c.world_share, -1, 100);
        const std::string pending = trim(c.move_to_group);
        if (pending == "-") info.group.clear();
        else if (!pending.empty()) info.group = pending;
        else info.group = group ? std::string{} : parent;
    };
    for (const auto& dir : dirs(root)) {
        ec.clear();
        const std::string leaf = dir.filename().string();
        if (fs::is_regular_file(dir / "group.ini", ec)) {
            fm::stations::Config g = load_config(dir, leaf, true);
            menu::StationInfo info;
            fill(info, g, true, leaf, {});
            info.group.clear();
            out.push_back(std::move(info));
            for (const auto& mdir : dirs(dir)) {
                fm::stations::Config m = load_config(mdir, mdir.filename().string(), false);
                menu::StationInfo member;
                fill(member, m, false, leaf + "/" + mdir.filename().string(), leaf);
                out.push_back(std::move(member));
            }
        } else {
            fm::stations::Config c = load_config(dir, leaf, false);
            menu::StationInfo info;
            fill(info, c, false, leaf, {});
            out.push_back(std::move(info));
        }
    }
    return out;
}

std::vector<std::string> Runtime::list_station_groups()
{
    namespace fs = std::filesystem;
    std::vector<std::string> out;
    std::error_code ec;
    const fs::path root = data / "stations";
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type_ec, group_ec;
        if (!it->is_directory(type_ec) || type_ec) continue;
        if (!fs::is_regular_file(it->path() / "group.ini", group_ec)) continue;
        out.push_back(it->path().filename().string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::string Runtime::set_station_menu(const std::string& id, const std::string& key, const std::string& value)
{
    namespace fs = std::filesystem;
    using namespace fm::stations;
    if (id.empty()) return "Station not found.";
    const fs::path root = data / "stations";
    fs::path dir = root;
    size_t at = 0;
    while (at <= id.size()) {
        const size_t slash = id.find('/', at);
        const std::string part = id.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        if (part.empty() || part == "." || part == "..") return "Invalid station folder.";
        dir /= part;
        if (slash == std::string::npos) break;
        at = slash + 1;
    }
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return "Station folder not found.";
    const bool is_group = fs::is_regular_file(dir / "group.ini", ec);
    const fs::path ini = dir / (is_group ? "group.ini" : "station.ini");
    if (!fs::is_regular_file(ini, ec)) return "Station settings file not found.";
    auto norm = [](const fs::path& path) {
        std::error_code e;
        const auto canonical = fs::weakly_canonical(path, e);
        return e ? path.lexically_normal() : canonical;
    };
    const fs::path want = norm(dir);
    ExtraStation* owner = nullptr;
    StationMember* member = nullptr;
    for (auto& ex : extra_stations) {
        if (ex.dir.empty()) continue;
        if (norm(fs::path(ex.dir)) == want) { owner = &ex; break; }
        for (auto& m : ex.members) {
            if (!m.dir.empty() && norm(fs::path(m.dir)) == want) { owner = &ex; member = &m; break; }
        }
        if (owner) break;
    }
    auto apply_owner = [&] {
        if (!owner) return;
        if (member) {
            g_engine.set_station_settings(member->engine_index,
                                          member->volume >= 0 ? member->volume : owner->volume,
                                          member->shuffle >= 0 ? member->shuffle : owner->shuffle);
        } else if (!owner->is_group) {
            g_engine.set_station_settings(owner->engine_index, owner->volume, owner->shuffle);
        } else {
            for (const auto& m : owner->members)
                g_engine.set_station_settings(m.engine_index, m.volume >= 0 ? m.volume : owner->volume,
                                              m.shuffle >= 0 ? m.shuffle : owner->shuffle);
        }
    };
    auto parse_int = [](const std::string& text, int& out) {
        if (text.empty()) return false;
        char* end = nullptr;
        const long v = std::strtol(text.c_str(), &end, 10);
        if (end == text.c_str() || *end != '\0') return false;
        out = static_cast<int>(v);
        return true;
    };
    const std::string k = lower(trim(key));
    const std::string v = trim(value);
    if (k == "name") {
        if (v.empty()) return "Enter a station name.";
        if (!write_key(ini, "name", v)) return "Could not write the station settings.";
        if (!is_group && id.find('/') == std::string::npos) write_key(ini, "rename_folder", "1");
        if (owner) {
            if (member) member->name = v;
            else owner->name = v;
            sync_extra_stations();
        }
        return {};
    }
    if (k == "volume") {
        int n = 0;
        if (!parse_int(v, n) || n < -1 || n > 100) return "Invalid volume.";
        if (!write_key(ini, "volume", std::to_string(n))) return "Could not write the station settings.";
        if (owner) {
            if (member) member->volume = n;
            else owner->volume = n;
            apply_owner();
        }
        return {};
    }
    if (k == "shuffle") {
        int n = 0;
        if (!parse_int(v, n) || n < -1 || n > 1) return "Invalid shuffle setting.";
        if (!write_key(ini, "shuffle", std::to_string(n))) return "Could not write the station settings.";
        if (owner) {
            if (member) member->shuffle = n;
            else owner->shuffle = n;
            apply_owner();
        }
        return {};
    }
    if (k == "on_wheel") {
        int n = 0;
        if (!parse_int(v, n) || (n != 0 && n != 1)) return "Invalid setting.";
        if (!write_key(ini, "on_wheel", std::to_string(n))) return "Could not write the station settings.";
        return {};
    }
    if (k == "position") {
        int n = 0;
        if (!parse_int(v, n) || n < 0 || n > 999) return "Invalid position.";
        if (!write_key(ini, "position", std::to_string(n))) return "Could not write the station settings.";
        return {};
    }
    if (k == "world_genre") {
        if (!write_key(ini, "world_genre", v)) return "Could not write the station settings.";
        if (owner && !member) {
            owner->world_genre = v;
            owner->own_world_mode = v.empty() ? -1 : static_cast<int>(station_genre_mode(v));
            sync_extra_stations();
        }
        return {};
    }
    if (k == "world_share") {
        int n = 0;
        if (!parse_int(v, n) || n < -1 || n > 100) return "Invalid chance.";
        if (!write_key(ini, "world_share", std::to_string(n))) return "Could not write the station settings.";
        if (owner && !member) owner->world_share = n;
        return {};
    }
    if (k == "group") {
        std::string target = v;
        if (target == "None" || target == "none") target.clear();
        if (target.empty()) target = "-";
        if (target != "-" && !fs::is_regular_file(root / target / "group.ini", ec))
            return "That group folder doesn't exist.";
        if (!write_key(ini, "move_to_group", target)) return "Could not write the station settings.";
        return {};
    }
    return "Unknown station setting.";
}
