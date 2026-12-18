# SPDX-License-Identifier: Apache-2.0
# Provenance: plan.md §2, ADR-3, §4 Phase 3; §A01.2 (svc/car). No GPL-3.0 sources.
#
# svc/ — in-process (Binder-less) service hub: ActivityManager, WindowManager,
# PackageManager, Clipboard, SharedPreferences, ContentResolver, notifications.
svc_sources = files('svc.cpp')

# The host D-Bus backends (ConnectivityManager, NotificationManager, the media session, battery,
# Bluetooth, storage, day/night, NSD, Share). The D-Bus half of each is gated on ACL_HAVE_SDBUS
# inside the module, so they build without sdbus-c++ too and their natives are bound either
# way: a framework class that calls one then gets the offline answer, not an
# UnsatisfiedLinkError. Each is its own static lib; some have a dev probe tool.
subdir('net')
subdir('notify')
subdir('battery')
subdir('modem')
subdir('bluetooth')
subdir('storage')
subdir('appearance')
if have_jni
  # svc/mpris: the app's media session as an MPRIS player.
  subdir('mpris')
  # svc/nsd: android.net.nsd.NsdManager over the host mDNS/DNS-SD daemon (Avahi) —
  # browse / resolve / advertise.
  subdir('nsd')
  # svc/share: hand a shared URI (Intent.ACTION_SEND of a URL) to xdg-desktop-portal's OpenURI.
  subdir('share')
endif

# svc/sensor: android.hardware.SensorManager over Linux IIO (sysfs) / synthetic. No D-Bus
# needed (an optional iio-sensor-proxy source would add sdbus later); needs JNI for the
# AclSensorManager seam.
if have_jni
  subdir('sensor')
  # svc/camera: android.hardware.Camera over libcamera (when present; no camera without it).
  subdir('camera')
  # svc/location: android.location.LocationManager over host GeoClue2 (sdbus-c++, when present) or
  # a synthetic fixed point. Needs JNI for the AclLocationManager seam; the GeoClue2 source is
  # gated on sdbus inside the module.
  subdir('location')
  # svc/power: android.os.PowerManager / IThermalService over systemd-logind (session
  # active/idle/lock + inhibitor wake locks), power-profiles-daemon (battery saver) and
  # the kernel thermal zones. The D-Bus half is gated inside the module, so it also
  # builds without sdbus (thermal sysfs + awake defaults).
  subdir('power')
  # svc/keystore: java.security.KeyStore("AndroidKeyStore") key MATERIAL persisted in the login
  # keyring via the freedesktop Secret Service (libsecret). Gated on ACL_HAVE_SECRET inside the
  # module; without libsecret it is the in-memory Null backend. Needs JNI for the KeystoreBridge seam.
  subdir('keystore')
  # svc/permission: whether the app may use a device (the microphone), from the desktop's
  # permission store. The D-Bus half is gated inside the module, so it also builds without
  # sdbus (ACL_ALLOW_DEVICES only). Needs JNI for the HostPermissions seam.
  subdir('permission')
endif

# Automotive vehicle services (svc/car) compile in ONLY under the automotive
# profile, so an OFF build emits zero automotive symbols (CI nm-diff gate, A01.1).
if profile_automotive
  subdir('car')
  svc_sources += svc_car_sources
endif

module_libs += static_library(
  'acl_svc',
  svc_sources,
  include_directories : [config_inc, core_inc],
  dependencies : [fmt_dep],   # via log/log.h
)
