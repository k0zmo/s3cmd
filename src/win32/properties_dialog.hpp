#pragma once

#include "properties.hpp"

#include <Windows.h>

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
    static INT_PTR CALLBACK dialog_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam);
    void update(HWND dialog);
    void poll(HWND dialog);
    void close(HWND dialog);
    void copy(HWND dialog, int control);

private:
    PropertiesController controller_;
};

} // namespace s3cmd
