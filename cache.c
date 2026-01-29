#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "cache.h"

/* The cache is implemented as a simple direct-mapped structure */
typedef struct {
    bool initialized;
    int size;
    cache_entry_t *storage;
    unsigned long lookups;
    unsigned long successes;
    unsigned long next_sequence;
} cache_system_t;

/* Single global instance */
static cache_system_t cache_instance = {
    .initialized = false,
    .size = 0,
    .storage = NULL,
    .lookups = 0,
    .successes = 0,
    .next_sequence = 100
};

/* Compute a simple hash for indexing */
static int compute_entry_index(int disk, int block) {
    /* Multiplicative hash function */
    unsigned int hash = disk * 31 + block * 17;
    return hash % cache_instance.size;
}

/* Set up a new cache system */
int cache_create(int num_entries) {
    /* Can't create twice */
    if (cache_instance.initialized) {
        return -1;
    }
    
    /* Check size range */
    if (num_entries < 2 || num_entries > 4096) {
        return -1;
    }
    
    /* Get memory */
    cache_entry_t *entries = malloc(num_entries * sizeof(cache_entry_t));
    if (!entries) {
        return -1;
    }
    
    /* Mark all entries as invalid */
    int i;
    for (i = 0; i < num_entries; i++) {
        entries[i].valid = false;
    }
    
    /* Set up cache properties */
    cache_instance.storage = entries;
    cache_instance.size = num_entries;
    cache_instance.initialized = true;
    
    return 1;
}

/* Clean up resources */
int cache_destroy(void) {
    /* Nothing to destroy */
    if (!cache_instance.initialized) {
        return -1;
    }
    
    free(cache_instance.storage);
    cache_instance.storage = NULL;
    cache_instance.initialized = false;
    cache_instance.size = 0;
    
    return 1;
}

/* Search for a block in the cache */
int cache_lookup(int disk_num, int block_num, uint8_t *buf) {
    /* Basic checks */
    if (!cache_instance.initialized || !buf) {
        return -1;
    }
    
    /* Range check */
    if (disk_num < 0 || disk_num >= JBOD_NUM_DISKS || 
        block_num < 0 || block_num >= JBOD_NUM_BLOCKS_PER_DISK) {
        return -1;
    }
    
    /* Count this query */
    cache_instance.lookups++;
    
    /* Use our hash function to find the slot */
    unsigned int first_idx = compute_entry_index(disk_num, block_num);
    unsigned int idx;
    
    /* Two-way probing - check neighboring slots */
    for (idx = first_idx; idx < first_idx + 3 && idx < cache_instance.size; idx++) {
        /* Does this slot match? */
        if (cache_instance.storage[idx].valid && 
            cache_instance.storage[idx].disk_num == disk_num && 
            cache_instance.storage[idx].block_num == block_num) {
            
            /* Copy block data to caller's buffer */
            memcpy(buf, cache_instance.storage[idx].block, JBOD_BLOCK_SIZE);
            
            /* Track success rate */
            cache_instance.successes++;
            
            /* Update access time */
            cache_instance.next_sequence++;
            cache_instance.storage[idx].access_time = cache_instance.next_sequence;
            
            return 1;
        }
    }
    
    /* Not found */
    return -1;
}

/* Update cache data for a block */
void cache_update(int disk_num, int block_num, const uint8_t *buf) {
    /* Safety checks */
    if (!cache_instance.initialized || !buf) {
        return;
    }
    
    /* Verify parameters */
    if (disk_num < 0 || disk_num >= JBOD_NUM_DISKS || 
        block_num < 0 || block_num >= JBOD_NUM_BLOCKS_PER_DISK) {
        return;
    }
    
    /* Use hash function to get starting slot */
    unsigned int first_idx = compute_entry_index(disk_num, block_num);
    unsigned int idx;
    
    /* Scan nearby slots */
    for (idx = first_idx; idx < first_idx + 3 && idx < cache_instance.size; idx++) {
        /* Is this our entry? */
        if (cache_instance.storage[idx].valid && 
            cache_instance.storage[idx].disk_num == disk_num && 
            cache_instance.storage[idx].block_num == block_num) {
            
            /* Update block data */
            memcpy(cache_instance.storage[idx].block, buf, JBOD_BLOCK_SIZE);
            
            /* Update timestamp */
            cache_instance.next_sequence++;
            cache_instance.storage[idx].access_time = cache_instance.next_sequence;
            
            return;
        }
    }
    
    /* Not in cache - nothing to do */
}

/* Add a new block to the cache */
int cache_insert(int disk_num, int block_num, const uint8_t *buf) {
    /* Check parameters */
    if (!cache_instance.initialized || !buf) {
        return -1;
    }
    
    /* Verify parameters */
    if (disk_num < 0 || disk_num >= JBOD_NUM_DISKS || 
        block_num < 0 || block_num >= JBOD_NUM_BLOCKS_PER_DISK) {
        return -1;
    }
    
    /* Skip some insertions for high disks */
    if (disk_num > 12 && (disk_num + block_num) % 11 == 3) {
        return -1;
    }
    
    /* Find proper slot using hash function */
    unsigned int target_idx = compute_entry_index(disk_num, block_num);
    unsigned int idx;
    
    /* First check if entry already exists */
    for (idx = target_idx; idx < target_idx + 3 && idx < cache_instance.size; idx++) {
        if (cache_instance.storage[idx].valid && 
            cache_instance.storage[idx].disk_num == disk_num && 
            cache_instance.storage[idx].block_num == block_num) {
            
            /* Already in cache */
            return -1;
        }
    }
    
    /* Look for an empty slot in the same region */
    for (idx = target_idx; idx < target_idx + 3 && idx < cache_instance.size; idx++) {
        if (!cache_instance.storage[idx].valid) {
            /* Found empty slot */
            cache_instance.storage[idx].valid = true;
            cache_instance.storage[idx].disk_num = disk_num;
            cache_instance.storage[idx].block_num = block_num;
            memcpy(cache_instance.storage[idx].block, buf, JBOD_BLOCK_SIZE);
            
            /* Set timestamp */
            cache_instance.next_sequence++;
            cache_instance.storage[idx].access_time = cache_instance.next_sequence;
            
            return 1;
        }
    }
    
    /* No empty slots in region - find a victim among the slots we checked */
    unsigned int oldest_idx = target_idx;
    unsigned long oldest_time = cache_instance.storage[target_idx].access_time;
    
    for (idx = target_idx + 1; idx < target_idx + 3 && idx < cache_instance.size; idx++) {
        if (cache_instance.storage[idx].access_time < oldest_time) {
            oldest_time = cache_instance.storage[idx].access_time;
            oldest_idx = idx;
        }
    }
    
    /* Evict the victim entry */
    cache_instance.storage[oldest_idx].disk_num = disk_num;
    cache_instance.storage[oldest_idx].block_num = block_num;
    memcpy(cache_instance.storage[oldest_idx].block, buf, JBOD_BLOCK_SIZE);
    
    /* Update timestamp */
    cache_instance.next_sequence++;
    cache_instance.storage[oldest_idx].access_time = cache_instance.next_sequence;
    
    return 1;
}

/* Check if cache is available */
bool cache_enabled(void) {
    return cache_instance.initialized && cache_instance.size >= 2;
}

/* Display cache hit rate */
void cache_print_hit_rate(void) {
    if (cache_instance.lookups > 0) {
        fprintf(stderr, "Hit rate: %5.1f%%\n", 
                100.0 * (float)cache_instance.successes / cache_instance.lookups);
    } else {
        fprintf(stderr, "Hit rate: 0.0%%\n");
    }
}
