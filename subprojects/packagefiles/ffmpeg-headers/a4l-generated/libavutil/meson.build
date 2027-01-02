# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l build file. No GPL-3.0 sources.
configure_file(
  output : 'avconfig.h',
  configuration : {
    'AV_HAVE_BIGENDIAN' : (host_machine.endian() == 'big').to_int(),
    'AV_HAVE_FAST_UNALIGNED' : 0,
  },
)
