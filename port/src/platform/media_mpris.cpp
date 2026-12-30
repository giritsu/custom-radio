#include "media_mpris.hpp"

#include <dbus/dbus.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <cctype>
#include <fcntl.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fm::platform {
namespace {

using Message = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;
constexpr int kTimeoutMs = 400;

std::string lower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

Message call(DBusConnection* bus, const char* destination, const char* path, const char* interface,
             const char* method, const std::function<void(DBusMessage*)>& append = {})
{
    Message message(dbus_message_new_method_call(destination, path, interface, method), dbus_message_unref);
    if (!message) throw std::runtime_error("D-Bus allocation failed");
    if (append) append(message.get());
    DBusError error;
    dbus_error_init(&error);
    DBusMessage* raw = dbus_connection_send_with_reply_and_block(bus, message.get(), kTimeoutMs, &error);
    if (dbus_error_is_set(&error)) {
        const std::string reason = error.message ? error.message : "D-Bus request failed";
        dbus_error_free(&error);
        throw std::runtime_error(reason);
    }
    if (!raw) throw std::runtime_error("D-Bus request timed out");
    return Message(raw, dbus_message_unref);
}

std::string string_value(DBusMessageIter iter)
{
    const int type = dbus_message_iter_get_arg_type(&iter);
    if (type != DBUS_TYPE_STRING && type != DBUS_TYPE_OBJECT_PATH) return {};
    const char* value = nullptr;
    dbus_message_iter_get_basic(&iter, &value);
    return value ? value : "";
}

bool bool_value(DBusMessageIter iter)
{
    if (dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_BOOLEAN) return false;
    dbus_bool_t value = false;
    dbus_message_iter_get_basic(&iter, &value);
    return value != 0;
}

int64_t integer_value(DBusMessageIter iter)
{
    int64_t value = 0;
    const int type = dbus_message_iter_get_arg_type(&iter);
    if (type == DBUS_TYPE_INT64) dbus_message_iter_get_basic(&iter, &value);
    else if (type == DBUS_TYPE_UINT64) {
        uint64_t u = 0;
        dbus_message_iter_get_basic(&iter, &u);
        value = u <= static_cast<uint64_t>(INT64_MAX) ? static_cast<int64_t>(u) : INT64_MAX;
    } else if (type == DBUS_TYPE_INT32) {
        int32_t i = 0;
        dbus_message_iter_get_basic(&iter, &i);
        value = i;
    } else if (type == DBUS_TYPE_UINT32) {
        uint32_t u = 0;
        dbus_message_iter_get_basic(&iter, &u);
        value = u;
    }
    return value;
}

double double_value(DBusMessageIter iter)
{
    double value = 1.0;
    if (dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_DOUBLE) dbus_message_iter_get_basic(&iter, &value);
    return value;
}

template<class F> void dictionary(DBusMessageIter iter, F visit)
{
    if (dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY) return;
    DBusMessageIter entries;
    dbus_message_iter_recurse(&iter, &entries);
    while (dbus_message_iter_get_arg_type(&entries) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter pair;
        dbus_message_iter_recurse(&entries, &pair);
        const std::string key = string_value(pair);
        if (dbus_message_iter_next(&pair) && dbus_message_iter_get_arg_type(&pair) == DBUS_TYPE_VARIANT) {
            DBusMessageIter value;
            dbus_message_iter_recurse(&pair, &value);
            visit(key, value);
        }
        dbus_message_iter_next(&entries);
    }
}

bool contains_any(const std::string& value, std::initializer_list<std::string_view> needles)
{
    return std::any_of(needles.begin(), needles.end(), [&](std::string_view needle) { return value.find(needle) != std::string::npos; });
}

std::vector<std::string> executable_candidates(int target)
{
    if (target == 1) return {"spotify", "spotifast"};
    if (target == 2) return {"cider", "cider-2", "apple-music", "itunes"};
    if (target == 3) return {"tidal-hifi", "tidal", "TIDAL"};
    return {};
}

std::string find_executable(const std::string& name)
{
    if (name.find('/') != std::string::npos) return access(name.c_str(), X_OK) == 0 ? name : std::string();
    const char* path_env = getenv("PATH");
    std::string paths = path_env ? path_env : "/usr/local/bin:/usr/bin:/bin";
    size_t start = 0;
    while (start <= paths.size()) {
        size_t end = paths.find(':', start);
        if (end == std::string::npos) end = paths.size();
        const std::filesystem::path dir = paths.substr(start, end - start).empty() ? "." : paths.substr(start, end - start);
        const std::filesystem::path candidate = dir / name;
        if (access(candidate.c_str(), X_OK) == 0) return candidate.string();
        if (end == paths.size()) break;
        start = end + 1;
    }
    return {};
}

bool spawn_detached(const std::vector<std::string>& args, std::string& error)
{
    if (args.empty()) return false;
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const std::string& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    int exec_error[2];
    if (pipe2(exec_error, O_CLOEXEC) != 0) {
        error = std::strerror(errno);
        return false;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        close(exec_error[0]);
        close(exec_error[1]);
        error = std::strerror(errno);
        return false;
    }
    if (pid == 0) {
        close(exec_error[0]);
        setsid();
        const pid_t child = fork(); // final player is reparented, so its later exit needs no reaper here
        if (child == 0) {
            const int nullfd = open("/dev/null", O_RDWR);
            if (nullfd >= 0) {
                dup2(nullfd, STDIN_FILENO);
                dup2(nullfd, STDOUT_FILENO);
                dup2(nullfd, STDERR_FILENO);
                if (nullfd > STDERR_FILENO) close(nullfd);
            }
            execv(argv[0], argv.data());
            const int saved = errno;
            (void)!write(exec_error[1], &saved, sizeof saved);
            _exit(127);
        }
        if (child < 0) {
            const int saved = errno;
            (void)!write(exec_error[1], &saved, sizeof saved);
        }
        _exit(child < 0 ? 127 : 0);
    }
    close(exec_error[1]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    int saved = 0;
    const ssize_t got = read(exec_error[0], &saved, sizeof saved);
    close(exec_error[0]);
    if (got > 0) {
        error = std::strerror(saved);
        return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        error = "player launcher exited before startup";
        return false;
    }
    return true;
}

std::array<std::atomic<uint32_t>, 5> selected_pids{};

} // namespace

MediaMpris::MediaMpris()
{
    if (!dbus_threads_init_default()) throw std::runtime_error("D-Bus threading unavailable");
    DBusError error;
    dbus_error_init(&error);
    bus_ = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
    if (!bus_) {
        const std::string reason = error.message ? error.message : "No D-Bus session";
        dbus_error_free(&error);
        throw std::runtime_error(reason);
    }
    dbus_connection_set_exit_on_disconnect(bus_, false);
}

MediaMpris::~MediaMpris()
{
    if (bus_) {
        dbus_connection_close(bus_);
        dbus_connection_unref(bus_);
    }
}

std::vector<std::string> MediaMpris::players()
{
    auto reply = call(bus_, DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "ListNames");
    DBusMessageIter root, entries;
    std::vector<std::string> names;
    if (!dbus_message_iter_init(reply.get(), &root) || dbus_message_iter_get_arg_type(&root) != DBUS_TYPE_ARRAY) return names;
    dbus_message_iter_recurse(&root, &entries);
    constexpr std::string_view prefix = "org.mpris.MediaPlayer2.";
    while (dbus_message_iter_get_arg_type(&entries) == DBUS_TYPE_STRING) {
        std::string name = string_value(entries);
        if (name.starts_with(prefix)) names.push_back(std::move(name));
        dbus_message_iter_next(&entries);
    }
    std::sort(names.begin(), names.end());
    return names;
}

MediaTrack MediaMpris::read(const std::string& player)
{
    auto reply = call(bus_, player.c_str(), "/org/mpris/MediaPlayer2", DBUS_INTERFACE_PROPERTIES, "GetAll",
                      [](DBusMessage* message) {
                          const char* interface = "org.mpris.MediaPlayer2.Player";
                          if (!dbus_message_append_args(message, DBUS_TYPE_STRING, &interface, DBUS_TYPE_INVALID))
                              throw std::runtime_error("D-Bus argument allocation failed");
                      });
    MediaTrack track;
    DBusMessageIter root;
    if (!dbus_message_iter_init(reply.get(), &root)) return track;
    dictionary(root, [&](const std::string& key, DBusMessageIter value) {
        if (key == "PlaybackStatus") track.status = string_value(value);
        else if (key == "Position") track.position_us = integer_value(value);
        else if (key == "CanControl") track.control = bool_value(value);
        else if (key == "CanGoNext") track.next = bool_value(value);
        else if (key == "CanGoPrevious") track.previous = bool_value(value);
        else if (key == "CanPlay") track.play = bool_value(value);
        else if (key == "CanPause") track.pause = bool_value(value);
        else if (key == "CanSeek") track.seek = bool_value(value);
        else if (key == "Shuffle") { track.has_shuffle = true; track.shuffle = bool_value(value); }
        else if (key == "Volume") { track.has_volume = true; track.volume = double_value(value); }
        else if (key == "Metadata") {
            dictionary(value, [&](const std::string& tag, DBusMessageIter data) {
                if (tag == "mpris:trackid") track.id = string_value(data);
                else if (tag == "mpris:artUrl") track.artwork = string_value(data);
                else if (tag == "mpris:length") track.length_us = integer_value(data);
                else if (tag == "xesam:title") track.title = string_value(data);
                else if (tag == "xesam:album") track.album = string_value(data);
                else if (tag == "xesam:url") track.url = string_value(data);
                else if (tag == "xesam:artist") {
                    if (dbus_message_iter_get_arg_type(&data) == DBUS_TYPE_ARRAY) {
                        DBusMessageIter artist;
                        dbus_message_iter_recurse(&data, &artist);
                        while (dbus_message_iter_get_arg_type(&artist) == DBUS_TYPE_STRING) {
                            if (!track.artist.empty()) track.artist += ", ";
                            track.artist += string_value(artist);
                            dbus_message_iter_next(&artist);
                        }
                    } else track.artist = string_value(data);
                }
            });
        }
    });
    return track;
}

bool MediaMpris::command(const std::string& player, const std::string& method)
{
    const MediaTrack track = read(player);
    if (!track.control || (method == "Next" && !track.next) || (method == "Previous" && !track.previous) ||
        (method == "Play" && !track.play) || (method == "Pause" && !track.pause)) return false;
    call(bus_, player.c_str(), "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player", method.c_str());
    return true;
}

bool MediaMpris::seek_to(const std::string& player, const MediaTrack& track, int64_t position_us)
{
    if (!track.control || !track.seek) return false;
    const int64_t clamped = std::max<int64_t>(0, position_us);
    // Validate mpris:trackid before passing it as DBUS_TYPE_OBJECT_PATH; non-path IDs
    // (such as "spotify:track:...") would otherwise trip libdbus validation.
    if (!track.id.empty() && dbus_validate_path(track.id.c_str(), nullptr)) {
        call(bus_, player.c_str(), "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player", "SetPosition",
             [&](DBusMessage* message) {
                 const char* id = track.id.c_str();
                 if (!dbus_message_append_args(message, DBUS_TYPE_OBJECT_PATH, &id, DBUS_TYPE_INT64, &clamped,
                                               DBUS_TYPE_INVALID)) throw std::runtime_error("D-Bus argument allocation failed");
             });
        return true;
    }
    const int64_t offset = clamped - track.position_us;
    call(bus_, player.c_str(), "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player", "Seek",
         [&](DBusMessage* message) {
             if (!dbus_message_append_args(message, DBUS_TYPE_INT64, &offset, DBUS_TYPE_INVALID))
                 throw std::runtime_error("D-Bus argument allocation failed");
         });
    return true;
}

bool MediaMpris::set_shuffle(const std::string& player, bool on)
{
    if (!read(player).has_shuffle) return false;
    call(bus_, player.c_str(), "/org/mpris/MediaPlayer2", DBUS_INTERFACE_PROPERTIES, "Set",
         [&](DBusMessage* message) {
             const char* interface = "org.mpris.MediaPlayer2.Player";
             const char* property = "Shuffle";
             dbus_bool_t value = on;
             DBusMessageIter root, variant;
             if (!dbus_message_append_args(message, DBUS_TYPE_STRING, &interface, DBUS_TYPE_STRING, &property,
                                           DBUS_TYPE_INVALID) ||
                 (dbus_message_iter_init_append(message, &root), false) ||
                 !dbus_message_iter_open_container(&root, DBUS_TYPE_VARIANT, "b", &variant) ||
                 !dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &value) ||
                 !dbus_message_iter_close_container(&root, &variant))
                 throw std::runtime_error("D-Bus shuffle argument allocation failed");
         });
    return true;
}

bool MediaMpris::set_volume(const std::string& player, double volume)
{
    if (!read(player).has_volume) return false;
    volume = std::clamp(volume, 0.0, 1.0);
    call(bus_, player.c_str(), "/org/mpris/MediaPlayer2", DBUS_INTERFACE_PROPERTIES, "Set",
         [&](DBusMessage* message) {
             const char* interface = "org.mpris.MediaPlayer2.Player";
             const char* property = "Volume";
             DBusMessageIter root, variant;
             if (!dbus_message_append_args(message, DBUS_TYPE_STRING, &interface, DBUS_TYPE_STRING, &property,
                                           DBUS_TYPE_INVALID) ||
                 (dbus_message_iter_init_append(message, &root), false) ||
                 !dbus_message_iter_open_container(&root, DBUS_TYPE_VARIANT, "d", &variant) ||
                 !dbus_message_iter_append_basic(&variant, DBUS_TYPE_DOUBLE, &volume) ||
                 !dbus_message_iter_close_container(&root, &variant))
                 throw std::runtime_error("D-Bus volume argument allocation failed");
         });
    return true;
}

uint32_t MediaMpris::pid(const std::string& player)
{
    auto owned = call(bus_, DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "GetNameOwner",
                      [&](DBusMessage* message) {
                          const char* name = player.c_str();
                          dbus_message_append_args(message, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
                      });
    DBusMessageIter root;
    if (!dbus_message_iter_init(owned.get(), &root)) return 0;
    const std::string owner = string_value(root);
    if (owner.empty()) return 0;
    auto reply = call(bus_, DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "GetConnectionUnixProcessID",
                      [&](DBusMessage* message) {
                          const char* name = owner.c_str();
                          dbus_message_append_args(message, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
                      });
    uint32_t pid = 0;
    if (dbus_message_iter_init(reply.get(), &root) && dbus_message_iter_get_arg_type(&root) == DBUS_TYPE_UINT32)
        dbus_message_iter_get_basic(&root, &pid);
    return pid;
}

int media_player_kind(int target, const std::string& bus_name, const MediaTrack& track)
{
    if (target < 1 || target > 4) return 0;
    const std::string name = lower(bus_name);
    const bool spotify = contains_any(name, {"spotify", "spotifast"});
    const bool apple = contains_any(name, {"applemusic", "apple-music", "itunes", "cider"});
    const bool tidal = name.find("tidal") != std::string::npos;
    if ((target == 1 && spotify) || (target == 2 && apple) || (target == 3 && tidal)) return 1;
    // Never identify one native player as another source merely because it exposes a browser-like name.
    if (spotify || apple || tidal) return 0;
    // Media app (#113): any other player, app or browser tab (the three above have sources of their own).
    if (target == 4) return 1;
    if (!contains_any(name, {"chromium", "chrome", "firefox", "brave", "opera", "vivaldi", "msedge", "electron"})) return 0;
    const std::string evidence = lower(track.url + "\n" + track.artwork + "\n" + track.id);
    if (target == 1 && contains_any(evidence, {"open.spotify.com", "spotify.com/", "spotify:track", "scdn.co"})) return 2;
    if (target == 2 && contains_any(evidence, {"music.apple.com", "apple.com/apple-music", "mzstatic.com"})) return 2;
    if (target == 3 && contains_any(evidence, {"listen.tidal.com", "tidal.com/browse", "tidal.com/track", "tidal.com"})) return 2;
    return 0;
}

bool media_launch_app(int target, std::string& error)
{
    error.clear();
    for (const std::string& name : executable_candidates(target)) {
        const std::string exe = find_executable(name);
        if (!exe.empty()) return spawn_detached({exe}, error);
    }
    const std::string flatpak = find_executable("flatpak");
    if (!flatpak.empty()) {
        const char* id = target == 1 ? "com.spotify.Client" : target == 2 ? "sh.cider.Cider" : target == 3 ? "com.mastermindzh.tidal-hifi" : "";
        if (*id && spawn_detached({flatpak, "run", id}, error)) return true;
    }
    if (error.empty()) error = "no installed desktop launcher was found";
    return false;
}

bool media_app_installed(int target)
{
    for (const std::string& name : executable_candidates(target)) if (!find_executable(name).empty()) return true;
    // An installed web player is also a valid source when its MPRIS metadata identifies the site.
    for (const char* browser : {"firefox", "chromium", "google-chrome", "brave", "vivaldi", "opera"})
        if (!find_executable(browser).empty()) return true;
    // Do not invoke a slow package manager on a UI thread. These are the standard per-user/export locations.
    const char* app = target == 1 ? "com.spotify.Client" : target == 2 ? "sh.cider.Cider" : target == 3 ? "com.mastermindzh.tidal-hifi" : "";
    if (!*app) return false;
    const std::string suffix = std::string("/exports/share/applications/") + app + ".desktop";
    if (const char* home = getenv("HOME")) {
        const std::string base = home;
        if (access((base + "/.local/share/flatpak" + suffix).c_str(), F_OK) == 0) return true;
        // A Flatpak app's data directory exists on the host even when the title runs inside a
        // Distrobox/container that does not mount /var/lib/flatpak or export Flatpak launchers.
        if (access((base + "/.var/app/" + app).c_str(), F_OK) == 0) return true;
        if (access((base + "/.local/share/flatpak/app/" + app).c_str(), F_OK) == 0) return true;
    }
    const std::string flatpak = find_executable("flatpak");
    if (flatpak.empty()) return false;
    return access(("/var/lib/flatpak" + suffix).c_str(), F_OK) == 0;
}

std::string media_target_name(int target)
{
    return target == 1 ? "Spotify" : target == 2 ? "Apple Music" : target == 3 ? "TIDAL"
         : target == 4 ? "Media app" : "media player";
}
void media_publish_selected_pid(int target, uint32_t pid)
{
    if (target >= 0 && target < 5) selected_pids[static_cast<size_t>(target)].store(pid, std::memory_order_release);
}
uint32_t media_selected_pid(int target)
{
    return target >= 0 && target < 5 ? selected_pids[static_cast<size_t>(target)].load(std::memory_order_acquire) : 0;
}

} // namespace fm::platform
