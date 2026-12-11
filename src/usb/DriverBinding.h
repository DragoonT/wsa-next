// WSA-Next © 2026 Marek Wesołowski - wesmar
#pragma once
#include "support/Common.h"
#include "usb/Device.h"

namespace WN::Usb {

bool HasDriverBackup(const Device& device);
// Called only for an explicitly selected external device. SetupAPI chooses from compatible
// inbox packages already signed for that device; this never creates a catalog or adds a driver.
Result<> SwitchDriver(const Device& device);
Result<> RestoreDriver(const Device& device);

}  // namespace WN::Usb
