#include "storage_mgr.h"
#include "dberror.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void initStorageManager(void) {
    // Initialize storage manager
}

RC createPageFile(char *fileName) {
    FILE *fp = fopen(fileName, "wb");
    if (fp == NULL) {
        return RC_FILE_NOT_FOUND;
    }
    
    // Create one empty page
    char *emptyPage = (char *)calloc(PAGE_SIZE, sizeof(char));
    fwrite(emptyPage, sizeof(char), PAGE_SIZE, fp);
    free(emptyPage);
    
    fclose(fp);
    return RC_OK;
}

RC openPageFile(char *fileName, SM_FileHandle *fHandle) {
    FILE *fp = fopen(fileName, "rb+");
    if (fp == NULL) {
        return RC_FILE_NOT_FOUND;
    }
    
    // Get file size
    fseek(fp, 0, SEEK_END);
    long fileSize = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    
    fHandle->fileName = fileName;
    fHandle->totalNumPages = fileSize / PAGE_SIZE;
    fHandle->curPagePos = 0;
    fHandle->mgmtInfo = fp;
    
    return RC_OK;
}

RC closePageFile(SM_FileHandle *fHandle) {
    if (fHandle->mgmtInfo != NULL) {
        fclose((FILE *)fHandle->mgmtInfo);
        fHandle->mgmtInfo = NULL;
    }
    return RC_OK;
}

RC destroyPageFile(char *fileName) {
    if (unlink(fileName) != 0) {
        return RC_FILE_NOT_FOUND;
    }
    return RC_OK;
}

RC readBlock(int pageNum, SM_FileHandle *fHandle, SM_PageHandle memPage) {
    if (pageNum < 0 || pageNum >= fHandle->totalNumPages) {
        return RC_READ_NON_EXISTING_PAGE;
    }
    
    FILE *fp = (FILE *)fHandle->mgmtInfo;
    fseek(fp, pageNum * PAGE_SIZE, SEEK_SET);
    fread(memPage, sizeof(char), PAGE_SIZE, fp);
    fHandle->curPagePos = pageNum;
    
    return RC_OK;
}

int getBlockPos(SM_FileHandle *fHandle) {
    return fHandle->curPagePos;
}

RC readFirstBlock(SM_FileHandle *fHandle, SM_PageHandle memPage) {
    return readBlock(0, fHandle, memPage);
}

RC readPreviousBlock(SM_FileHandle *fHandle, SM_PageHandle memPage) {
    return readBlock(fHandle->curPagePos - 1, fHandle, memPage);
}

RC readCurrentBlock(SM_FileHandle *fHandle, SM_PageHandle memPage) {
    return readBlock(fHandle->curPagePos, fHandle, memPage);
}

RC readNextBlock(SM_FileHandle *fHandle, SM_PageHandle memPage) {
    return readBlock(fHandle->curPagePos + 1, fHandle, memPage);
}

RC readLastBlock(SM_FileHandle *fHandle, SM_PageHandle memPage) {
    return readBlock(fHandle->totalNumPages - 1, fHandle, memPage);
}

RC writeBlock(int pageNum, SM_FileHandle *fHandle, SM_PageHandle memPage) {
    if (pageNum < 0 || pageNum > fHandle->totalNumPages) {
        return RC_WRITE_FAILED;
    }
    
    FILE *fp = (FILE *)fHandle->mgmtInfo;
    
    // If writing beyond current size, expand file
    if (pageNum >= fHandle->totalNumPages) {
        char *emptyPage = (char *)calloc(PAGE_SIZE, sizeof(char));
        fseek(fp, 0, SEEK_END);
        for (int i = fHandle->totalNumPages; i <= pageNum; i++) {
            fwrite(emptyPage, sizeof(char), PAGE_SIZE, fp);
            fHandle->totalNumPages++;
        }
        free(emptyPage);
    }
    
    fseek(fp, pageNum * PAGE_SIZE, SEEK_SET);
    fwrite(memPage, sizeof(char), PAGE_SIZE, fp);
    fHandle->curPagePos = pageNum;
    fflush(fp);
    
    return RC_OK;
}

RC writeCurrentBlock(SM_FileHandle *fHandle, SM_PageHandle memPage) {
    return writeBlock(fHandle->curPagePos, fHandle, memPage);
}

RC appendEmptyBlock(SM_FileHandle *fHandle) {
    char *emptyPage = (char *)calloc(PAGE_SIZE, sizeof(char));
    FILE *fp = (FILE *)fHandle->mgmtInfo;
    
    fseek(fp, 0, SEEK_END);
    fwrite(emptyPage, sizeof(char), PAGE_SIZE, fp);
    fHandle->totalNumPages++;
    free(emptyPage);
    
    return RC_OK;
}

RC ensureCapacity(int numberOfPages, SM_FileHandle *fHandle) {
    while (fHandle->totalNumPages < numberOfPages) {
        appendEmptyBlock(fHandle);
    }
    return RC_OK;
}
