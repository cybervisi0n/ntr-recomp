project('ntr-recompiled-rom', 'c', 'cpp',
    meson_version: '>=1.3.0',
    default_options: ['c_std=gnu11', 'build_target=@BUILD_TARGET@'])

# libntr's build_target option yields to the parent project.
subproject('libntr')
libntr = dependency('NitroSDK')
subdir('overlays')

lifted = static_library('ntr_lifted',
    'ntr_runtime.c',
    'ntr_arm.c',
    'ntr_fs.c',
    'recompiled.c',
    'arm9_image.c',
    overlay_sources,
    dependencies: libntr,
)
lifted_dep = declare_dependency(
    link_with: lifted,
    dependencies: libntr,
    include_directories: include_directories('.'),
)
meson.override_dependency('ntr-generated', lifted_dep)

executable('ntr-recompiled-rom', 'ntr_main.c', 'ntr_sound.c',
    dependencies: lifted_dep,
    link_language: 'cpp',
)
