project('goodix-521d', 'c', 'cpp',
  version: '0.1.0',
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
