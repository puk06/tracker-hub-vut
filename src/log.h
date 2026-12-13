#pragma once

#include <cstdarg>
#include <cstdio>

namespace tracker_hub_vut
{

inline void log_message(const char * level, const char * format, ...)
{
	std::fprintf(stderr, "[%s] ", level);
	va_list args;
	va_start(args, format);
	std::vfprintf(stderr, format, args);
	va_end(args);
	std::fputc('\n', stderr);
	std::fflush(stderr);
}

} // namespace tracker_hub_vut

#define LOG_INFO(...) ::tracker_hub_vut::log_message("INFO", __VA_ARGS__)
#define LOG_WARN(...) ::tracker_hub_vut::log_message("WARN", __VA_ARGS__)
#define LOG_ERROR(...) ::tracker_hub_vut::log_message("ERROR", __VA_ARGS__)
