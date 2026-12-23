# SPDX-License-Identifier: Apache-2.0
# Provenance: plan.md §2 (svc/ in-process hub), ADR-3; ModemManager's D-Bus API mapped to
# android.telephony.TelephonyManager. No GPL-3.0 sources.
#
# svc/modem — the host's mobile modem, from ModemManager. The D-Bus half is gated on
# ACL_HAVE_SDBUS inside the module; without it there is no modem.
modem_lib = static_library(
  'acl_svc_modem',
  files('call_keeper.cpp', 'modem_backend.cpp', 'modem_jni.cpp', 'modem_state.cpp'),
  include_directories : [config_inc, core_inc],
  dependencies : [fmt_dep, jni_dep] + (have_modem ? [sdbus_dep] : []),
)
module_libs += modem_lib

# Dev tool: prints the modem as an app would see it.
modem_probe = executable(
  'acl-modem-probe',
  files('modem_probe_main.cpp'),
  include_directories : [config_inc, core_inc],
  link_with : [modem_lib, acl_log],
  dependencies : [fmt_dep, dependency('threads')] + (have_modem ? [sdbus_dep] : []),
  install : false,
  build_rpath : a4l_lib_rpath,
)
