# SPDX-License-Identifier: Apache-2.0
# Provenance: plan.md §2, ADR-5, §4 Phase 4. No GPL-3.0 sources.
#
# ndk/ — libandroid.so, ANativeWindow, ALooper, AAssetManager; and the in-process bionic linker
# loader (bionic_runtime) that loads app lib/<abi>/*.so into the glibc host process (Stage 0b,
# docs/ndk-scope.md). Staged to Phase 4; Java-only apps ship without it.
#
# bionic_runtime.cpp is built -fno-stack-protector: it swaps the thread pointer (%fs on x86_64)
# between glibc and bionic, and the stack canary lives at %fs:0x28 — a mid-function %fs change
# would false-fail the check. The swap is confined to this TU.
# jni_dep (when a JDK is present) provides jni.h for the JNIEnv/JavaVM boundary trampolines.
# dl: dlsym and dlvsym, in libdl before glibc 2.34.
# bionic_runtime.cpp calls pthread_* (glibc before 2.34 keeps them in libpthread).
ndk_deps = [fmt_dep, cxx.find_library('dl', required : false), dependency('threads')]
if have_jni
  ndk_deps += jni_dep
endif

# Per-thread attach builds a bionic TCB by hand, which needs bionic's INTERNAL struct layout.
# Measure it from the headers of the bionic we stage rather than hand-copying structs that drift
# (a moved field would not fail a build — it would corrupt the TCB). See
# tools/gen-bionic-offsets.sh + docs/ndk-scope.md. Where the layout comes from:
#   -Dbionic_offsets=<file>   that header, made by the script where the AOSP tree is. Nothing
#                             on this machine is read. For a4l built apart from the tree its
#                             bionic is staged from.
#   otherwise                 the script, at build time, from $ACL_AOSP_ROOT. Unset, or with
#                             no usable tree there, it writes
#                             ACL_BIONIC_OFFSETS_AVAILABLE 0 and attach compiles out; with
#                             -Dbionic_attach=enabled that is an error and not a quiet loss.
#   -Dbionic_attach=disabled  no layout, and no tree looked at.
bionic_attach = get_option('bionic_attach')
bionic_offsets_file = get_option('bionic_offsets')
bionic_for = host_machine.cpu_family() == 'aarch64' ? 'AARCH64' : 'X86_64'
if bionic_attach.disabled()
  if bionic_offsets_file != ''
    error('-Dbionic_offsets is given and -Dbionic_attach is disabled')
  endif
  bionic_offsets_h = custom_target(
    'bionic-offsets-h',
    output : 'bionic_offsets.h',
    command : [files('../../tools/gen-bionic-offsets.sh'), '--disabled', '@OUTPUT@',
               host_machine.cpu_family()],
    build_by_default : true,
  )
  summary({'bionic thread attach' : 'disabled'})
elif bionic_offsets_file != ''
  if not fs.is_file(bionic_offsets_file)
    error('-Dbionic_offsets=' + bionic_offsets_file + ': no such file')
  endif
  _offsets = fs.read(bionic_offsets_file)
  if not _offsets.contains('#define ACL_BIONIC_OFFSETS_AVAILABLE 1')
    error('-Dbionic_offsets=' + bionic_offsets_file
      + ': not a header with offsets (ACL_BIONIC_OFFSETS_AVAILABLE 1); make it with tools/gen-bionic-offsets.sh --require')
  endif
  if not _offsets.contains('#define ACL_BIONIC_OFFSETS_FOR_' + bionic_for + ' 1')
    error('-Dbionic_offsets=' + bionic_offsets_file + ': not measured for '
      + host_machine.cpu_family() + ' by this checkout\'s tools/gen-bionic-offsets.sh (no ACL_BIONIC_OFFSETS_FOR_'
      + bionic_for + ')')
  endif
  bionic_offsets_h = configure_file(
    input : bionic_offsets_file,
    output : 'bionic_offsets.h',
    copy : true,
  )
  summary({'bionic thread attach' : 'offsets from ' + bionic_offsets_file})
else
  if bionic_attach.enabled()
    # Measured once here as well, so that a tree that is not there stops the configure
    # with the reason, and not the build some minutes in.
    _try = run_command(files('../../tools/gen-bionic-offsets.sh'), '--require',
                       meson.current_build_dir() / 'bionic_offsets.check.h',
                       host_machine.cpu_family(), check : false)
    if _try.returncode() != 0
      error('-Dbionic_attach=enabled: ' + _try.stderr().strip())
    endif
  endif
  bionic_offsets_h = custom_target(
    'bionic-offsets-h',
    output : 'bionic_offsets.h',
    command : [files('../../tools/gen-bionic-offsets.sh')]
              + (bionic_attach.enabled() ? ['--require'] : [])
              + ['@OUTPUT@', host_machine.cpu_family()],
    depend_files : files('../../tools/bionic_offsets_probe.cpp'),
    build_by_default : true,
  )
  summary({'bionic thread attach' : bionic_attach.enabled()
    ? 'required; offsets measured at build time from $ACL_AOSP_ROOT'
    : 'if $ACL_AOSP_ROOT has a built tree (measured at build time)'})
endif

acl_ndk = static_library(
  'acl_ndk',
  files('ndk.cpp', 'bionic_runtime.cpp', 'lib_image.cpp', 'native_bind.cpp', 'webview_functor_vk.cpp') + [bionic_offsets_h],
  include_directories : [config_inc, core_inc],
  dependencies : ndk_deps,
  cpp_args : ['-fno-stack-protector'],
)
module_libs += acl_ndk

# Dev tool: load a bionic .so in-process and call a symbol (or the --boundary / --jni / --realvm /
# --thread self-tests), to verify the loader end to end. Needs a staged bionic runtime at run time
# (ACL_BIONIC_LINKER/_SYSROOT/_STUB); build always. tests/integration/run_ndk_attach_test.py drives
# --thread.
# The probe's --realvm self-test calls JNI_CreateJavaVM directly, so this standalone tool
# links libjvm (jvm_link_dep). The a4l binary never does — it dlopens libjvm with RTLD_LOCAL.
# A cross build has no libjvm for the target; the probe is then built without --realvm.
ndk_probe_exe = executable(
  'acl-ndk-probe',
  files('ndk_probe_main.cpp'),
  include_directories : [config_inc, core_inc],
  link_with : [acl_ndk, acl_pkg, acl_log],
  dependencies : ndk_deps + (have_jni ? [jvm_link_dep] : []),
  cpp_args : have_libjvm ? ['-DACL_NDK_PROBE_REALVM=1'] : [],
  install : false,
  build_rpath : a4l_lib_rpath,
)
