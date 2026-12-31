project('ntr-recomp', 'c', 'cpp',
  version: '0.1.0',
  meson_version: '>=1.3.0',
  default_options: ['cpp_std=c++20', 'warning_level=3', 'build_target=linux'])

fs = import('fs')
assets = configuration_data()
assets.set('CATALOG', fs.read('data/sdk_catalog.json'))
assets.set('YOSHI_CATALOG', fs.read('data/yoshi_ayie_sdk_catalog.json'))
assets.set('SCRIBBLENAUTS_CATALOG', fs.read('data/scribblenauts_bsle_sdk_catalog.json'))
assets.set('NORMALIZED_CATALOG', fs.read('data/sdk_normalized_catalog.json'))
assets.set('RUNTIME_H', fs.read('runtime/ntr_runtime.h'))
assets.set('RUNTIME_C', fs.read('runtime/ntr_runtime.c'))
assets.set('ARM_C', fs.read('runtime/ntr_arm.c'))
assets.set('FS_C', fs.read('runtime/ntr_fs.c'))
assets.set('SOUND_C', fs.read('runtime/ntr_sound.c'))
assets.set('MAIN_C', fs.read('runtime/ntr_main.c'))
assets.set('GEOMETRY_CPP', fs.read('runtime/ntr_geometry.cpp'))
# Use the selected target as the generated project's overridable default.
generated_meson = fs.read('runtime/meson.build').replace('@BUILD_TARGET@', get_option('build_target'))
assets.set('GENERATED_MESON', generated_meson)
assets.set('GENERATED_OPTIONS', fs.read('meson.options'))
assets.set('LIBNTR_WRAP', fs.read('subprojects/libntr.wrap'))
asset_header = configure_file(input: 'src/assets.hpp.in', output: 'assets.hpp', configuration: assets)

ntr_recomp = executable('ntr-recomp',
  'src/main.cpp', 'src/rom.cpp', 'src/sdk.cpp', 'src/lift.cpp', 'src/recompile.cpp',
  asset_header,
  dependencies: [dependency('boost', modules: ['json']), dependency('libcrypto')],
  install: true,
)

python = find_program('python3', 'python', required: false)
if python.found()
  smoke_env = environment()
  smoke_env.set('NTR_RECOMP', ntr_recomp.full_path())
  smoke_env.set('NTR_BUILD_TARGET', get_option('build_target'))
  test('recompiler', python, args: files('tests/test_recomp.py') + meson.get_compiler('c').cmd_array(),
    env: smoke_env, depends: ntr_recomp, timeout: 180)
endif
