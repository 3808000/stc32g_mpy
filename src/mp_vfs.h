#ifndef MP_VFS_H
#define MP_VFS_H

#include "mpy.h"

#if MP_ENABLE_VFS
/* Each operation loads the directory once. Mutations update its RAM copy,
 * then commit it once. Store and path helpers return zero or positive errno. */
int mp_store_ready(void);
int mp_store_entry(uint8_t slot, char *name, uint16_t *size);
int mp_store_create(const char *name, uint8_t *slot);
int mp_store_resize(uint8_t slot, uint16_t size);
int mp_store_read(uint8_t slot, uint16_t pos, uint8_t *buf, uint16_t len);
int mp_store_write(uint8_t slot, uint16_t pos, const uint8_t *buf, uint16_t len);
int mp_store_commit(void);
int mp_store_remove(uint8_t slot);
int mp_store_rename(uint8_t slot, const char *name);
void mp_store_space(uint16_t *blocks, uint16_t *free_blocks, uint16_t *free_slots);

void mp_path_reset(void);
int mp_path_open(MpValue path, char mode, uint8_t *slot, uint16_t *size);
int mp_vfs_busy(uint8_t slot);
int mp_vfs_writing(uint8_t slot);
void mp_vfs_reset(void);
MpValue mp_os_error(int err);
MpValue mp_vfs_open(const MpCall *c);
MpNativeFn mp_file_method(const char *name);
int mp_file_attr(MpValue file, const char *name, MpValue *out);
MpValue mp_file_next(MpValue file);
int mp_file_enter(MpValue file);
void mp_file_close(MpValue file);
void mp_file_release(void *obj);

MpValue mp_os_listdir(const MpCall *c);
MpValue mp_os_ilistdir(const MpCall *c);
MpValue mp_os_stat(const MpCall *c);
MpValue mp_os_statvfs(const MpCall *c);
MpValue mp_os_getcwd(const MpCall *c);
MpValue mp_os_chdir(const MpCall *c);
MpValue mp_os_mkdir(const MpCall *c);
MpValue mp_os_rmdir(const MpCall *c);
MpValue mp_os_rename(const MpCall *c);
MpValue mp_os_remove(const MpCall *c);
MpValue mp_os_sync(const MpCall *c);
#endif
#endif
