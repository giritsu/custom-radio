#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fm::platform {

struct StartedProgram {
    int32_t pid = 0;
    int output = -1;
    int errors = -1;
    std::vector<int> extra;
};

// True when the host's network-capable program helper table was installed.
bool host_programs_available();
// Starts argv[0] through the host programs helper. Returns 0 on success or an errno value
// (EACCES when the mod did not ask for network in mod.toml, ENOSYS when the helper is absent).
int start_host_program(const std::vector<std::string>& argv, int input_fd, unsigned extra,
                       bool network, StartedProgram& started);
void close_started(StartedProgram& started);

} // namespace fm::platform
