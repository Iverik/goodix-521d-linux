project('goodix-521d', 'c', 'cpp',
  version: '0.1.1',
  meson_version: '>= 1.0',
  default_options: ['c_std=gnu11', 'cpp_std=c++17', 'warning_level=2', 'werror=true'])

glib = dependency('glib-2.0')
gio = dependency('gio-2.0')
gusb = dependency('gusb')
ssl = dependency('libssl')
crypto = dependency('libcrypto')

core = static_library('g521d-core',
  'src/g521d-proto.c',
  'src/g521d-session.c',
  dependencies: [glib, gio, gusb, ssl, crypto],
  gnu_symbol_visibility: 'hidden',
  pic: true)
core_dep = declare_dependency(link_with: core,
  include_directories: include_directories('src'),
  dependencies: [glib, gio, gusb, ssl, crypto])

executable('g521d-capture', 'tools/g521d-capture.c', dependencies: core_dep)

test('proto', executable('test-proto', 'tests/test-proto.c', dependencies: core_dep))
# OpenCV: Ubuntu ships opencv4.pc only in the libopencv-dev metapackage, so
# link the three modules we use directly.
cpp = meson.get_compiler('cpp')
opencv = declare_dependency(
  include_directories: include_directories('/usr/include/opencv4', is_system: true),
  dependencies: [cpp.find_library('opencv_core'), cpp.find_library('opencv_imgproc'),
                 cpp.find_library('opencv_features2d'), cpp.find_library('opencv_calib3d')])

match = static_library('g521d-match', 'src/g521d-match.cpp',
  dependencies: [glib, opencv], gnu_symbol_visibility: 'hidden', pic: true)
match_dep = declare_dependency(link_with: match,
  include_directories: include_directories('src'), dependencies: [glib, opencv])

executable('g521d-eval', 'tools/g521d-eval.c', dependencies: match_dep,
  link_language: 'cpp')

executable('g521d-calibrate', 'tools/g521d-calibrate.c',
  dependencies: [core_dep, match_dep], link_language: 'cpp')

# The libfprint TOD module. Install with scripts/install.sh; test in isolation
# with scripts/fp-example.sh.
tod = dependency('libfprint-2-tod-1')
shared_module('fprint-goodix521d', 'src/drv-goodix521d.c',
  name_prefix: 'lib',  # loader only picks up lib*.so
  dependencies: [core_dep, match_dep, tod, dependency('libfprint-2'),
                 dependency('gmodule-2.0')],
  link_language: 'cpp',
  c_args: ['-DG_LOG_DOMAIN="libfprint-goodix521d"'],
  gnu_symbol_visibility: 'hidden',
  # never unload: GTypes registered here and library threads must outlive
  # libfprint's dlclose() at context teardown
  link_args: ['-Wl,-z,nodelete'],
  # not installed by meson: scripts/install.sh puts it under /usr/local so the
  # distro's TOD directory is never touched
  install: false)

# Pairing (erase / key write / reflash). Deliberately NOT linked into the
# libfprint module: fprintd never gets these code paths.
pair = static_library('g521d-pair', 'src/g521d-pair.c', dependencies: core_dep,
  gnu_symbol_visibility: 'hidden')
pair_dep = declare_dependency(link_with: pair, dependencies: core_dep)
executable('g521d-pair', 'tools/g521d-pair.c', dependencies: pair_dep)

test('pair', executable('test-pair', 'tests/test-pair.c', dependencies: pair_dep),
  env: {'G521D_FW_IMAGE': meson.project_source_root() /
        'firmware/GFUSB_GM168SEC_APP_10034.bin'})
test('fuzz', executable('test-fuzz', 'tests/test-fuzz.c',
  dependencies: [core_dep, match_dep], link_language: 'cpp'),
  timeout: 300)
