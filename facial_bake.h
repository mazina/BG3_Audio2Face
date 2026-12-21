#pragma once
#include <filesystem>
#include <string>
#include <string_view>
#include <stdexcept>

namespace FacialBake {
inline void ValidateId(std::string_view id) {
    if (id.size()!=32 || id.find_first_not_of("0123456789abcdef")!=std::string_view::npos)
        throw std::invalid_argument("Expected 32 lowercase hex digits for bake ID");
}
class Launcher {
public:
    void start(std::filesystem::path const& assets, std::string_view id);
    std::string status(std::string_view id);
    void stop(std::string_view id={});
};
inline Launcher& Instance() {
    static Launcher launcher;
    return launcher;
}
}
