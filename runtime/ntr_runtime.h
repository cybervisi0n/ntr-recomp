#ifndef NTR_RUNTIME_H
#define NTR_RUNTIME_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#define NTR_NORETURN [[noreturn]]
#else
#define NTR_NORETURN _Noreturn
#endif

#define NTR_RAM_BASE UINT32_C(0x02000000)
#define NTR_RAM_SIZE UINT32_C(0x00400000)
#define NTR_RAM_END (NTR_RAM_BASE + NTR_RAM_SIZE)
#define NTR_RETURN UINT32_C(0xfffffffc)

typedef struct NtrState NtrState;
typedef struct NtrFsFile NtrFsFile;
typedef struct NtrFiles NtrFiles;
typedef void (*NtrStep)(NtrState *s);
typedef uint8_t *(*NtrMapMemory)(uint32_t address, size_t size);
typedef void (*NtrWaitInterrupt)(unsigned clear, uint32_t mask);
typedef unsigned (*NtrWriteIo)(uint32_t address, unsigned width, uint32_t value);
typedef void (*NtrSoundCommands)(NtrState *s, uint32_t commands);

typedef struct {
    uint32_t id, base, size, bss, init_begin, init_end;
    uint32_t file_id, flags, file_begin, file_end;
    const uint8_t *image;
    NtrStep step;
} NtrOverlay;

typedef struct {
    uint32_t base, size;
    uint8_t *data;
    NtrStep step;
} NtrRegion;

struct NtrFiles {
    NtrFsFile *open_files;
    void (*finish)(NtrFiles *files);
};

typedef struct {
    const char *path;
    FILE *stream;
    uint64_t size;
    uint32_t chip_id;
    unsigned block_pos, block_size;
    uint8_t registers[16], block[0x4000];
} NtrCartridge;

typedef struct {
    uint8_t registers[0x40];
} NtrMath;

typedef struct {
    uint8_t registers[0x40];
} NtrDma;

typedef struct {
    uint32_t control, cacheability[2], write_buffer, tcm_regions[2];
    uint32_t permissions[4], protection_regions[8];
} NtrCp15;

typedef struct {
    uint16_t reload, count, control, fraction;
} NtrTimer;

typedef struct {
    uint64_t cycles;
    NtrTimer channels[4];
    unsigned enabled;
} NtrTimers;

typedef struct {
    uint8_t bytes[0x80000];
    uint32_t command;
    unsigned awaiting_command_address;
    uint32_t capacity;
} NtrCardBackup;

typedef struct {
    NtrCardBackup *card_backup;
    uint32_t sound_work;
    struct {
        uint64_t deadline;
        uint32_t delay, period;
        uint8_t id;
    } alarms[8];
    uint8_t active_alarms;
    uint32_t alarm_reply;
    NtrSoundCommands sound_commands;
    unsigned sound_shared_work_command;
    uint16_t fifo_control;
    uint16_t sync;
    unsigned peer_sync;
    uint32_t reply;
    uint32_t wm_status, wm_scan, wm_reply;
    unsigned touch_request;
    unsigned touch_frequency;
    unsigned touch_samples_pending;
    uint16_t nvram_packet[6];
    uint8_t nvram_status;
    uint8_t nvram_settings[0x600];
    uint16_t mic_packet[7];
    unsigned power_command, power_argument;
    uint8_t power_registers[5];
} NtrPxi;

struct NtrState {
    uint32_t r[16];
    uint32_t pc;
    uint32_t next;
    uint8_t *ram;
    NtrMapMemory map_memory;
    NtrWaitInterrupt wait_interrupt;
    unsigned n, z, c, v, shifter_carry;
    uint32_t cpsr_control;
    uint32_t banked_sp[6], banked_lr[6], spsr[6], fiq_high[5];
    uint32_t irq_vector, irq_pending;
    unsigned irq_poll;
    NtrStep main_step;
    const NtrOverlay *overlays;
    uint8_t *overlay_state;
    size_t overlay_count;
    const NtrRegion *regions;
    size_t region_count;
    NtrFiles *files;
    NtrCartridge *cartridge;
    NtrMath *math;
    NtrPxi *pxi;
    NtrDma *dma;
    NtrCp15 *cp15;
    NtrTimers *timers;
    NtrWriteIo write_io;
};

NTR_NORETURN void ntr_fault(NtrState *s, const char *reason, uint32_t detail);
uint8_t *ntr_ptr(NtrState *s, uint32_t addr, size_t size);
void ntr_send32(NtrState *s, uint32_t source, uint32_t dest, uint32_t size);
void ntr_mem_copy(NtrState *s, uint32_t source, uint32_t dest, uint32_t size, unsigned width);
void ntr_mem_fill(NtrState *s, uint32_t value, uint32_t dest, uint32_t size, unsigned width);
unsigned ntr_texture_block_palette(unsigned mode, const uint16_t *palette, uint16_t colors[4]);
unsigned ntr_text_bg_palette(uint32_t display, const uint16_t control[4], const uint8_t *vram,
                             const uint8_t *bank, uint16_t colors[256]);
unsigned ntr_condition(const NtrState *s, unsigned cond);
void ntr_jump(NtrState *s, uint32_t target, int mode);
uint32_t ntr_mrs(NtrState *s, unsigned saved);
void ntr_msr(NtrState *s, uint32_t value, unsigned fields, unsigned saved);
void ntr_wait_irq(NtrState *s, unsigned clear, uint32_t mask);
void ntr_halt(NtrState *s);
unsigned ntr_bios_svc(NtrState *s, unsigned service);
unsigned ntr_cp15_transfer(NtrState *s, uint32_t word);
uint32_t ntr_irq_control(NtrState *s, unsigned mask, unsigned value);
uint32_t ntr_shift(NtrState *s, uint32_t value, unsigned kind, unsigned count,
                   unsigned by_register, unsigned update);
void ntr_alu(NtrState *s, unsigned op, unsigned rd, uint32_t a, uint32_t b,
             unsigned flags, unsigned thumb);
void ntr_mul(NtrState *s, unsigned rd, uint32_t a, uint32_t b, uint32_t acc,
             unsigned flags);
uint32_t ntr_smla_halfwords(NtrState *s, uint32_t a, uint32_t b, unsigned halves, uint32_t acc);
uint32_t ntr_smul_halfwords(uint32_t a, uint32_t b, unsigned halves);
void ntr_mull(NtrState *s, unsigned lo, unsigned hi, uint32_t a, uint32_t b,
              unsigned flags);
unsigned ntr_clz(uint32_t value);
uint32_t ntr_load(NtrState *s, uint32_t addr, unsigned width, unsigned signed_load);
void ntr_store(NtrState *s, uint32_t addr, unsigned width, uint32_t value);
void ntr_multiple(NtrState *s, unsigned base, unsigned mask, unsigned flags);
void ntr_execute(NtrState *s);
void ntr_init_legacy_card(NtrState *s, NtrCardBackup *backup);
unsigned ntr_arm_guard(NtrState *s, uint32_t expected);
void ntr_thumb_guard(NtrState *s, uint32_t expected, unsigned size);
uint64_t ntr_sound_ticks(void);
void ntr_untranslated(NtrState *s, uint32_t base, uint32_t size);
uint32_t ntr_overlay_info(NtrState *s, uint32_t info, uint32_t target, uint32_t id);
uint32_t ntr_overlay_image(NtrState *s, uint32_t info);
void ntr_overlay_start(NtrState *s, uint32_t info);
uint32_t ntr_overlay_unload_image(NtrState *s, uint32_t info);
uint32_t ntr_overlay_load(NtrState *s, uint32_t target, uint32_t id);
uint32_t ntr_overlay_unload(NtrState *s, uint32_t target, uint32_t id);
void ntr_fs_init_file(NtrState *s, uint32_t handle);
uint32_t ntr_fs_open(NtrState *s, uint32_t handle, uint32_t path);
uint32_t ntr_fs_close(NtrState *s, uint32_t handle);
int32_t ntr_fs_read(NtrState *s, uint32_t handle, uint32_t dest, int32_t length, unsigned async);
uint32_t ntr_fs_seek(NtrState *s, uint32_t handle, int32_t offset, uint32_t origin);
uint32_t ntr_fs_wait(NtrState *s, uint32_t handle);
void ntr_fs_cancel(NtrState *s, uint32_t handle);
uint32_t ntr_fs_length(NtrState *s, uint32_t handle);
uint32_t ntr_fs_position(NtrState *s, uint32_t handle);
void ntr_card_read(NtrState *s, uint32_t offset, uint32_t dest, uint32_t size);
void ntr_card_read_async(NtrState *s, uint32_t offset, uint32_t dest, uint32_t size);
void ntr_card_read_internal(NtrState *s);

/* The caller supplies NTR_RAM_SIZE bytes of writable guest main RAM. */
uint32_t ntr_run(uint8_t *ram);
uint32_t ntr_run_mapped(uint8_t *ram, NtrMapMemory map_memory);
uint32_t ntr_run_mapped_rom(uint8_t *ram, NtrMapMemory map_memory, const char *rom_path);
uint32_t ntr_run_host(uint8_t *ram, NtrMapMemory map_memory, NtrWaitInterrupt wait_interrupt);
uint32_t ntr_run_host_io_sound(uint8_t *ram, NtrMapMemory map_memory,
                               NtrWaitInterrupt wait_interrupt, NtrWriteIo write_io,
                               NtrSoundCommands sound_commands);
uint32_t ntr_run_host_io(uint8_t *ram, NtrMapMemory map_memory, NtrWaitInterrupt wait_interrupt,
                        NtrWriteIo write_io);

#undef NTR_NORETURN
#ifdef __cplusplus
}
#endif

#endif
