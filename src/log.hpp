#pragma once

#include <fmt/format.h>

#include <exception>
#include <string_view>

namespace s3cmd {

struct RemotePath;

void vlog(std::string_view format_str, fmt::format_args args);

template <typename... Args>
void log(std::string_view format_str, const Args&... args)
{
    return vlog(format_str, fmt::make_format_args(args...));
}

void log_error(std::string_view operation, std::string_view message);

template <class Error>
void log_aws_error(std::string_view operation, const Error& error)
{
    log_error(operation, error.GetMessage());
}

void log_unexpected(std::string_view operation, const std::exception& error);
void log_operation(std::string_view operation, const RemotePath& path);
void log_local_operation(std::string_view operation, const char16_t* path);

} // namespace s3cmd
