#ifndef VERSION_H
#define VERSION_H

#define AMIBACKUP_VERNUM   "0.1"
#define AMIBACKUP_VERDATE  "18.12.2026"      /* dd.mm.yyyy, update with VERNUM */
#define AMIBACKUP_VERSION  "V" AMIBACKUP_VERNUM
#define AMIBACKUP_VERTITLE "AmiBackup " AMIBACKUP_VERSION
/* AmigaOS "Version" command string; defined in main.c (kept alive there). */
#define AMIBACKUP_VERSTRING "$VER: AmiBackup " AMIBACKUP_VERNUM " (" AMIBACKUP_VERDATE ")"

/* Defined in build.c, recompiled on every build (see Makefile). */
extern const char AmiBackup_BuildStamp[];

#endif
