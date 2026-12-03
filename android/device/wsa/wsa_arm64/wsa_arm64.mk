# WSA-Next © 2026 Marek Wesołowski - wesmar
# Android 15 system images for the Windows Subsystem for Android 2407 host on Windows on ARM.
# Everything but the processor is shared with the x86_64 product (wsa_common.mk). ARM apps run
# natively here, so there is no Houdini and no ndk_translation; the HALs, services and init
# files of device/wsa/wsa_x86_64 are built from source for ARM64 the same way.

# Read by the private integration layer (vendor/wsa/wsa-vendor.mk) to pick Microsoft's ARM64 files.
WSA_ARCH := arm64

$(call inherit-product, device/wsa/wsa_x86_64/wsa_common.mk)

PRODUCT_NAME := wsa_arm64
PRODUCT_DEVICE := wsa_arm64
