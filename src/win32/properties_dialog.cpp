#include "win32/properties_dialog.hpp"
#include "win32/resource.h"
#include "platform.hpp"
#include "utils.hpp"

#include <commctrl.h>

#include <cstring>
#include <stdexcept>
#include <string_view>
#include <utility>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace s3cmd {

namespace {
constexpr UINT start_loading = WM_APP + 1;

void set_text(HWND dialog, int control, std::string_view text)
{
    SetDlgItemTextW(dialog, control, win32_string(to_utf16(text).c_str()));
}
} // namespace

PropertiesDialog::PropertiesDialog(S3Properties properties, PrepareFn prepare, LoadFn load,
                                   PresignFn presign, UnregisterFn unregister)
    : controller_(std::move(properties), std::move(prepare), std::move(load), std::move(presign),
                  std::move(unregister))
{
}

void PropertiesDialog::update(HWND dialog)
{
    const auto& properties = controller_.properties();
    const bool show_tags = controller_.show_tags();
    const bool show_sharing = controller_.show_sharing();
    for (const auto control :
         {IDC_PROPERTIES_TAG_GROUP, IDC_PROPERTIES_TAGS, IDC_PROPERTIES_TAG_STATUS})
    {
        ShowWindow(GetDlgItem(dialog, control), show_tags ? SW_SHOW : SW_HIDE);
    }
    for (const auto control :
         {IDC_PROPERTIES_LINK_GROUP, IDC_PROPERTIES_EXPIRY_LABEL, IDC_PROPERTIES_EXPIRY,
          IDC_PROPERTIES_GENERATE, IDC_PROPERTIES_URL, IDC_PROPERTIES_COPY_URL,
          IDC_PROPERTIES_LINK_STATUS, IDC_PROPERTIES_WARNING})
    {
        ShowWindow(GetDlgItem(dialog, control), show_sharing ? SW_SHOW : SW_HIDE);
    }

    const int height = !show_tags ? 130 : show_sharing ? 318 : 218;
    RECT bounds{0, 0, 410, height};
    MapDialogRect(dialog, &bounds);
    RECT unregister_bounds{7, height - 21, 75, 0};
    MapDialogRect(dialog, &unregister_bounds);
    SetWindowPos(GetDlgItem(dialog, IDC_PROPERTIES_UNREGISTER), nullptr, unregister_bounds.left,
                 unregister_bounds.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(GetDlgItem(dialog, IDC_PROPERTIES_UNREGISTER),
               controller_.show_unregister() ? SW_SHOW : SW_HIDE);
    EnableWindow(GetDlgItem(dialog, IDC_PROPERTIES_UNREGISTER), controller_.can_unregister());
    RECT close_bounds{347, height - 21, 403, 0};
    MapDialogRect(dialog, &close_bounds);
    SetWindowPos(GetDlgItem(dialog, IDCANCEL), nullptr, close_bounds.left, close_bounds.top, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    AdjustWindowRectEx(&bounds, static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_STYLE)), FALSE,
                       static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_EXSTYLE)));
    SetWindowPos(dialog, nullptr, 0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    set_text(dialog, IDC_PROPERTIES_ADDRESS, properties.address);
    set_text(dialog, IDC_PROPERTIES_REGION, controller_.display_region());
    set_text(dialog, IDC_PROPERTIES_DETAILS, properties.details);
    set_text(dialog, IDC_PROPERTIES_TAG_STATUS, properties.tag_status);
    set_text(dialog, IDC_PROPERTIES_URL, controller_.link_url());
    set_text(dialog, IDC_PROPERTIES_LINK_STATUS, controller_.link_status());

    const auto list = GetDlgItem(dialog, IDC_PROPERTIES_TAGS);
    ListView_DeleteAllItems(list);
    for (const auto& [key, value] : properties.tags)
    {
        auto wide_key = to_utf16(key);
        auto wide_value = to_utf16(value);
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = ListView_GetItemCount(list);
        item.pszText = win32_string(wide_key.data());
        const auto row = SendMessageW(list, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));
        item.iSubItem = 1;
        item.pszText = win32_string(wide_value.data());
        SendMessageW(list, LVM_SETITEMTEXTW, row, reinterpret_cast<LPARAM>(&item));
    }

    const bool can_sign = controller_.can_sign();
    EnableWindow(GetDlgItem(dialog, IDC_PROPERTIES_GENERATE), can_sign);
    EnableWindow(GetDlgItem(dialog, IDC_PROPERTIES_EXPIRY), can_sign);
    EnableWindow(GetDlgItem(dialog, IDC_PROPERTIES_COPY_URL), !controller_.link_url().empty());
}

void PropertiesDialog::copy(HWND dialog, int control)
{
    const auto edit = GetDlgItem(dialog, control);
    const auto length = GetWindowTextLengthW(edit);
    if (!length)
        return;
    std::u16string text(static_cast<std::size_t>(length) + 1, u'\0');
    GetWindowTextW(edit, win32_string(text.data()), static_cast<int>(text.size()));
    const auto bytes = text.size() * sizeof(char16_t);
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory)
        throw std::runtime_error("Cannot allocate clipboard text.");
    const auto buffer = GlobalLock(memory);
    if (!buffer)
    {
        GlobalFree(memory);
        throw std::runtime_error("Cannot access clipboard text.");
    }
    std::memcpy(buffer, text.data(), bytes);
    GlobalUnlock(memory);
    if (!OpenClipboard(dialog))
    {
        GlobalFree(memory);
        throw std::runtime_error("Cannot open the clipboard. Try again.");
    }
    const bool copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
    CloseClipboard();
    if (!copied)
    {
        GlobalFree(memory);
        throw std::runtime_error("Cannot copy text to the clipboard.");
    }
}

void PropertiesDialog::poll(HWND dialog)
{
    const auto result = controller_.poll();
    if (result.properties_changed || result.link_changed)
        update(dialog);
    if (result.ready_to_close)
        EndDialog(dialog, IDCANCEL);
}

void PropertiesDialog::close(HWND dialog)
{
    // Keep the dialog and SDK alive until cancellation finishes, while pumping UI messages.
    controller_.request_close();
    SetWindowTextW(dialog, win32_string(u"S3 Properties - Closing..."));
    EnableWindow(GetDlgItem(dialog, IDCANCEL), FALSE);
    update(dialog);
    poll(dialog);
}

INT_PTR CALLBACK PropertiesDialog::dialog_proc(HWND dialog, UINT message, WPARAM wparam,
                                               LPARAM lparam)
{
    auto* state = reinterpret_cast<PropertiesDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    try
    {
        if (message == WM_INITDIALOG)
        {
            state = reinterpret_cast<PropertiesDialog*>(lparam);
            SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
            const auto list = GetDlgItem(dialog, IDC_PROPERTIES_TAGS);
            ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
            RECT bounds{};
            GetClientRect(list, &bounds);
            LVCOLUMNW column{};
            column.mask = LVCF_TEXT | LVCF_WIDTH;
            column.cx = (bounds.right - bounds.left) / 3;
            column.pszText = win32_string(const_cast<char16_t*>(u"Key"));
            SendMessageW(list, LVM_INSERTCOLUMNW, 0, reinterpret_cast<LPARAM>(&column));
            column.cx = (bounds.right - bounds.left) * 2 / 3 - GetSystemMetrics(SM_CXVSCROLL);
            column.pszText = win32_string(const_cast<char16_t*>(u"Value"));
            SendMessageW(list, LVM_INSERTCOLUMNW, 1, reinterpret_cast<LPARAM>(&column));
            for (const auto expiry : {u"15 minutes", u"1 hour", u"24 hours"})
            {
                SendDlgItemMessageW(dialog, IDC_PROPERTIES_EXPIRY, CB_ADDSTRING, 0,
                                    reinterpret_cast<LPARAM>(expiry));
            }
            SendDlgItemMessageW(dialog, IDC_PROPERTIES_EXPIRY, CB_SETCURSEL,
                                static_cast<WPARAM>(default_link_expiry_index), 0);
            state->update(dialog);
            if (!SetTimer(dialog, 1, 50, nullptr))
                throw std::runtime_error("Cannot start the properties timer.");
            PostMessageW(dialog, start_loading, 0, 0);
            return TRUE;
        }
        if (!state)
            return FALSE;
        if (message == start_loading && !state->controller_.is_closing())
        {
            RedrawWindow(dialog, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
            state->controller_.start_loading();
            state->update(dialog);
            state->poll(dialog);
            return TRUE;
        }
        if (message == WM_TIMER && wparam == 1)
        {
            state->poll(dialog);
            return TRUE;
        }
        if (message == WM_CLOSE ||
            (message == WM_COMMAND && (LOWORD(wparam) == IDCANCEL || LOWORD(wparam) == IDOK)))
        {
            state->close(dialog);
            return TRUE;
        }
        if (message == WM_COMMAND)
        {
            switch (LOWORD(wparam))
            {
            case IDC_PROPERTIES_COPY_ADDRESS:
                try
                {
                    state->copy(dialog, IDC_PROPERTIES_ADDRESS);
                }
                catch (const std::exception& error)
                {
                    MessageBoxW(dialog, win32_string(to_utf16(error.what()).c_str()),
                                win32_string(u"S3 Properties"), MB_OK | MB_ICONWARNING);
                }
                return TRUE;
            case IDC_PROPERTIES_COPY_URL:
                try
                {
                    state->copy(dialog, IDC_PROPERTIES_URL);
                    state->controller_.set_link_status("Link copied.");
                }
                catch (const std::exception& error)
                {
                    state->controller_.set_link_status(error.what());
                }
                set_text(dialog, IDC_PROPERTIES_LINK_STATUS, state->controller_.link_status());
                return TRUE;
            case IDC_PROPERTIES_EXPIRY:
                if (HIWORD(wparam) == CBN_SELCHANGE)
                {
                    state->controller_.clear_link();
                    state->update(dialog);
                }
                return TRUE;
            case IDC_PROPERTIES_GENERATE:
            {
                const auto selected =
                    SendDlgItemMessageW(dialog, IDC_PROPERTIES_EXPIRY, CB_GETCURSEL, 0, 0);
                if (state->controller_.start_signing(selected))
                    state->update(dialog);
                return TRUE;
            }
            case IDC_PROPERTIES_UNREGISTER:
                if (state->controller_.unregister())
                    state->close(dialog);
                else
                    state->update(dialog);
                return TRUE;
            }
        }
    }
    catch (const std::exception& error)
    {
        set_text(dialog, IDC_PROPERTIES_DETAILS, error.what());
        SetDlgItemTextW(dialog, IDC_PROPERTIES_TAG_STATUS, win32_string(u"Properties unavailable."));
    }
    return FALSE;
}

void PropertiesDialog::show(HWND owner)
{
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES};
    if (!InitCommonControlsEx(&controls))
        throw std::runtime_error("Cannot initialize the properties controls.");

    INT_PTR result{};
    try
    {
        result = DialogBoxParamW(reinterpret_cast<HINSTANCE>(&__ImageBase),
                                 MAKEINTRESOURCEW(IDD_PROPERTIES), owner, dialog_proc,
                                 reinterpret_cast<LPARAM>(this));
    }
    catch (...)
    {
        controller_.finish_work();
        throw;
    }
    controller_.finish_work();
    if (result == -1)
        throw std::runtime_error("Cannot open the Properties dialog.");
}

} // namespace s3cmd
