#include "controller.h"
#include "config.hpp"
#include "game_audio.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <optional>

namespace {

constexpr std::uint64_t kBad = UINT64_MAX;
constexpr std::uint64_t kRadioPtrRva = 0x0AB5CDF8ull;
constexpr std::uint32_t kCustomHash = 0xF60CF1EAu; // joaat("VIP_RADIO_CUSTOM")
constexpr std::uint32_t kLongShowStation = 0x914C61B6u; // radio_the_vault

constexpr std::uint32_t O_TAB = 0x8;
constexpr std::uint32_t O_TAB_CNT = 0x10;
constexpr std::uint32_t O_LIST = 0x40;
constexpr std::uint32_t O_COUNT = 0x840;
constexpr std::uint32_t O_WHEEL = 0x964;
constexpr std::uint32_t O_CHANGE = 0x978;
constexpr std::uint32_t O_CUR = 0xF60;
constexpr std::uint32_t ST_SIZE = 0x668;
constexpr std::uint32_t ST_ASSET = 0x360;
constexpr std::uint32_t ST_GENRE = 0x380;
constexpr std::uint32_t AS_OFF = 0x700;
constexpr std::uint32_t AS_MAX = 0x400;
constexpr std::uint32_t kWheelWindow = 112;

// Verified title call sites from the reference receiver and radio lock.
constexpr std::uint64_t RADIO_LOCK = 0x4B40;
constexpr std::uint64_t RADIO_UNLOCK = 0x4D9DAB0;
constexpr std::uint64_t RADIO_LOCK_OBJECT = 0xAAD44E0;
constexpr std::uint64_t UNLOCKED_STATIONS = 0x4C08390;
constexpr std::uint64_t TITLE_ALLOCATE = 0x4F97130;
constexpr std::uint64_t ENTITY_FROM_HANDLE = 0x350170;
constexpr std::uint64_t RECEIVER_FROM_ENTITY = 0x1BE5130;
constexpr std::uint64_t RECEIVER_SOUND_ACTIVE = 0x51235F0;
constexpr std::uint64_t RADIO_WHEEL_OPEN = 0x12AC20;

struct Vec3 { float x{}, y{}, z{}; };
struct Entity { std::uint64_t lo{}, hi{}; };

bool validEntity(Entity e) { return (e.lo | e.hi) != 0; }
bool sameEntity(Entity a, Entity b) { return a.lo == b.lo && a.hi == b.hi; }

std::uint64_t monotonicMs()
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool rangeOk(std::uint64_t address, std::size_t size)
{
    return address >= 0x10000 && size <= UINT64_MAX - address;
}

bool rd(const NativeBlock& b, std::uint64_t address, void* out, std::size_t size)
{
    return b.read && rangeOk(address, size) && b.read(b.context, address, out, size);
}

bool wr(const NativeBlock& b, std::uint64_t address, const void* data, std::size_t size)
{
    return b.write && rangeOk(address, size) && b.write(b.context, address, data, size);
}

template <class T>
bool readValue(const NativeBlock& b, std::uint64_t address, T& value)
{
    value = {};
    return rd(b, address, &value, sizeof value);
}

template <class T>
bool writeValue(const NativeBlock& b, std::uint64_t address, const T& value)
{
    return wr(b, address, &value, sizeof value);
}

std::optional<std::uint64_t> ptr(const NativeBlock& b, std::uint64_t address)
{
    std::uint64_t value = 0;
    if (!readValue(b, address, value) || value < 0x10000) return std::nullopt;
    return value;
}

std::optional<std::uint64_t> rawCall(const NativeBlock& b, std::uint64_t address,
                                     const std::uint64_t* args, std::size_t count)
{
    if (!b.call || !rangeOk(address, 1)) return std::nullopt;
    std::uint64_t status = 0;
    const std::uint64_t result = b.call(b.context, address, args, count, &status);
    if (result == kBad) return std::nullopt;
    return result;
}

class RadioLock {
public:
    RadioLock(const NativeBlock& block, bool needed)
        : b(block), object(block.base + RADIO_LOCK_OBJECT)
    {
        if (needed && rangeOk(object, 1)) {
            const std::uint64_t arg = object;
            held = rawCall(b, b.base + RADIO_LOCK, &arg, 1).has_value();
        }
    }
    ~RadioLock()
    {
        if (held) {
            const std::uint64_t arg = object;
            (void)rawCall(b, b.base + RADIO_UNLOCK, &arg, 1);
        }
    }
    RadioLock(const RadioLock&) = delete;
    RadioLock& operator=(const RadioLock&) = delete;
    explicit operator bool() const { return held; }
private:
    const NativeBlock& b;
    std::uint64_t object;
    bool held = false;
};

void logLine(const NativeBlock& b, const char* text)
{
    if (!fm::g_logging_enabled.load(std::memory_order_relaxed)) return;
    if (b.log && text) b.log(b.context, text, std::strlen(text));
}

enum NativeId : std::size_t {
    NUM_UNLOCKED,
    PLAYER_STATION_HASH,
    PLAYER_STATION_INDEX,
    STATION_NAME,
    PLAYER_PED,
    SEATED,
    PLAYER_VEHICLE,
    ENTITY_EXISTS,
    ENTITY_COORDS,
    ENTITY_RADIO_ON,
    ENTITY_STATION,
    ENTITY_TUNED,
    ENTITY_LOUDNESS,
    PED_JUMPING,
    PED_FALLING,
    ENTITY_MODEL,
    IS_BICYCLE,
    PED_IN_VEHICLE,
    VEH_HAS_RADIO,
    NATIVE_COUNT
};

constexpr std::array<const char*, NATIVE_COUNT> kNativeNames = {{
    "AUDIO::GET_NUM_UNLOCKED_RADIO_STATIONS",
    "AUDIO::_GET_PLAYER_RADIO_STATION_HASH",
    "AUDIO::GET_PLAYER_RADIO_STATION_INDEX",
    "AUDIO::GET_RADIO_STATION_NAME",
    "PLAYER::PLAYER_PED_ID",
    "PED::IS_PED_SITTING_IN_ANY_VEHICLE",
    "PED::GET_VEHICLE_PED_IS_USING",
    "ENTITY::DOES_ENTITY_EXIST",
    "ENTITY::GET_ENTITY_COORDS",
    "AUDIO::_GET_ENTITY_RADIO_IS_ON",
    "AUDIO::_GET_ENTITY_RADIO_STATION",
    "AUDIO::_GET_ENTITY_TUNED_RADIO_STATION",
    "AUDIO::_GET_ENTITY_RADIO_LOUDNESS",
    "PED::IS_PED_JUMPING",
    "PED::IS_PED_FALLING",
    "ENTITY::GET_ENTITY_MODEL",
    "VEHICLE::IS_THIS_MODEL_A_BICYCLE",
    "PED::IS_PED_IN_VEHICLE",
    "AUDIO::DOES_PLAYER_VEH_HAVE_RADIO",
}};

struct ReceiverState {
    bool known = false;
    bool ours = false;
    bool powered = false;
    bool definitely_other = false;
    int station = -1;
};

struct Candidate {
    bool present = false;
    bool car = false;
    Entity entity{};
    Vec3 position{};
    float distance = 0;
    float score = 0;
    float gain = 0;
    int station = -1;
};

float distance(Vec3 a, Vec3 b)
{
    const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return std::sqrt(x*x + y*y + z*z);
}

float sourceRange(bool car)
{
    return std::max(5.0f, car ? fm::g_cfg.outside_range : fm::g_cfg.radio_range);
}

float distanceGain(float d, bool car)
{
    const float range = sourceRange(car);
    if (!(d >= 0.0f) || d >= range) return 0.0f;
    const float law = 1.5f / std::max(1.5f, d);
    const float edge = std::clamp((range - d) / (0.3f * range), 0.0f, 1.0f);
    const float level = std::clamp(car ? fm::g_cfg.outside_volume : fm::g_cfg.radio_volume, 0.0f, 1.0f);
    return level * law * edge * edge;
}

std::uint32_t genreHash(const char* name)
{
    std::uint32_t h = 0;
    auto add = [&h](const char* text) {
        for (; *text; ++text) {
            unsigned char ch = static_cast<unsigned char>(*text);
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<unsigned char>(ch - 'A' + 'a');
            h += ch;
            h += h << 10;
            h ^= h >> 6;
        }
    };
    add("radio_genre_");
    add(name);
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

struct CloneStorage { alignas(16) std::uint8_t bytes[0x2000]; };
struct UiStorage { alignas(16) std::uint8_t bytes[0x4000]; };

class Controller {
public:
    // Clone/UI allocations are made by the title and intentionally title-owned:
    // receivers can retain them after this controller is destroyed.
    ~Controller() = default;

    void tick(const NativeBlock& b, RadioSource& out)
    {
        resolveNatives(b);
        if (b.base && b.read && b.write) registerStation(b);

        Entity ped{};
        if (!nativeEntity(b, PLAYER_PED, nullptr, 0, ped) || !validEntity(ped)) return;
        out.valid = 1;

        Vec3 listener{};
        const bool haveListener = nativeCoords(b, ped, listener);
        const bool seated = nativeBool(b, SEATED, &ped.lo, 2).value_or(false);
        Entity current{};
        if (seated) {
            if (!nativeEntity(b, PLAYER_VEHICLE, &ped.lo, 2, current) || !validEntity(current))
                current = {};
        }
        // A bicycle or a vehicle the game says has no radio counts as on foot (#87, #85, #96):
        // headphones, world speakers and parked-car audio keep working instead of being treated as a car.
        if (validEntity(current) && !sameEntity(current, bikeChecked)) {
            bikeChecked = current;
            const auto model = scalar(b, ENTITY_MODEL, &current.lo, 2);
            const std::uint32_t modelHash = model ? static_cast<std::uint32_t>(*model) : 0u;
            const std::uint64_t modelArg = modelHash;
            bicycle = modelHash != 0 && nativeBool(b, IS_BICYCLE, &modelArg, 1).value_or(false);
            radioless = 0;
            radioCheckAt = 0;
            bike = bicycle;
            if (bike) logLine(b, "on a bicycle (no radio of its own): Custom plays as on foot");
        } else if (!validEntity(current)) {
            bikeChecked = {};
            bike = bicycle = false;
            radioless = 0;
            radioCheckAt = 0;
        }
        // Asked every second once fully seated; two consecutive false answers treat the vehicle
        // as having no radio so a car's transient answer while getting in never takes its radio away.
        if (validEntity(current) && !bicycle) {
            const std::uint64_t nowMs = monotonicMs();
            if (nowMs >= radioCheckAt) {
                radioCheckAt = nowMs + 1000;
                const std::uint64_t inVehArgs[5] = {ped.lo, ped.hi, current.lo, current.hi, 0};
                const bool fullySeated = nativeBool(b, PED_IN_VEHICLE, inVehArgs, 5).value_or(false);
                const auto hasRadio = fullySeated ? nativeBool(b, VEH_HAS_RADIO, nullptr, 0) : std::nullopt;
                radioless = hasRadio.has_value() && !*hasRadio ? std::min(radioless + 1, 2) : 0;
                const bool none = radioless >= 2;
                if (none != bike) {
                    logLine(b, none ? "this vehicle has no radio of its own: Custom plays as on foot"
                                    : "this vehicle has a radio after all");
                }
                bike = none;
            }
        }
        const bool inRadioVehicle = seated && validEntity(current) && !bike;
        out.no_radio_vehicle = (seated && bike) ? 1u : 0u;

        Entity vehicle{};
        Candidate car{};
        if (inRadioVehicle) {
            vehicleSelected = false;
            worldTarget = false;
            worldOffTicks = 0;
            worldWheelGrace = 0;
            vehicle = current;
            const bool selected = playerSelected(b);
            ReceiverState receiver = receiverState(b, vehicle);
            const bool ours = selected && (receiver.known ? receiver.ours : true);
            vehicleSelected = ours;
            lastVehicleStation = receiver.station >= 0 ? receiver.station : 0;
            lastVehicle = vehicle;
            haveLastVehicle = ours;
            out.selected = ours ? 1u : 0u;
            out.station_index = ours ? static_cast<std::uint32_t>(lastVehicleStation) : 0u;
            out.entity_lo = vehicle.lo;
            out.entity_hi = vehicle.hi;
            if (ours) {
                Vec3 position{};
                if (nativeCoords(b, vehicle, position)) {
                    out.x = position.x; out.y = position.y; out.z = position.z;
                } else if (haveListener) {
                    out.x = listener.x; out.y = listener.y; out.z = listener.z;
                }
                out.interior = 1;
                out.gain = 1.0f;
                out.powered = receiver.powered ? 1u : 0u;
            }
        } else if (seated && !validEntity(current)) {
            haveLastVehicle = false;
            vehicleSelected = false;
        } else if (haveLastVehicle) {
            vehicle = lastVehicle;
            const bool exists = nativeBool(b, ENTITY_EXISTS, &vehicle.lo, 2).value_or(false);
            ReceiverState receiver = exists ? receiverState(b, vehicle) : ReceiverState{};
            if (!exists || (receiver.known && !receiver.ours)) {
                haveLastVehicle = false;
                vehicleSelected = false;
            } else if (vehicleSelected && receiver.powered && haveListener) {
                if (receiver.station >= 0) lastVehicleStation = receiver.station;
                Vec3 position{};
                if (nativeCoords(b, vehicle, position)) {
                    const float d = distance(listener, position);
                    const float gain = fm::g_cfg.play_outside ? distanceGain(d, true) : 0.0f;
                    if (gain > 0) {
                        car = {true, true, vehicle, position, d, d / sourceRange(true), gain};
                    }
                }
            }
        } else {
            vehicleSelected = false;
        }

        Candidate speaker{};
        // Jumping can clear IS_PED_ON_FOOT, but the reference still evaluates
        // nearby radios while airborne; only a player seated in a radio-equipped
        // vehicle is ineligible.
        if (!inRadioVehicle && haveListener) speaker = worldRadio(b, ped, listener);
        const Candidate* source = nullptr;
        if (car.present && speaker.present) source = car.score <= speaker.score ? &car : &speaker;
        else if (car.present) source = &car;
        else if (speaker.present) source = &speaker;
        if (source) {
            out.valid = out.selected = out.powered = 1;
            out.interior = 0;
            out.station_index = source->car ? static_cast<std::uint32_t>(std::max(0, lastVehicleStation))
                                            : static_cast<std::uint32_t>(std::max(0, source->station));
            out.entity_lo = source->entity.lo;
            out.entity_hi = source->entity.hi;
            out.x = source->position.x;
            out.y = source->position.y;
            out.z = source->position.z;
            out.gain = source->gain;
            out.kind = source->car ? 1u : 2u;
        }
        if (registered && fm::g_logging_enabled.load(std::memory_order_relaxed)) {
            const DiagState state{
                true, out.selected, out.powered, out.interior, out.no_radio_vehicle, out.kind
            };
            if (state != lastDiag) {
                lastDiag = state;
                char message[160];
                std::snprintf(message, sizeof message,
                              "source selected=%u powered=%u interior=%u no_radio=%u kind=%u",
                              out.selected, out.powered, out.interior, out.no_radio_vehicle, out.kind);
                logLine(b, message);
            }
        }
    }

    std::uint64_t stationAddress() const { return stationAddressAt(0); }
    std::uint64_t settingsAddress() const { return settingsAddressAt(0); }
    std::uint64_t stationAddressAt(std::size_t index) const
    {
        return registered && index < stationCount ? cloneAddresses[index] : 0;
    }
    std::uint64_t settingsAddressAt(std::size_t index) const
    {
        const std::uint64_t station = stationAddressAt(index);
        return station ? station + AS_OFF : 0;
    }
    std::size_t stationCountNow() const { return stationCount; }
    std::uint32_t stationHashAt(std::size_t index) const
    {
        return index < stationCount ? stationHashes[index] : 0;
    }
    void setStations(const std::uint32_t* hashes, const std::uint8_t* visible, std::size_t count)
    {
        if (!hashes || !visible || count == 0 || count > kMaxStations || hashes[0] != kCustomHash) return;
        if (count == stationCount) {
            bool same = true;
            for (std::size_t i = 0; i < count; ++i)
                same &= hashes[i] == stationHashes[i] && (visible[i] != 0) == stationVisible[i];
            if (same) return;
        }
        if (registered) {
            bool prefix = count >= stationCount;
            for (std::size_t i = 0; i < stationCount && prefix; ++i)
                prefix = hashes[i] == stationHashes[i];
            if (!prefix) return;   // changes while running need a restart
        }
        for (std::size_t i = 0; i < count; ++i) {
            const bool nowVisible = visible[i] != 0;
            if (i < stationCount && hashes[i] == stationHashes[i]) {
                if (stationVisible[i] != nowVisible) {
                    stationVisible[i] = nowVisible;
                    registered = false;   // hide/show clones live
                }
                continue;
            }
            stationHashes[i] = hashes[i];
            stationVisible[i] = nowVisible;
            stationBuilt[i] = false;
            cloneAddresses[i] = 0;
            clones[i].reset();
        }
        stationCount = count;
        if (registered) registered = false;   // re-run publication for new stations
    }
    void setStationGenres(const char* const* names, std::size_t count)
    {
        const std::size_t limit = std::min(count, kMaxStations - 1);
        for (std::size_t i = 0; i < limit; ++i) {
            const std::string next = names && names[i] ? names[i] : "";
            if (stationGenreNames[i + 1] != next) {
                stationGenreNames[i + 1] = next;
                stationGenreResolved[i + 1] = false;
            }
        }
        for (std::size_t i = limit + 1; i < kMaxStations; ++i) {
            stationGenreNames[i].clear();
            stationGenreResolved[i] = false;
        }
    }

private:
    struct DiagState {
        bool valid = false;
        std::uint32_t selected = 0, powered = 0, interior = 0, no_radio = 0, kind = 0;
        bool operator==(const DiagState&) const = default;
    };
    static constexpr std::size_t kMaxStations = 90;
    std::array<std::uint64_t, NATIVE_COUNT> hashes{};
    bool nativesResolved = false;
    DiagState lastDiag{};
    std::array<std::unique_ptr<CloneStorage>, kMaxStations> clones;
    std::array<std::uint32_t, kMaxStations> stationHashes{{kCustomHash}};
    std::array<bool, kMaxStations> stationVisible{{true}};
    std::array<std::uint64_t, kMaxStations> cloneAddresses{};
    std::array<bool, kMaxStations> stationBuilt{};
    std::array<std::string, kMaxStations> stationGenreNames;
    std::array<std::uint64_t, kMaxStations> stationGenreWanted{};
    std::array<bool, kMaxStations> stationGenreResolved{};
    struct GenreCacheEntry { std::uint32_t hash = 0; std::uint64_t pointer = 0; };
    std::array<GenreCacheEntry, 64> genreCache{};
    std::size_t genreCacheNext = 0;
    std::size_t stationCount = 1;
    std::uint64_t templateSource = 0;
    std::unique_ptr<UiStorage> ui;
    bool registered = false;
    std::uint64_t cloneAddress = 0;
    unsigned genreCheck = 0;
    bool closed = false;
    bool unavailableLogged = false;
    bool injectLogged = false;
    unsigned registerDelay = 0;
    std::uint64_t manager = 0;
    std::uint64_t genreWanted = 0;
    std::uint32_t genreTarget = 0;
    std::uint64_t templateGenre = 0;

    Entity lastVehicle{};
    bool haveLastVehicle = false;
    bool vehicleSelected = false;
    int lastVehicleStation = 0;

    Entity bikeChecked{};
    bool bike = false;
    bool bicycle = false;
    int radioless = 0;
    std::uint64_t radioCheckAt = 0;

    Entity worldEntity{};
    Vec3 worldPosition{};
    int worldStation = -1;
    float worldVolume = 1.0f;
    bool worldTarget = false;
    unsigned worldOffTicks = 0;
    unsigned worldWheelGrace = 0;
    unsigned worldTick = 0;

    void resolveNatives(const NativeBlock& b)
    {
        if (nativesResolved) return;
        nativesResolved = true;
        if (!b.resolve) return;
        for (std::size_t i = 0; i < hashes.size(); ++i) {
            const char* name = kNativeNames[i];
            const std::uint64_t h = b.resolve(b.context, name, std::strlen(name));
            hashes[i] = h == kBad ? 0 : h;
        }
    }

    bool invoke(const NativeBlock& b, NativeId id, const std::uint64_t* args, std::size_t count,
                std::uint64_t result[4], std::uint64_t& value) const
    {
        std::fill_n(result, 4, 0);
        value = 0;
        const std::uint64_t hash = hashes[id];
        if (!hash || !b.native) return false;
        const std::uint64_t answer = b.native(b.context, hash, args, count, result);
        if (answer == kBad) return false;
        value = answer;
        return true;
    }

    std::optional<std::uint64_t> scalar(const NativeBlock& b, NativeId id,
                                        const std::uint64_t* args, std::size_t count) const
    {
        std::uint64_t extra[4], value;
        if (!invoke(b, id, args, count, extra, value)) return std::nullopt;
        return value;
    }

    std::optional<bool> nativeBool(const NativeBlock& b, NativeId id,
                                   const std::uint64_t* args, std::size_t count) const
    {
        const auto value = scalar(b, id, args, count);
        if (!value) return std::nullopt;
        return (*value & 0xffu) != 0;
    }

    bool nativeEntity(const NativeBlock& b, NativeId id, const std::uint64_t* args,
                      std::size_t count, Entity& entity) const
    {
        std::uint64_t extra[4], value;
        if (!invoke(b, id, args, count, extra, value)) return false;
        entity = {value, extra[1]};
        return true;
    }

    bool nativeCoords(const NativeBlock& b, Entity entity, Vec3& position) const
    {
        const std::uint64_t args[3] = {entity.lo, entity.hi, 1};
        std::uint64_t extra[4], value;
        if (!invoke(b, ENTITY_COORDS, args, 3, extra, value)) return false;
        const std::uint32_t xbits = static_cast<std::uint32_t>(value);
        const std::uint32_t ybits = static_cast<std::uint32_t>(value >> 32);
        const std::uint32_t zbits = static_cast<std::uint32_t>(extra[1]);
        std::memcpy(&position.x, &xbits, sizeof xbits);
        std::memcpy(&position.y, &ybits, sizeof ybits);
        std::memcpy(&position.z, &zbits, sizeof zbits);
        return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
    }

    std::optional<std::uint64_t> callRva(const NativeBlock& b, std::uint64_t rva,
                                         const std::uint64_t* args, std::size_t count) const
    {
        if (!b.base || rva > UINT64_MAX - b.base) return std::nullopt;
        return rawCall(b, b.base + rva, args, count);
    }

    int unlockedStations(const NativeBlock& b) const
    {
        if (const auto n = scalar(b, NUM_UNLOCKED, nullptr, 0)) {
            const int value = static_cast<int>(*n);
            if (value >= 0 && value <= 1024) return value;
        }
        const auto direct = callRva(b, UNLOCKED_STATIONS, nullptr, 0);
        if (!direct) return -1;
        const int value = static_cast<int>(*direct);
        return value >= 0 && value <= 1024 ? value : -1;
    }

    int stationForHash(std::uint32_t hash) const
    {
        if (hash == 0) return -1;
        for (std::size_t i = 0; i < stationCount; ++i)
            if (stationHashes[i] == hash) return static_cast<int>(i);
        return -1;
    }

    int stationForClone(std::uint64_t address) const
    {
        if (!address) return -1;
        for (std::size_t i = 0; i < stationCount; ++i)
            if (cloneAddresses[i] == address) return static_cast<int>(i);
        return -1;
    }

    bool playerSelected(const NativeBlock& b) const
    {
        // The reference uses the player's tuner, not the manager's transient
        // current pointer: that pointer can remain on Custom after radio-off.
        if (const auto h = scalar(b, PLAYER_STATION_HASH, nullptr, 0)) {
            return stationForHash(static_cast<std::uint32_t>(*h)) >= 0;
        }
        if (manager) {
            if (const auto current = ptr(b, manager + O_CUR)) {
                return stationForClone(*current) >= 0;
            }
        }
        const auto index = scalar(b, PLAYER_STATION_INDEX, nullptr, 0);
        if (index && *index < 256) {
            const std::uint64_t arg = *index;
            if (const auto h = scalar(b, STATION_NAME, &arg, 1)) {
                return stationForHash(static_cast<std::uint32_t>(*h)) >= 0;
            }
        }
        return false;
    }

    ReceiverState directReceiver(const NativeBlock& b, Entity entity) const
    {
        ReceiverState state;
        if (!registered || !cloneAddress) return state;
        RadioLock lock(b, true);
        if (!lock) return state;
        const std::uint64_t handleArg = reinterpret_cast<std::uint64_t>(&entity.lo);
        const auto object = callRva(b, ENTITY_FROM_HANDLE, &handleArg, 1);
        if (!object || !*object) return state;
        const auto receiver = callRva(b, RECEIVER_FROM_ENTITY, &*object, 1);
        if (!receiver || *receiver < 0x10000) return state;
        const auto station = ptr(b, *receiver + 0x1c0);
        if (!station) return state;
        state.known = true;
        state.station = stationForClone(*station);
        state.ours = state.station >= 0;
        state.definitely_other = !state.ours;
        if (!state.ours) return state;
        std::uint8_t enabled = 0;
        const auto audible = callRva(b, RECEIVER_SOUND_ACTIVE, &*object, 1);
        state.powered = readValue(b, *receiver + 0x3d7, enabled) && enabled == 1 &&
                        audible && (*audible & 0xffu) != 0;
        return state;
    }

    ReceiverState nativeReceiver(const NativeBlock& b, Entity entity) const
    {
        ReceiverState state;
        const auto station = scalar(b, ENTITY_STATION, &entity.lo, 2);
        const auto powered = nativeBool(b, ENTITY_RADIO_ON, &entity.lo, 2);
        const auto tuned = scalar(b, ENTITY_TUNED, &entity.lo, 2);
        state.known = station.has_value() || powered.has_value() || tuned.has_value();
        const std::uint32_t st_hash = station ? static_cast<std::uint32_t>(*station) : 0u;
        const std::uint32_t tuned_hash = tuned ? static_cast<std::uint32_t>(*tuned) : 0u;
        const int by_station = stationForHash(st_hash);
        const int by_tuned = st_hash == 0u ? stationForHash(tuned_hash) : -1;
        state.station = by_station >= 0 ? by_station : by_tuned;
        state.ours = state.station >= 0;
        state.definitely_other = (st_hash != 0u && stationForHash(st_hash) < 0) ||
                                 (st_hash == 0u && tuned_hash != 0u && stationForHash(tuned_hash) < 0);
        // The reference determines an active player's receiver with this native.
        // Do not additionally gate it on the borrowed direct sound helper.
        state.powered = powered.value_or(false);
        return state;
    }

    ReceiverState receiverState(const NativeBlock& b, Entity entity) const
    {
        const ReceiverState direct = directReceiver(b, entity);
        const ReceiverState native = nativeReceiver(b, entity);
        ReceiverState result;
        result.known = direct.known || native.known;
        const bool direct_ours = direct.ours && !native.definitely_other;
        const bool native_ours = native.ours && !direct.definitely_other;
        result.ours = direct_ours || native_ours;
        result.station = direct_ours ? direct.station : native_ours ? native.station : -1;
        result.definitely_other = !result.ours && (direct.definitely_other || native.definitely_other);
        // Never combine `ours` from one source with `powered` from a source that
        // reports a different station, while still allowing direct-clone identity
        // with native power when silence_clone leaves direct sound inactive.
        result.powered = result.ours &&
            ((direct_ours && direct.powered) ||
             (native_ours && native.powered) ||
             (direct_ours && native.powered));
        return result;
    }

    float worldLoudness(const NativeBlock& b, Entity entity) const
    {
        const auto value = scalar(b, ENTITY_LOUDNESS, &entity.lo, 2);
        if (!value) return 1.0f;
        std::uint32_t bits = static_cast<std::uint32_t>(*value);
        float gain;
        std::memcpy(&gain, &bits, sizeof gain);
        return std::isfinite(gain) && gain > 0 ? std::clamp(gain, 0.0f, 1.0f) : 1.0f;
    }

    bool airborne(const NativeBlock& b, Entity ped) const
    {
        return nativeBool(b, PED_JUMPING, &ped.lo, 2).value_or(false) ||
               nativeBool(b, PED_FALLING, &ped.lo, 2).value_or(false);
    }

    bool wheelOpen(const NativeBlock& b) const
    {
        const auto value = callRva(b, RADIO_WHEEL_OPEN, nullptr, 0);
        return value && (*value & 0xffu) != 0;
    }

    Candidate trackedWorld(const NativeBlock& b, Vec3 listener, bool jumping)
    {
        Candidate result;
        if (!worldTarget) return result;
        if (!nativeBool(b, ENTITY_EXISTS, &worldEntity.lo, 2).value_or(false)) {
            worldTarget = false;
            return result;
        }
        const ReceiverState receiver = receiverState(b, worldEntity);
        if (!receiver.known) {
            if (++worldOffTicks > 3) worldTarget = false;
        } else if (receiver.ours && receiver.powered) {
            worldOffTicks = 0;
            worldWheelGrace = 0;
            if (receiver.station >= 0) worldStation = receiver.station;
            Vec3 position{};
            if (nativeCoords(b, worldEntity, position)) worldPosition = position;
            worldVolume = worldLoudness(b, worldEntity);
        } else if (receiver.definitely_other || (!receiver.ours && receiver.powered)) {
            worldTarget = false;
            return result;
        } else {
            ++worldOffTicks;
            // Native power-off can precede the jump/fall flag by a few ticks.
            // Only classify a wheel-off after that observation window, and never
            // classify a receiver as intentionally off while airborne.
            if (worldOffTicks >= 3 && worldWheelGrace && !jumping) {
                worldTarget = false;
                return result;
            }
            // The game's own radio/script transitions decide when power and
            // station return. Upstream never turns a world receiver back on
            // or retunes it to cover transient off-state during a jump.
            if (worldOffTicks > 12) {
                worldTarget = false;
                return result;
            }
        }
        if (!worldTarget) return result;
        const float d = distance(listener, worldPosition);
        const float gain = distanceGain(d, false) * worldVolume;
        if (gain > 0) {
            result = {true, false, worldEntity, worldPosition, d, d / sourceRange(false), gain};
            result.station = receiver.station >= 0 ? receiver.station : worldStation;
        }
        return result;
    }

    Candidate scanWorld(const NativeBlock& b, Vec3 listener)
    {
        Candidate best;
        if (!b.objects || !fm::g_cfg.play_from_radios) return best;
        std::array<RadioEntity, 32> objects{};
        const std::size_t count = std::min<std::size_t>(objects.size(),
            b.objects(b.context, objects.data(), objects.size()));
        for (std::size_t i = 0; i < count; ++i) {
            Entity entity{objects[i].lo, objects[i].hi};
            if (!validEntity(entity) || !nativeBool(b, ENTITY_EXISTS, &entity.lo, 2).value_or(false)) continue;
            const ReceiverState receiver = receiverState(b, entity);
            if (!receiver.ours || !receiver.powered) continue;
            Vec3 position{};
            if (!nativeCoords(b, entity, position)) continue;
            const float d = distance(listener, position);
            const float gain = distanceGain(d, false) * worldLoudness(b, entity);
            if (gain <= 0) continue;
            const float score = d / sourceRange(false);
            if (!best.present || score < best.score) {
                best = {true, false, entity, position, d, score, gain};
                best.station = receiver.station;
                worldStation = receiver.station;
                worldVolume = worldLoudness(b, entity);
            }
        }
        if (best.present) {
            worldTarget = true;
            worldEntity = best.entity;
            worldPosition = best.position;
            worldOffTicks = 0;
        }
        return best;
    }

    Candidate worldRadio(const NativeBlock& b, Entity ped, Vec3 listener)
    {
        if (!fm::g_cfg.play_from_radios) {
            worldTarget = false;
            return {};
        }
        const bool wheel = wheelOpen(b);
        if (wheel) worldWheelGrace = 45;
        else if (worldWheelGrace) --worldWheelGrace;
        const bool jumping = airborne(b, ped);
        Candidate tracked = trackedWorld(b, listener, jumping);
        ++worldTick;
        if (worldTick % 15 != 0) return tracked;
        Candidate found = scanWorld(b, listener);
        if (!tracked.present) return found;
        if (!found.present) return tracked;
        return tracked.score <= found.score ? tracked : found;
    }

    std::uint32_t stationHash(const NativeBlock& b, std::uint64_t station) const
    {
        const auto asset = ptr(b, station + ST_ASSET);
        std::uint32_t hash = 0;
        return asset && readValue(b, *asset + 8, hash) ? hash : 0;
    }

    bool stationsOnWheel(const NativeBlock& b, std::uint64_t object) const
    {
        if (!cloneAddress) return false;
        std::uint32_t wheel = 0;
        if (!readValue(b, object + O_WHEEL, wheel) || wheel == 0 || wheel > kWheelWindow) return false;
        std::array<std::uint64_t, 256> on{};
        if (!rd(b, object + O_LIST, on.data(), 8ull * wheel)) return false;
        std::array<bool, kMaxStations> seen{};
        for (std::uint32_t j = 0; j < wheel; ++j) {
            const std::uint64_t station = on[j];
            if (!station) continue;
            for (std::size_t i = 0; i < stationCount; ++i) {
                if (station != cloneAddresses[i]) continue;
                if (!stationVisible[i]) return false;   // a hidden station must not stay in the wheel
                seen[i] = true;
                break;
            }
        }
        for (std::size_t i = 0; i < stationCount; ++i) {
            if (!cloneAddresses[i]) return false;
            if (stationVisible[i] && !seen[i]) return false;
        }
        return true;
    }

    bool isGenre(const NativeBlock& b, std::uint64_t address) const
    {
        std::uint8_t h[8]{};
        return rd(b, address, h, sizeof h) && h[0] == 0x15 && h[2] == 0xaa && h[3] == 0xaa &&
               h[4] == 0xaa && h[5] == 0 && h[6] == 0 && h[7] == 0;
    }

    std::uint64_t knownGenre(const NativeBlock& b) const
    {
        if (templateGenre && isGenre(b, templateGenre)) return templateGenre;
        std::uint32_t wheel = 0;
        if (!readValue(b, manager + O_WHEEL, wheel)) return 0;
        for (std::uint32_t i = 0; i < wheel && i < kWheelWindow; ++i) {
            const auto station = ptr(b, manager + O_LIST + 8ull*i);
            if (!station) continue;
            const auto genre = ptr(b, *station + ST_GENRE);
            if (genre && isGenre(b, *genre)) return *genre;
        }
        return 0;
    }

    std::uint64_t findGenre(const NativeBlock& b, std::uint64_t from, std::uint32_t wanted) const
    {
        constexpr std::size_t span = 0x4000;
        std::array<std::uint8_t, 2*span + 16> bytes{};
        const std::uint64_t lo = (from - span) & ~0xfffull;
        for (std::size_t off = 0; off < 2*span; off += 0x1000) {
            if (!rd(b, lo + off, bytes.data() + off, 0x1000)) {
                std::fill_n(bytes.data() + off, 0x1000, 0);
            }
        }
        for (std::size_t i = 0; i + 12 <= 2*span; ++i) {
            if (bytes[i] != 0x15 || bytes[i+2] != 0xaa || bytes[i+3] != 0xaa ||
                bytes[i+4] != 0xaa || bytes[i+5] || bytes[i+6] || bytes[i+7]) continue;
            std::uint32_t hash;
            std::memcpy(&hash, bytes.data() + i + 8, sizeof hash);
            if (hash == wanted) return lo + i;
        }
        return 0;
    }

    void resolveGenre(const NativeBlock& b)
    {
        genreWanted = 0;
        std::string configured = fm::g_cfg.world_genre;
        for (char& ch : configured)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (!fm::g_cfg.wheel_mode || !fm::game_audio_installed() ||
            configured.empty() || configured == "none" || configured == "off" || configured == "0") {
            genreTarget = 0;
            return;
        }
        // The "any" policy keeps DANCE on the clone so the title's on-foot
        // dance interaction remains available while world-mix hooks decide
        // how often cars and places pick Custom.
        const std::string selected = configured == "any" ? std::string("dance") : configured;
        genreTarget = genreHash(selected.c_str());
        const std::uint64_t from = knownGenre(b);
        if (from) genreWanted = findGenre(b, from, genreTarget);
    }

    // Genre object a station of yours carries: "" / none / any = no genre; a specific
    // world_genre resolves to the game's RADIO_GENRE_<name> object (cached per hash).
    std::uint64_t resolveStationGenre(const NativeBlock& b, std::size_t index)
    {
        const std::string& own = index < stationGenreNames.size() ? stationGenreNames[index] : std::string{};
        std::string configured = own.empty() ? fm::g_cfg.world_genre : own;
        for (char& ch : configured)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (!fm::g_cfg.wheel_mode || !fm::game_audio_installed() || configured.empty() ||
            configured == "none" || configured == "off" || configured == "0" || configured == "any")
            return 0;
        const std::uint32_t hash = genreHash(configured.c_str());
        for (const auto& entry : genreCache)
            if (entry.hash == hash && entry.pointer) return entry.pointer;
        const std::uint64_t from = knownGenre(b);
        const std::uint64_t found = from ? findGenre(b, from, hash) : 0;
        if (found && hash) {
            genreCache[genreCacheNext++ % genreCache.size()] = {hash, found};
        }
        return found;
    }

    bool buildClone(const NativeBlock& b, std::uint64_t source, std::size_t index)
    {
        if (index >= stationCount) return false;
        if (!clones[index]) clones[index].reset(new (std::nothrow) CloneStorage{});
        CloneStorage* clone = clones[index].get();
        if (!clone) return false;
        std::memset(clone->bytes, 0, sizeof clone->bytes);
        if (!rd(b, source, clone->bytes, ST_SIZE)) return false;
        const std::uint64_t allocationSize = sizeof clone->bytes;
        const auto allocation = callRva(b, TITLE_ALLOCATE, &allocationSize, 1);
        if (!allocation || *allocation < 0x10000) return false;
        const std::uint64_t destination = *allocation;
        for (std::uint32_t off = 0; off + 8 <= ST_SIZE; off += 8) {
            std::uint64_t value;
            std::memcpy(&value, clone->bytes + off, 8);
            if (value >= source && value < source + ST_SIZE) {
                value = destination + (value - source);
                std::memcpy(clone->bytes + off, &value, 8);
            }
        }
        auto put32 = [&](std::uint32_t off, std::uint32_t value) {
            std::memcpy(clone->bytes + off, &value, 4);
        };
        auto put64 = [&](std::uint32_t off, std::uint64_t value) {
            std::memcpy(clone->bytes + off, &value, 8);
        };
        put32(0x14, 0);
        std::memset(clone->bytes + 0x20, 0, 0x100);
        put32(0x120, 10); put64(0x124, 0); put32(0x12c, 0);
        put64(0x330, 0xffffffffull); put32(0x338, 0);
        put64(0x340, 0x7f); put64(0x348, 0x7f);
        std::memset(clone->bytes + 0x350, 0, 0x10);
        std::memcpy(&templateGenre, clone->bytes + ST_GENRE, 8);
        std::memset(clone->bytes + 0x368, 0, 0x38);
        put64(0x3a0, 0xbff0000000000000ull);
        std::memset(clone->bytes + 0x3e7, 0, 0x60a - 0x3e7);
        put32(0x61c, 0xffffffffu);
        const bool through_game = fm::g_cfg.game_sound && fm::game_audio_installed();
        const bool silence = fm::g_cfg.silence_clone && !through_game;
        const std::uint32_t carrier = through_game && fm::g_cfg.long_show ? kLongShowStation : 0u;
        if (silence) {
            // Runtime track lists copied from the template: empty them so the game has no song to stream on Custom.
            put64(0x3c0, 0); put64(0x3d8, 0);
        } else if (carrier) {
            // Long show: take the carrier station's first runtime track list so the hidden track Custom's music
            // plays over is its long show. The second list (+0x3d0) stays the template's.
            std::uint64_t src = 0;
            std::uint32_t count = 0;
            if (manager && readValue(b, manager + O_COUNT, count)) {
                for (std::uint32_t i = 0; i < count && i < 256 && !src; ++i) {
                    const auto station = ptr(b, manager + O_LIST + 8ull*i);
                    if (station && *station != source && stationHash(b, *station) == carrier) src = *station;
                }
            }
            std::uint8_t list[0x18]{};
            if (!src) {
                char message[160];
                std::snprintf(message, sizeof message,
                              "Custom Radio: long show: station %08X not found; Custom keeps the template's songs",
                              carrier);
                logLine(b, message);
            } else if (!rd(b, src + 0x3b8, list, sizeof list)) {
                char message[192];
                std::snprintf(message, sizeof message,
                              "Custom Radio: long show: station %08X has no track list yet; Custom keeps the template's songs",
                              carrier);
                logLine(b, message);
            } else {
                std::uint64_t track = 0;
                std::uint32_t entries = 0;
                std::memcpy(&track, list, sizeof track);
                std::memcpy(&entries, list + 8, sizeof entries);
                if (!track || !entries) {
                    char message[192];
                    std::snprintf(message, sizeof message,
                                  "Custom Radio: long show: station %08X has no track list yet; Custom keeps the template's songs",
                                  carrier);
                    logLine(b, message);
                } else {
                    std::memcpy(clone->bytes + 0x3b8, list, sizeof list);
                    char message[160];
                    std::snprintf(message, sizeof message,
                                  "Custom Radio: long show: Custom plays station %08X's track list (%u entries)",
                                  carrier, entries);
                    logLine(b, message);
                }
            }
        }

        const auto asset = ptr(b, source + ST_ASSET);
        std::uint8_t settings[AS_MAX]{};
        if (!asset || !rd(b, *asset, settings, sizeof settings)) return false;
        std::uint32_t length = AS_MAX;
        for (std::uint32_t i = 12; i + 5 <= AS_MAX; ++i) {
            if (settings[i] == 0x10 && settings[i+2] == 0xa0 && settings[i+3] == 0xaa &&
                settings[i+4] == 0xaa) { length = i; break; }
        }
        const std::uint32_t hash = stationHashes[index];
        std::memcpy(settings + 8, &hash, 4);
        if (length > 0x48) {
            std::memset(settings + 0x3c, 0, 4);
            std::memset(settings + 0x40, 0, length - 0x40);
        }
        std::memset(settings + 0x38, 0, 4);
        std::memcpy(clone->bytes + AS_OFF, settings, length);
        const std::uint64_t cloneAsset = destination + AS_OFF;
        std::memcpy(clone->bytes + ST_ASSET, &cloneAsset, 8);
        std::uint64_t genre = 0;
        if (index == 0) {
            resolveGenre(b);
            genre = genreWanted;
        } else {
            genre = resolveStationGenre(b, index);
            stationGenreWanted[index] = genre;
            stationGenreResolved[index] = true;
        }
        std::memcpy(clone->bytes + ST_GENRE, &genre, 8);
        if (!wr(b, destination, clone->bytes, sizeof clone->bytes)) return false;
        cloneAddresses[index] = destination;
        stationBuilt[index] = true;
        if (index == 0) cloneAddress = destination;
        return true;
    }

    bool uiEntry(const NativeBlock& b, std::uint32_t hash)
    {
        const auto tableValue = ptr(b, manager + O_TAB);
        std::uint16_t count = 0, capacity = 0;
        if (!tableValue || !readValue(b, manager + O_TAB_CNT, count) ||
            !readValue(b, manager + O_TAB_CNT + 2, capacity) ||
            count == 0 || count > 512 || capacity < count || capacity > 1024) return false;
        const std::uint64_t table = *tableValue;
        // The host mod paints the Spotify logo / embedded album cover into this
        // tile (wheel.rs); an empty binding is how the title leaves that cell for us.
        // Copying radio_mudclub's icon here made the native Mud Club texture win.
        const std::uint64_t logo = 0;
        for (std::uint16_t i = 0; i < count; ++i) {
            std::uint32_t key = 0;
            if (!readValue(b, table + i*0x18ull, key) || key != hash) continue;
            const std::uint64_t at = table + i*0x18ull;
            std::uint8_t old[0x18]{};
            if (!rd(b, at, old, sizeof old)) return false;
            if (writeValue(b, at + 4, hash) && writeValue(b, at + 8, logo)) return true;
            (void)wr(b, at, old, sizeof old);
            return false;
        }
        std::uint8_t record[0x18]{};
        std::memcpy(record, &hash, 4);
        std::memcpy(record + 4, &hash, 4);
        std::memcpy(record + 8, &logo, 8);
        const std::uint16_t newCount = static_cast<std::uint16_t>(count + 1);
        if (capacity > count) {
            const std::uint64_t at = table + count*0x18ull;
            std::uint8_t old[0x18]{};
            if (!rd(b, at, old, sizeof old)) return false;
            if (wr(b, at, record, sizeof record) && writeValue(b, manager + O_TAB_CNT, newCount)) return true;
            (void)wr(b, at, old, sizeof old);
            (void)writeValue(b, manager + O_TAB_CNT, count);
            return false;
        }
        if (!ui) ui.reset(new (std::nothrow) UiStorage{});
        if (!ui || (count + 1u)*0x18u > sizeof ui->bytes) return false;
        if (!rd(b, table, ui->bytes, count*0x18ull)) return false;
        std::memcpy(ui->bytes + count*0x18ull, record, sizeof record);
        const std::uint64_t allocationSize = sizeof ui->bytes;
        const auto allocation = callRva(b, TITLE_ALLOCATE, &allocationSize, 1);
        if (!allocation || *allocation < 0x10000) return false;
        const std::uint64_t replacement = *allocation;
        if (!wr(b, replacement, ui->bytes, (count + 1u)*0x18u)) return false;
        if (writeValue(b, manager + O_TAB, replacement) &&
            writeValue(b, manager + O_TAB_CNT, newCount) &&
            writeValue(b, manager + O_TAB_CNT + 2, newCount)) return true;
        (void)writeValue(b, manager + O_TAB, table);
        (void)writeValue(b, manager + O_TAB_CNT, count);
        (void)writeValue(b, manager + O_TAB_CNT + 2, capacity);
        return false;
    }

    void rollbackList(const NativeBlock& b, const std::array<std::uint64_t, 256>& original,
                      std::uint32_t count, std::uint32_t wheel)
    {
        (void)wr(b, manager + O_LIST, original.data(), 8ull*(count + 1));
        (void)writeValue(b, manager + O_COUNT, count);
        (void)writeValue(b, manager + O_WHEEL, wheel);
        const std::uint8_t one = 1;
        (void)wr(b, manager + O_CHANGE, &one, 1);
    }

    void registerStation(const NativeBlock& b)
    {
        if (closed || !b.call) return;
        if (registerDelay) { --registerDelay; return; }
        const auto object = ptr(b, b.base + kRadioPtrRva);
        if (!object) { registerDelay = 15; return; }
        if (registered && *object == manager && stationsOnWheel(b, *object)) {
            if (++genreCheck >= 120) {
                genreCheck = 0;
                const auto beforeTarget = genreTarget;
                const auto beforeAddress = genreWanted;
                resolveGenre(b);
                std::uint64_t current = 0;
                if ((genreTarget != beforeTarget || genreWanted != beforeAddress) &&
                    readValue(b, cloneAddress + ST_GENRE, current) && current != genreWanted) {
                    (void)writeValue(b, cloneAddress + ST_GENRE, genreWanted);
                    char message[180];
                    std::snprintf(message, sizeof message,
                                  "Custom Radio: world genre updated (%s, object %s)",
                                  fm::g_cfg.world_genre.c_str(), genreWanted ? "found" : "none");
                    logLine(b, message);
                } else if (genreWanted && readValue(b, cloneAddress + ST_GENRE, current) &&
                           current != genreWanted) {
                    (void)writeValue(b, cloneAddress + ST_GENRE, genreWanted);
                }
                for (std::size_t i = 1; i < stationCount; ++i) {
                    if (!stationBuilt[i] || !cloneAddresses[i]) continue;
                    const std::uint64_t wanted = resolveStationGenre(b, i);
                    std::uint64_t have = 0;
                    if (readValue(b, cloneAddresses[i] + ST_GENRE, have) && have != wanted &&
                        writeValue(b, cloneAddresses[i] + ST_GENRE, wanted)) {
                        stationGenreWanted[i] = wanted;
                        stationGenreResolved[i] = true;
                    }
                }
            }
            return;
        }
        if (registered) {
            // A load/new world can rebuild the registry without invalidating our
            // clone. Re-publish into that registry; never duplicate a listed clone.
            registered = false;
        }
        const int unlocked = unlockedStations(b);
        if (unlocked < 22) { registerDelay = 15; return; }
        RadioLock lock(b, true);
        if (!lock) {
            registerDelay = 60;
            if (!unavailableLogged) {
                unavailableLogged = true;
                logLine(b, "Custom Radio: title radio lock unavailable; registration deferred");
            }
            return;
        }
        const auto confirmed = ptr(b, b.base + kRadioPtrRva);
        if (!confirmed || *confirmed != *object) { registerDelay = 15; return; }
        manager = *object;
        if (stationsOnWheel(b, manager)) {
            registered = true;
            return;
        }
        std::uint32_t count = 0, wheel = 0;
        if (!readValue(b, manager + O_COUNT, count) || !readValue(b, manager + O_WHEEL, wheel) ||
            count < 100 || count > 250 || wheel < 22 || wheel > kWheelWindow || wheel >= count) {
            registerDelay = 120;
            if (!unavailableLogged) {
                unavailableLogged = true;
                logLine(b, "Custom Radio: unexpected radio registry layout; no station written");
            }
            return;
        }
        std::array<std::uint64_t, 256> list{};
        if (!rd(b, manager + O_LIST, list.data(), 8ull*(count + 1))) { registerDelay = 60; return; }
        if (!templateSource) {
            const std::uint64_t current = ptr(b, manager + O_CUR).value_or(0);
            std::uint64_t source = 0;
            for (std::uint32_t i = 1; i < wheel && !source; ++i) {
                const std::uint64_t station = list[i];
                if (station < 0x10000 || station == current) continue;
                std::uint64_t self = 0, first = 0, second = 0, third = 0;
                if (readValue(b, station, self) && readValue(b, station + 0x18, first) &&
                    readValue(b, station + 0x190, second) && readValue(b, station + 0x268, third) &&
                    self == station && first == station + 0x20 && second == station + 0x198 &&
                    third == station + 0x270) {
                    source = station;
                }
            }
            if (!source) {
                registerDelay = 60;
                if (!unavailableLogged) {
                    unavailableLogged = true;
                    logLine(b, "Custom Radio: no idle station matched the clone layout");
                }
                return;
            }
            templateSource = source;
        }
        for (std::size_t i = 0; i < stationCount; ++i) {
            if (!stationBuilt[i] && !buildClone(b, templateSource, i)) {
                registerDelay = 60;
                return;
            }
        }
        for (std::size_t i = 0; i < stationCount; ++i) {
            const std::uint64_t address = cloneAddresses[i];
            if (!address) { registerDelay = 60; return; }
            if (!stationVisible[i]) {
                std::uint32_t at = count;
                for (std::uint32_t j = 0; j < count; ++j)
                    if (list[j] == address) { at = j; break; }
                if (at < count) {
                    const bool onWheel = at < wheel;
                    for (std::uint32_t j = at; j + 1 < count; ++j) list[j] = list[j + 1];
                    list[count - 1] = 0;
                    const std::uint32_t newCount = count - 1, newWheel = onWheel ? wheel - 1 : wheel;
                    const std::uint8_t one = 1;
                    const bool ok = wr(b, manager + O_LIST, list.data(), 8ull * count) &&
                                    writeValue(b, manager + O_COUNT, newCount) &&
                                    writeValue(b, manager + O_WHEEL, newWheel) &&
                                    wr(b, manager + O_CHANGE, &one, 1);
                    if (!ok) { registerDelay = 30; return; }
                    count = newCount;
                    wheel = newWheel;
                    logLine(b, "Custom Radio: station removed from the radio wheel");
                }
                continue;
            }
            std::uint32_t at = count;
            for (std::uint32_t j = 0; j < count; ++j)
                if (list[j] == address) { at = j; break; }
            if (at >= wheel && at < count) {
                // Temporarily outside the wheel (mission/cutscene restriction); defer
                // rather than permanently closing registration for the rest of the session.
                registerDelay = 60;
                if (!unavailableLogged) {
                    unavailableLogged = true;
                    logLine(b, "Custom Radio: cloned station is present outside the wheel; waiting");
                }
                return;
            }
        }
        for (std::size_t i = 0; i < stationCount; ++i) {
            if (!stationVisible[i]) continue;
            const std::uint64_t address = cloneAddresses[i];
            bool listed = false;
            for (std::uint32_t j = 0; j < count; ++j) listed = listed || list[j] == address;
            if (listed) continue;
            if (wheel >= kWheelWindow || count >= 250) {
                registerDelay = 60;
                if (!unavailableLogged) {
                    unavailableLogged = true;
                    logLine(b, "Custom Radio: no room on the radio wheel for another station");
                }
                return;
            }
            const auto before = list;
            for (std::uint64_t j = count; j > wheel; --j) list[j] = before[j - 1];
            list[wheel] = address;
            const std::uint32_t newCount = count + 1, newWheel = wheel + 1;
            const std::uint8_t one = 1;
            const bool inserted = wr(b, manager + O_LIST, list.data(), 8ull*newCount) &&
                                  writeValue(b, manager + O_COUNT, newCount) &&
                                  writeValue(b, manager + O_WHEEL, newWheel) &&
                                  wr(b, manager + O_CHANGE, &one, 1);
            if (!inserted || !uiEntry(b, stationHashes[i])) {
                rollbackList(b, before, count, wheel);
                registerDelay = 120;
                if (!unavailableLogged) {
                    unavailableLogged = true;
                    logLine(b, "Custom Radio: station publication failed; registry restored");
                }
                return;
            }
            count = newCount;
            wheel = newWheel;
        }
        registered = true;
        if (!injectLogged) {
            injectLogged = true;
            char message[200];
            std::snprintf(message, sizeof message,
                          "Custom Radio: cloned stations registered (wheel %u, total %u, %zu station(s), DANCE genre %s)",
                          wheel, count, stationCount, genreWanted ? "attached" : "unavailable");
            logLine(b, message);
        }
    }
};

} // namespace

extern "C" void* radio_controller_create()
{
    return new (std::nothrow) Controller();
}

extern "C" void radio_controller_tick(void* handle, const NativeBlock* block,
                                      RadioSource* output, const RadioTrack* track)
{
    (void)track; // local playback and tags are owned by the host backend
    if (output) *output = RadioSource{};
    if (!handle || !block || !output) return;
    static_cast<Controller*>(handle)->tick(*block, *output);
}

extern "C" void radio_controller_destroy(void* handle)
{
    delete static_cast<Controller*>(handle);
}

extern "C" std::uint64_t radio_controller_station(void* handle)
{
    return handle ? static_cast<Controller*>(handle)->stationAddress() : 0;
}

extern "C" std::uint64_t radio_controller_settings(void* handle)
{
    return handle ? static_cast<Controller*>(handle)->settingsAddress() : 0;
}

extern "C" void radio_controller_set_stations(void* handle, const std::uint32_t* hashes,
                                             const std::uint8_t* visible, std::size_t count)
{
    if (handle && hashes && visible) static_cast<Controller*>(handle)->setStations(hashes, visible, count);
}
extern "C" void radio_controller_set_station_genres(void* handle, const char* const* names, std::size_t count)
{
    if (handle) static_cast<Controller*>(handle)->setStationGenres(names, count);
}

extern "C" std::size_t radio_controller_station_count(void* handle)
{
    return handle ? static_cast<Controller*>(handle)->stationCountNow() : 0;
}

extern "C" void radio_controller_station_entry(void* handle, std::size_t index, std::uint32_t* hash,
                                               std::uint64_t* station, std::uint64_t* settings)
{
    if (!handle) return;
    auto* controller = static_cast<Controller*>(handle);
    if (hash) *hash = controller->stationHashAt(index);
    if (station) *station = controller->stationAddressAt(index);
    if (settings) *settings = controller->settingsAddressAt(index);
}
