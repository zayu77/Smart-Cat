#pragma once

#include <iosfwd>
#include <string>

namespace smart_cat {

struct BuildInfo {
    std::string project_name;
    std::string version;
    std::string standard;
    std::string platform;
};

BuildInfo build_info();
std::string build_summary();

// Hardware-free smoke path. It will later be replaced by the real service
// coordinator while keeping this entry point useful on a development PC.
bool run_simulation(std::ostream& output);

}  // namespace smart_cat
