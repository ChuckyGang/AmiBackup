/*
 * abtypes.h - basic types and limits shared by every AmiBackup source.
 */
#ifndef ABTYPES_H
#define ABTYPES_H

#ifdef AMIBACKUP_HOST
#include "amiga_compat.h"
#else
#include <exec/types.h>
#endif

#include "clib.h"

typedef struct { ULONG days, mins, ticks; } ABDate;   /* = struct DateStamp */
typedef unsigned long long ABQ;                       /* byte counts       */

/* record / object types (docs/FORMAT.md 4.2) */
#define REC_FILE      1
#define REC_DIR       2
#define REC_SOFTLINK  3
#define REC_HARDFILE  4
#define REC_HARDDIR   5

#define AB_PATHLEN     1024      /* full paths                         */
#define AB_NAMELEN     108       /* one name (FIB: 107 + NUL)          */
#define AB_COMMENTLEN  80        /* filenote (FIB: 79 + NUL)           */
#define AB_STAMPLEN    16        /* "YYYYMMDD-HHMMSS" + NUL            */
#define AB_MAXSRC      32        /* sources per job                    */
#define AB_MAXBAK      500       /* backups per set (then a full is forced) */
#define AB_CHUNK       65536UL   /* data piece size in the archive      */
#define AB_VOLMAX      0x7FFFFFFFUL  /* largest safe file size           */
#define AB_VOLHDR      64

#define FIBF_ARCHIVE_BIT 0x10    /* the A bit: ignored when comparing   */

#ifndef RETURN_OK
#define RETURN_OK    0
#define RETURN_WARN  5
#define RETURN_ERROR 10
#define RETURN_FAIL  20
#endif

#endif
