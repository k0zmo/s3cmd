#pragma once

#include "doublecmd/extension.hpp"
#include "properties.hpp"

#include <cstdint>
#include <exception>
#include <string>

namespace s3cmd {

class PropertiesDialog
{
public:
    using PrepareFn = PropertiesController::PrepareFn;
    using LoadFn = PropertiesController::LoadFn;
    using PresignFn = PropertiesController::PresignFn;
    using UnregisterFn = PropertiesController::UnregisterFn;

    PropertiesDialog(S3Properties properties, PrepareFn prepare, LoadFn load, PresignFn presign,
                     UnregisterFn unregister = {});
    void show(HWND owner);

private:
    static std::intptr_t dialog_proc(std::uintptr_t dialog, const char* item, std::intptr_t message,
                                     std::intptr_t wparam, std::intptr_t lparam) noexcept;
    void set_text(std::uintptr_t dialog, const char* item, const std::string& value);
    void update(std::uintptr_t dialog);
    void poll(std::uintptr_t dialog);
    void generate(std::uintptr_t dialog);
    void close(std::uintptr_t dialog);

private:
    PropertiesController controller_;
    dc::DialogApi api_;
    std::exception_ptr failure_;
    bool initialized_{};
    bool host_closed_{};
};

} // namespace s3cmd
