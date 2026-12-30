#include "smart_cat/app.hpp"
#include "smart_cat/v4l2_camera.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <sstream>

int main() {
    const auto info = smart_cat::build_info();
    assert(info.project_name == "smart_cat_edge");
    assert(!info.version.empty());
    assert(info.standard == "C++17");

    smart_cat::CameraConfig camera_config;
    std::string error;
    assert(smart_cat::validate_camera_config(camera_config, error));
    camera_config.width = 0;
    assert(!smart_cat::validate_camera_config(camera_config, error));
    camera_config.width = 640;
    camera_config.pixel_format = "BAD!";
    assert(!smart_cat::validate_camera_config(camera_config, error));

    std::ostringstream output;
    assert(smart_cat::run_simulation(output));
    assert(output.str().find("skeleton is ready") != std::string::npos);
    return 0;
}
