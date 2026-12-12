#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <future>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace s3cmd {

enum class PropertiesKind
{
    bucket,
    object,
    prefix
};

struct S3Properties
{
    PropertiesKind kind{PropertiesKind::bucket};
    std::string address;
    std::string region;
    std::string details{"Loading properties..."};
    std::vector<std::pair<std::string, std::string>> tags;
    std::string tag_status{"Loading tags..."};
};

inline constexpr unsigned link_expirations[] = {900, 3600, 86400};
inline constexpr std::size_t default_link_expiry_index = 1;

class PropertiesController
{
public:
    using PrepareFn = std::function<void(S3Properties&)>;
    using LoadFn = std::function<S3Properties(S3Properties, const std::atomic<bool>&)>;
    using PresignFn = std::function<std::string(unsigned)>;
    using UnregisterFn = std::function<void()>;

    struct PollResult
    {
        bool properties_changed{};
        bool link_changed{};
        bool ready_to_close{};
    };

    PropertiesController(S3Properties properties, PrepareFn prepare, LoadFn load,
                         PresignFn presign, UnregisterFn unregister = {});

    const S3Properties& properties() const noexcept { return properties_; }
    std::string_view display_region() const noexcept;
    const std::string& link_url() const noexcept { return link_url_; }
    const std::string& link_status() const noexcept { return link_status_; }

    bool show_tags() const noexcept { return properties_.kind != PropertiesKind::prefix; }
    bool show_sharing() const noexcept { return properties_.kind == PropertiesKind::object; }
    bool show_unregister() const noexcept;
    bool can_sign() const noexcept;
    bool can_unregister() const noexcept;
    bool is_started() const noexcept { return started_; }
    bool is_closing() const noexcept { return closing_; }
    bool can_close() const noexcept;

    void start_loading();
    PollResult poll();
    bool start_signing(std::ptrdiff_t expiry_index);
    bool unregister();
    void clear_link();
    void set_link_status(std::string status);
    void request_close();
    void cancel();
    void finish_work();

private:
    S3Properties properties_;
    PrepareFn prepare_;
    LoadFn load_;
    PresignFn presign_;
    UnregisterFn unregister_;
    std::atomic<bool> cancelled_{};
    std::future<S3Properties> loading_;
    std::future<std::string> signing_;
    bool started_{};
    bool preparing_{};
    bool prepared_{};
    bool closing_{};
    bool unregistered_{};
    std::string link_url_;
    std::string link_status_;
};

} // namespace s3cmd
