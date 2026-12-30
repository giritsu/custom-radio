#include "media_pipewire.hpp"

#include <pipewire/pipewire.h>
#include <pipewire/extensions/metadata.h>
#include <spa/param/audio/format-utils.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace fm::platform {
namespace {

constexpr uint32_t kRate = 48000;
constexpr size_t kRingFrames = 1u << 16;

uint32_t integer(const std::string& text)
{
    uint32_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size() ? value : 0;
}

bool descendant(uint32_t child, uint32_t parent)
{
    if (!child || !parent) return false;
    for (unsigned depth = 0; child > 1 && depth < 32; ++depth) {
        if (child == parent) return true;
        std::ifstream status("/proc/" + std::to_string(child) + "/status");
        std::string line;
        uint32_t next = 0;
        while (std::getline(status, line)) {
            if (!line.starts_with("PPid:")) continue;
            const size_t digit = line.find_first_of("0123456789");
            if (digit != std::string::npos) next = integer(line.substr(digit));
            break;
        }
        if (!next || next == child) return false;
        child = next;
    }
    return false;
}

std::string flatpak_scope(uint32_t pid)
{
    if (!pid || pid <= 1) return {};
    std::ifstream cgroup("/proc/" + std::to_string(pid) + "/cgroup");
    std::string line;
    while (std::getline(cgroup, line)) {
        const size_t at = line.find("app-flatpak-");
        if (at == std::string::npos) continue;
        const size_t slash = line.rfind('/', at);
        return line.substr(slash == std::string::npos ? 0 : slash + 1);
    }
    return {};
}

bool same_flatpak_app(uint32_t child, uint32_t selected)
{
    const auto child_scope = flatpak_scope(child);
    return !child_scope.empty() && child_scope == flatpak_scope(selected);
}

struct LoopLock {
    explicit LoopLock(pw_thread_loop* value) : loop(value) { pw_thread_loop_lock(loop); }
    ~LoopLock() { pw_thread_loop_unlock(loop); }
    pw_thread_loop* loop;
};

// Wait-free single-producer (PipeWire data thread), single-consumer (capture service thread).
// Producer only writes `write`; consumer only writes `read` (both pop and clear run on consumer).
struct FloatRing {
    std::array<float, kRingFrames * 2> samples{};
    std::atomic<uint64_t> write{0}, read{0};

    void push(const float* input, size_t frames) noexcept
    {
        const uint64_t end = write.load(std::memory_order_relaxed);
        const uint64_t begin = read.load(std::memory_order_acquire);
        const uint64_t used = end >= begin ? (end - begin) : kRingFrames;
        const size_t free_frames = used < kRingFrames ? static_cast<size_t>(kRingFrames - used) : 0;
        const size_t take = std::min(frames, free_frames);
        size_t done = 0;
        while (done < take) {
            const size_t at = static_cast<size_t>((end + done) % kRingFrames);
            const size_t count = std::min(take - done, kRingFrames - at);
            std::copy_n(input + done * 2, count * 2, samples.data() + at * 2);
            done += count;
        }
        write.store(end + take, std::memory_order_release);
    }

    size_t pop(float* output, size_t frames) noexcept
    {
        const uint64_t begin = read.load(std::memory_order_relaxed);
        const uint64_t end = write.load(std::memory_order_acquire);
        const size_t avail = end > begin ? static_cast<size_t>(std::min<uint64_t>(end - begin, kRingFrames)) : 0;
        const size_t count = std::min(frames, avail);
        size_t done = 0;
        while (done < count) {
            const size_t at = static_cast<size_t>((begin + done) % kRingFrames);
            const size_t part = std::min(count - done, kRingFrames - at);
            std::copy_n(samples.data() + at * 2, part * 2, output + done * 2);
            done += part;
        }
        read.store(begin + count, std::memory_order_release);
        return count;
    }

    void clear() noexcept
    {
        const uint64_t end = write.load(std::memory_order_acquire);
        read.store(end, std::memory_order_release);
    }
};

} // namespace

struct MediaPipeWire::Impl {
    pw_thread_loop* loop = nullptr;
    pw_context* context = nullptr;
    pw_core* core = nullptr;
    pw_registry* registry = nullptr;
    pw_metadata* metadata = nullptr;
    pw_stream* capture = nullptr;
    spa_hook core_listener{}, registry_listener{}, metadata_listener{}, capture_listener{};
    uint32_t metadata_id = PW_ID_ANY;
    int sync_sequence = 0;
    bool synchronized = false, started = false, failed = false, stream_error = false;
    bool active = false;
    std::string failure;
    FloatRing ring;

    struct Client {
        pw_client* proxy = nullptr;
        spa_hook listener{};
        uint32_t pid = 0;
        ~Client() { if (proxy) { spa_hook_remove(&listener); pw_proxy_destroy(reinterpret_cast<pw_proxy*>(proxy)); } }
    };
    struct Route {
        std::string serial, target;
        std::optional<std::pair<std::string, std::string>> original;
        bool confirmed = false, abandoned = false;
    };
    std::map<uint32_t, std::map<std::string, std::string>> nodes;
    std::map<uint32_t, std::unique_ptr<Client>> clients;
    std::map<uint32_t, std::optional<std::pair<std::string, std::string>>> targets;
    std::map<uint32_t, Route> routes;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> links;

    ~Impl()
    {
        if (started) {
            {
                LoopLock lock(loop);
                restore_routes();
                roundtrip();
            }
            pw_thread_loop_stop(loop);
        }
        if (capture) pw_stream_destroy(capture);
        clients.clear();
        if (metadata) { spa_hook_remove(&metadata_listener); pw_proxy_destroy(reinterpret_cast<pw_proxy*>(metadata)); }
        if (registry) { spa_hook_remove(&registry_listener); pw_proxy_destroy(reinterpret_cast<pw_proxy*>(registry)); }
        if (core) { spa_hook_remove(&core_listener); pw_core_disconnect(core); }
        if (context) pw_context_destroy(context);
        if (loop) pw_thread_loop_destroy(loop);
    }

    static void core_done(void* data, uint32_t id, int sequence)
    {
        auto& self = *static_cast<Impl*>(data);
        if (id == PW_ID_CORE && sequence == self.sync_sequence) {
            self.synchronized = true;
            pw_thread_loop_signal(self.loop, false);
        }
    }
    static void core_error(void* data, uint32_t, int, int, const char*)
    {
        auto& self = *static_cast<Impl*>(data);
        self.failed = true;
        self.failure = "PipeWire connection failed";
        pw_thread_loop_signal(self.loop, false);
    }

    static void client_info(void* data, const pw_client_info* info)
    {
        if (!info || !info->props) return;
        const char* pid = spa_dict_lookup(info->props, PW_KEY_SEC_PID);
        static_cast<Client*>(data)->pid = pid ? integer(pid) : 0;
    }

    static void global(void* data, uint32_t id, uint32_t, const char* type, uint32_t version, const spa_dict* props)
    {
        auto& self = *static_cast<Impl*>(data);
        try {
            if (!std::strcmp(type, PW_TYPE_INTERFACE_Node)) {
                auto& node = self.nodes[id];
                if (props) {
                    const spa_dict_item* item;
                    spa_dict_for_each(item, props) node[item->key] = item->value;
                }
            } else if (!std::strcmp(type, PW_TYPE_INTERFACE_Client)) {
                auto client = std::make_unique<Client>();
                client->proxy = static_cast<pw_client*>(pw_registry_bind(self.registry, id, type,
                    std::min(version, static_cast<uint32_t>(PW_VERSION_CLIENT)), 0));
                if (!client->proxy) return;
                static const auto events = [] { pw_client_events value{}; value.version = PW_VERSION_CLIENT_EVENTS; value.info = client_info; return value; }();
                pw_client_add_listener(client->proxy, &client->listener, &events, client.get());
                self.clients.emplace(id, std::move(client));
            } else if (!std::strcmp(type, PW_TYPE_INTERFACE_Metadata) && props && !self.metadata) {
                const char* name = spa_dict_lookup(props, PW_KEY_METADATA_NAME);
                if (!name || std::strcmp(name, "default")) return;
                self.metadata = static_cast<pw_metadata*>(pw_registry_bind(self.registry, id, type,
                    std::min(version, static_cast<uint32_t>(PW_VERSION_METADATA)), 0));
                if (!self.metadata) return;
                self.metadata_id = id;
                static const pw_metadata_events events{PW_VERSION_METADATA_EVENTS, metadata_property};
                pw_metadata_add_listener(self.metadata, &self.metadata_listener, &events, &self);
            } else if (!std::strcmp(type, PW_TYPE_INTERFACE_Link) && props) {
                const char* input = spa_dict_lookup(props, PW_KEY_LINK_INPUT_NODE);
                const char* output = spa_dict_lookup(props, PW_KEY_LINK_OUTPUT_NODE);
                if (input && output) self.links[id] = {integer(output), integer(input)};
            }
        } catch (...) { self.failed = true; self.failure = "PipeWire registry allocation failed"; }
    }

    static void removed(void* data, uint32_t id)
    {
        auto& self = *static_cast<Impl*>(data);
        self.nodes.erase(id);
        self.clients.erase(id);
        self.targets.erase(id);
        self.routes.erase(id);
        self.links.erase(id);
        if (id == self.metadata_id) { self.failed = true; self.failure = "WirePlumber metadata disappeared"; }
        pw_thread_loop_signal(self.loop, false);
    }

    static int metadata_property(void* data, uint32_t id, const char* key, const char* type, const char* value)
    {
        auto& self = *static_cast<Impl*>(data);
        if (!key || !std::strcmp(key, "target.object")) {
            self.targets[id] = value ? std::optional<std::pair<std::string, std::string>>{{type ? type : "", value}} : std::nullopt;
            if (auto it = self.routes.find(id); it != self.routes.end()) {
                auto& route = it->second;
                if (value && route.target == value) route.confirmed = true;
                else if (route.confirmed) route.abandoned = true;
            }
        } else if (!std::strcmp(key, "target.node")) {
            if (auto it = self.routes.find(id); it != self.routes.end() && !it->second.abandoned) {
                it->second.abandoned = true;
                // Remove only our target.object override; never overwrite an explicit user route.
                const auto current = self.targets.find(id);
                if (current != self.targets.end() && current->second && current->second->second == it->second.target)
                    pw_metadata_set_property(self.metadata, id, "target.object", nullptr, nullptr);
            }
        }
        return 0;
    }

    static void stream_state(void* data, pw_stream_state, pw_stream_state state, const char*)
    {
        if (state == PW_STREAM_STATE_ERROR) static_cast<Impl*>(data)->stream_error = true;
    }

    static void process(void* data) noexcept
    {
        auto& self = *static_cast<Impl*>(data);
        pw_buffer* buffer = pw_stream_dequeue_buffer(self.capture);
        if (!buffer) return;
        if (buffer->buffer->n_datas && buffer->buffer->datas[0].data && buffer->buffer->datas[0].chunk) {
            auto& data = buffer->buffer->datas[0];
            const uint32_t offset = std::min(data.chunk->offset, data.maxsize);
            const uint32_t bytes = std::min(data.chunk->size, data.maxsize - offset);
            const auto* samples = reinterpret_cast<const float*>(static_cast<const char*>(data.data) + offset);
            self.ring.push(samples, bytes / (2 * sizeof(float)));
        }
        pw_stream_queue_buffer(self.capture, buffer);
    }

    void roundtrip()
    {
        if (!core || failed) return;
        synchronized = false;
        sync_sequence = pw_core_sync(core, PW_ID_CORE, 0);
        timespec deadline{};
        pw_thread_loop_get_time(loop, &deadline, 1000000000);
        while (!synchronized && !failed)
            if (pw_thread_loop_timed_wait_full(loop, &deadline) < 0) break;
    }

    void restore_routes()
    {
        for (auto& [id, route] : routes) {
            const auto node = nodes.find(id);
            if (route.abandoned || node == nodes.end() || node->second["object.serial"] != route.serial) continue;
            const auto current = targets.find(id);
            if (current == targets.end() || !current->second || current->second->second != route.target) continue;
            pw_metadata_set_property(metadata, id, "target.object",
                route.original ? route.original->first.c_str() : nullptr,
                route.original ? route.original->second.c_str() : nullptr);
        }
        active = false;
        routes.clear();
        ring.clear();
    }

    bool selected(uint32_t id, uint32_t wanted_pid) const
    {
        const auto found = nodes.find(id);
        if (found == nodes.end()) return false;
        const auto& props = found->second;
        const auto media_class = props.find("media.class");
        if (media_class == props.end() || media_class->second != "Stream/Output/Audio") return false;
        uint32_t process = 0;
        if (const auto client_id = props.find("client.id"); client_id != props.end()) {
            const auto client = clients.find(integer(client_id->second));
            if (client != clients.end()) process = client->second->pid;
        }
        auto matches = [&](uint32_t process) {
            return process && (descendant(process, wanted_pid) || same_flatpak_app(process, wanted_pid));
        };
        if (matches(process)) return true;
        // Flatpak app streams can expose a namespace-local application.process.id; prefer
        // PipeWire's host sec.pid above, but try the node value too when present.
        if (const auto value = props.find("application.process.id"); value != props.end()) {
            const uint32_t node_pid = integer(value->second);
            if (node_pid != process && matches(node_pid)) return true;
        }
        return false;
    }

    void start()
    {
        static std::once_flag initialized;
        std::call_once(initialized, [] { pw_init(nullptr, nullptr); });
        loop = pw_thread_loop_new("custom-radio-media", nullptr);
        if (!loop) throw std::runtime_error("Cannot create PipeWire loop");
        context = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);
        if (!context) throw std::runtime_error("Cannot create PipeWire context");
        core = pw_context_connect(context, nullptr, 0);
        if (!core) throw std::runtime_error("Cannot connect to PipeWire");
        static const auto core_events = [] { pw_core_events value{}; value.version = PW_VERSION_CORE_EVENTS; value.done = core_done; value.error = core_error; return value; }();
        pw_core_add_listener(core, &core_listener, &core_events, this);
        registry = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
        if (!registry) throw std::runtime_error("Cannot get PipeWire registry");
        static const pw_registry_events registry_events{PW_VERSION_REGISTRY_EVENTS, global, removed};
        pw_registry_add_listener(registry, &registry_listener, &registry_events, this);

        static std::atomic<unsigned> instance{0};
        const std::string sink_name = "custom-radio.capture." + std::to_string(getpid()) + "." + std::to_string(instance++);
        pw_properties* props = pw_properties_new(
            PW_KEY_APP_NAME, "Custom Radio", PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
            PW_KEY_MEDIA_ROLE, "Music", PW_KEY_NODE_NAME, sink_name.c_str(),
            PW_KEY_NODE_DESCRIPTION, "Custom Radio (private media capture)", PW_KEY_MEDIA_CLASS, "Audio/Sink",
            PW_KEY_NODE_AUTOCONNECT, "false", PW_KEY_NODE_VIRTUAL, "true", PW_KEY_NODE_LATENCY, "512/48000",
            "priority.session", "0", "node.want-driver", "true", "object.linger", "false", nullptr);
        if (!props) throw std::runtime_error("PipeWire properties allocation failed");
        capture = pw_stream_new(core, "Custom Radio Media Capture", props);
        if (!capture) throw std::runtime_error("PipeWire stream allocation failed");
        static const auto events = [] { pw_stream_events value{}; value.version = PW_VERSION_STREAM_EVENTS; value.state_changed = stream_state; value.process = process; return value; }();
        pw_stream_add_listener(capture, &capture_listener, &events, this);
        uint8_t storage[1024];
        spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage, sizeof storage);
        spa_audio_info_raw format{};
        format.format = SPA_AUDIO_FORMAT_F32;
        format.rate = kRate;
        format.channels = 2;
        format.position[0] = SPA_AUDIO_CHANNEL_FL;
        format.position[1] = SPA_AUDIO_CHANNEL_FR;
        const spa_pod* params[] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &format)};
        if (pw_stream_connect(capture, PW_DIRECTION_INPUT, PW_ID_ANY, PW_STREAM_FLAG_MAP_BUFFERS, params, 1) < 0)
            throw std::runtime_error("PipeWire capture connection failed");
        if (pw_thread_loop_start(loop) < 0) throw std::runtime_error("Cannot start PipeWire loop");
        started = true;
        LoopLock lock(loop);
        roundtrip();
        roundtrip();
        if (failed || !synchronized) throw std::runtime_error(failure.empty() ? "PipeWire startup timed out" : failure);
    }

    MediaCaptureStatus service(uint32_t wanted_pid, bool capture_active)
    {
        LoopLock lock(loop);
        MediaCaptureStatus status;
        if (failed || stream_error) {
            status.failed = true;
            status.message = failure.empty() ? "PipeWire capture stream disconnected" : failure;
            return status;
        }
        if (!capture_active || !wanted_pid) {
            if (active || !routes.empty()) restore_routes();
            status.message = "Waiting for selected desktop player";
            return status;
        }
        if (!active) { active = true; ring.clear(); }
        if (!metadata) { status.message = "Waiting for WirePlumber default metadata"; return status; }
        const uint32_t sink_id = pw_stream_get_node_id(capture);
        const auto sink = nodes.find(sink_id);
        if (sink == nodes.end()) { status.message = "Waiting for private capture sink"; return status; }
        const auto serial = sink->second.find("object.serial");
        if (serial == sink->second.end() || serial->second.empty()) { status.message = "Waiting for capture sink serial"; return status; }
        const std::string sink_serial = serial->second;
        bool exclusive = true, manual = false;
        for (const auto& [id, props] : nodes) {
            if (!selected(id, wanted_pid)) continue;
            auto route_it = routes.find(id);
            if (route_it == routes.end()) {
                const auto dont_move = props.find("node.dont-move"), dont_fallback = props.find("node.dont-fallback");
                if ((dont_move != props.end() && dont_move->second == "true") ||
                    (dont_fallback != props.end() && dont_fallback->second == "true")) {
                    exclusive = false;
                    continue;
                }
                Route route;
                route.serial = props.contains("object.serial") ? props.at("object.serial") : std::to_string(id);
                route.target = sink_serial;
                if (const auto old = targets.find(id); old != targets.end()) route.original = old->second;
                route_it = routes.emplace(id, std::move(route)).first;
                if (pw_metadata_set_property(metadata, id, "target.object", "Spa:Id", sink_serial.c_str()) < 0) {
                    status.failed = true;
                    status.message = "WirePlumber denied per-app routing";
                    return status;
                }
            }
            auto& route = route_it->second;
            if (route.abandoned) { manual = true; exclusive = false; continue; }
            bool linked = false, other = false;
            for (const auto& [link_id, endpoints] : links) {
                (void)link_id;
                if (endpoints.first == id) {
                    linked |= endpoints.second == sink_id;
                    other |= endpoints.second != sink_id;
                }
            }
            const bool ready = route.confirmed && linked && !other;
            exclusive &= ready;
            ++status.routed;
        }
        status.ready = active && status.routed > 0 && exclusive && !manual;
        if (manual) status.message = "Manual audio route detected; capture suspended until source restart";
        else if (status.routed) status.message = status.ready ? "Desktop audio routed to Custom Radio" : "Waiting for exclusive app routing";
        else status.message = "Waiting for the selected app's audio stream";
        if (!status.ready) ring.clear();
        return status;
    }
};

MediaPipeWire::MediaPipeWire() : impl_(std::make_unique<Impl>()) {}
MediaPipeWire::~MediaPipeWire() = default;
void MediaPipeWire::start() { impl_->start(); }
MediaCaptureStatus MediaPipeWire::service(uint32_t player_pid, bool active) { return impl_->service(player_pid, active); }
size_t MediaPipeWire::read(float* stereo, size_t frames) { return impl_->ring.pop(stereo, frames); }
void MediaPipeWire::discard() { impl_->ring.clear(); }

} // namespace fm::platform
