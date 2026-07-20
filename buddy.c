#include <stdlib.h>
#include "buddy.h"
#define NULL ((void *)0)

/* Buddy System Implementation
 * - Minimum allocation unit is 1 page (4KB), rank=1
 * - Page size = 4K * 2^(rank-1)
 * - Valid rank = 1, 2, ..., 16
 */

/* Free list node: stored at beginning of free block */
typedef struct FreeNode {
    struct FreeNode *next;
} FreeNode;

/* Global state */
static void *mem_start = NULL;
static int total_pages = 0;

/* free_list[r] = head of free blocks at rank r (r from 1 to 16) */
/* We use FIFO ordering: add to tail, pop from head */
static FreeNode *free_list_head[17];
static FreeNode *free_list_tail[17];

/* alloc_rank[p] = allocated rank for page p (0 if not start of allocated block) */
static char *alloc_rank;

/* free_rank[p] = current buddy rank for page p (0 if allocated or merged) */
static char *free_rank;

/* Helper: check if address is valid page-aligned address within pool */
static int is_valid_page(void *p) {
    if (p == NULL) return 0;
    unsigned long addr = (unsigned long)p;
    unsigned long start = (unsigned long)mem_start;
    if (addr < start) return 0;
    unsigned long offset = addr - start;
    if (offset >= ((unsigned long)total_pages << 12)) return 0;
    if (offset & 0xFFF) return 0;  /* Not aligned to 4KB */
    return 1;
}

/* Get page index from address */
static int page_index(void *p) {
    return ((unsigned long)p - (unsigned long)mem_start) >> 12;
}

/* Get address from page index */
static void *page_addr(int idx) {
    return (void *)((unsigned long)mem_start + ((unsigned long)idx << 12));
}

/* Get buddy address at given rank */
static void *buddy_addr(void *p, int rank) {
    unsigned long offset = (unsigned long)p - (unsigned long)mem_start;
    unsigned long buddy_off = offset ^ (1UL << (rank + 11));  /* rank 1 = 2^12 bytes */
    return (void *)((unsigned long)mem_start + buddy_off);
}

/* Add block to tail of free list at given rank (FIFO) */
static void list_add_tail(void *p, int rank) {
    FreeNode *node = (FreeNode *)p;
    node->next = NULL;
    if (free_list_tail[rank]) {
        free_list_tail[rank]->next = node;
    } else {
        free_list_head[rank] = node;
    }
    free_list_tail[rank] = node;
}

/* Add block to head of free list (LIFO, used for buddy splitting) */
static void list_add_head(void *p, int rank) {
    FreeNode *node = (FreeNode *)p;
    node->next = free_list_head[rank];
    free_list_head[rank] = node;
    if (!free_list_tail[rank]) {
        free_list_tail[rank] = node;
    }
}

/* Remove block from free list at given rank */
static void list_remove(void *p, int rank) {
    FreeNode **pp = &free_list_head[rank];
    FreeNode *prev = NULL;
    while (*pp) {
        if (*pp == (FreeNode *)p) {
            *pp = (*pp)->next;
            if (!*pp) {
                free_list_tail[rank] = prev;
            }
            return;
        }
        prev = *pp;
        pp = &(*pp)->next;
    }
}

/* Pop block from head of free list at given rank */
static void *list_pop(int rank) {
    FreeNode *node = free_list_head[rank];
    if (node) {
        free_list_head[rank] = node->next;
        if (!free_list_head[rank]) {
            free_list_tail[rank] = NULL;
        }
        return node;
    }
    return NULL;
}

/* Check if free list is empty */
static int list_empty(int rank) {
    return free_list_head[rank] == NULL;
}

/* Initialize the buddy system */
int init_page(void *p, int pgcount) {
    mem_start = p;
    total_pages = pgcount;
    
    /* Clear free lists */
    for (int r = 0; r <= 16; r++) {
        free_list_head[r] = NULL;
        free_list_tail[r] = NULL;
    }
    
    /* Allocate tracking arrays */
    alloc_rank = (char *)malloc(pgcount * sizeof(char));
    free_rank = (char *)malloc(pgcount * sizeof(char));
    
    for (int i = 0; i < pgcount; i++) {
        alloc_rank[i] = 0;
        free_rank[i] = 0;
    }
    
    /* Add all pages to free pool, organized as buddy blocks */
    /* Walk through pages and create largest possible aligned blocks */
    int idx = 0;
    while (idx < pgcount) {
        int remaining = pgcount - idx;
        
        /* Find largest rank that fits and is aligned */
        int best_rank = 1;
        for (int r = 16; r >= 1; r--) {
            int size = 1 << (r - 1);  /* pages needed */
            if (size <= remaining && (idx & (size - 1)) == 0) {
                best_rank = r;
                break;
            }
        }
        
        /* Add this block to free list (FIFO - add to tail) */
        int size = 1 << (best_rank - 1);
        list_add_tail(page_addr(idx), best_rank);
        
        /* Mark all pages in this block with their free rank */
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
        if (!list_empty(r)) {
            src_rank = r;
            break;
        }
    }
    
    if (src_rank < 0) {
        return ERR_PTR(-ENOSPC);
    }
    
    /* Split blocks down to desired rank */
    while (src_rank > rank) {
        void *block = list_pop(src_rank);
        int idx = page_index(block);
        int size = 1 << (src_rank - 1);
        
        /* Clear free rank for these pages */
        for (int i = 0; i < size; i++) {
            free_rank[idx + i] = 0;
        }
        
        /* Split into two buddies at rank src_rank-1 */
        int half = size >> 1;
        void *buddy1 = block;
        void *buddy2 = page_addr(idx + half);
        
        /* Add both to free list at lower rank (using head for buddies) */
        list_add_head(buddy2, src_rank - 1);
        list_add_head(buddy1, src_rank - 1);
        
        /* Mark free rank for both halves */
        for (int i = 0; i < half; i++) {
            free_rank[idx + i] = src_rank - 1;
            free_rank[idx + half + i] = src_rank - 1;
        }
        
        src_rank--;
    }
    
    /* Now we have a block at exact rank */
    void *block = list_pop(rank);
    if (!block) {
        return ERR_PTR(-ENOSPC);
    }
    
    int idx = page_index(block);
    int size = 1 << (rank - 1);
    
    /* Mark as allocated */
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
    
    /* Check if this page is the start of an allocated block */
    if (alloc_rank[idx] == 0) {
        return -EINVAL;
    }
    
    int rank = alloc_rank[idx];
    alloc_rank[idx] = 0;  /* Clear allocation marker */
    
    int size = 1 << (rank - 1);
    
    /* Mark as free */
    for (int i = 0; i < size; i++) {
        free_rank[idx + i] = rank;
    }
    
    /* Try to merge with buddy */
    while (rank < 16) {
        void *buddy = buddy_addr(p, rank);
        int buddy_idx = page_index(buddy);
        
        /* Check if buddy is within bounds */
        if (buddy_idx < 0 || buddy_idx >= total_pages) {
            break;
        }
        
        /* Check if buddy is free at same rank */
        int buddy_free = 1;
        int buddy_size = 1 << (rank - 1);
        
        if (buddy_idx + buddy_size > total_pages) {
            break;
        }
        
        /* Buddy must be completely free with matching rank */
        for (int i = 0; i < buddy_size; i++) {
            if (free_rank[buddy_idx + i] != rank) {
                buddy_free = 0;
                break;
            }
        }
        
        if (!buddy_free) {
            break;
        }
        
        /* Check if buddy is in our free list (not just marked free) */
        int in_free_list = 0;
        FreeNode *node = free_list_head[rank];
        while (node) {
            if ((void *)node == buddy) {
                in_free_list = 1;
                break;
            }
            node = node->next;
        }
        
        if (!in_free_list) {
            break;
        }
        
        /* Merge: remove buddy from free list */
        list_remove(buddy, rank);
        
        /* Coalesce to larger block */
        void *lower = (p < buddy) ? p : buddy;
        int lower_idx = page_index(lower);
        
        rank++;
        size = 1 << (rank - 1);
        
        /* Update free rank for merged block */
        for (int i = 0; i < size; i++) {
            free_rank[lower_idx + i] = rank;
        }
        
        p = lower;
        idx = lower_idx;
    }
    
    /* Add final merged block to free list */
    list_add_tail(p, rank);
    
    return OK;
}

/* Query the rank of a page */
int query_ranks(void *p) {
    if (!is_valid_page(p)) {
        return -EINVAL;
    }
    
    int idx = page_index(p);
    
    /* If allocated, return allocation rank */
    if (alloc_rank[idx] > 0) {
        return alloc_rank[idx];
    }
    
    /* If free, return the rank of the free block this page belongs to */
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
    
    int count = 0;
    FreeNode *node = free_list_head[rank];
    while (node) {
        count++;
        node = node->next;
    }
    
    return count;
}
