project('ntr-recompiled-rom', 'c', 'cpp',
    meson_version: '>=1.3.0',
    default_options: ['c_std=gnu11', 'buildtype=debugoptimized', 'build_target=@BUILD_TARGET@'])

# libntr copies matrix results across consecutive C register variables.
# GCC otherwise reverses their layout in optimized builds.
if not meson.is_subproject() and meson.get_compiler('c').get_id() == 'gcc'
    add_global_arguments('-fno-toplevel-reorder', language: 'c')
endif

# Desktop libntr builds sim_vars.c for the build machine, even on native
# builds. Host-only flags leave GXSTAT inside the clip matrix copy.
if not meson.is_subproject() and get_option('build_target') in ['linux', 'win64']
    if meson.get_compiler('c', native: true).get_id() == 'gcc'
        add_global_arguments('-fno-toplevel-reorder', language: 'c', native: true)
    endif
endif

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

# Intercept the simulator's OBJ color lookup and 2-bit texture decoder.
# Sound channel registers also need separate storage for indexed writes.
wrap_args = []
graphics_args = []
if get_option('build_target') in ['win64', 'linux']
    wrap_args += ['-Wl,--wrap=_Z15G2SIM_PlotPixelPhhhhjji']
    wrap_args += ['-Wl,--wrap=_ZN3SIM2G34Util10DecodeTex4EPhPtS2_jjh']
    wrap_args += ['-Wl,--wrap=_ZN3SIM2G311GlobalState13SubmitPolygonEi']
    graphics_args += ['-DNTR_WRAP_GRAPHICS']
    foreach reg : ['CNT', 'CNT_VOL_16', 'CNT_VOL', 'CNT_PAN', 'TMR']
        wrap_args += ['-Wl,--wrap=s_reg_SND_SOUND0' + reg]
    endforeach
endif

header = import('fs').copyfile('header.bin')
executable('ntr-recompiled-rom', 'ntr_main.c', 'ntr_sound.c', 'ntr_geometry.cpp',
    dependencies: lifted_dep,
    link_depends: header,
    link_args: wrap_args,
    c_args: graphics_args,
    cpp_args: graphics_args,
    link_language: 'cpp',
)
