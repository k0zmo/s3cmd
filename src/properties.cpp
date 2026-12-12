#include "properties.hpp"

#include <chrono>
#include <exception>
#include <iterator>
#include <utility>

namespace s3cmd {

PropertiesController::PropertiesController(S3Properties properties, PrepareFn prepare, LoadFn load,
                                           PresignFn presign, UnregisterFn unregister)
    : properties_(std::move(properties)),
      prepare_(std::move(prepare)),
      load_(std::move(load)),
      presign_(std::move(presign)),
      unregister_(std::move(unregister))
{
}

std::string_view PropertiesController::display_region() const noexcept
{
    return properties_.region.empty() ? std::string_view{"Unknown"}
                                      : std::string_view{properties_.region};
}

bool PropertiesController::show_unregister() const noexcept
{
    return properties_.kind == PropertiesKind::bucket && static_cast<bool>(unregister_);
}

bool PropertiesController::can_sign() const noexcept
{
    return prepared_ && properties_.kind == PropertiesKind::object && !closing_ && !signing_.valid();
}

bool PropertiesController::can_unregister() const noexcept
{
    return show_unregister() && !unregistered_ && !closing_;
}

bool PropertiesController::can_close() const noexcept
{
    return closing_ && !preparing_ && !loading_.valid() && !signing_.valid();
}

void PropertiesController::start_loading()
{
    if (started_ || closing_)
        return;

    started_ = true;
    // Prefixes have no independent metadata or tags. Their initial snapshot is complete.
    if (properties_.kind == PropertiesKind::prefix)
        return;

    preparing_ = true;
    try
    {
        // Credential refresh and SSO prompts must run on the host's UI thread.
        prepare_(properties_);
        prepared_ = true;
        if (!closing_ && !cancelled_)
        {
            loading_ = std::async(std::launch::async,
                                  [this, properties = properties_]() mutable {
                                      return load_(std::move(properties), cancelled_);
                                  });
        }
    }
    catch (const std::exception& error)
    {
        properties_.details = error.what();
        properties_.tag_status = "Properties unavailable.";
    }
    preparing_ = false;
}

PropertiesController::PollResult PropertiesController::poll()
{
    using namespace std::chrono_literals;
    PollResult result{};

    if (loading_.valid() && loading_.wait_for(0s) == std::future_status::ready)
    {
        try
        {
            properties_ = loading_.get();
        }
        catch (const std::exception& error)
        {
            properties_.details = error.what();
            properties_.tag_status = "Tags unavailable.";
        }
        result.properties_changed = true;
    }

    if (signing_.valid() && signing_.wait_for(0s) == std::future_status::ready)
    {
        try
        {
            link_url_ = signing_.get();
            link_status_ = "Link generated.";
        }
        catch (const std::exception& error)
        {
            link_status_ = error.what();
        }
        result.link_changed = true;
    }

    result.ready_to_close = can_close();
    return result;
}

bool PropertiesController::start_signing(std::ptrdiff_t expiry_index)
{
    if (!can_sign() || expiry_index < 0 ||
        static_cast<std::size_t>(expiry_index) >= std::size(link_expirations))
    {
        return false;
    }

    link_url_.clear();
    link_status_ = "Generating link...";
    const auto seconds = link_expirations[expiry_index];
    signing_ = std::async(std::launch::async, [this, seconds] { return presign_(seconds); });
    return true;
}

bool PropertiesController::unregister()
{
    if (!can_unregister())
        return false;
    try
    {
        unregister_();
        unregistered_ = true;
        return true;
    }
    catch (const std::exception& error)
    {
        properties_.details = error.what();
        return false;
    }
}

void PropertiesController::clear_link()
{
    link_url_.clear();
    link_status_.clear();
}

void PropertiesController::set_link_status(std::string status)
{
    link_status_ = std::move(status);
}

void PropertiesController::request_close()
{
    closing_ = true;
    cancelled_ = true;
}

void PropertiesController::cancel()
{
    cancelled_ = true;
}

void PropertiesController::finish_work()
{
    cancelled_ = true;
    if (loading_.valid())
        loading_.wait();
    if (signing_.valid())
        signing_.wait();
}

} // namespace s3cmd
