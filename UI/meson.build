project('helm', 'c',
  version: '0.1.0',
  license: 'MIT',
  meson_version: '>=0.60.0',
  default_options: ['c_std=c11', 'warning_level=2', 'werror=false'])

cc = meson.get_compiler('c')

# wlroots 0.17 ships as "wlroots"; 0.18 as "wlroots-0.18".
wlroots = dependency(['wlroots-0.18', 'wlroots'], version: ['>=0.17.0', '<0.19.0'])
wayland_server = dependency('wayland-server')
wayland_protos = dependency('wayland-protocols', version: '>=1.32')
xkbcommon = dependency('xkbcommon')
cairo = dependency('cairo')
libdrm = dependency('libdrm')
pixman = dependency('pixman-1')
libm = cc.find_library('m', required: false)

wayland_scanner = find_program('wayland-scanner')
xdg_shell_xml = wayland_protos.get_variable('pkgdatadir') / 'stable/xdg-shell/xdg-shell.xml'

xdg_shell_h = custom_target('xdg-shell-protocol.h',
  input: xdg_shell_xml,
  output: 'xdg-shell-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'])

executable('helm',
  ['src/helm.c', xdg_shell_h],
  dependencies: [wlroots, wayland_server, xkbcommon, cairo, libdrm, pixman, libm],
  install: true)

install_data('data/helm.conf', install_dir: get_option('sysconfdir') / 'helm')
install_data('data/helm.desktop', install_dir: get_option('datadir') / 'wayland-sessions')
