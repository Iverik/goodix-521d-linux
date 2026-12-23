project('goodix-521d', 'c',
  version: '0.1.2',
  meson_version: '>= 1.0',
  default_options: ['c_std=gnu11', 'warning_level=2', 'werror=true'])

glib = dependency('glib-2.0')
gio = dependency('gio-2.0')
gusb = dependency('gusb')
ssl = dependency('libssl')
crypto = dependency('libcrypto')
libm = meson.get_compiler('c').find_library('m', required: false)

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

# Compares images pixel by pixel: about three times slower without
# vectorisation, so optimised in debug builds too.
match = static_library('g521d-match', 'src/g521d-match.c',
  dependencies: [glib, libm], override_options: ['optimization=3'],
  gnu_symbol_visibility: 'hidden', pic: true)
match_dep = declare_dependency(link_with: match,
  include_directories: include_directories('src'), dependencies: [glib, libm])

executable('g521d-eval', 'tools/g521d-eval.c', dependencies: match_dep)

executable('g521d-calibrate', 'tools/g521d-calibrate.c',
  dependencies: [core_dep, match_dep])

# The libfprint TOD module. Install with scripts/install.sh; test in isolation
# with scripts/fp-example.sh.
tod = dependency('libfprint-2-tod-1')
shared_module('fprint-goodix521d', 'src/drv-goodix521d.c',
  name_prefix: 'lib',  # loader only picks up lib*.so
  dependencies: [core_dep, match_dep, tod, dependency('libfprint-2'),
                 dependency('gmodule-2.0')],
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
  dependencies: [core_dep, match_dep]),
  timeout: 300)
test('match', executable('test-match', 'tests/test-match.c',
  dependencies: [match_dep]))
