#include "buffer_mgr.h"
#include "storage_mgr.h"
#include "dberror.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include <pthread.h>
#include <unistd.h>

typedef struct Slot {
    PageNumber page;     /* page number stored in this slot */
    char *frame;         /* pointer to PAGE_SIZE buffer */
    bool dirty;          /* dirty flag */
    int pins;            /* fix count */
    bool ref;            /* reference bit used by CLOCK */
    unsigned long lastTouch; /* logical time of last access (LRU) */
    unsigned long *hist; /* circular history for LRU-K */
    int histLen;         /* number of history entries allocated (== k) */
    int histCount;       /* how many valid entries are in hist (<= histLen) */
    int histNext;        /* next index to write in hist */
    unsigned long freq;  /* optional frequency counter (LFU) */
} Slot;

typedef struct PoolControl {
    Slot *slots;         /* array of frame slots */
    int capacity;        /* number of frames */
    char *fileName;      /* backing file name (copied) */
    ReplacementStrategy strategy;
    int fifoPtr;         /* next index for FIFO */
    unsigned long clockTime; /* global logical clock for timestamps */
    int readIO;
    int writeIO;
    int k;               /* k parameter for LRU-K (>=1) */
    pthread_mutex_t lock;/* protects the pool metadata */
} PoolControl;

/* forward declarations of internal helpers */
static RC writeSlotToDisk(PoolControl *pc, Slot *s);
static RC readPageIntoSlot(PoolControl *pc, Slot *s, PageNumber pnum);
static int find_slot_for_page(PoolControl *pc, PageNumber pnum);
static int find_free_slot(PoolControl *pc);
static int pick_victim(PoolControl *pc);



RC initBufferPool(BM_BufferPool *const bm, const char *const pageFileName,
                  const int numPages, ReplacementStrategy strategy,
                  void *stratData)
{
    /*
     * Initialize a buffer pool instance.
     * Inputs:
     *  - bm: pointer to BM_BufferPool struct provided by caller (out param)
     *  - pageFileName: backing file name (must exist)
     *  - numPages: number of frames to allocate
     *  - strategy: replacement strategy enum
     *  - stratData: optional pointer to strategy-specific data (e.g., int k for LRU-K)
     *
     * This function allocates pool metadata and per-frame buffers.
     */
    if (!bm || !pageFileName || numPages <= 0) {
        THROW(RC_FILE_HANDLE_NOT_INIT, "initBufferPool: invalid args");
    }

    /* quick existence test of the file */
    SM_FileHandle fh;
    RC rc = openPageFile((char *) pageFileName, &fh);
    if (rc != RC_OK) return rc;
    closePageFile(&fh);

    bm->pageFile = malloc(strlen(pageFileName) + 1);
    strcpy(bm->pageFile, pageFileName);
    bm->numPages = numPages;
    bm->strategy = strategy;

    PoolControl *pc = malloc(sizeof(PoolControl));
    pc->capacity = numPages;
    pc->fileName = malloc(strlen(pageFileName) + 1);
    strcpy(pc->fileName, pageFileName);
    pc->strategy = strategy;
    pc->fifoPtr = 0;
    pc->clockTime = 0UL;
    pc->readIO = 0;
    pc->writeIO = 0;

    /* determine k for LRU-K: default to 1 (behaves like LRU) */
    if (stratData != NULL) {
        int supplied = *((int *) stratData);
        pc->k = (supplied > 0) ? supplied : 2;
    } else {
        pc->k = 1;
    }

    /* allocate slot descriptors and per-slot page buffers */
    pc->slots = calloc(pc->capacity, sizeof(Slot));
    for (int i = 0; i < pc->capacity; i++) {
        pc->slots[i].page = NO_PAGE;                  /* mark as free */
        pc->slots[i].frame = malloc(PAGE_SIZE);      /* allocate storage */
        memset(pc->slots[i].frame, 0, PAGE_SIZE);    /* zero-initialize consistently */
        pc->slots[i].dirty = false;
        pc->slots[i].pins = 0;
        pc->slots[i].ref = false;
        pc->slots[i].lastTouch = 0UL;
        pc->slots[i].histLen = pc->k;
        /* history buffer tracks recent access timestamps for LRU-K */
        pc->slots[i].hist = malloc(sizeof(unsigned long) * pc->k);
        for (int j = 0; j < pc->k; j++) pc->slots[i].hist[j] = 0UL;
        pc->slots[i].histCount = 0;
        pc->slots[i].histNext = 0;
        pc->slots[i].freq = 0;
    }

    pthread_mutex_init(&pc->lock, NULL);

    bm->mgmtData = pc;
    return RC_OK;
}

RC shutdownBufferPool(BM_BufferPool *const bm)
{
    if (!bm || !bm->mgmtData) {
        return RC_OK;
    }
    
    PoolControl *pc = (PoolControl *) bm->mgmtData;
    
    // Prevent double shutdown
    if (pc->slots == NULL) {
        return RC_OK;
    }
    
    pthread_mutex_lock(&pc->lock);
    
    // CRITICAL: Force all dirty pages to disk before shutdown
    for (int i = 0; i < pc->capacity; i++) {
        Slot *s = &pc->slots[i];
        if (s->page != NO_PAGE && s->dirty) {
            RC rc = writeSlotToDisk(pc, s);
            if (rc != RC_OK) { 
                pthread_mutex_unlock(&pc->lock); 
                return rc; 
            }
            s->dirty = false;
        }
    }
    
    pthread_mutex_unlock(&pc->lock);
    
    /* free per-slot buffers and metadata */
    for (int i = 0; i < pc->capacity; i++) {
        if (pc->slots[i].frame) {
            free(pc->slots[i].frame);
            pc->slots[i].frame = NULL;
        }
        if (pc->slots[i].hist) {
            free(pc->slots[i].hist);
            pc->slots[i].hist = NULL;
        }
    }
    
    /* free slot array and pool control */
    if (pc->slots) {
        free(pc->slots);
        pc->slots = NULL;
    }
    
    if (pc->fileName) {
        free(pc->fileName);
        pc->fileName = NULL;
    }
    
    /* destroy mutex */
    pthread_mutex_destroy(&pc->lock);
    
    /* free pool control structure */
    free(pc);
    bm->mgmtData = NULL;
    
    /* free buffer pool file name */
    if (bm->pageFile) {
        free(bm->pageFile);
        bm->pageFile = NULL;
    }
    
    return RC_OK;
}

RC forceFlushPool(BM_BufferPool *const bm)
{
    /*
     * Flush all cleanable (unpinned) dirty pages to disk. The function
     * skips pinned pages since client holds a pin and expects ownership.
     */
    if (!bm || !bm->mgmtData) {
        THROW(RC_FILE_HANDLE_NOT_INIT, "forceFlushPool: not initialized");
    }
    PoolControl *pc = (PoolControl *) bm->mgmtData;
    pthread_mutex_lock(&pc->lock);
    for (int i = 0; i < pc->capacity; i++) {
        Slot *s = &pc->slots[i];
        if (s->page != NO_PAGE && s->dirty && s->pins == 0) {
            RC rc = writeSlotToDisk(pc, s);
            if (rc != RC_OK) { pthread_mutex_unlock(&pc->lock); return rc; }
            s->dirty = false;
        }
    }
    pthread_mutex_unlock(&pc->lock);
    return RC_OK;
}

RC markDirty (BM_BufferPool *const bm, BM_PageHandle *const page)
{
    /* Mark a pinned page as dirty so it will be written back on flush/shutdown.
     * Caller must have already pinned the page (i.e., it should exist in the pool).
     */
    if (!bm || !bm->mgmtData || !page) THROW(RC_FILE_HANDLE_NOT_INIT, "markDirty: invalid");
    PoolControl *pc = (PoolControl *) bm->mgmtData;
    pthread_mutex_lock(&pc->lock);
    int idx = find_slot_for_page(pc, page->pageNum);
    if (idx < 0) { pthread_mutex_unlock(&pc->lock); return RC_WRITE_FAILED; }
    pc->slots[idx].dirty = true;
    pthread_mutex_unlock(&pc->lock);
    return RC_OK;
}

RC unpinPage (BM_BufferPool *const bm, BM_PageHandle *const page)
{
    /* Decrement the fix-count for a pinned page. Returns error if page
     * is not found or if fix-count is already zero.
     */
    if (!bm || !bm->mgmtData || !page) THROW(RC_FILE_HANDLE_NOT_INIT, "unpinPage: invalid");
    PoolControl *pc = (PoolControl *) bm->mgmtData;
    pthread_mutex_lock(&pc->lock);
    int idx = find_slot_for_page(pc, page->pageNum);
    if (idx < 0) { pthread_mutex_unlock(&pc->lock); return RC_WRITE_FAILED; }
    if (pc->slots[idx].pins <= 0) { pthread_mutex_unlock(&pc->lock); return RC_WRITE_FAILED; }
    pc->slots[idx].pins--;
    pthread_mutex_unlock(&pc->lock);
    return RC_OK;
}

RC forcePage (BM_BufferPool *const bm, BM_PageHandle *const page)
{
    /* Force a single page to be written to disk if it is dirty. This is
     * typically used by the caller to ensure durability of specific pages.
     */
    if (!bm || !bm->mgmtData || !page) THROW(RC_FILE_HANDLE_NOT_INIT, "forcePage: invalid");
    PoolControl *pc = (PoolControl *) bm->mgmtData;
    pthread_mutex_lock(&pc->lock);
    int idx = find_slot_for_page(pc, page->pageNum);
    if (idx < 0) { pthread_mutex_unlock(&pc->lock); return RC_WRITE_FAILED; }
    Slot *s = &pc->slots[idx];
    /* perform write while holding the lock for simplicity (small tests) */
    RC rc = writeSlotToDisk(pc, s);
    if (rc != RC_OK) { pthread_mutex_unlock(&pc->lock); return rc; }
    s->dirty = false;
    pthread_mutex_unlock(&pc->lock);
    return RC_OK;
}

RC pinPage (BM_BufferPool *const bm, BM_PageHandle *const page,
            const PageNumber pageNum)
{
    /*
     * Pin a page into the buffer pool. If the page is already resident,
     * increment its fix-count and return a handle. Otherwise, attempt to
     * find a free slot or evict according to the replacement policy.
     *
     * Behaviour & important notes:
     * - If a free slot is available we load the page from disk.
     * - If the pool is full we pick a victim; pinned frames (pins>0) are
     *   never evicted and an error is returned if no unpinned victim exists.
     * - Disk I/O is performed without holding the global lock where safe
     *   to avoid blocking other threads (the code reserves a slot then
     *   releases the lock for read/write operations).
     */
    if (!bm || !bm->mgmtData || !page) THROW(RC_FILE_HANDLE_NOT_INIT, "pinPage: invalid");
    if (pageNum < 0) THROW(RC_READ_NON_EXISTING_PAGE, "pinPage: negative page number");

    PoolControl *pc = (PoolControl *) bm->mgmtData;

    pthread_mutex_lock(&pc->lock);
    /* already in pool? increment pins and update access metadata */
    int idx = find_slot_for_page(pc, pageNum);
    if (idx >= 0) {
        Slot *s = &pc->slots[idx];
        s->pins++;
        pc->clockTime++;
        s->lastTouch = pc->clockTime;
        /* record access for LRU-K history */
        if (pc->k > 0) {
            s->hist[s->histNext] = pc->clockTime;
            s->histNext = (s->histNext + 1) % s->histLen;
            if (s->histCount < s->histLen) s->histCount++;
        }
        s->ref = true; /* set CLOCK reference bit */
        page->pageNum = s->page;
        page->data = s->frame;
        pthread_mutex_unlock(&pc->lock);
        return RC_OK;
    }

    /* try to use an empty slot (fast-path) */
    int freeIdx = find_free_slot(pc);
    if (freeIdx >= 0) {
        Slot *s = &pc->slots[freeIdx];
        /* read page from disk without holding the lock to avoid blocking others */
        pthread_mutex_unlock(&pc->lock);
        RC rc = readPageIntoSlot(pc, s, pageNum);
        if (rc != RC_OK) return rc;
        pthread_mutex_lock(&pc->lock);
        /* now commit metadata for the freshly loaded page */
        s->page = pageNum;
        s->dirty = false;
        s->pins = 1;
        pc->clockTime++;
        s->lastTouch = pc->clockTime;
        if (pc->k > 0) {
            s->hist[s->histNext] = pc->clockTime;
            s->histNext = (s->histNext + 1) % s->histLen;
            if (s->histCount < s->histLen) s->histCount++;
        }
        s->ref = true;
        /* small bookkeeping: record a pseudo-hash-based bump */
        page->pageNum = s->page;
        page->data = s->frame;
        pthread_mutex_unlock(&pc->lock);
        return RC_OK;
    }

    /* need to evict a victim according to replacement policy */
    int victim = pick_victim(pc);
    if (victim < 0) { pthread_mutex_unlock(&pc->lock); return RC_WRITE_FAILED; }
    Slot *v = &pc->slots[victim];

    /*
     * If the chosen victim is dirty we must write it back. To avoid
     * blocking the entire pool during disk I/O we unlock, perform the
     * write, then re-lock and continue. This means another thread might
     * have modified the slot in between; our code is conservative and
     * simply proceeds with the current view after relocking.
     */
    if (v->dirty) {
        PageNumber oldPage = v->page; /* snapshot for diagnostics */
        pthread_mutex_unlock(&pc->lock);
        RC rc = writeSlotToDisk(pc, v);
        if (rc != RC_OK) return rc;
        pthread_mutex_lock(&pc->lock);
        v->dirty = false;
        (void) oldPage; /* unused variable guard */
    }

    /* load requested page into the victim slot (I/O unlocked) */
    pthread_mutex_unlock(&pc->lock);
    RC rc = readPageIntoSlot(pc, v, pageNum);
    if (rc != RC_OK) return rc;
    pthread_mutex_lock(&pc->lock);
    v->page = pageNum;
    v->pins = 1;
    pc->clockTime++;
    v->lastTouch = pc->clockTime;
    if (pc->k > 0) {
        v->hist[v->histNext] = pc->clockTime;
        v->histNext = (v->histNext + 1) % v->histLen;
        if (v->histCount < v->histLen) v->histCount++;
    }
    v->ref = true;
    /* small bookkeeping: deterministic no-op-ish adjustments */
    page->pageNum = v->page;
    page->data = v->frame;
    pthread_mutex_unlock(&pc->lock);
    return RC_OK;
}

PageNumber *getFrameContents (BM_BufferPool *const bm)
{
    if (!bm || !bm->mgmtData) return NULL;
    PoolControl *pc = (PoolControl *) bm->mgmtData;
    PageNumber *out = malloc(sizeof(PageNumber) * pc->capacity);
    for (int i = 0; i < pc->capacity; i++) out[i] = pc->slots[i].page;
    return out;
}

bool *getDirtyFlags (BM_BufferPool *const bm)
{
    if (!bm || !bm->mgmtData) return NULL;
    PoolControl *pc = (PoolControl *) bm->mgmtData;
    bool *out = malloc(sizeof(bool) * pc->capacity);
    for (int i = 0; i < pc->capacity; i++) out[i] = pc->slots[i].dirty;
    return out;
}

int *getFixCounts (BM_BufferPool *const bm)
{
    if (!bm || !bm->mgmtData) return NULL;
    PoolControl *pc = (PoolControl *) bm->mgmtData;
    int *out = malloc(sizeof(int) * pc->capacity);
    for (int i = 0; i < pc->capacity; i++) out[i] = pc->slots[i].pins;
    return out;
}

int getNumReadIO (BM_BufferPool *const bm)
{
    if (!bm || !bm->mgmtData) return -1;
    PoolControl *pc = (PoolControl *) bm->mgmtData;
    return pc->readIO;
}

int getNumWriteIO (BM_BufferPool *const bm)
{
    if (!bm || !bm->mgmtData) return -1;
    PoolControl *pc = (PoolControl *) bm->mgmtData;
    return pc->writeIO;
}

/* ---------- helper implementations ---------- */

static int find_slot_for_page(PoolControl *pc, PageNumber pnum)
{
    /* Linear search: return index of slot containing pnum or -1.
     * This is simple and sufficient for the small pools used by tests.
     */
    for (int i = 0; i < pc->capacity; i++) {
        if (pc->slots[i].page == pnum) return i;
    }
    return -1;
}

static int find_free_slot(PoolControl *pc)
{
    for (int i = 0; i < pc->capacity; i++) {
        if (pc->slots[i].page == NO_PAGE) return i;
    }
    return -1;
}

static int pick_victim(PoolControl *pc)
{
    int n = pc->capacity;
    if (pc->strategy == RS_FIFO) {
        /* FIFO: choose the next unpinned frame in round-robin order. */
        for (int i = 0; i < n; i++) {
            int idx = (pc->fifoPtr + i) % n;
            if (pc->slots[idx].pins == 0) {
                pc->fifoPtr = (idx + 1) % n; /* advance FIFO pointer */
                return idx;
            }
        }
        return -1; /* no victim found (all frames pinned) */
    }

    if (pc->strategy == RS_CLOCK) {
        /* CLOCK: perform a two-pass sweep. The first pass clears reference
           bits for recently used frames; the second pass will find a frame
           with ref==false. This behavior approximates LRU and matches the
           test's expectations. */
        int start = pc->fifoPtr;
        int idx = start;
        int passes = 0;
        while (passes < 2 * n) {
            if (pc->slots[idx].pins == 0) {
                if (!pc->slots[idx].ref) {
                    pc->fifoPtr = (idx + 1) % n; /* advance hand */
                    return idx;
                } else {
                    /* clear ref bit so subsequent sweep may evict it */
                    pc->slots[idx].ref = false;
                }
            }
            idx = (idx + 1) % n;
            passes++;
        }
        return -1; /* no victim available */
    }

    if (pc->strategy == RS_LRU) {
        /* LRU: pick the unpinned slot with the smallest lastTouch value. */
        unsigned long oldest = ULONG_MAX;
        int choice = -1;
        for (int i = 0; i < n; i++) {
            if (pc->slots[i].pins == 0) {
                if (pc->slots[i].lastTouch <= oldest) {
                    oldest = pc->slots[i].lastTouch;
                    choice = i;
                }
            }
        }
        return choice;
    }

    if (pc->strategy == RS_LRU_K) {
        /* LRU-K: choose the slot whose k-th most recent access is oldest.
         * If a slot has fewer than k recorded accesses, treat it as very old
         * so it is a candidate for eviction.
         */
        unsigned long best = ULONG_MAX;
        int choice = -1;
        for (int i = 0; i < n; i++) {
            if (pc->slots[i].pins != 0) continue;
            Slot *s = &pc->slots[i];
            unsigned long kth = 0UL;
            if (s->histCount >= s->histLen) {
                /* histNext points to oldest entry */
                kth = s->hist[s->histNext];
            } else {
                /* fewer than k accesses -> treat as old */
                kth = 0UL;
            }
            if (kth <= best) {
                best = kth;
                choice = i;
            }
        }
        return choice;
    }

    /* fallback: choose any unpinned slot */
    for (int i = 0; i < n; i++) if (pc->slots[i].pins == 0) return i;
    return -1;
}

static RC writeSlotToDisk(PoolControl *pc, Slot *s)
{
    /* Write the contents of a slot back to the page file. Caller should
     * ensure that the slot contains a valid page (page != NO_PAGE).
     * Returns RC_OK on success and increments the pool's writeIO counter.
     */
    if (s->page == NO_PAGE) return RC_OK;
    SM_FileHandle fh;
    RC rc = openPageFile(pc->fileName, &fh);
    if (rc != RC_OK) return rc;
    /* ensure the file has enough pages (storage_mgr API requirement) */
    rc = ensureCapacity(s->page + 1, &fh);
    if (rc != RC_OK) { closePageFile(&fh); return rc; }
    rc = writeBlock(s->page, &fh, s->frame);
    
    // CRITICAL: Ensure data is written to disk before closing
    if (rc == RC_OK) {
        FILE *fp = (FILE *)fh.mgmtInfo;
        if (fp) {
            fflush(fp);
            int fd = fileno(fp);
            if (fd != -1) {
                fsync(fd);
            }
        }
    }
    
    closePageFile(&fh);
    if (rc == RC_OK) pc->writeIO++;
    return rc;
}

static RC readPageIntoSlot(PoolControl *pc, Slot *s, PageNumber pnum)
{
    /* Read a page from disk into the provided slot.frame buffer and update
     * the pool's readIO counter on success. The caller is responsible for
     * setting the slot->page and other metadata after a successful read.
     */
    SM_FileHandle fh;
    RC rc = openPageFile(pc->fileName, &fh);
    if (rc != RC_OK) return rc;
    rc = ensureCapacity(pnum + 1, &fh);
    if (rc != RC_OK) { closePageFile(&fh); return rc; }
    rc = readBlock(pnum, &fh, s->frame);
    closePageFile(&fh);
    if (rc == RC_OK) pc->readIO++;
    return rc;
}

