#include "ntr_runtime.h"

#include <nitro/fs.h>
#include <stdlib.h>
#include <string.h>

/* NitroSDK 4 ARM9 FSFile fields accessed by the guest and its inline accessors. */
enum {
    GUEST_FS_STATUS = 0x0c,
    GUEST_FS_COMMAND = 0x10,
    GUEST_FS_RESULT = 0x14,
    GUEST_FS_TOP = 0x24,
    GUEST_FS_BOTTOM = 0x28,
    GUEST_FS_POSITION = 0x2c,
    GUEST_FS_HEADER = 0x20,
    GUEST_FS_FILE_PREFIX = 0x30,
};

struct NtrFsFile {
    NtrFsFile *next;
    FSFile native;
    uint32_t handle;
    uint32_t length;
    uint32_t position;
    unsigned succeeded;
};

static NtrFsFile **find_slot(NtrFiles *files, uint32_t handle)
{
    NtrFsFile **slot = &files->open_files;
    while (*slot && (*slot)->handle != handle)
        slot = &(*slot)->next;
    return slot;
}

static uint32_t close_slot(NtrFsFile **slot)
{
    NtrFsFile *file = *slot;
    *slot = file->next;
    const uint32_t closed = FS_CloseFile(&file->native) != 0;
    free(file);
    return closed;
}

static void finish_files(NtrFiles *files)
{
    while (files->open_files)
        (void)close_slot(&files->open_files);
}

static void sync_guest_file(NtrState *s, const NtrFsFile *file)
{
    ntr_store(s, file->handle + GUEST_FS_STATUS, 4, FS_FILE_STATUS_IS_FILE);
    ntr_store(s, file->handle + GUEST_FS_RESULT, 4,
              file->succeeded ? FS_RESULT_SUCCESS : FS_RESULT_FAILURE);
    ntr_store(s, file->handle + GUEST_FS_TOP, 4, 0);
    ntr_store(s, file->handle + GUEST_FS_BOTTOM, 4, file->length);
    ntr_store(s, file->handle + GUEST_FS_POSITION, 4, file->position);
}

static unsigned guest_path(NtrState *s, uint32_t address, char *path, size_t capacity)
{
    size_t length = 0;
    while (length + 1 < capacity) {
        const uint8_t byte = *ntr_ptr(s, address + (uint32_t)length, 1);
        if (!byte)
            break;
        path[length++] = byte == '\\' ? '/' : (char)byte;
    }
    if (!length || (length + 1 == capacity && *ntr_ptr(s, address + (uint32_t)length, 1)))
        return 0;
    path[length] = '\0';

    const char *component = strncmp(path, "rom:", 4) == 0 ? path + 4 : path;
    if (component[0] == '/' && component[1] == '/')
        return 0;
    while (*component) {
        const size_t size = strcspn(component, "/");
        if (memchr(component, ':', size) || (size == 2 && memcmp(component, "..", 2) == 0))
            return 0;
        component += size;
        if (*component)
            ++component;
    }
    return 1;
}

void ntr_fs_init_file(NtrState *s, uint32_t handle)
{
    uint8_t *guest = ntr_ptr(s, handle, GUEST_FS_HEADER);
    NtrFsFile **slot = find_slot(s->files, handle);
    if (*slot)
        (void)close_slot(slot);
    memset(guest, 0, GUEST_FS_HEADER);
    ntr_store(s, handle + GUEST_FS_COMMAND, 4, FS_COMMAND_INVALID);
}

uint32_t ntr_fs_open(NtrState *s, uint32_t handle, uint32_t path)
{
    char name[1024] = {0};
    ntr_ptr(s, handle, GUEST_FS_FILE_PREFIX);
    if (*find_slot(s->files, handle) || !guest_path(s, path, name, sizeof(name)))
        return 0;
    NtrFsFile *file = calloc(1, sizeof(*file));
    if (!file)
        return 0;
    FS_InitFile(&file->native);
    if (!FS_OpenFile(&file->native, name)) {
        free(file);
        return 0;
    }
    file->handle = handle;
    file->length = FS_GetLength(&file->native);
    file->succeeded = 1;
    file->next = s->files->open_files;
    s->files->open_files = file;
    s->files->finish = finish_files;
    sync_guest_file(s, file);
    return 1;
}

uint32_t ntr_fs_close(NtrState *s, uint32_t handle)
{
    NtrFsFile **slot = find_slot(s->files, handle);
    if (!*slot)
        return 0;
    const uint32_t closed = close_slot(slot);
    ntr_store(s, handle + GUEST_FS_STATUS, 4, 0);
    ntr_store(s, handle + GUEST_FS_COMMAND, 4, FS_COMMAND_INVALID);
    ntr_store(s, handle + GUEST_FS_RESULT, 4, closed ? FS_RESULT_SUCCESS : FS_RESULT_FAILURE);
    return closed;
}

int32_t ntr_fs_read(NtrState *s, uint32_t handle, uint32_t dest, int32_t length, unsigned async)
{
    NtrFsFile *file = *find_slot(s->files, handle);
    if (!file || length < 0)
        return -1;
    const uint32_t remaining = file->length - file->position;
    if ((uint32_t)length > remaining)
        length = (int32_t)remaining;
    int32_t read = 0;
    if (length) {
        uint8_t *buffer = ntr_ptr(s, dest, (size_t)length);
        if (async) {
            read = FS_ReadFileAsync(&file->native, buffer, length);
            /* Complete the host operation before returning the guest buffer to its caller. */
            if (read >= 0 && !FS_WaitAsync(&file->native))
                read = -1;
        } else {
            read = FS_ReadFile(&file->native, buffer, length);
        }
        if (read > length)
            ntr_fault(s, "libntr file read exceeded the requested length", handle);
    }
    file->succeeded = read >= 0;
    if (read > 0)
        file->position += (uint32_t)read;
    sync_guest_file(s, file);
    return read;
}

uint32_t ntr_fs_seek(NtrState *s, uint32_t handle, int32_t offset, uint32_t origin)
{
    NtrFsFile *file = *find_slot(s->files, handle);
    if (!file)
        return 0;
    int64_t position = offset;
    switch (origin) {
    case FS_SEEK_SET: break;
    case FS_SEEK_CUR: position += file->position; break;
    case FS_SEEK_END: position += file->length; break;
    default: return 0;
    }
    if (position < 0)
        position = 0;
    if (position > file->length)
        position = file->length;
    if (position > INT32_MAX)
        return 0;
    file->succeeded = FS_SeekFile(&file->native, (int32_t)position, FS_SEEK_SET) != 0;
    if (file->succeeded)
        file->position = (uint32_t)position;
    sync_guest_file(s, file);
    return file->succeeded;
}

uint32_t ntr_fs_wait(NtrState *s, uint32_t handle)
{
    NtrFsFile *file = *find_slot(s->files, handle);
    return file && file->succeeded && FS_WaitAsync(&file->native);
}

void ntr_fs_cancel(NtrState *s, uint32_t handle)
{
    NtrFsFile *file = *find_slot(s->files, handle);
    if (file)
        FS_CancelFile(&file->native);
}

uint32_t ntr_fs_length(NtrState *s, uint32_t handle)
{
    const NtrFsFile *file = *find_slot(s->files, handle);
    return file ? file->length : 0;
}

uint32_t ntr_fs_position(NtrState *s, uint32_t handle)
{
    const NtrFsFile *file = *find_slot(s->files, handle);
    return file ? file->position : 0;
}
