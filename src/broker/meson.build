# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l design (#155). No GPL-3.0 sources.
#
# broker/ — the app broker: `a4l broker`, which apps of one user register with
# to call each other's services over Binder links, and the registration
# `a4l run` does when ACL_BROKER is set.
broker_lib = static_library(
  'acl_broker',
  files(
    'account_owners.cpp',
    'broker.cpp',
    'bus_name.cpp',
    'installed.cpp',
    'launch.cpp',
    'refresh.cpp',
    'sms_keeper.cpp',
    'uid_registry.cpp',
  ),
  include_directories : [config_inc, core_inc],
  # sdbus_dep, where there is one: the broker's name on the session bus (bus_name.cpp).
  dependencies : [fmt_dep, sdbus_dep],
)
module_libs += broker_lib
