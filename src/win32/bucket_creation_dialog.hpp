#pragma once

#include "bucket_creation.hpp"

#include <Windows.h>

#include <optional>
#include <string_view>

namespace s3cmd {

class BucketCreationDialog
{
public:
    using AccountIdLookupFn = BucketCreationController::AccountIdLookupFn;

    BucketCreationDialog(std::string_view prefix,
                         std::string_view region,
                         AccountIdLookupFn lookup_account);

    std::optional<BucketCreationOptions> show();

private:
    static INT_PTR CALLBACK dialog_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam);

    void update(HWND dialog);
    void lookup_account(HWND dialog);

private:
    BucketCreationController controller_;
};

} // namespace s3cmd
