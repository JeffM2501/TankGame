#pragma once

#include <spdlog/spdlog.h>

#include <string_view>

namespace tg::log {

// Sets up the default logger (colored console) named after the application.
void init(std::string_view appName, bool verbose = false);

} // namespace tg::log

#define TG_TRACE(...) ::spdlog::trace(__VA_ARGS__)
#define TG_DEBUG(...) ::spdlog::debug(__VA_ARGS__)
#define TG_INFO(...) ::spdlog::info(__VA_ARGS__)
#define TG_WARN(...) ::spdlog::warn(__VA_ARGS__)
#define TG_ERROR(...) ::spdlog::error(__VA_ARGS__)
