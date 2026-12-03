// WSA-Next © 2026 Marek Wesołowski - wesmar
// Windows Hello user verification through WinRT UserConsentVerifier (fingerprint, face or PIN).
#pragma once
#include <stop_token>
#include <string>
#include <string_view>

namespace WN::Bio {

enum class HelloStatus {
    Available,
    DeviceNotPresent,
    NotConfigured,
    DisabledByPolicy,
    DeviceBusy,
    Error,
};

enum class VerifyResult {
    Verified,
    Canceled,
    NotAvailable,
    Busy,
    Failed,
};

// Queries whether Windows Hello is configured for the current interactive Windows user.
HelloStatus CheckAvailability();

// Short human-readable description of a HelloStatus (CLI diagnostics and logs).
std::wstring StatusText(HelloStatus status);

// Prompts the current Windows user with the native Windows Hello dialog (fingerprint / PIN / face)
// and waits for the answer; a stop request on `cancel` closes the dialog (result Canceled).
// From an elevated process the dialog is shown by a helper running with the user's own token
// (RunVerifyHelper): Windows Hello Face fails for elevated callers (#27).
VerifyResult RequestVerification(std::wstring_view message, std::stop_token cancel = {});

// Whether RequestVerification shows the dialog through the helper here (diagnostics: hello --test).
bool VerifiesThroughHelper();

// The helper's side ("WSA-Next.exe hello-verify <event> <prompt>"): shows the dialog in this process,
// closes it when the named event is set, and returns the VerifyResult as the exit code.
int RunVerifyHelper(std::wstring_view cancelEvent, std::wstring_view message);

}  // namespace WN::Bio
