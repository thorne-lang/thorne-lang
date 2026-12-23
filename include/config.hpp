#ifndef CONFIG_HPP
#define CONFIG_HPP

#include <string_view>

#ifndef NDEBUG
    #define LANG_DEBUG 0
#endif

namespace lang::config {
    inline constexpr std::string_view LANG_NAME = "Thorne";
    inline constexpr std::string_view COMPILER_NAME = "thc";
    inline constexpr std::string_view VERSION = "1.1.1";
}

#endif
