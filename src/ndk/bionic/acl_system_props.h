// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. No GPL-3.0 sources.
//
// The system properties a4l reports. Read by the runtime, which sets them for
// android.os.SystemProperties, and by a4l's libandroid.so, which answers an
// app's native __system_property_* calls from them. One table, so Java and
// native code in the same app read the same Build.VERSION.SDK_INT.
//
// Plain C: this is compiled for the host (C++) and for bionic (C).
//
// The build identity is a4l's own and says what it is: an engineering build
// with test keys of the AOSP release its framework is built from, as a custom
// build of Android describes itself. It names no certified device. Google's
// check-in is sent these; all-placeholder names and a build date of 1970 gave
// it nothing to tell a4l from a broken device.
#ifndef ACL_NDK_BIONIC_ACL_SYSTEM_PROPS_H_
#define ACL_NDK_BIONIC_ACL_SYSTEM_PROPS_H_

struct acl_system_prop {
  const char* key;
  const char* value;
};

// The ABIs are the host's, in the order a4l picks an APK's native libraries
// (Apk::host_abi_candidates). An app reads them to choose its code: Zoom on an
// arm64 host that reported x86_64 warned that it would soon need an ARM device.
#if defined(__aarch64__)
#define ACL_PROP_ABILIST "arm64-v8a,armeabi-v7a,armeabi"
#define ACL_PROP_ABILIST64 "arm64-v8a"
#define ACL_PROP_ABILIST32 "armeabi-v7a,armeabi"
#elif defined(__x86_64__)
#define ACL_PROP_ABILIST "x86_64,x86"
#define ACL_PROP_ABILIST64 "x86_64"
#define ACL_PROP_ABILIST32 "x86"
#elif defined(__i386__)
#define ACL_PROP_ABILIST "x86"
#define ACL_PROP_ABILIST64 ""
#define ACL_PROP_ABILIST32 "x86"
#elif defined(__arm__)
#define ACL_PROP_ABILIST "armeabi-v7a,armeabi"
#define ACL_PROP_ABILIST64 ""
#define ACL_PROP_ABILIST32 "armeabi-v7a,armeabi"
#else
#error "acl_system_props.h: no ABI list for this architecture"
#endif

// The product and its first ABI: one product per architecture, as AOSP names
// its own (aosp_arm64).
#if defined(__aarch64__)
#define ACL_PROP_PRODUCT "a4l_arm64"
#define ACL_PROP_ABI "arm64-v8a"
#elif defined(__x86_64__)
#define ACL_PROP_PRODUCT "a4l_x86_64"
#define ACL_PROP_ABI "x86_64"
#elif defined(__i386__)
#define ACL_PROP_PRODUCT "a4l_x86"
#define ACL_PROP_ABI "x86"
#else
#define ACL_PROP_PRODUCT "a4l_arm"
#define ACL_PROP_ABI "armeabi-v7a"
#endif

// The AOSP release the framework and ART are built from (android-13.0.0_r84):
// its build id, security patch level and that level's date. They change with
// the AOSP branch, not with a4l's version.
#define ACL_PROP_BUILD_ID "TQ3A.230805.001.S2"
#define ACL_PROP_SECURITY_PATCH "2023-08-05"
#define ACL_PROP_BUILD_DATE_UTC "1691193600"  // 2023-08-05 00:00 UTC
#define ACL_PROP_BUILD_DATE "Sat Aug  5 00:00:00 UTC 2023"
// The revision of this identity: raised when a value an app or a server may
// have recorded changes.
#define ACL_PROP_INCREMENTAL "1"
#define ACL_PROP_BRAND "Android-4-Linux"
#define ACL_PROP_DEVICE "a4l"
// brand/product/device:release/id/incremental:type/tags, as AOSP makes it.
#define ACL_PROP_FINGERPRINT                                       \
  ACL_PROP_BRAND "/" ACL_PROP_PRODUCT "/" ACL_PROP_DEVICE          \
                 ":13/" ACL_PROP_BUILD_ID "/" ACL_PROP_INCREMENTAL \
                 ":eng/test-keys"

static const struct acl_system_prop kAclSystemProps[] = {
    {"ro.product.cpu.abilist", ACL_PROP_ABILIST},
    {"ro.product.cpu.abilist64", ACL_PROP_ABILIST64},
    {"ro.product.cpu.abilist32", ACL_PROP_ABILIST32},
    // No camera service: camera2's CameraManager has no cameras, and does not
    // look for one. A host camera is there through android.hardware.Camera.
    {"config.disable_cameraservice", "true"},
    // Shared memory is a memfd, never /dev/ashmem. Chromium asks this property
    // which of the two a region may be: below 202604 it asks the ashmem driver
    // about each, and aborts where there is none.
    {"ro.vendor.api_level", "202604"},
    {"ro.build.version.sdk", "33"},
    {"ro.build.version.release", "13"},
    {"ro.build.version.codename", "REL"},
    {"ro.build.version.incremental", ACL_PROP_INCREMENTAL},
    {"ro.build.version.all_codenames", "REL"},
    {"ro.build.version.known_codenames", "REL"},
    {"ro.build.version.preview_sdk", "0"},
    {"ro.build.version.preview_sdk_fingerprint", "REL"},
    {"ro.build.version.min_supported_target_sdk", "0"},
    {"ro.build.version.security_patch", ACL_PROP_SECURITY_PATCH},
    {"ro.build.id", ACL_PROP_BUILD_ID},
    {"ro.build.display.id", ACL_PROP_PRODUCT
     "-eng 13 " ACL_PROP_BUILD_ID " " ACL_PROP_INCREMENTAL " test-keys"},
    {"ro.build.description", ACL_PROP_PRODUCT
     "-eng 13 " ACL_PROP_BUILD_ID " " ACL_PROP_INCREMENTAL " test-keys"},
    {"ro.build.type", "eng"},
    {"ro.build.tags", "test-keys"},
    {"ro.build.flavor", ACL_PROP_PRODUCT "-eng"},
    {"ro.build.date.utc", ACL_PROP_BUILD_DATE_UTC},
    {"ro.build.host", ACL_PROP_DEVICE},
    {"ro.build.user", ACL_PROP_DEVICE},
    {"ro.build.fingerprint", ACL_PROP_FINGERPRINT},
    {"ro.product.name", ACL_PROP_PRODUCT},
    {"ro.product.device", ACL_PROP_DEVICE},
    {"ro.product.board", ACL_PROP_DEVICE},
    {"ro.product.brand", ACL_PROP_BRAND},
    {"ro.product.model", ACL_PROP_DEVICE},
    {"ro.product.manufacturer", ACL_PROP_BRAND},
    {"ro.hardware", ACL_PROP_DEVICE},
    // What AOSP reports where the boot loader states no version.
    {"ro.bootloader", "unknown"},
    // The rest of what AOSP's build writes (build/make/tools/buildinfo.sh and
    // core/sysprop.mk): the same keys, and the system partition's copies, which
    // Build.getFingerprintedPartitions() and newer apps read.
    {"ro.build.date", ACL_PROP_BUILD_DATE},
    {"ro.build.product", ACL_PROP_DEVICE},
    {"ro.build.version.release_or_codename", "13"},
    {"ro.build.version.release_or_preview_display", "13"},
    {"ro.build.version.base_os", ""},
    {"ro.build.characteristics", "default"},
    {"ro.product.cpu.abi", ACL_PROP_ABI},
    {"ro.product.system.brand", ACL_PROP_BRAND},
    {"ro.product.system.device", ACL_PROP_DEVICE},
    {"ro.product.system.manufacturer", ACL_PROP_BRAND},
    {"ro.product.system.model", ACL_PROP_DEVICE},
    {"ro.product.system.name", ACL_PROP_PRODUCT},
    {"ro.system.build.date", ACL_PROP_BUILD_DATE},
    {"ro.system.build.date.utc", ACL_PROP_BUILD_DATE_UTC},
    {"ro.system.build.fingerprint", ACL_PROP_FINGERPRINT},
    {"ro.system.build.id", ACL_PROP_BUILD_ID},
    {"ro.system.build.tags", "test-keys"},
    {"ro.system.build.type", "eng"},
    {"ro.system.build.version.incremental", ACL_PROP_INCREMENTAL},
    {"ro.system.build.version.release", "13"},
    {"ro.system.build.version.release_or_codename", "13"},
    {"ro.system.build.version.sdk", "33"},
    {"ro.secure", "0"},
    {"ro.debuggable", "1"},
    {"ro.dalvik.vm.native.bridge", "0"},
};

#endif  // ACL_NDK_BIONIC_ACL_SYSTEM_PROPS_H_
