// USB device selection and guest session lifetime.
#pragma once
#include <Windows.h>

namespace WN::Ui {
[[nodiscard]] bool HasUsbHelper();
[[nodiscard]] bool UsbInBackground();
void CheckUsbBackground(HWND owner);
inline constexpr UINT_PTR kUsbBackgroundTimer = 3;
void ShowUsbDialog(HWND owner);
int UsbMaintenance(bool uninstall);
}  // namespace WN::Ui
