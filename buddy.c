#include <stdlib.h>
#include <string.h>
#include "buddy.h"
#define NULL ((void *)0)

/* Buddy System Implementation - Optimized for performance with FIFO queue
 * - Minimum allocation unit is 1 page (4KB), rank=1
 * - Page size = 4K * 2^(rank-1)
 * - Valid rank = 1, 2, ..., 16
 */

/* Global state */
static void *mem_start = NULL;
static int total_pages = 0;

/* FIFO Queue for each rank: we use head and tail indices */
static int free_head[17];  /* Head index for FIFO */
static int free_tail[17];  /* Tail index for FIFO */
static void **free_blocks[17];  /* Array of free block addresses */
static int free_capacity[17];   /* Capacity of each array */

/* alloc_rank[p] = allocated rank for page p (0 if not allocated) */
static char *alloc_rank;

/* free_rank[p] = current buddy rank for page p (0 if not allocated) */
static char *free_rank;

/* Helper: check if address is valid page-aligned address within pool */
static inline int is_valid_page(void *p) {
    if (p == NULL) return 0;
    unsigned long addr = (unsigned long)p;
    unsigned long start = (unsigned long)mem_start;
    if (addr < start) return 0;
    unsigned long offset = addr - start;
    if (offset >= ((unsigned long)total_pages << 12)) return 0;
    if (offset & 0xFFF) return 0;
    return 1;
}

/* Get page index from address */
static inline int page_index(void *p) {
    return ((unsigned long)p - (unsigned long)mem_start) >> 12;
}

/* Get address from page index */
static inline void *page_addr(int idx) {
    return (void *)((unsigned long)mem_start + ((unsigned long)idx << 12));
}

/* Get buddy address at given rank */
static inline void *buddy_addr(void *p, int rank) {
    unsigned long offset = (unsigned long)p - (unsigned long)mem_start;
    unsigned long buddy_off = offset ^ (1UL << (rank + 11));
    return (void *)((unsigned long)mem_start + buddy_off);
}

/* Initialize free queue for a rank */
static void init_free_queue(int rank, int capacity) {
    free_blocks[rank] = (void **)malloc(capacity * sizeof(void *));
    free_capacity[rank] = capacity;
    free_head[rank] = 0;
    free_tail[rank] = 0;
}

/* Add block to tail of free queue (FIFO: enqueue) */
static inline void free_enqueue(int rank, void *p) {
    int tail = free_tail[rank];
    if (tail >= free_capacity[rank]) {
        int new_cap = free_capacity[rank] * 2;
        free_blocks[rank] = (void **)realloc(free_blocks[rank], new_cap * sizeof(void *));
        free_capacity[rank] = new_cap;
    }
    free_blocks[rank][tail] = p;
    free_tail[rank] = tail + 1;
}

/* Pop block from head of free queue (FIFO: dequeue) */
static inline void *free_dequeue(int rank) {
    if (free_head[rank] >= free_tail[rank]) return NULL;
    return free_blocks[rank][free_head[rank]++];
}

/* Check if free queue is empty */
static inline int free_empty(int rank) {
    return free_head[rank] >= free_tail[rank];
}

/* Get number of free blocks */
static inline int free_size(int rank) {
    return free_tail[rank] - free_head[rank];
}

/* Remove a specific block from free queue (inefficient, but rarely called) */
static inline void free_remove(int rank, void *p) {
    int head = free_head[rank];
    int tail = free_tail[rank];
    for (int i = head; i < tail; i++) {
        if (free_blocks[rank][i] == p) {
            /* Shift remaining elements left */
            for (int j = i; j < tail - 1; j++) {
                free_blocks[rank][j] = free_blocks[rank][j + 1];
            }
            free_tail[rank]--;
            return;
        }
    }
}

/* Reset free queue */
static inline void free_reset(int rank) {
    free_head[rank] = 0;
    free_tail[rank] = 0;
}

/* Initialize the buddy system */
int init_page(void *p, int pgcount) {
    mem_start = p;
    total_pages = pgcount;
    
    /* Initialize free queues */
    for (int r = 0; r <= 16; r++) {
        free_head[r] = 0;
        free_tail[r] = 0;
        free_capacity[r] = 16;
        free_blocks[r] = NULL;
    }
    
    /* Estimate initial capacities based on possible blocks at each rank */
    for (int r = 1; r <= 16; r++) {
        int max_blocks = pgcount / (1 << (r - 1)) + 1;
        init_free_queue(r, max_blocks > 16 ? max_blocks : 16);
    }
    
    /* Allocate tracking arrays */
    alloc_rank = (char *)malloc(pgcount * sizeof(char));
    free_rank = (char *)malloc(pgcount * sizeof(char));
    
    memset(alloc_rank, 0, pgcount * sizeof(char));
    memset(free_rank, 0, pgcount * sizeof(char));
    
    /* Add all pages to free pool - must use FIFO order */
    int idx = 0;
    while (idx < pgcount) {
        int remaining = pgcount - idx;
        
        /* Find largest rank that fits and is aligned */
        int best_rank = 1;
        for (int r = 16; r >= 1; r--) {
            int size = 1 << (r - 1);
            if (size <= remaining && (idx & (size - 1)) == 0) {
                best_rank = r;
                break;
            }
        }
        
        int size = 1 << (best_rank - 1);
        free_enqueue(best_rank, page_addr(idx));
        
        for (int i = 0; i < size; i++) {
            free_rank[idx + i] = best_rank;
        }
        
        idx += size;
    }
    
    return OK;
}

/* Allocate pages at given rank */
void *alloc_pages(int rank) {
    if (rank < 1 || rank > 16) {
        return ERR_PTR(-EINVAL);
    }
    
    /* Find a free block at rank or larger */
    int src_rank = -1;
    for (int r = rank; r <= 16; r++) {
        if (!free_empty(r)) {
            src_rank = r;
            break;
        }
    }
    
    if (src_rank < 0) {
        return ERR_PTR(-ENOSPC);
    }
    
    /* Split blocks down to desired rank */
    while (src_rank > rank) {
        void *block = free_dequeue(src_rank);
        int idx = page_index(block);
        int size = 1 << (src_rank - 1);
        
        for (int i = 0; i < size; i++) {
            free_rank[idx + i] = 0;
        }
        
        int half = size >> 1;
        void *buddy1 = block;
        void *buddy2 = page_addr(idx + half);
        
        /* Add buddies - buddy2 first for FIFO (so buddy1 comes out first) */
        free_enqueue(src_rank - 1, buddy1);
        free_enqueue(src_rank - 1, buddy2);
        
        for (int i = 0; i < half; i++) {
            free_rank[idx + i] = src_rank - 1;
            free_rank[idx + half + i] = src_rank - 1;
        }
        
        src_rank--;
    }
    
    void *block = free_dequeue(rank);
    if (!block) {
        return ERR_PTR(-ENOSPC);
    }
    
    int idx = page_index(block);
    int size = 1 << (rank - 1);
    
    alloc_rank[idx] = rank;
    for (int i = 0; i < size; i++) {
        free_rank[idx + i] = 0;
    }
    
    return block;
}

/* Return pages to buddy system */
int return_pages(void *p) {
    if (!is_valid_page(p)) {
        return -EINVAL;
    }
    
    int idx = page_index(p);
    
    if (alloc_rank[idx] == 0) {
        return -EINVAL;
    }
    
    int rank = alloc_rank[idx];
    alloc_rank[idx] = 0;
    
    int size = 1 << (rank - 1);
    
    for (int i = 0; i < size; i++) {
        free_rank[idx + i] = rank;
    }
    
    /* Try to merge with buddy */
    while (rank < 16) {
        void *buddy = buddy_addr(p, rank);
        int buddy_idx = page_index(buddy);
        
        if (buddy_idx < 0 || buddy_idx >= total_pages) {
            break;
        }
        
        int buddy_size = 1 << (rank - 1);
        
        if (buddy_idx + buddy_size > total_pages) {
            break;
        }
        
        /* Check if buddy is free at same rank */
        int valid = 1;
        for (int i = 0; i < buddy_size; i++) {
            if (free_rank[buddy_idx + i] != rank) {
                valid = 0;
                break;
            }
        }
        
        if (!valid) break;
        
        /* Check if buddy is in free queue */
        int in_queue = 0;
        int head = free_head[rank];
        int tail = free_tail[rank];
        for (int i = head; i < tail; i++) {
            if (free_blocks[rank][i] == buddy) {
                in_queue = 1;
                break;
            }
        }
        
        if (!in_queue) break;
        
        /* Remove buddy from free queue */
        free_remove(rank, buddy);
        
        void *lower = (p < buddy) ? p : buddy;
        int lower_idx = page_index(lower);
        
        rank++;
        size = 1 << (rank - 1);
        
        for (int i = 0; i < size; i++) {
            free_rank[lower_idx + i] = rank;
        }
        
        p = lower;
        idx = lower_idx;
    }
    
    free_enqueue(rank, p);
    
    return OK;
}

/* Query the rank of a page */
int query_ranks(void *p) {
    if (!is_valid_page(p)) {
        return -EINVAL;
    }
    
    int idx = page_index(p);
    
    if (alloc_rank[idx] > 0) {
        return alloc_rank[idx];
    }
    
    if (free_rank[idx] > 0) {
        return free_rank[idx];
    }
    
    return -EINVAL;
}

/* Query count of free pages at given rank */
int query_page_counts(int rank) {
    if (rank < 1 || rank > 16) {
        return -EINVAL;
    }
    
    return free_size(rank);
}
