#include "core/Log.h"

#include <spdlog/sinks/stdout_color_sinks.h>

#include <string>

namespace tg::log {

void init(std::string_view appName, bool verbose)
{
    auto logger = spdlog::stdout_color_mt(std::string(appName));
    spdlog::set_default_logger(logger);
    spdlog::set_pattern("[%H:%M:%S.%e] [%n] [%^%l%$] %v");
    spdlog::set_level(verbose ? spdlog::level::debug : spdlog::level::info);
}

} // namespace tg::log
