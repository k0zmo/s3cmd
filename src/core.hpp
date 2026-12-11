#pragma once

#include "fsplugin.h"

#include <fmt/xchar.h>

#include <string>
#include <string_view>

namespace s3cmd {

class PluginHost
{
public:
    PluginHost(int plugin_number,
               tProgressProcW progress_proc,
               tLogProcW log_proc,
               tRequestProcW request_proc);

    // Reports progress; returns true if the host requests cancellation.
    // Returns false when no progress callback is available.
    bool notify_progress(const char16_t* source, const char16_t* target, int percent);

    // Logs an important error; does nothing when no log callback is available.
    void notify_log(const char16_t* message);

	// Request types matching the WFX RT_* constants.
	enum class message_box_type : int
	{
		other,
		user_name,
		password,
		account,
		user_name_firewall,
		password_firewall,
		target_dir,
		url,
		msg_ok,
		msg_yes_no,
		msg_ok_cancel
	};

    // Returns whether the host supplied a request callback.
    bool is_notify_message_box_available() const { return request_proc_ != nullptr; }

    // Shows a host dialog without text input.
    // Returns value depends on the type of dialog that was shown and what user selected
    bool notify_message_box(message_box_type type,
                            const char16_t* title,
                            const char16_t* text);

    // Formats the dialog text, then calls notify_message_box().
    template <typename... Args>
    bool notify_message_box(message_box_type type,
                            const char16_t* title,
                            std::u16string_view format_str,
                            const Args&... args)
    {
        return notify_message_box(type, title, fmt::format(format_str, args...).c_str());
    }

    // Shows a host dialog using `out` as the text input buffer.
    // `out` must be pre-sized with a room for terminating null.
    // Its size is passed to the host and is not adjusted after the call.
    // Returns value depends on the type of dialog that was shown and what user selected
    bool notify_message_box_result(message_box_type type,
                                   const char16_t* title,
                                   const char16_t* text,
                                   std::u16string& out);

private:
    int plugin_number_;
    tProgressProcW progress_proc_;
    tLogProcW log_proc_;
    tRequestProcW request_proc_;
};

struct RemotePathView
{
    std::u16string_view profile;
    std::u16string_view bucket;
    std::u16string_view key;

    static RemotePathView make(std::u16string_view path) noexcept;

    bool operator==(const RemotePathView&) const = default;
};

struct RemotePath
{
    std::string profile;
    std::string bucket;
    std::string key;

    // Splits a host path into profile, bucket and key, accepting '\\' and '/' separators.
    static RemotePath make(std::u16string_view path);

    // Returns key as an S3 directory prefix, adding a trailing '/' when needed.
    // It assumes `key` refers to a directory, thus this function should only be called for S3
    // directory operations
    std::string directory_prefix() const;

    bool operator==(const RemotePath&) const = default;
};

void set_current_host(int plugin_number,
                      tProgressProcW progress_proc,
                      tLogProcW log_proc,
                      tRequestProcW request_proc);
PluginHost* current_host() noexcept;
bool report_progress(const char16_t* source, const char16_t* target, int percent);

} // namespace s3cmd
