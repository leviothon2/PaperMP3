/* host-test stand-in for FatFs (power lab test): appends land in memory */
#pragma once
#include <stdint.h>
typedef unsigned int UINT;
typedef uint8_t BYTE;
typedef enum { FR_OK = 0, FR_DISK_ERR } FRESULT;
typedef struct { int idx; } FIL;
#define FA_WRITE 0x02
#define FA_OPEN_APPEND 0x30
#define FA_CREATE_ALWAYS 0x08
FRESULT f_open(FIL *f, const char *path, BYTE mode);
FRESULT f_write(FIL *f, const void *b, UINT n, UINT *bw);
FRESULT f_close(FIL *f);
FRESULT f_unlink(const char *path);
uint32_t f_size(FIL *f);
