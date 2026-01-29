#ifndef MDADM_H
#define MDADM_H

#include <stdint.h>

/**
 * Mounts the JBOD system.
 * Returns 1 on success, -1 on failure.
 */
int mdadm_mount(void);

/**
 * Unmounts the JBOD system.
 * Returns 1 on success, -1 on failure.
 */
int mdadm_unmount(void);

/**
 * Reads `len` bytes starting from `addr` into `buf`.
 * Returns number of bytes read on success, -1 on failure.
 */
int mdadm_read(uint32_t addr, uint32_t len, uint8_t *buf);

/**
 * Writes `len` bytes from `buf` starting at `addr`.
 * Returns number of bytes written on success, -1 on failure.
 */
int mdadm_write(uint32_t addr, uint32_t len, const uint8_t *buf);

#endif
