#include "ntr_runtime.h"

#include <nitro/snd.h>
#include <simulator/sim.h>
#include <simulator/sim_audio.h>
#include <simulator/config/sim_config.h>
#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* libntr's ARM7 sequencer entry points used by its sound backend. */
void SNDi_SetPlayerParam7(int player, u32 offset, u32 data, int size);
void SNDi_SetTrackParam7(int player, u32 tracks, u32 offset, u32 data, int size);
void SND_LockChannel7(u32 channels, u32 flags);
void SND_UnlockChannel7(u32 channels, u32 flags);
void SND_StopUnlockedChannel7(u32 channels, u32 flags);
extern int sMasterPan;
extern u8 sOrgPan[SND_CHANNEL_NUM];

/* libntr's sequencer applies SND_CHANNEL_REG_OFFSET to pointers to individual
   host registers, which can clobber unrelated registers (including VRAMCNT).
   Reserve the full stride in elements of each pointer type for those accesses.
   The actual mixer continues to use s_SIM_sndcnt and s_SIM_sndtmr. */
enum { CHANNEL_REG_COUNT = SND_CHANNEL_REG_OFFSET(SND_CHANNEL_NUM) };
volatile u32 __wrap_s_reg_SND_SOUND0CNT[CHANNEL_REG_COUNT];
volatile u16 __wrap_s_reg_SND_SOUND0CNT_VOL_16[CHANNEL_REG_COUNT];
volatile u8 __wrap_s_reg_SND_SOUND0CNT_VOL[CHANNEL_REG_COUNT];
volatile u8 __wrap_s_reg_SND_SOUND0CNT_PAN[CHANNEL_REG_COUNT];
volatile u16 __wrap_s_reg_SND_SOUND0TMR[CHANNEL_REG_COUNT];

enum {
    COMMAND_WORDS = 6, COMMAND_COUNT = 256, GUEST_BANK_HEADER = 60,
    SDK2_SHARED_WORK_COMMAND = 26,
};

typedef struct {
    SNDWaveArc *data;
    uint32_t archive_address, first_sample, last_sample;
    size_t size;
} WaveCopy;

typedef struct SoundBank {
    struct SoundBank *next;
    uint32_t address;
    SNDBankData *data;
    WaveCopy waves[SND_BANK_TO_WAVEARC_MAX];
} SoundBank;

static SoundBank *banks;
static SNDSharedWork shared_work;
static unsigned host_volume;

_Static_assert(offsetof(SNDBankData, instOffset) == GUEST_BANK_HEADER + 32,
               "libntr bank layout");
_Static_assert(offsetof(SNDWaveArc, waveOffset) == 60, "NitroSDK wave archive layout");
_Static_assert(offsetof(SNDWaveData, samples) == 12, "NitroSDK wave layout");

static unsigned bits(uint32_t value, unsigned shift, unsigned mask)
{
    return (value >> shift) & mask;
}

static uint8_t *main_ram(NtrState *s, uint32_t address, size_t size)
{
    if (address < NTR_RAM_BASE || address > NTR_RAM_END || size > NTR_RAM_END - address)
        return NULL;
    return s->ram + (address - NTR_RAM_BASE);
}

/* A SWAR loaded in full has relative offsets and the same sample/table layout
   as libntr expects. A partial SWAR can reference separately loaded guest
   waves. Give libntr relative offsets to those samples in a native copy. */
static SNDWaveArc *wave_archive(NtrState *s, uint32_t address, WaveCopy *copy)
{
    const size_t header = offsetof(SNDWaveArc, waveOffset);
    SNDWaveArc *arc = (SNDWaveArc *)main_ram(s, address, header);
    if (!arc || (address & 3) || arc->waveCount > (NTR_RAM_END - address - header) / 4)
        return NULL;

    copy->archive_address = address;
    const size_t table = header + arc->waveCount * sizeof(uint32_t);
    bool external = false;
    for (u32 i = 0; i < arc->waveCount; ++i)
        external |= arc->waveOffset[i] >= NTR_RAM_BASE;
    if (!external)
        return arc;

    size_t total = table;
    copy->first_sample = NTR_RAM_END;
    for (u32 i = 0; i < arc->waveCount; ++i) {
        const uint32_t offset = arc->waveOffset[i];
        if (!offset)
            continue;
        const uint32_t sample = offset >= NTR_RAM_BASE ? offset : address + offset;
        const SNDWaveData *wave = (const SNDWaveData *)main_ram(s, sample, sizeof(SNDWaveParam));
        if (!wave || (sample & 3))
            return NULL;
        const size_t size = sizeof(SNDWaveParam) +
                            4ull * (wave->param.loopstart + (uint64_t)wave->param.looplen);
        if (!main_ram(s, sample, size) || size > NTR_RAM_SIZE - total)
            return NULL;
        total += size;
        if (copy->first_sample > sample)
            copy->first_sample = sample;
        if (copy->last_sample < sample + size)
            copy->last_sample = sample + size;
    }

    copy->data = calloc(1, total);
    if (!copy->data)
        ntr_fault(s, "could not allocate native sound wave archive", address);
    copy->size = total;
    memcpy(copy->data, arc, header);
    copy->data->topLink = NULL;
    size_t cursor = table;
    for (u32 i = 0; i < arc->waveCount; ++i) {
        const uint32_t offset = arc->waveOffset[i];
        if (!offset)
            continue;
        const uint32_t sample = offset >= NTR_RAM_BASE ? offset : address + offset;
        const SNDWaveData *wave = (const SNDWaveData *)main_ram(s, sample, sizeof(SNDWaveParam));
        const size_t size = sizeof(SNDWaveParam) +
                            4ull * (wave->param.loopstart + (uint64_t)wave->param.looplen);
        copy->data->waveOffset[i] = cursor;
        memcpy((uint8_t *)copy->data + cursor, wave, size);
        cursor += size;
    }
    return copy->data;
}

static SNDBankData *sound_bank(NtrState *s, uint32_t address)
{
    for (SoundBank *bank = banks; bank; bank = bank->next)
        if (bank->address == address)
            return bank->data;

    if (!main_ram(s, address, GUEST_BANK_HEADER) || (address & 3))
        return NULL;
    const uint32_t size = ntr_load(s, address + 8, 4, 0);
    const uint32_t count = ntr_load(s, address + 56, 4, 0);
    const uint8_t *guest = main_ram(s, address, size);
    if (!guest || size < GUEST_BANK_HEADER || count > (size - GUEST_BANK_HEADER) / 4)
        return NULL;

    SoundBank *bank = calloc(1, sizeof(*bank));
    if (!bank)
        ntr_fault(s, "could not allocate native sound bank", address);
    bank->data = calloc(1, size + 32);
    if (!bank->data)
        ntr_fault(s, "could not allocate native sound bank data", address);
    memcpy(bank->data, guest, offsetof(SNDBankData, waveArcLink));
    memcpy(&bank->data->instCount, guest + 56, size - 56);
    for (unsigned i = 0; i < SND_BANK_TO_WAVEARC_MAX; ++i) {
        const uint32_t arc = ntr_load(s, address + 24 + i * 8, 4, 0);
        if (arc)
            bank->data->waveArcLink[i].waveArc = wave_archive(s, arc, &bank->waves[i]);
    }
    bank->address = address;
    bank->next = banks;
    banks = bank;
    return bank->data;
}

static void discard_bank(SoundBank **link)
{
    SoundBank *bank = *link;
    SND_InvalidateBank7(bank->data, bank->data);
    for (unsigned i = 0; i < SND_BANK_TO_WAVEARC_MAX; ++i) {
        WaveCopy *wave = &bank->waves[i];
        if (wave->data) {
            SND_InvalidateWave(wave->data, (const uint8_t *)wave->data + wave->size - 1);
            free(wave->data);
        }
    }
    *link = bank->next;
    free(bank->data);
    free(bank);
}

static void invalidate(NtrState *s, unsigned id, uint32_t first, uint32_t end)
{
    if (end <= first)
        return;
    uint8_t *start = main_ram(s, first, end - first);
    if (!start)
        return;
    if (id == SND_COMMAND_INVALIDATE_SEQ) {
        SND_InvalidateSeq7(start, start + (end - first) - 1);
        return;
    }
    if (id == SND_COMMAND_INVALIDATE_WAVE)
        SND_InvalidateWave(start, start + (end - first) - 1);

    for (SoundBank **link = &banks; *link;) {
        SoundBank *bank = *link;
        bool discard = id == SND_COMMAND_INVALIDATE_BANK && first <= bank->address && bank->address < end;
        if (id == SND_COMMAND_INVALIDATE_WAVE) {
            for (unsigned i = 0; i < SND_BANK_TO_WAVEARC_MAX; ++i) {
                const WaveCopy *wave = &bank->waves[i];
                discard |= (first <= wave->archive_address && wave->archive_address < end) ||
                           (wave->data && first < wave->last_sample && wave->first_sample < end);
            }
        }
        if (discard)
            discard_bank(link);
        else
            link = &bank->next;
    }
}

static void channel_command(NtrState *s, unsigned id, const uint32_t a[4])
{
    unsigned channel = bits(a[0], 0, 0xffff);
    switch (id) {
    case SND_COMMAND_SETUP_CHANNEL_PCM: {
        const unsigned loop = bits(a[3], 0, 0xffff);
        const unsigned length = bits(a[2], 0, 0x3fffff);
        const uint8_t *data = main_ram(s, a[1] & SND_CHANNEL_SAD_MASK, (loop + length) * 4u);
        if (channel < SND_CHANNEL_NUM && data)
            SND_SetupChannelPcm7(channel, data, bits(a[3], 24, 3), bits(a[3], 26, 3),
                                 loop, length, bits(a[2], 24, 127), bits(a[2], 22, 3),
                                 a[0] >> 16, bits(a[3], 16, 127));
        return;
    }
    case SND_COMMAND_SETUP_CHANNEL_PSG:
    case SND_COMMAND_SETUP_CHANNEL_NOISE: {
        const bool psg = id == SND_COMMAND_SETUP_CHANNEL_PSG;
        if (a[0] >= (psg ? 8u : 14u) && a[0] < (psg ? 14u : SND_CHANNEL_NUM)) {
            /* This setup path writes libntr's simulator channel registers. */
            SND_SetupChannelPcm7(a[0], NULL, SND_WAVE_FORMAT_PSG, SND_CHANNEL_LOOP_MANUAL,
                                 0, 0, a[1] & 127, bits(a[1], 8, 3),
                                 bits(a[2], 8, 0xffff), a[2] & 127);
            if (psg)
                s_SIM_sndcnt[a[0]] |= (a[3] & 7) << 24;
        }
        return;
    }
    default:
        break;
    }

    for (channel = 0; channel < SND_CHANNEL_NUM; ++channel) {
        if (!(a[0] & (1u << channel)))
            continue;
        switch (id) {
        case SND_COMMAND_START_TIMER:
            SND_StartChannel7(channel);
            break;
        case SND_COMMAND_STOP_TIMER:
            SND_StopChannel7(channel, a[3]);
            break;
        case SND_COMMAND_CHANNEL_TIMER:
            s_SIM_sndtmr[channel] = (u16)(0u - a[1]);
            break;
        case SND_COMMAND_CHANNEL_VOLUME:
            s_SIM_sndcnt[channel] = (s_SIM_sndcnt[channel] & ~UINT32_C(0x37f)) |
                                    (a[1] & 127) | ((a[2] & 3) << 8);
            break;
        case SND_COMMAND_CHANNEL_PAN:
            SND_SetChannelPan7(channel, a[1] & 127);
            break;
        }
    }
}

static void execute_command(NtrState *s, unsigned id, const uint32_t a[4])
{
    const unsigned player = id == SND_COMMAND_TRACK_PARAM ? a[0] & 0xffffff : a[0];
    switch (id) {
    case SND_COMMAND_START_SEQ:
    case SND_COMMAND_PREPARE_SEQ:
        if (player < SND_PLAYER_NUM && a[1] >= NTR_RAM_BASE && a[1] < NTR_RAM_END &&
            a[2] < NTR_RAM_END - a[1]) {
            SNDBankData *bank = sound_bank(s, a[3]);
            if (bank) {
                const uint8_t *seq = main_ram(s, a[1], a[2] + 1);
                if (id == SND_COMMAND_START_SEQ)
                    SND_StartSeq7(player, seq, a[2], bank);
                else
                    SND_PrepareSeq7(player, seq, a[2], bank);
            }
        }
        break;
    case SND_COMMAND_STOP_SEQ:
        if (player < SND_PLAYER_NUM)
            SND_StopSeq7(player);
        break;
    case SND_COMMAND_START_PREPARED_SEQ:
        if (player < SND_PLAYER_NUM)
            SND_StartPreparedSeq7(player);
        break;
    case SND_COMMAND_PAUSE_SEQ:
        if (player < SND_PLAYER_NUM)
            SND_PauseSeq7(player, a[1]);
        break;
    case SND_COMMAND_SKIP_SEQ:
        if (player < SND_PLAYER_NUM)
            SND_SkipSeq7(player, a[1]);
        break;
    case SND_COMMAND_PLAYER_PARAM:
        /* The scalar prefix precedes the host-sized bank pointer. */
        if (player < SND_PLAYER_NUM && (a[3] == 1 || a[3] == 2 || a[3] == 4) &&
            !(a[1] & (a[3] - 1)) && a[1] <= offsetof(SNDPlayer, bank) - a[3])
            SNDi_SetPlayerParam7(player, a[1], a[2], a[3]);
        break;
    case SND_COMMAND_TRACK_PARAM: {
        const unsigned size = a[0] >> 24;
        unsigned offset = a[2];
        if (s->pxi->sound_shared_work_command == SDK2_SHARED_WORK_COMMAND && offset == 18 && size == 1)
            offset = offsetof(SNDTrack, pan_range);
        /* The scalar prefix precedes the sequence and channel pointers. */
        if (player < SND_PLAYER_NUM && (size == 1 || size == 2 || size == 4) &&
            !(offset & (size - 1)) && offset <= offsetof(SNDTrack, base) - size)
            SNDi_SetTrackParam7(player, a[1], offset, a[3], size);
        break;
    }
    case SND_COMMAND_MUTE_TRACK:
        if (player < SND_PLAYER_NUM)
            SND_SetTrackMute7(player, a[1], s->pxi->sound_shared_work_command == SDK2_SHARED_WORK_COMMAND && a[2]
                                             ? SND_SEQ_MUTE_STOP : a[2]);
        break;
    case SND_COMMAND_ALLOCATABLE_CHANNEL:
        if (player < SND_PLAYER_NUM)
            SND_SetTrackAllocatableChannel7(player, a[1], a[2]);
        break;
    case SND_COMMAND_PLAYER_LOCAL_VAR:
        if (player < SND_PLAYER_NUM && a[1] < SND_PLAYER_VARIABLE_NUM)
            shared_work.player[player].variable[a[1]] = (s16)a[2];
        break;
    case SND_COMMAND_PLAYER_GLOBAL_VAR:
        if (a[0] < SND_GLOBAL_VARIABLE_NUM)
            shared_work.globalVariable[a[0]] = (s16)a[1];
        break;
    case SND_COMMAND_SETUP_ALARM:
        if (a[0] < 8) {
            s->pxi->alarms[a[0]].delay = a[1];
            s->pxi->alarms[a[0]].period = a[2];
            s->pxi->alarms[a[0]].id = a[3];
        }
        break;
    case SND_COMMAND_START_TIMER:
    case SND_COMMAND_STOP_TIMER:
        for (unsigned i = 0; i < 8; ++i) {
            if (!(a[2] & (1u << i)))
                continue;
            if (id == SND_COMMAND_START_TIMER) {
                s->pxi->alarms[i].deadline = ntr_sound_ticks() + s->pxi->alarms[i].delay;
                s->pxi->active_alarms |= 1u << i;
            } else {
                s->pxi->active_alarms &= ~(1u << i);
            }
        }
        channel_command(s, id, a);
        break;
    case SND_COMMAND_SETUP_CHANNEL_PCM:
    case SND_COMMAND_SETUP_CHANNEL_PSG:
    case SND_COMMAND_SETUP_CHANNEL_NOISE:
    case SND_COMMAND_CHANNEL_TIMER:
    case SND_COMMAND_CHANNEL_VOLUME:
    case SND_COMMAND_CHANNEL_PAN:
        channel_command(s, id, a);
        break;
    case SND_COMMAND_MASTER_VOLUME:
        SIM_GetConfigPtr()->masterVolume = host_volume * (a[0] & 127) / 127;
        break;
    case SND_COMMAND_MASTER_PAN:
        sMasterPan = (int32_t)a[0] == -1 ? -1 : (int)(a[0] & 127);
        for (unsigned i = 0; i < SND_CHANNEL_NUM; ++i)
            SND_SetChannelPan7(i, sOrgPan[i]);
        break;
    case SND_COMMAND_LOCK_CHANNEL:
        SND_LockChannel7(a[0], a[1]);
        break;
    case SND_COMMAND_UNLOCK_CHANNEL:
        SND_UnlockChannel7(a[0], a[1]);
        break;
    case SND_COMMAND_STOP_UNLOCKED_CHANNEL:
        SND_StopUnlockedChannel7(a[0], a[1]);
        break;
    case SND_COMMAND_INVALIDATE_SEQ:
    case SND_COMMAND_INVALIDATE_BANK:
    case SND_COMMAND_INVALIDATE_WAVE:
        invalidate(s, id, a[0], a[1]);
        break;
    default:
        /* Capture, output routing and driver snapshots need
           additional guest integration beyond the playback mixer. */
        break;
    }
}

/* NitroSDK 2 uses a different enum from the NitroSDK 4 protocol in libntr.
   In particular, its first sequence command starts playback immediately. */
static unsigned sound_command_id(const NtrPxi *pxi, unsigned id)
{
    static const SNDCommandID sdk2_ids[] = {
        SND_COMMAND_START_SEQ, SND_COMMAND_STOP_SEQ, SND_COMMAND_PAUSE_SEQ,
        SND_COMMAND_PLAYER_PARAM, SND_COMMAND_TRACK_PARAM, SND_COMMAND_MUTE_TRACK,
        SND_COMMAND_ALLOCATABLE_CHANNEL, SND_COMMAND_PLAYER_LOCAL_VAR,
        SND_COMMAND_PLAYER_GLOBAL_VAR, SND_COMMAND_START_TIMER, SND_COMMAND_STOP_TIMER,
        SND_COMMAND_SETUP_CHANNEL_PCM, SND_COMMAND_SETUP_CHANNEL_PSG,
        SND_COMMAND_SETUP_CHANNEL_NOISE, SND_COMMAND_SETUP_CAPTURE, SND_COMMAND_SETUP_ALARM,
        SND_COMMAND_CHANNEL_TIMER, SND_COMMAND_CHANNEL_VOLUME, SND_COMMAND_CHANNEL_PAN,
        SND_COMMAND_SURROUND_DECAY, SND_COMMAND_MASTER_VOLUME, SND_COMMAND_MASTER_PAN,
        SND_COMMAND_OUTPUT_SELECTOR, SND_COMMAND_LOCK_CHANNEL, SND_COMMAND_UNLOCK_CHANNEL,
        SND_COMMAND_STOP_UNLOCKED_CHANNEL, SND_COMMAND_SHARED_WORK, SND_COMMAND_READ_DRIVER_INFO,
        SND_COMMAND_INVALIDATE_SEQ, SND_COMMAND_INVALIDATE_BANK, SND_COMMAND_INVALIDATE_WAVE,
    };
    if (pxi->sound_shared_work_command == SDK2_SHARED_WORK_COMMAND)
        return id < sizeof(sdk2_ids) / sizeof(*sdk2_ids) ? sdk2_ids[id] : UINT32_MAX;
    return id;
}

void ntr_sound_commands(NtrState *s, uint32_t commands)
{
    uint32_t command = commands;
    unsigned count = 0;
    SDL_LockAudio();
    while (command && count++ < COMMAND_COUNT) {
        if ((command & 3) || !main_ram(s, command, COMMAND_WORDS * 4))
            break;
        const unsigned id = ntr_load(s, command + 4, 4, 0);
        uint32_t args[4];
        for (unsigned i = 0; i < 4; ++i)
            args[i] = ntr_load(s, command + (i + 2) * 4, 4, 0);
        if (id == s->pxi->sound_shared_work_command) {
            if (!(args[0] & 3) && main_ram(s, args[0], sizeof(shared_work))) {
                if (!s->pxi->sound_work)
                    host_volume = SIM_GetConfigPtr()->masterVolume;
                s->pxi->sound_work = args[0];
                SNDi_InitSharedWork(&shared_work);
                SNDi_SharedWork = &shared_work;
            }
        } else if (s->pxi->sound_work) {
            execute_command(s, sound_command_id(s->pxi, id), args);
        }
        command = ntr_load(s, command, 4, 0);
    }

    const uint32_t work = s->pxi->sound_work;
    if (work) {
        if (commands && !command)
            ++shared_work.finishCommandTag;
        shared_work.channelStatus = 0;
        for (unsigned i = 0; i < SND_CHANNEL_NUM; ++i)
            if (SND_IsChannelActive7(i))
                shared_work.channelStatus |= 1u << i;
        memcpy(main_ram(s, work, sizeof(shared_work)), &shared_work, sizeof(shared_work));
    }
    SDL_UnlockAudio();
}

void ntr_sound_finish(void)
{
    SDL_LockAudio();
    if (SNDi_SharedWork == &shared_work) {
        for (unsigned i = 0; i < SND_PLAYER_NUM; ++i)
            SND_StopSeq7(i);
        for (unsigned i = 0; i < SND_CHANNEL_NUM; ++i)
            SND_StopChannel7(i, 0);
        while (banks)
            discard_bank(&banks);
        SND_UnlockChannel7(0xffff, SND_LOCK_IMPLIED_ALLOC_CHANNEL);
        SND_UnlockChannel7(0xffff, 0);
        SNDi_SharedWork = NULL;
        sMasterPan = -1;
        SIM_GetConfigPtr()->masterVolume = host_volume;
    }
    SDL_UnlockAudio();
}
