#include "smart_cat/app.hpp"

#include <ostream>
#include <sstream>

#ifndef SMART_CAT_VERSION
#define SMART_CAT_VERSION "0.0.0-dev"
#endif

namespace smart_cat {

BuildInfo build_info() {
    return {
        "smart_cat_edge",
        SMART_CAT_VERSION,
        "C++17",
#if defined(__aarch64__)
        "aarch64-linux"
#elif defined(_WIN32)
        "windows"
#elif defined(__linux__)
        "linux"
#else
        "unknown"
#endif
    };
}

std::string build_summary() {
    const auto info = build_info();
    std::ostringstream output;
    output << info.project_name << " " << info.version
           << " (" << info.standard << ", " << info.platform << ")";
    return output.str();
}

bool run_simulation(std::ostream& output) {
    output << "[SIM] Smart-Cat edge application skeleton is ready\n";
    output << "[SIM] hardware adapters are not connected yet\n";
    output << "[SIM] V4L2 camera adapter is available on Linux builds\n";
    output << "[SIM] next module: RKNN inference\n";
    return true;
}

}  // namespace smart_cat
