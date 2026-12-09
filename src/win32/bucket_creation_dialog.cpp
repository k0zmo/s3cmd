#include "win32/bucket_creation_dialog.hpp"
#include "win32/resource.h"
#include "platform.hpp"
#include "utils.hpp"

#include <array>
#include <stdexcept>
#include <utility>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace s3cmd {

BucketCreationDialog::BucketCreationDialog(
    std::string_view prefix,
    std::string_view region,
    AccountIdLookupFn lookup_account)
    : controller_(prefix, region, std::move(lookup_account))
{
}

void BucketCreationDialog::update(HWND dialog)
{
    const auto prefix_control = GetDlgItem(dialog, IDC_BUCKET_PREFIX);
    std::u16string prefix(GetWindowTextLengthW(prefix_control) + 1, u'\0');
    GetWindowTextW(prefix_control, win32_string(prefix.data()), static_cast<int>(prefix.size()));
    std::array<char16_t, 65> region{};
    GetDlgItemTextW(dialog, IDC_BUCKET_REGION, win32_string(region.data()),
                    static_cast<int>(region.size()));
    const bool account_regional =
        SendDlgItemMessageW(dialog, IDC_BUCKET_NAMESPACE, CB_GETCURSEL, 0, 0) == 1;

    const auto state =
        controller_.update(to_utf8(prefix.c_str()), to_utf8(region.data()), account_regional);
    SetDlgItemTextW(dialog, IDC_BUCKET_PREVIEW, win32_string(to_utf16(state.preview).c_str()));
    SetDlgItemTextW(dialog, IDC_BUCKET_ERROR, win32_string(to_utf16(state.error).c_str()));
    EnableWindow(GetDlgItem(dialog, IDOK), state.valid);
}

void BucketCreationDialog::lookup_account(HWND dialog)
{
    if (!controller_.needs_account_lookup())
        return;

    SetDlgItemTextW(dialog, IDC_BUCKET_ERROR, win32_string(u"Looking up the AWS account ID..."));
    EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
    UpdateWindow(dialog);
    const auto cursor = SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_WAIT)));
    controller_.lookup_account();
    SetCursor(cursor);
}

INT_PTR CALLBACK BucketCreationDialog::dialog_proc(HWND dialog, UINT message, WPARAM wparam,
                                                   LPARAM lparam)
{
    auto* state = reinterpret_cast<BucketCreationDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_INITDIALOG)
    {
        state = reinterpret_cast<BucketCreationDialog*>(lparam);
        SetDlgItemTextW(dialog, IDC_BUCKET_PREFIX,
                        win32_string(to_utf16(state->controller_.prefix()).c_str()));
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
        SendDlgItemMessageW(dialog, IDC_BUCKET_NAMESPACE, CB_ADDSTRING, 0,
                            reinterpret_cast<LPARAM>(u"Global"));
        SendDlgItemMessageW(dialog, IDC_BUCKET_NAMESPACE, CB_ADDSTRING, 0,
                            reinterpret_cast<LPARAM>(u"Account regional"));
        SendDlgItemMessageW(dialog, IDC_BUCKET_NAMESPACE, CB_SETCURSEL, 0, 0);
        for (const auto region : bucket_regions)
        {
            SendDlgItemMessageW(dialog, IDC_BUCKET_REGION, CB_ADDSTRING, 0,
                                reinterpret_cast<LPARAM>(to_utf16(region).c_str()));
        }
        SendDlgItemMessageW(dialog, IDC_BUCKET_REGION, CB_LIMITTEXT, 63, 0);
        SetDlgItemTextW(dialog, IDC_BUCKET_REGION,
                        win32_string(to_utf16(state->controller_.options().region).c_str()));
        state->update(dialog);
        return TRUE;
    }

    if (!state || message != WM_COMMAND || state->controller_.is_looking_up())
        return FALSE;

    switch (LOWORD(wparam))
    {
    case IDCANCEL:
        EndDialog(dialog, IDCANCEL);
        return TRUE;

    case IDOK:
        state->update(dialog);
        if (IsWindowEnabled(GetDlgItem(dialog, IDOK)))
            EndDialog(dialog, IDOK);
        return TRUE;

    case IDC_BUCKET_PREFIX:
        if (HIWORD(wparam) == EN_CHANGE)
            state->update(dialog);
        return TRUE;

    case IDC_BUCKET_NAMESPACE:
        if (HIWORD(wparam) == CBN_SELCHANGE)
        {
            state->update(dialog);
            state->lookup_account(dialog);
            state->update(dialog);
        }
        return TRUE;

    case IDC_BUCKET_REGION:
        if (HIWORD(wparam) == CBN_SELCHANGE)
        {
            const auto selected =
                SendDlgItemMessageW(dialog, IDC_BUCKET_REGION, CB_GETCURSEL, 0, 0);
            if (selected != CB_ERR)
            {
                std::array<char16_t, 65> region{};
                SendDlgItemMessageW(dialog, IDC_BUCKET_REGION, CB_GETLBTEXT, selected,
                                    reinterpret_cast<LPARAM>(region.data()));
                SetDlgItemTextW(dialog, IDC_BUCKET_REGION, win32_string(region.data()));
            }
            state->update(dialog);
        }
        else if (HIWORD(wparam) == CBN_EDITCHANGE)
        {
            state->update(dialog);
        }
        else if (HIWORD(wparam) == CBN_KILLFOCUS)
        {
            state->update(dialog);
            state->lookup_account(dialog);
            state->update(dialog);
        }
        return TRUE;

    default:
        return FALSE;
    }
}

std::optional<BucketCreationOptions> BucketCreationDialog::show()
{
    const auto result = DialogBoxParamW(reinterpret_cast<HINSTANCE>(&__ImageBase),
                                        MAKEINTRESOURCEW(IDD_BUCKET_CREATION), GetActiveWindow(),
                                        dialog_proc, reinterpret_cast<LPARAM>(this));
    if (result == -1)
        throw std::runtime_error("Cannot open the Create bucket dialog.");
    if (result != IDOK)
        return std::nullopt;
    return controller_.options();
}

} // namespace s3cmd
