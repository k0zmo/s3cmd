#include "doublecmd/properties_dialog.hpp"
#include "properties_lfm.hpp"

#include <stdexcept>
#include <string_view>
#include <utility>

namespace s3cmd {

PropertiesDialog::PropertiesDialog(S3Properties properties, PrepareFn prepare, LoadFn load,
                                   PresignFn presign, UnregisterFn unregister)
    : controller_(std::move(properties), std::move(prepare), std::move(load), std::move(presign),
                  std::move(unregister))
{
}

void PropertiesDialog::set_text(std::uintptr_t dialog, const char* item, const std::string& value)
{
    api_.send_message(dialog, item, dc::dm_set_text,
                      reinterpret_cast<std::intptr_t>(value.c_str()), 0);
}

void PropertiesDialog::update(std::uintptr_t dialog)
{
    const auto& properties = controller_.properties();
    api_.send_message(dialog, "TagsGroup", dc::dm_show_item, controller_.show_tags(), 0);
    api_.send_message(dialog, "ShareGroup", dc::dm_show_item, controller_.show_sharing(), 0);
    set_text(dialog, "PropertiesAddress", properties.address);
    set_text(dialog, "PropertiesRegion", std::string(controller_.display_region()));
    set_text(dialog, "PropertiesDetails", properties.details);
    set_text(dialog, "TagStatus", properties.tag_status);
    set_text(dialog, "PropertiesUrl", controller_.link_url());
    set_text(dialog, "LinkStatus", controller_.link_status());
    std::string tags;
    for (const auto& [key, value] : properties.tags)
        tags += key + " = " + value + '\n';
    set_text(dialog, "PropertiesTags", tags);
    const bool can_sign = controller_.can_sign();
    api_.send_message(dialog, "GenerateButton", dc::dm_enable, can_sign, 0);
    api_.send_message(dialog, "LinkExpiry", dc::dm_enable, can_sign, 0);
    api_.send_message(dialog, "UnregisterButton", dc::dm_show_item, controller_.show_unregister(), 0);
    api_.send_message(dialog, "UnregisterButton", dc::dm_enable, controller_.can_unregister(), 0);
}

void PropertiesDialog::poll(std::uintptr_t dialog)
{
    const auto result = controller_.poll();
    if (result.properties_changed || result.link_changed)
        update(dialog);
    if (result.ready_to_close)
    {
        api_.send_message(dialog, "PropertiesTimer", dc::dm_enable, 0, 0);
        api_.send_message(dialog, nullptr, dc::dm_close, dc::id_cancel, 0);
    }
}

void PropertiesDialog::generate(std::uintptr_t dialog)
{
    const auto selected = api_.send_message(dialog, "LinkExpiry", dc::dm_list_get_index, 0, 0);
    if (controller_.start_signing(selected))
        update(dialog);
}

void PropertiesDialog::close(std::uintptr_t dialog)
{
    controller_.request_close();
    set_text(dialog, nullptr, "S3 Properties - Closing...");
    api_.send_message(dialog, "CloseButton", dc::dm_enable, 0, 0);
    update(dialog);
    poll(dialog);
}

std::intptr_t DCPCALL PropertiesDialog::dialog_proc(
    std::uintptr_t dialog, const char* item, std::intptr_t message,
    std::intptr_t wparam, std::intptr_t) noexcept
{
    PropertiesDialog* state{};
    try
    {
        const auto api = dc::dialog_api();
        if (!api.send_message)
            return 0;
        state = reinterpret_cast<PropertiesDialog*>(
            api.send_message(dialog, nullptr, dc::dm_get_dialog_data, 0, 0));
        if (!state)
            return 0;
        if (message == dc::dn_close)
        {
            state->host_closed_ = true;
            state->controller_.cancel();
            return 0;
        }
        if (state->host_closed_)
            return 0;

        const std::string_view name = item ? item : "";
        if (message == dc::dn_init_dialog)
        {
            state->api_.send_message(dialog, "LinkExpiry", dc::dm_list_set_index,
                                     static_cast<std::intptr_t>(default_link_expiry_index), 0);
            state->update(dialog);
            state->initialized_ = true;
        }
        else if (state->initialized_)
        {
            if (message == dc::dn_timer && name == "PropertiesTimer")
            {
                if (!state->controller_.is_started() && !state->controller_.is_closing())
                {
                    state->controller_.start_loading();
                    if (!state->host_closed_)
                        state->update(dialog);
                }
                if (!state->host_closed_)
                    state->poll(dialog);
            }
            else if (message == dc::dn_click && name == "CloseButton")
                state->close(dialog);
            else if (message == dc::dn_key_down && wparam &&
                     *reinterpret_cast<std::uint16_t*>(wparam) == 27)
            {
                *reinterpret_cast<std::uint16_t*>(wparam) = 0;
                state->close(dialog);
            }
            else if (!state->controller_.is_closing() && message == dc::dn_click &&
                     name == "GenerateButton")
            {
                state->generate(dialog);
            }
            else if (!state->controller_.is_closing() && message == dc::dn_click &&
                     name == "UnregisterButton")
            {
                if (state->controller_.unregister())
                    state->close(dialog);
                else
                    state->update(dialog);
            }
            else if (!state->controller_.is_closing() && message == dc::dn_change &&
                     name == "LinkExpiry")
            {
                state->controller_.clear_link();
                state->update(dialog);
            }
        }
    }
    catch (...)
    {
        // Do not unwind C++ exceptions through the host's Pascal event handler.
        if (state)
        {
            state->failure_ = std::current_exception();
            state->controller_.cancel();
            state->api_.send_message(dialog, nullptr, dc::dm_close, dc::id_cancel, 0);
        }
    }
    return 0;
}

void PropertiesDialog::show(HWND)
{
    api_ = dc::dialog_api();
    if (!api_.show_dialog || !api_.send_message)
        throw std::runtime_error("Double Commander does not provide the Properties dialog API.");
    try
    {
        api_.show_dialog(const_cast<char*>(embedded_dialogs::properties),
                         sizeof(embedded_dialogs::properties) - 1, dialog_proc,
                         dc::db_lfm, this, nullptr);
    }
    catch (...)
    {
        controller_.finish_work();
        throw;
    }
    controller_.finish_work();
    if (failure_)
        std::rethrow_exception(failure_);
    if (!initialized_)
        throw std::runtime_error("Cannot open the Properties dialog.");
}

} // namespace s3cmd
