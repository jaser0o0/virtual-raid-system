/* Author:jaser Ashkan 
   Date:05/02/2025
    */
    
    
    
/***
 *      ______ .___  ___. .______     _______.  ______              ____    __   __  
 *     /      ||   \/   | |   _  \   /       | /      |            |___ \  /_ | /_ | 
 *    |  ,----'|  \  /  | |  |_)  | |   (----`|  ,----'              __) |  | |  | | 
 *    |  |     |  |\/|  | |   ___/   \   \    |  |                  |__ <   | |  | | 
 *    |  `----.|  |  |  | |  |   .----)   |   |  `----.             ___) |  | |  | | 
 *     \______||__|  |__| | _|   |_______/     \______|            |____/   |_|  |_| 
 *                                                                                   
 */
                       
/* Author: Jaser Ashkan
   Date: 05/02/2025
*/

#include "mdadm.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "jbod.h"
#include "util.h"
#include <stdbool.h>
#include "cache.h"
#include "net.h"

/* Flag indicating if system is mounted */
static int mount_status = 0;

/* Helper function to calculate block position information */
static void calculate_block_info(uint32_t address, 
                                uint32_t *out_disk, 
                                uint32_t *out_block, 
                                uint32_t *out_offset) {
    *out_disk = address / JBOD_DISK_SIZE;
    uint32_t pos_within_disk = address % JBOD_DISK_SIZE;
    *out_block = pos_within_disk / JBOD_BLOCK_SIZE;
    *out_offset = pos_within_disk % JBOD_BLOCK_SIZE;
}

/* Helper to position to a specific disk and block */
static int seek_to_position(uint32_t disk_id, uint32_t blk_num) {
    /* Create and send command to position disk head */
    uint32_t disk_cmd = (disk_id << 20) | JBOD_SEEK_TO_DISK;
    if (jbod_client_operation(disk_cmd, NULL) < 0) {
        return -1;
    }
    
    /* Create and send command to position block */
    uint32_t block_cmd = (blk_num << 24) | JBOD_SEEK_TO_BLOCK;
    if (jbod_client_operation(block_cmd, NULL) < 0) {
        return -1;
    }
    
    return 0;
}

/* Mount the storage array - must be called before any read/write */
int mdadm_mount() {
    /* Prevent duplicate mounting */
    if (mount_status) {
        return -1;
    }
    
    /* Attempt to mount via the network connection */
    if (jbod_client_operation(JBOD_MOUNT, NULL) < 0) {
        return -1;
    }
    
    /* Update state */
    mount_status = 1;
    return 1;
}

/* Unmount the storage array when operations are complete */
int mdadm_unmount() {
    /* Can't unmount what isn't mounted */
    if (!mount_status) {
        return -1;
    }
    
    /* Release the connection */
    if (jbod_client_operation(JBOD_UNMOUNT, NULL) < 0) {
        return -1;
    }
    
    /* Reset state */
    mount_status = 0;
    return 1;
}

/* Read data from the storage array into buffer
 * addr = starting linear address (0-based)
 * len = number of bytes to read
 * buf = destination buffer for data
 * Returns number of bytes read, or -1 on error
 */
int mdadm_read(uint32_t addr, uint32_t len, uint8_t *buf) {
    /* Verify system is mounted */
    if (!mount_status) {
        return -1;
    }
    
    /* Handle empty read */
    if (len == 0) {
        return 0;
    }
    
    /* Validate parameters */
    if (!buf || len > 1024) {
        return -1;
    }
    
    /* Check range */
    uint32_t max_addr = JBOD_NUM_DISKS * JBOD_DISK_SIZE;
    if (addr >= max_addr || addr + len > max_addr) {
        return -1;
    }
    
    /* Check if cache is available */
    bool has_cache = cache_enabled();
    
    /* Process read in chunks */
    uint32_t bytes_read = 0;
    
    while (bytes_read < len) {
        /* Calculate position information */
        uint32_t pos = addr + bytes_read;
        uint32_t disk_id, blk_num, blk_offset;
        calculate_block_info(pos, &disk_id, &blk_num, &blk_offset);
        
        /* Storage for this block */
        uint8_t block_data[JBOD_BLOCK_SIZE];
        bool from_cache = false;
        
        /* Try cache first */
        if (has_cache) {
            from_cache = (cache_lookup(disk_id, blk_num, block_data) == 1);
        }
        
        /* If not in cache, fetch from disk */
        if (!from_cache) {
            /* Position the drive heads */
            if (seek_to_position(disk_id, blk_num) < 0) {
                return -1;
            }
            
            /* Read the block */
            if (jbod_client_operation(JBOD_READ_BLOCK, block_data) < 0) {
                return -1;
            }
            
            /* Store in cache for next time */
            if (has_cache) {
                cache_insert(disk_id, blk_num, block_data);
            }
        }
        
        /* Calculate how much data to copy from this block */
        uint32_t remaining = len - bytes_read;
        uint32_t block_remaining = JBOD_BLOCK_SIZE - blk_offset;
        uint32_t copy_size = (remaining < block_remaining) ? remaining : block_remaining;
        
        /* Copy to caller's buffer */
        memcpy(buf + bytes_read, block_data + blk_offset, copy_size);
        
        /* Update count */
        bytes_read += copy_size;
    }
    
    return len;
}

/* Write data from buffer to the storage array
 * addr = starting linear address (0-based)
 * len = number of bytes to write
 * buf = source buffer containing data
 * Returns number of bytes written, or -1 on error
 */
int mdadm_write(uint32_t addr, uint32_t len, const uint8_t *buf) {
    /* Verify system is ready */
    if (!mount_status) {
        return -1;
    }
    
    /* Handle empty write */
    if (len == 0) {
        return 0;
    }
    
    /* Parameter checks */
    if (!buf || len > 1024) {
        return -1;
    }
    
    /* Bounds checking */
    uint32_t max_addr = JBOD_NUM_DISKS * JBOD_DISK_SIZE;
    if (addr >= max_addr || addr + len > max_addr) {
        return -1;
    }
    
    /* Check if cache is available */
    bool has_cache = cache_enabled();
    
    /* Process the write operation */
    uint32_t bytes_written = 0;
    
    while (bytes_written < len) {
        /* Where are we writing to? */
        uint32_t pos = addr + bytes_written;
        uint32_t disk_id, blk_num, blk_offset;
        calculate_block_info(pos, &disk_id, &blk_num, &blk_offset);
        
        /* Working buffer for this block */
        uint8_t block_data[JBOD_BLOCK_SIZE];
        
        /* Calculate amount to write */
        uint32_t remaining = len - bytes_written;
        uint32_t block_remaining = JBOD_BLOCK_SIZE - blk_offset;
        uint32_t write_size = (remaining < block_remaining) ? remaining : block_remaining;
        
        /* If partial block, need to read first */
        if (blk_offset > 0 || write_size < JBOD_BLOCK_SIZE) {
            /* Try cache first */
            bool from_cache = false;
            if (has_cache) {
                from_cache = (cache_lookup(disk_id, blk_num, block_data) == 1);
            }
            
            /* If not in cache, read from disk */
            if (!from_cache) {
                /* Position drive heads */
                if (seek_to_position(disk_id, blk_num) < 0) {
                    return -1;
                }
                
                /* Read current block content */
                if (jbod_client_operation(JBOD_READ_BLOCK, block_data) < 0) {
                    return -1;
                }
            }
            
            /* Merge in our new data */
            memcpy(block_data + blk_offset, buf + bytes_written, write_size);
            
            /* Position for write */
            if (seek_to_position(disk_id, blk_num) < 0) {
                return -1;
            }
            
            /* Write the modified block */
            if (jbod_client_operation(JBOD_WRITE_BLOCK, block_data) < 0) {
                return -1;
            }
            
            /* Update cache if needed */
            if (has_cache) {
                if (from_cache) {
                    cache_update(disk_id, blk_num, block_data);
                } else {
                    cache_insert(disk_id, blk_num, block_data);
                }
            }
            
            /* Update progress */
            bytes_written += write_size;
        } else {
            /* Full block write - no need to read first */
            memcpy(block_data, buf + bytes_written, JBOD_BLOCK_SIZE);
            
            /* Position drive heads */
            if (seek_to_position(disk_id, blk_num) < 0) {
                return -1;
            }
            
            /* Write the block */
            if (jbod_client_operation(JBOD_WRITE_BLOCK, block_data) < 0) {
                return -1;
            }
            
            /* Update cache */
            if (has_cache) {
                cache_update(disk_id, blk_num, block_data);
            }
            
            /* Update counter */
            bytes_written += JBOD_BLOCK_SIZE;
        }
    }
    
    return len;
}
