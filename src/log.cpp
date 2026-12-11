#include "log.hpp"
#include "core.hpp"
#include "utils.hpp"

#ifdef _WIN32
#  include "platform.hpp"
#  include <Windows.h>
#else
#  include <cstdio>
#endif

#include <cassert>
#include <iterator>
#include <string>
#include <string_view>

namespace s3cmd {

void vlog(std::string_view format_str, fmt::format_args args)
{
    std::string buf;
    fmt::vformat_to(std::back_inserter(buf), format_str, args);
    buf.push_back('\n');
#ifdef _WIN32
    OutputDebugStringW(win32_string(to_utf16(buf).c_str()));
#else
    std::fwrite(buf.data(), 1, buf.size(), stderr);
#endif
}

void log_error(std::string_view operation, std::string_view message)
{
    const auto text = fmt::format("{}: {}", operation, message);
    auto* host = current_host();
    assert(host);
    host->notify_log(to_utf16(text).data());
    log("[s3cmd] {}", text);
}

void log_unexpected(std::string_view operation, const std::exception& error)
{
    log_error(operation, error.what());
}

void log_operation(std::string_view operation, const RemotePath& path)
{
    log("[s3cmd] operation={} profile={} bucket={} key={}", operation, path.profile,
        path.bucket, path.key);
}

void log_local_operation(std::string_view operation, const char16_t* path)
{
    log("[s3cmd] operation={} path={}", operation, to_utf8(path));
}

} // namespace s3cmd
