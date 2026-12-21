#include "programs.hpp"

#include <cerrno>
#include <cstdint>
#include <unistd.h>

namespace {
struct RawProgramRun {
    std::uint32_t size;
    std::uint32_t argc;
    const char* const* argv;
    std::int32_t input;
    std::uint32_t extra;
    std::uint32_t flags;
};
static_assert(sizeof(RawProgramRun) == 32);

struct RawProgramStarted {
    std::uint32_t size;
    std::uint32_t pid;
    std::int32_t output;
    std::int32_t errors;
    std::int32_t extra[8];
};
static_assert(sizeof(RawProgramStarted) == 48);

using RunFn = std::int32_t (*)(std::uintptr_t, const RawProgramRun*, RawProgramStarted*);

std::uintptr_t g_context = 0;
RunFn g_run = nullptr;
} // namespace

// Called from Rust during mod initialization after validating the host's HostApi table.
extern "C" void youtube_set_host_programs(std::uintptr_t context, std::uintptr_t run)
{
    g_context = context;
    g_run = reinterpret_cast<RunFn>(run);
}

namespace fm::platform {

bool host_programs_available() { return g_run != nullptr; }

int start_host_program(const std::vector<std::string>& argv, int input_fd, unsigned extra,
                       bool network, StartedProgram& started)
{
    started = {};
    if (!g_run) return ENOSYS;
    if (argv.empty() || argv.front().empty() || extra > 8) return EINVAL;
    std::vector<const char*> pointers;
    pointers.reserve(argv.size());
    for (const std::string& arg : argv) pointers.push_back(arg.c_str());
    RawProgramRun request{};
    request.size = sizeof(RawProgramRun);
    request.argc = static_cast<std::uint32_t>(pointers.size());
    request.argv = pointers.data();
    request.input = input_fd >= 0 ? input_fd : -1;
    request.extra = extra;
    request.flags = network ? 1u : 0u;
    RawProgramStarted answer{};
    answer.size = sizeof(RawProgramStarted);
    answer.output = answer.errors = -1;
    for (int& fd : answer.extra) fd = -1;
    const int error = g_run(g_context, &request, &answer);
    if (error != 0) return error;
    started.pid = static_cast<std::int32_t>(answer.pid);
    started.output = answer.output;
    started.errors = answer.errors;
    started.extra.reserve(extra);
    for (unsigned i = 0; i < extra; ++i) started.extra.push_back(answer.extra[i]);
    return 0;
}

void close_started(StartedProgram& started)
{
    if (started.output >= 0) { close(started.output); started.output = -1; }
    if (started.errors >= 0) { close(started.errors); started.errors = -1; }
    for (int& fd : started.extra)
        if (fd >= 0) { close(fd); fd = -1; }
    started.extra.clear();
}

} // namespace fm::platform
