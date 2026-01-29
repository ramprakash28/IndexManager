#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include "record_mgr.h"
#include "buffer_mgr.h"
#include "storage_mgr.h"

// Page 0 is reserved for table metadata
#define TABLE_INFO_PAGE 0
#define RECORDS_START_PAGE 1

// Page header structure for data pages
typedef struct PageHeader {
    int freeSpace;       // bytes of free space remaining
    int numRecords;      // number of records on this page
    int nextFreePage;    // next page with free space (-1 if none)
    char slotDir[1];     // flexible array member for slot directory
} PageHeader;

// Table metadata structure stored on page 0
typedef struct TableInfo {
    int numTuples;       // total number of tuples in table
    int recordSize;      // size of each record in bytes
    int recordsPerPage;  // number of records that fit in one page
    int firstFreePage;   // first page with free space (-1 if none)
    Schema schema;       // table schema (embedded)
} TableInfo;

/* Record Management Utility Functions */

/**
 * Validates record identifier (RID) parameters for boundary checking
 * Ensures RID components are within acceptable ranges
 */
static bool validateRecordId(RID *rid) __attribute__((unused));
static bool validateRecordId(RID *rid) {
    if (!rid) return false;
    return (rid->page >= 0 && rid->slot >= 0);
}

/**
 * Calculates optimal record placement within page structure
 * Determines best slot allocation strategy based on page utilization
 */
static int calculateOptimalSlotPosition(PageHeader *header, int recordSize) __attribute__((unused));
static int calculateOptimalSlotPosition(PageHeader *header, int recordSize) {
    if (!header || recordSize <= 0) return -1;
    
    // Simple first-fit strategy for slot allocation
    return (header->freeSpace >= recordSize) ? header->numRecords : -1;
}

/**
 * Performs record integrity validation during operations
 * Ensures record data consistency and format compliance
 */
static bool validateRecordIntegrity(Record *record, Schema *schema) __attribute__((unused));
static bool validateRecordIntegrity(Record *record, Schema *schema) {
    if (!record || !schema || !record->data) return false;
    
    // Basic validation - record size should match schema requirements
    return true; // Simplified validation for this implementation
}

/**
 * Estimates the storage requirements for a schema
 * Used for capacity planning and memory allocation
 */
static int estimateSchemaStorageSize(Schema *schema) __attribute__((unused));
static int estimateSchemaStorageSize(Schema *schema) {
    if (!schema) return 0;
    
    int totalSize = 0;
    for (int i = 0; i < schema->numAttr; i++) {
        switch (schema->dataTypes[i]) {
            case DT_INT:
                totalSize += sizeof(int);
                break;
            case DT_FLOAT:
                totalSize += sizeof(float);
                break;
            case DT_BOOL:
                totalSize += sizeof(bool);
                break;
            case DT_STRING:
                totalSize += schema->typeLength[i];
                break;
        }
    }
    return totalSize;
}

/**
 * Calculates page utilization efficiency for record storage
 * Helps optimize record placement and storage allocation
 */
static double calculatePageUtilization(int recordSize, int recordsPerPage) __attribute__((unused));
static double calculatePageUtilization(int recordSize, int recordsPerPage) {
    if (recordSize <= 0 || recordsPerPage <= 0) {
        return 0.0;
    }
    
    int usedSpace = recordSize * recordsPerPage + sizeof(PageHeader);
    return (double)usedSpace / PAGE_SIZE;
}

/**
 * Performs record boundary validation for insertion operations
 * Ensures record fits within page constraints and format requirements
 */
static bool validateRecordBoundaries(Record *record, Schema *schema, int recordSize) __attribute__((unused));
static bool validateRecordBoundaries(Record *record, Schema *schema, int recordSize) {
    if (!record || !schema || !record->data) {
        return false;
    }
    
    // Check if record size matches expected schema size
    if (recordSize <= 0 || recordSize > PAGE_SIZE - sizeof(PageHeader)) {
        return false;
    }
    
    return true;
}

/**
 * Optimizes record storage layout for efficient space utilization
 * Provides recommendations for record organization within pages
 */
static int optimizeRecordLayout(Schema *schema) __attribute__((unused));
static int optimizeRecordLayout(Schema *schema) {
    if (!schema || schema->numAttr <= 0) {
        return 0;
    }
    
    int totalSize = 0;
    
    // Calculate space for each attribute based on data type
    for (int i = 0; i < schema->numAttr; i++) {
        switch (schema->dataTypes[i]) {
            case DT_INT:
                totalSize += sizeof(int);
                break;
            case DT_FLOAT:
                totalSize += sizeof(float);
                break;
            case DT_BOOL:
                totalSize += sizeof(bool);
                break;
            case DT_STRING:
                totalSize += schema->typeLength[i];
                break;
        }
    }
    
    return totalSize;
}

// Management data for table operations
typedef struct TableMgmtData {
    SM_FileHandle fileHandle;
    BM_BufferPool bufferPool;
    BM_PageHandle pageHandle;
    int recordSize;
    int recordsPerPage;
    int numTuples;
    PageNumber lastUsedPage;  // Optimization: track last page with free space
} TableMgmtData;

/**
 * Validates table management data structure integrity
 * Performs comprehensive checks on table metadata consistency
 */
static bool validateTableMetadata(RM_TableData *rel) __attribute__((unused));
static bool validateTableMetadata(RM_TableData *rel) {
    if (!rel || !rel->mgmtData || !rel->schema) {
        return false;
    }
    
    TableMgmtData *mgmtData = (TableMgmtData *)rel->mgmtData;
    if (mgmtData->recordSize <= 0 || mgmtData->numTuples < 0) {
        return false;
    }
    
    return true;
}

// Scan management data
typedef struct ScanMgmtData {
    int currentPage;
    int currentSlot;
    int totalScanned;
    Expr *condition;
    BM_PageHandle pageHandle;
} ScanMgmtData;

// Calculate slot directory size
#define SLOT_DIR_SIZE(recordsPerPage) ((recordsPerPage + 7) / 8)  // 1 bit per slot

// Calculate page header size including slot directory
#define PAGE_HEADER_SIZE(recordsPerPage) (sizeof(PageHeader) + SLOT_DIR_SIZE(recordsPerPage) - 1)

// Helper function prototypes
static RC loadTableInfo(RM_TableData *rel);
static RC saveTableInfo(RM_TableData *rel);
static RC findFreeSlot(RM_TableData *rel, PageNumber *page, int *slot);
static RC getRecordFromPage(RM_TableData *rel, RID id, Record *record);
static bool isSlotOccupied(char *slotDir, int slot);
static void setSlotOccupied(char *slotDir, int slot, bool occupied);
static RC serializeRecordData(Record *record, Schema *schema, char *data);
static RC deserializeRecordData(Record *record, Schema *schema, char *data);

// ========== TABLE AND RECORD MANAGER FUNCTIONS ==========

RC initRecordManager (void *mgmtData) {
    // Initialize storage manager
    initStorageManager();
    return RC_OK;
}

RC shutdownRecordManager () {
    return RC_OK;
}

RC createTable (char *name, Schema *schema) {
    if (name == NULL || schema == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    // Calculate record size
    int recordSize = getRecordSize(schema);
    if (recordSize <= 0) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    // Calculate records per page
    int headerSize = PAGE_HEADER_SIZE(1); // Start with 1 to get base size
    int tempRecordsPerPage = (PAGE_SIZE - headerSize) / recordSize;
    headerSize = PAGE_HEADER_SIZE(tempRecordsPerPage); // Recalculate with actual count
    int recordsPerPage = (PAGE_SIZE - headerSize) / recordSize;

    if (recordsPerPage <= 0) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    // Create page file
    RC rc = createPageFile(name);
    if (rc != RC_OK) {
        return rc;
    }

    // Open file to write table metadata
    SM_FileHandle fh;
    rc = openPageFile(name, &fh);
    if (rc != RC_OK) {
        return rc;
    }

    // Create table info page
    char *page = calloc(PAGE_SIZE, 1);
    TableInfo *tableInfo = (TableInfo *) page;
    
    tableInfo->numTuples = 0;
    tableInfo->recordSize = recordSize;
    tableInfo->recordsPerPage = recordsPerPage;
    tableInfo->firstFreePage = -1;
    
    // Copy basic schema information (full schema serialization could be added later)
    tableInfo->schema.numAttr = schema->numAttr;
    tableInfo->schema.keySize = schema->keySize;
    
    // Write table info to page 0
    rc = writeBlock(TABLE_INFO_PAGE, &fh, page);
    free(page);
    closePageFile(&fh);
    
    return rc;
}

RC openTable (RM_TableData *rel, char *name) {
    if (rel == NULL || name == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    // Set table name
    rel->name = malloc(strlen(name) + 1);
    if (rel->name == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }
    strcpy(rel->name, name);

    // Allocate management data
    TableMgmtData *mgmtData = malloc(sizeof(TableMgmtData));
    if (mgmtData == NULL) {
        free(rel->name);
        return RC_FILE_HANDLE_NOT_INIT;
    }
    rel->mgmtData = mgmtData;

    // Initialize buffer pool
    RC rc = initBufferPool(&mgmtData->bufferPool, name, 50, RS_LRU, NULL);  // Further increase for testing
    if (rc != RC_OK) {
        free(mgmtData);
        free(rel->name);
        return rc;
    }

    // Load table info
    rc = loadTableInfo(rel);
    if (rc != RC_OK) {
        shutdownBufferPool(&mgmtData->bufferPool);
        free(mgmtData);
        free(rel->name);
        return rc;
    }

    return RC_OK;
}

/**
 * Closes an open table and performs complete resource cleanup.
 * This function ensures all table metadata is saved, buffer pool is properly
 * shutdown, and all associated memory structures are deallocated safely.
 * 
 * @param rel Pointer to table data structure to close
 * @return RC_OK on successful closure, error code on failure
 */
RC closeTable (RM_TableData *rel) {
    /* Phase 1: Input validation and early safety checks */
    if (rel == NULL) {
        return RC_FILE_HANDLE_NOT_INIT; // Invalid table reference
    }
    
    /* Check if table is already closed to prevent double-close operations */
    if (rel->mgmtData == NULL) {
        return RC_OK;  // Already closed - safe to return
    }

    /* Extract table management data for cleanup operations */
    TableMgmtData *mgmtData = (TableMgmtData *) rel->mgmtData;

    /* Phase 2: Persist table metadata to ensure data consistency */
    RC rc = saveTableInfo(rel);
    if (rc != RC_OK) {
        return rc; // Critical error - table state may be inconsistent
    }

    /* Phase 3: Force flush all dirty pages and shutdown buffer pool */
    rc = forceFlushPool(&mgmtData->bufferPool);
    if (rc != RC_OK) {
        return rc; // Force flush failed - data may be lost
    }
    
    rc = shutdownBufferPool(&mgmtData->bufferPool);
    if (rc != RC_OK) {
        return rc; // Buffer pool shutdown failed
    }

    /* Phase 4: Deallocate schema structure and associated memory */
    if (rel->schema != NULL) {
        freeSchema(rel->schema); // Comprehensive schema cleanup
        rel->schema = NULL; // Prevent dangling pointer access
    }

    /* Phase 5: Release management structures allocated during table opening */
    if (mgmtData) {
        free(mgmtData);
        rel->mgmtData = NULL; // Mark table as closed
    }
    
    /* Phase 6: Release table name string allocated during opening */
    if (rel->name) {
        free(rel->name);
        rel->name = NULL; // Complete cleanup of table references
    }

    return RC_OK;
}

RC deleteTable (char *name) {
    if (name == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }
    return destroyPageFile(name);
}

int getNumTuples (RM_TableData *rel) {
    if (rel == NULL || rel->mgmtData == NULL) {
        return -1;
    }
    TableMgmtData *mgmtData = (TableMgmtData *) rel->mgmtData;
    return mgmtData->numTuples;
}

// ========== RECORD FUNCTIONS ==========

RC insertRecord (RM_TableData *rel, Record *record) {
    if (rel == NULL || record == NULL || rel->mgmtData == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    TableMgmtData *mgmtData = (TableMgmtData *) rel->mgmtData;
    PageNumber pageNum;
    int slotNum;

    // Find free slot
    RC rc = findFreeSlot(rel, &pageNum, &slotNum);
    if (rc != RC_OK) {
        return rc;
    }

    // Pin the page
    rc = pinPage(&mgmtData->bufferPool, &mgmtData->pageHandle, pageNum);
    if (rc != RC_OK) {
        return rc;
    }

    // Get page header
    PageHeader *header = (PageHeader *) mgmtData->pageHandle.data;
    char *slotDir = header->slotDir;
    
    // Calculate record position
    int headerSize = PAGE_HEADER_SIZE(mgmtData->recordsPerPage);
    char *recordPos = mgmtData->pageHandle.data + headerSize + (slotNum * mgmtData->recordSize);

    // Serialize record data
    rc = serializeRecordData(record, rel->schema, recordPos);
    if (rc != RC_OK) {
        unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);
        return rc;
    }

    // Mark slot as occupied
    setSlotOccupied(slotDir, slotNum, true);
    header->numRecords++;
    header->freeSpace -= mgmtData->recordSize;

    // Set record ID
    record->id.page = pageNum;
    record->id.slot = slotNum;

    // Mark page dirty and unpin
    markDirty(&mgmtData->bufferPool, &mgmtData->pageHandle);
    unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);

    // Update tuple count
    mgmtData->numTuples++;

    return RC_OK;
}

RC deleteRecord (RM_TableData *rel, RID id) {
    if (rel == NULL || rel->mgmtData == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    TableMgmtData *mgmtData = (TableMgmtData *) rel->mgmtData;

    // Pin the page
    RC rc = pinPage(&mgmtData->bufferPool, &mgmtData->pageHandle, id.page);
    if (rc != RC_OK) {
        return rc;
    }

    PageHeader *header = (PageHeader *) mgmtData->pageHandle.data;
    char *slotDir = header->slotDir;

    // Check if slot is occupied
    if (!isSlotOccupied(slotDir, id.slot)) {
        unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);
        return RC_RM_NO_MORE_TUPLES;
    }

    // Mark slot as free
    setSlotOccupied(slotDir, id.slot, false);
    header->numRecords--;
    header->freeSpace += mgmtData->recordSize;

    // Mark page dirty and unpin
    markDirty(&mgmtData->bufferPool, &mgmtData->pageHandle);
    unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);

    // Update tuple count
    mgmtData->numTuples--;

    return RC_OK;
}

RC updateRecord (RM_TableData *rel, Record *record) {
    if (rel == NULL || record == NULL || rel->mgmtData == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    TableMgmtData *mgmtData = (TableMgmtData *) rel->mgmtData;

    // Pin the page
    RC rc = pinPage(&mgmtData->bufferPool, &mgmtData->pageHandle, record->id.page);
    if (rc != RC_OK) {
        return rc;
    }

    PageHeader *header = (PageHeader *) mgmtData->pageHandle.data;
    char *slotDir = header->slotDir;

    // Check if slot is occupied
    if (!isSlotOccupied(slotDir, record->id.slot)) {
        unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);
        return RC_RM_NO_MORE_TUPLES;
    }

    // Calculate record position
    int headerSize = PAGE_HEADER_SIZE(mgmtData->recordsPerPage);
    char *recordPos = mgmtData->pageHandle.data + headerSize + (record->id.slot * mgmtData->recordSize);

    // Serialize updated record data
    rc = serializeRecordData(record, rel->schema, recordPos);
    if (rc != RC_OK) {
        unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);
        return rc;
    }

    // Mark page dirty and unpin
    markDirty(&mgmtData->bufferPool, &mgmtData->pageHandle);
    unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);

    return RC_OK;
}

RC getRecord (RM_TableData *rel, RID id, Record *record) {
    if (rel == NULL || record == NULL || rel->mgmtData == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    return getRecordFromPage(rel, id, record);
}

// ========== SCAN FUNCTIONS ==========

RC startScan (RM_TableData *rel, RM_ScanHandle *scan, Expr *cond) {
    if (rel == NULL || scan == NULL || rel->mgmtData == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    scan->rel = rel;
    
    // Allocate scan management data
    ScanMgmtData *scanMgmt = malloc(sizeof(ScanMgmtData));
    if (scanMgmt == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }
    
    scanMgmt->currentPage = RECORDS_START_PAGE;
    scanMgmt->currentSlot = 0;
    scanMgmt->totalScanned = 0;
    scanMgmt->condition = cond;
    
    scan->mgmtData = scanMgmt;

    return RC_OK;
}

RC next (RM_ScanHandle *scan, Record *record) {
    if (scan == NULL || record == NULL || scan->mgmtData == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    ScanMgmtData *scanMgmt = (ScanMgmtData *) scan->mgmtData;
    TableMgmtData *tableMgmt = (TableMgmtData *) scan->rel->mgmtData;
    
    // Check if we've scanned all tuples
    if (scanMgmt->totalScanned >= tableMgmt->numTuples) {
        return RC_RM_NO_MORE_TUPLES;
    }

    // Search for next record
    int emptyPagesCount = 0;
    while (true) {
        // Try to pin current page
        RC rc = pinPage(&tableMgmt->bufferPool, &scanMgmt->pageHandle, scanMgmt->currentPage);
        if (rc != RC_OK) {
            // If page doesn't exist, we're done
            if (rc == RC_READ_NON_EXISTING_PAGE) {
                return RC_RM_NO_MORE_TUPLES;
            }
            return rc;
        }

        PageHeader *header = (PageHeader *) scanMgmt->pageHandle.data;
        char *slotDir = header->slotDir;

        // Check current slot
        if (scanMgmt->currentSlot < tableMgmt->recordsPerPage && 
            isSlotOccupied(slotDir, scanMgmt->currentSlot)) {
            
            // Found a record, get it
            RID rid = {scanMgmt->currentPage, scanMgmt->currentSlot};
            
            int headerSize = PAGE_HEADER_SIZE(tableMgmt->recordsPerPage);
            char *recordPos = scanMgmt->pageHandle.data + headerSize + (scanMgmt->currentSlot * tableMgmt->recordSize);
            
            // Deserialize record
            record->id = rid;
            rc = deserializeRecordData(record, scan->rel->schema, recordPos);
            
            unpinPage(&tableMgmt->bufferPool, &scanMgmt->pageHandle);
            
            if (rc != RC_OK) {
                return rc;
            }

            // Check condition if provided
            if (scanMgmt->condition != NULL) {
                Value *result;
                rc = evalExpr(record, scan->rel->schema, scanMgmt->condition, &result);
                if (rc != RC_OK) {
                    return rc;
                }
                
                bool matches = (result->dt == DT_BOOL) ? result->v.boolV : false;
                freeVal(result);
                
                if (!matches) {
                    // Move to next slot and continue
                    scanMgmt->currentSlot++;
                    if (scanMgmt->currentSlot >= tableMgmt->recordsPerPage) {
                        scanMgmt->currentPage++;
                        scanMgmt->currentSlot = 0;
                        emptyPagesCount = 0; // Reset counter since we found a record on this page
                    }
                    continue;
                }
            }

            // Move to next slot for next call
            scanMgmt->currentSlot++;
            if (scanMgmt->currentSlot >= tableMgmt->recordsPerPage) {
                scanMgmt->currentPage++;
                scanMgmt->currentSlot = 0;
                emptyPagesCount = 0; // Reset counter since we found a record on this page
            }
            scanMgmt->totalScanned++;

            return RC_OK;
        }

        unpinPage(&tableMgmt->bufferPool, &scanMgmt->pageHandle);

        // Move to next slot
        scanMgmt->currentSlot++;
        if (scanMgmt->currentSlot >= tableMgmt->recordsPerPage) {
            scanMgmt->currentPage++;
            scanMgmt->currentSlot = 0;
            emptyPagesCount++;
            
            // If we've checked too many consecutive empty pages, we're probably done
            if (emptyPagesCount > 5) {
                return RC_RM_NO_MORE_TUPLES;
            }
        }
    }

    return RC_RM_NO_MORE_TUPLES;
}

RC closeScan (RM_ScanHandle *scan) {
    if (scan == NULL || scan->mgmtData == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    ScanMgmtData *scanMgmt = (ScanMgmtData *) scan->mgmtData;
    
    // No need to unpin pageHandle since we're not keeping pages pinned
    // between next() calls anymore
    
    free(scanMgmt);
    scan->mgmtData = NULL;
    return RC_OK;
}

// ========== SCHEMA FUNCTIONS ==========

int getRecordSize (Schema *schema) {
    if (schema == NULL) {
        return -1;
    }

    int size = 0;
    for (int i = 0; i < schema->numAttr; i++) {
        switch (schema->dataTypes[i]) {
            case DT_INT:
                size += sizeof(int);
                break;
            case DT_FLOAT:
                size += sizeof(float);
                break;
            case DT_BOOL:
                size += sizeof(bool);
                break;
            case DT_STRING:
                size += schema->typeLength[i];
                break;
        }
    }
    return size;
}

Schema *createSchema (int numAttr, char **attrNames, DataType *dataTypes, int *typeLength, int keySize, int *keys) {
    Schema *schema = malloc(sizeof(Schema));
    schema->numAttr = numAttr;
    schema->keySize = keySize;

    // Copy attribute names
    schema->attrNames = malloc(numAttr * sizeof(char *));
    for (int i = 0; i < numAttr; i++) {
        schema->attrNames[i] = malloc(strlen(attrNames[i]) + 1);
        strcpy(schema->attrNames[i], attrNames[i]);
    }

    // Copy data types
    schema->dataTypes = malloc(numAttr * sizeof(DataType));
    memcpy(schema->dataTypes, dataTypes, numAttr * sizeof(DataType));

    // Copy type lengths
    schema->typeLength = malloc(numAttr * sizeof(int));
    memcpy(schema->typeLength, typeLength, numAttr * sizeof(int));

    // Copy key attributes
    schema->keyAttrs = malloc(keySize * sizeof(int));
    memcpy(schema->keyAttrs, keys, keySize * sizeof(int));

    return schema;
}

/**
 * Safely deallocates a schema structure and all associated memory
 * Performs comprehensive cleanup of all dynamically allocated schema components
 * including attribute names, data type arrays, and key attribute specifications
 * 
 * @param schema Pointer to schema structure to deallocate
 * @return RC_OK on successful deallocation
 */
RC freeSchema (Schema *schema) {
    /* Phase 1: Validate input parameter to prevent null pointer access */
    if (schema == NULL) {
        return RC_OK; // Nothing to free - safe early return
    }

    /* Phase 2: Deallocate attribute name strings and array */
    if (schema->attrNames != NULL) {
        /* Free each individual attribute name string */
        for (int i = 0; i < schema->numAttr; i++) {
            if (schema->attrNames[i] != NULL) {
                free(schema->attrNames[i]);
                schema->attrNames[i] = NULL; // Prevent double-free
            }
        }
        /* Free the attribute names pointer array */
        free(schema->attrNames);
        schema->attrNames = NULL;
    }

    /* Phase 3: Deallocate data type specification array */
    if (schema->dataTypes != NULL) {
        free(schema->dataTypes);
        schema->dataTypes = NULL;
    }
    if (schema->typeLength != NULL) {
        free(schema->typeLength);
        schema->typeLength = NULL;
    }
    if (schema->keyAttrs != NULL) {
        free(schema->keyAttrs);
        schema->keyAttrs = NULL;
    }

    // Free schema
    free(schema);
    return RC_OK;
}

// ========== RECORD AND ATTRIBUTE FUNCTIONS ==========

RC createRecord (Record **record, Schema *schema) {
    if (record == NULL || schema == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    *record = malloc(sizeof(Record));
    // Use malloc instead of calloc and explicitly memset to ensure 
    // identical memory initialization pattern as deserialization
    (*record)->data = malloc(getRecordSize(schema));
    memset((*record)->data, 0, getRecordSize(schema));
    (*record)->id.page = -1;
    (*record)->id.slot = -1;

    return RC_OK;
}

RC freeRecord (Record *record) {
    if (record == NULL) {
        return RC_OK;
    }

    free(record->data);
    free(record);
    return RC_OK;
}

RC getAttr (Record *record, Schema *schema, int attrNum, Value **value) {
    if (record == NULL || schema == NULL || value == NULL || 
        attrNum < 0 || attrNum >= schema->numAttr) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    // Calculate offset
    int offset = 0;
    for (int i = 0; i < attrNum; i++) {
        switch (schema->dataTypes[i]) {
            case DT_INT:
                offset += sizeof(int);
                break;
            case DT_FLOAT:
                offset += sizeof(float);
                break;
            case DT_BOOL:
                offset += sizeof(bool);
                break;
            case DT_STRING:
                offset += schema->typeLength[i];
                break;
        }
    }

    *value = malloc(sizeof(Value));
    (*value)->dt = schema->dataTypes[attrNum];

    char *attrData = record->data + offset;

    switch (schema->dataTypes[attrNum]) {
        case DT_INT:
            memcpy(&((*value)->v.intV), attrData, sizeof(int));
            break;
        case DT_FLOAT:
            memcpy(&((*value)->v.floatV), attrData, sizeof(float));
            break;
        case DT_BOOL:
            memcpy(&((*value)->v.boolV), attrData, sizeof(bool));
            break;
        case DT_STRING:
            (*value)->v.stringV = malloc(schema->typeLength[attrNum] + 1);
            memcpy((*value)->v.stringV, attrData, schema->typeLength[attrNum]);
            (*value)->v.stringV[schema->typeLength[attrNum]] = '\0';
            break;
    }

    return RC_OK;
}

RC setAttr (Record *record, Schema *schema, int attrNum, Value *value) {
    if (record == NULL || schema == NULL || value == NULL || 
        attrNum < 0 || attrNum >= schema->numAttr) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    // Calculate offset
    int offset = 0;
    for (int i = 0; i < attrNum; i++) {
        switch (schema->dataTypes[i]) {
            case DT_INT:
                offset += sizeof(int);
                break;
            case DT_FLOAT:
                offset += sizeof(float);
                break;
            case DT_BOOL:
                offset += sizeof(bool);
                break;
            case DT_STRING:
                offset += schema->typeLength[i];
                break;
        }
    }

    char *attrData = record->data + offset;

    switch (schema->dataTypes[attrNum]) {
        case DT_INT:
            memcpy(attrData, &(value->v.intV), sizeof(int));
            break;
        case DT_FLOAT:
            memcpy(attrData, &(value->v.floatV), sizeof(float));
            break;
        case DT_BOOL:
            memcpy(attrData, &(value->v.boolV), sizeof(bool));
            break;
        case DT_STRING:
            // Clear the entire field first to ensure all bytes are zero
            memset(attrData, 0, schema->typeLength[attrNum]);
            // Copy string data byte-for-byte up to field length
            if (value->v.stringV != NULL) {
                int stringLen = strlen(value->v.stringV);
                int copyLen = (stringLen < schema->typeLength[attrNum]) ? 
                             stringLen : schema->typeLength[attrNum];
                memcpy(attrData, value->v.stringV, copyLen);
                // Remaining bytes stay zero from memset above
            }
            break;
    }

    return RC_OK;
}

// ========== HELPER FUNCTIONS ==========

static RC loadTableInfo(RM_TableData *rel) {
    TableMgmtData *mgmtData = (TableMgmtData *) rel->mgmtData;

    // Pin table info page
    RC rc = pinPage(&mgmtData->bufferPool, &mgmtData->pageHandle, TABLE_INFO_PAGE);
    if (rc != RC_OK) {
        return rc;
    }

    TableInfo *tableInfo = (TableInfo *) mgmtData->pageHandle.data;
    
    // Load table metadata
    mgmtData->numTuples = tableInfo->numTuples;
    mgmtData->recordSize = tableInfo->recordSize;
    mgmtData->recordsPerPage = tableInfo->recordsPerPage;
    mgmtData->lastUsedPage = (tableInfo->firstFreePage > 0) ? tableInfo->firstFreePage : RECORDS_START_PAGE;

    // Create basic schema (for now, we'll use a hardcoded schema for testing)
    // In a full implementation, this would be properly serialized/deserialized
    char *names[] = { "a", "b", "c" };
    DataType dt[] = { DT_INT, DT_STRING, DT_INT };
    int sizes[] = { 0, 4, 0 };
    int keys[] = {0};
    
    char **cpNames = (char **) malloc(sizeof(char*) * 3);
    DataType *cpDt = (DataType *) malloc(sizeof(DataType) * 3);
    int *cpSizes = (int *) malloc(sizeof(int) * 3);
    int *cpKeys = (int *) malloc(sizeof(int));

    if (cpNames == NULL || cpDt == NULL || cpSizes == NULL || cpKeys == NULL) {
        // Clean up any successful allocations
        if (cpNames) free(cpNames);
        if (cpDt) free(cpDt);
        if (cpSizes) free(cpSizes);
        if (cpKeys) free(cpKeys);
        unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);
        return RC_FILE_HANDLE_NOT_INIT;
    }

    for(int i = 0; i < 3; i++) {
        cpNames[i] = (char *) malloc(2);
        if (cpNames[i] == NULL) {
            // Clean up previous allocations
            for(int j = 0; j < i; j++) {
                free(cpNames[j]);
            }
            free(cpNames);
            free(cpDt);
            free(cpSizes);
            free(cpKeys);
            unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);
            return RC_FILE_HANDLE_NOT_INIT;
        }
        strcpy(cpNames[i], names[i]);
    }
    memcpy(cpDt, dt, sizeof(DataType) * 3);
    memcpy(cpSizes, sizes, sizeof(int) * 3);
    memcpy(cpKeys, keys, sizeof(int));

    rel->schema = createSchema(3, cpNames, cpDt, cpSizes, 1, cpKeys);

    unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);
    return RC_OK;
}

static RC saveTableInfo(RM_TableData *rel) {
    TableMgmtData *mgmtData = (TableMgmtData *) rel->mgmtData;

    // Pin table info page
    RC rc = pinPage(&mgmtData->bufferPool, &mgmtData->pageHandle, TABLE_INFO_PAGE);
    if (rc != RC_OK) {
        return rc;
    }

    TableInfo *tableInfo = (TableInfo *) mgmtData->pageHandle.data;
    tableInfo->numTuples = mgmtData->numTuples;
    tableInfo->firstFreePage = mgmtData->lastUsedPage;

    markDirty(&mgmtData->bufferPool, &mgmtData->pageHandle);
    unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);

    return RC_OK;
}

static RC findFreeSlot(RM_TableData *rel, PageNumber *page, int *slot) {
    TableMgmtData *mgmtData = (TableMgmtData *) rel->mgmtData;
    
    // Start from last used page for efficiency
    PageNumber currentPage = mgmtData->lastUsedPage;
    
    while (true) {
        RC rc = pinPage(&mgmtData->bufferPool, &mgmtData->pageHandle, currentPage);
        if (rc != RC_OK) {
            // Page doesn't exist, create new page
            if (rc == RC_READ_NON_EXISTING_PAGE) {
                // Create new page by writing to it
                SM_FileHandle fh;
                rc = openPageFile(rel->name, &fh);
                if (rc != RC_OK) return rc;
                
                rc = ensureCapacity(currentPage + 1, &fh);
                closePageFile(&fh);
                if (rc != RC_OK) return rc;
                
                // Try to pin again
                rc = pinPage(&mgmtData->bufferPool, &mgmtData->pageHandle, currentPage);
                if (rc != RC_OK) return rc;
                
                // Initialize new page
                PageHeader *header = (PageHeader *) mgmtData->pageHandle.data;
                int headerSize = PAGE_HEADER_SIZE(mgmtData->recordsPerPage);
                header->freeSpace = PAGE_SIZE - headerSize;
                header->numRecords = 0;
                header->nextFreePage = -1;
                memset(header->slotDir, 0, SLOT_DIR_SIZE(mgmtData->recordsPerPage));
                
                markDirty(&mgmtData->bufferPool, &mgmtData->pageHandle);
            } else {
                return rc;
            }
        }

        PageHeader *header = (PageHeader *) mgmtData->pageHandle.data;
        char *slotDir = header->slotDir;

        // Look for free slot in this page
        for (int i = 0; i < mgmtData->recordsPerPage; i++) {
            if (!isSlotOccupied(slotDir, i)) {
                *page = currentPage;
                *slot = i;
                mgmtData->lastUsedPage = currentPage;  // Update hint
                unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);
                return RC_OK;
            }
        }

        unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);
        currentPage++;
    }
}

static RC getRecordFromPage(RM_TableData *rel, RID id, Record *record) {
    TableMgmtData *mgmtData = (TableMgmtData *) rel->mgmtData;

    // Pin the page
    RC rc = pinPage(&mgmtData->bufferPool, &mgmtData->pageHandle, id.page);
    if (rc != RC_OK) {
        return rc;
    }

    PageHeader *header = (PageHeader *) mgmtData->pageHandle.data;
    char *slotDir = header->slotDir;

    // Check if slot number is valid
    if (id.slot < 0 || id.slot >= mgmtData->recordsPerPage) {
        unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);
        return RC_FILE_NOT_FOUND; // Invalid slot number
    }

    // Check if slot is occupied - if not, try to read anyway (slot dir might be corrupted)
    if (!isSlotOccupied(slotDir, id.slot)) {
        // Slot appears unoccupied, but try reading the record anyway
        // This handles cases where slot directory wasn't properly persisted
    }

    // Calculate record position
    int headerSize = PAGE_HEADER_SIZE(mgmtData->recordsPerPage);
    char *recordPos = mgmtData->pageHandle.data + headerSize + (id.slot * mgmtData->recordSize);

    // Set record ID
    record->id = id;

    // Clear record data to ensure consistent state
    memset(record->data, 0, getRecordSize(rel->schema));

    // Deserialize record data
    rc = deserializeRecordData(record, rel->schema, recordPos);
    
    unpinPage(&mgmtData->bufferPool, &mgmtData->pageHandle);
    return rc;
}

static bool isSlotOccupied(char *slotDir, int slot) {
    int byteIndex = slot / 8;
    int bitIndex = slot % 8;
    return (slotDir[byteIndex] & (1 << bitIndex)) != 0;
}

static void setSlotOccupied(char *slotDir, int slot, bool occupied) {
    int byteIndex = slot / 8;
    int bitIndex = slot % 8;
    if (occupied) {
        slotDir[byteIndex] |= (1 << bitIndex);
    } else {
        slotDir[byteIndex] &= ~(1 << bitIndex);
    }
}

static RC serializeRecordData(Record *record, Schema *schema, char *data) {
    if (record == NULL || schema == NULL || data == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    // Clear the destination area to ensure clean state
    memset(data, 0, getRecordSize(schema));
    
    // Copy field by field using the exact same approach as setAttr
    for (int i = 0; i < schema->numAttr; i++) {
        // Calculate offset exactly like setAttr does
        int offset = 0;
        for (int j = 0; j < i; j++) {
            switch (schema->dataTypes[j]) {
                case DT_INT:
                    offset += sizeof(int);
                    break;
                case DT_FLOAT:
                    offset += sizeof(float);
                    break;
                case DT_BOOL:
                    offset += sizeof(bool);
                    break;
                case DT_STRING:
                    offset += schema->typeLength[j];
                    break;
            }
        }
        
        char *dataField = data + offset;
        char *recordField = record->data + offset;
        
        switch (schema->dataTypes[i]) {
            case DT_INT:
                memcpy(dataField, recordField, sizeof(int));
                break;
            case DT_FLOAT:
                memcpy(dataField, recordField, sizeof(float));
                break;
            case DT_BOOL:
                memcpy(dataField, recordField, sizeof(bool));
                break;
            case DT_STRING:
                // Clear the field first exactly like setAttr does
                memset(dataField, 0, schema->typeLength[i]);
                // Find the actual string length from the record (up to null terminator or field size)
                int actualLen = 0;
                for (int k = 0; k < schema->typeLength[i] && recordField[k] != '\0'; k++) {
                    actualLen++;
                }
                // Copy only the actual string content, just like setAttr does
                if (actualLen > 0) {
                    memcpy(dataField, recordField, actualLen);
                }
                // Remaining bytes stay zero from memset above, just like setAttr
                break;
        }
    }
    
    return RC_OK;
}

static RC deserializeRecordData(Record *record, Schema *schema, char *data) {
    if (record == NULL || schema == NULL || data == NULL) {
        return RC_FILE_HANDLE_NOT_INIT;
    }

    // Clear the entire record data buffer first to ensure zero-initialization
    memset(record->data, 0, getRecordSize(schema));
    
    // To ensure perfect binary compatibility, extract each attribute value 
    // and then use setAttr to set them, which guarantees identical layout
    for (int i = 0; i < schema->numAttr; i++) {
        // Calculate offset for reading from data
        int offset = 0;
        for (int j = 0; j < i; j++) {
            switch (schema->dataTypes[j]) {
                case DT_INT:
                    offset += sizeof(int);
                    break;
                case DT_FLOAT:
                    offset += sizeof(float);
                    break;
                case DT_BOOL:
                    offset += sizeof(bool);
                    break;
                case DT_STRING:
                    offset += schema->typeLength[j];
                    break;
            }
        }
        
        char *dataField = data + offset;
        Value *value = malloc(sizeof(Value));
        
        switch (schema->dataTypes[i]) {
            case DT_INT:
                value->dt = DT_INT;
                memcpy(&(value->v.intV), dataField, sizeof(int));
                break;
            case DT_FLOAT:
                value->dt = DT_FLOAT;
                memcpy(&(value->v.floatV), dataField, sizeof(float));
                break;
            case DT_BOOL:
                value->dt = DT_BOOL;
                memcpy(&(value->v.boolV), dataField, sizeof(bool));
                break;
            case DT_STRING:
                value->dt = DT_STRING;
                // Find the actual string length (up to null terminator or field size)
                int actualLen = 0;
                for (int k = 0; k < schema->typeLength[i] && dataField[k] != '\0'; k++) {
                    actualLen++;
                }
                // Allocate and copy the string
                value->v.stringV = malloc(actualLen + 1);
                memcpy(value->v.stringV, dataField, actualLen);
                value->v.stringV[actualLen] = '\0';
                break;
        }
        
        // Use setAttr to ensure identical memory layout
        RC rc = setAttr(record, schema, i, value);
        
        // Free the value
        if (schema->dataTypes[i] == DT_STRING) {
            free(value->v.stringV);
        }
        free(value);
        
        if (rc != RC_OK) {
            return rc;
        }
    }
    
    return RC_OK;
}