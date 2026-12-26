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

# The simulator also writes the hardware channel registers using channel
# offsets. Give these references separate backing storage on host builds.
register_args = []
if get_option('build_target') in ['win64', 'linux']
    foreach reg : ['CNT', 'CNT_VOL_16', 'CNT_VOL', 'CNT_PAN', 'TMR']
        register_args += ['-Wl,--wrap=s_reg_SND_SOUND0' + reg]
    endforeach
    # Interpose the simulator's G2SIM_DrawBG(u8, u8, u8, u8) on the host.
    register_args += ['-Wl,--wrap=_Z12G2SIM_DrawBGhhhh']
    # libntr writes all 16 words of the clip matrix through register zero.
    register_args += ['-Wl,--wrap=s_reg_G3X_CLIPMTX_RESULT_0']
endif

executable('ntr-recompiled-rom', 'ntr_main.c', 'ntr_sound.c',
    dependencies: lifted_dep,
    link_args: register_args,
    link_language: 'cpp',
)
