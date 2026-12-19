// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. No GPL-3.0 sources.
//
// The system properties a4l reports. Read by the runtime, which sets them for
// android.os.SystemProperties, and by a4l's libandroid.so, which answers an
// app's native __system_property_* calls from them. One table, so Java and
// native code in the same app read the same Build.VERSION.SDK_INT.
//
// Plain C: this is compiled for the host (C++) and for bionic (C). The values
// are placeholders, not a claim of a real device.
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
    {"ro.build.version.incremental", "acl"},
    {"ro.build.version.all_codenames", "REL"},
    {"ro.build.version.known_codenames", "REL"},
    {"ro.build.version.preview_sdk", "0"},
    {"ro.build.version.preview_sdk_fingerprint", "REL"},
    {"ro.build.version.min_supported_target_sdk", "0"},
    {"ro.build.version.security_patch", "2022-01-01"},
    {"ro.build.id", "acl"},
    {"ro.build.display.id", "acl"},
    {"ro.build.type", "eng"},
    {"ro.build.tags", "test-keys"},
    {"ro.build.flavor", "acl-eng"},
    {"ro.build.date.utc", "0"},
    {"ro.build.host", "acl"},
    {"ro.build.user", "acl"},
    {"ro.build.fingerprint", "acl/acl/acl:13/acl/acl:eng/test-keys"},
    {"ro.product.name", "acl"},
    {"ro.product.device", "acl"},
    {"ro.product.board", "acl"},
    {"ro.product.brand", "acl"},
    {"ro.product.model", "acl"},
    {"ro.product.manufacturer", "acl"},
    {"ro.hardware", "acl"},
    {"ro.bootloader", "acl"},
    {"ro.secure", "0"},
    {"ro.debuggable", "1"},
    {"ro.dalvik.vm.native.bridge", "0"},
};

#endif  // ACL_NDK_BIONIC_ACL_SYSTEM_PROPS_H_
