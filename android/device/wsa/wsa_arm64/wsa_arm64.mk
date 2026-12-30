# WSA-Next © 2026 Marek Wesołowski - wesmar
# Android 15 system images for the Windows Subsystem for Android 2407 host on Windows on ARM.
# Everything but the processor is shared with the x86_64 product (wsa_common.mk). ARM apps run
# natively here, so there is no Houdini and no ndk_translation; the HALs, services and init
# files of device/wsa/wsa_x86_64 are built from source for ARM64 the same way.

# Read by the private integration layer (vendor/wsa/wsa-vendor.mk) to pick Microsoft's ARM64 files.
WSA_ARCH := arm64

$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit.mk)
$(call inherit-product, device/wsa/wsa_x86_64/wsa_common.mk)

# 64-bit only, unless the user turns 32-bit ARM apps on and the processor runs them: then init sets
# these properties to both (system/core patch 0008), which it decides at every start. Snapdragon X
# (Qualcomm Oryon) runs no 32-bit ARM code, and Microsoft's vendor image runs
# /vendor/bin/boringssl_self_test32 in early-init whenever ro.product.cpu.abilist32 is set, with
# reboot_on_failure: the VM restarted a second after /metadata (#24). The vendor's build.prop says
# zygote64_32 and lists 32-bit ABIs; product properties are read last and override it, and an explicit
# ro.product.cpu.abilist stops init from deriving abilist32 from the vendor's.
PRODUCT_PRODUCT_PROPERTIES += \
    ro.zygote=zygote64 \
    ro.product.cpu.abilist=arm64-v8a \
    ro.product.cpu.abilist64=arm64-v8a
# The two media services AOSP would build 32-bit next to a 32-bit second architecture stay 64-bit
# (frameworks/av patch 0007), and there is no OMX service, as in AOSP's 64-bit only products.
$(call soong_config_set_bool,wsa,media_servers_64_bit,true)
TARGET_SUPPORTS_OMX_SERVICE := false
# Android got to the end of a start with 32-bit ARM apps: init's count of the ones that did not is over.
PRODUCT_COPY_FILES += \
    device/wsa/wsa_arm64/init/init.wsa-arm32.rc:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/init/init.wsa-arm32.rc
# ART's first-boot compilation runs dex2oat32 on a device with a 32-bit ABI in its build, and
# that cannot start on Oryon either (28 art_exec tombstones in #24). dex2oat64 compiles for both.
PRODUCT_PRODUCT_PROPERTIES += \
    dalvik.vm.dex2oat64.enabled=true

# Video encoders that take their pictures from a surface (Android Auto, screen recorders) are Codec2
# ones here. This image has neither Codec2's own input surface nor the OMX service CCodec asks next,
# and CCodec then calls through a null pointer. With -1 it uses its built-in source, as other
# Android 15 devices do (#322). On x86_64 the encoders are OMX and need nothing.
PRODUCT_PRODUCT_PROPERTIES += \
    debug.stagefright.c2inputsurface=-1

# Microsoft's vendor image has only a 32-bit audio HAL service (its 64-bit HAL libraries are
# there). init restarted it, killed audioserver with it, and system_server aborted without
# audioserver (#24). AOSP's service built 64-bit for VNDK 33 (device/wsa/wsa_arm64/audio)
# replaces it in the vendor disk when the release is packaged (android/tools/package-release.sh
# --arch arm64); it loads the HALs by name.
PRODUCT_PACKAGES += \
    android.hardware.audio.service.wsa64

PRODUCT_NAME := wsa_arm64
PRODUCT_DEVICE := wsa_arm64
