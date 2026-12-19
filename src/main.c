/*
 * main.c - AmiBackup entry point.
 *
 * Shell launch with arguments -> command line (cli.c, no GUI libraries).
 * Shell launch without arguments, or a Workbench launch -> the window
 * (gui.c).  A Workbench icon with the tooltype SCHEDULER starts the
 * scheduler instead (for WBStartup).
 *
 * AmigaOS 3.1 (v40) is the target, 2.04 (v37) is the floor.
 * m68k-amiga-elf-gcc (Bartman toolchain, -nostdlib: support/gcc8_c_support.c
 * provides _start and the libc bits).
 */
#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <intuition/intuition.h>
#include <graphics/gfxbase.h>
#include <libraries/gadtools.h>
#include <workbench/startup.h>
#include <workbench/workbench.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/gadtools.h>
#include <proto/icon.h>

#include "ab.h"
#include "cli.h"
#include "gui.h"
#include "version.h"
#include "locale_support.h"

/* "Version AmiBackup" string, kept alive through a volatile read below. */
const char amibackup_ver[] = AMIBACKUP_VERSTRING;

struct ExecBase      *SysBase;
struct DosLibrary    *DOSBase       = NULL;
struct IntuitionBase *IntuitionBase = NULL;
struct GfxBase       *GfxBase       = NULL;
struct Library       *GadToolsBase  = NULL;
struct Library       *IconBase      = NULL;

/* Set by Bartman's _start on a Workbench launch (support/gcc8_c_support.c). */
struct WBStartup *AmiBackup_WBStartup = NULL;

/* plat_amiga.c: where this program is, to start the scheduler. */
extern char AmiBackup_Path[];

/* AmiBackup runs on its own stack: the icon gives 4-8 KB, and the backup
 * walk, XPK and the windows sit on top of each other. */
#define OWN_STACK_SIZE (64UL * 1024UL)

static int amibackup_main(void);

/* support/gcc8_a_support.s: swap to the given stack, call fn, swap back. */
extern LONG RunOnStack(struct StackSwapStruct *sss, LONG (*fn)(void));
static LONG run_main(void) { return amibackup_main(); }

int main(void)
{
    struct StackSwapStruct sss;
    UBYTE *stk;
    int rc;

    SysBase = *((struct ExecBase **)4UL);
    stk = (UBYTE *)AllocMem(OWN_STACK_SIZE, MEMF_PUBLIC);
    if (!stk) return amibackup_main();
    sss.stk_Lower   = stk;
    sss.stk_Upper   = (ULONG)(stk + OWN_STACK_SIZE);
    sss.stk_Pointer = (APTR)sss.stk_Upper;
    rc = (int)RunOnStack(&sss, run_main);
    FreeMem(stk, OWN_STACK_SIZE);
    return rc;
}

/* The full path of this program, for "Run AmiBackup SCHEDULER". */
static void find_path(void)
{
    BPTR dir = 0;
    char name[108];
    AmiBackup_Path[0] = 0;
    if (AmiBackup_WBStartup && AmiBackup_WBStartup->sm_NumArgs > 0) {
        dir = AmiBackup_WBStartup->sm_ArgList[0].wa_Lock;
        ab_strlcpy(name, (const char *)AmiBackup_WBStartup->sm_ArgList[0].wa_Name, sizeof(name));
    } else {
        dir = GetProgramDir();
        if (!GetProgramName((STRPTR)name, sizeof(name))) name[0] = 0;
    }
    if (!dir || !name[0] || !NameFromLock(dir, (STRPTR)AmiBackup_Path, AB_PATHLEN)) {
        AmiBackup_Path[0] = 0;
        return;
    }
    if (!AddPart((STRPTR)AmiBackup_Path, FilePart((STRPTR)name), AB_PATHLEN)) AmiBackup_Path[0] = 0;
}

/* Workbench: does our icon carry the tooltype SCHEDULER?  Also its
 * commodity tooltypes CX_POPKEY and CX_POPUP=YES. */
static char wb_popkey[64] = SCHED_POPKEY;
static BOOL wb_popup = FALSE;

/* One icon's tooltypes; TRUE if it has SCHEDULER. */
static BOOL wb_tooltypes(struct WBArg *arg)
{
    struct DiskObject *dob;
    BOOL yes = FALSE;
    BPTR old = CurrentDir(arg->wa_Lock);
    STRPTR v;
    dob = GetDiskObject(arg->wa_Name);
    if (dob) {
        if (FindToolType(dob->do_ToolTypes, (STRPTR)"SCHEDULER")) yes = TRUE;
        if ((v = FindToolType(dob->do_ToolTypes, (STRPTR)"CX_POPKEY")) != NULL) ab_strlcpy(wb_popkey, (const char *)v, sizeof(wb_popkey));
        if ((v = FindToolType(dob->do_ToolTypes, (STRPTR)"CX_POPUP")) != NULL) wb_popup = MatchToolValue(v, (STRPTR)"YES");
        FreeDiskObject(dob);
    }
    CurrentDir(old);
    return yes;
}

/* Started from Workbench as the scheduler?  Either the program's own icon
 * has the tooltype SCHEDULER, or a project icon (AmiBackup-Scheduler in
 * WBStartup, Default Tool = AmiBackup) started it with that tooltype; the
 * project's tooltypes win. */
static BOOL wb_scheduler(void)
{
    BOOL yes;
    if (!AmiBackup_WBStartup || AmiBackup_WBStartup->sm_NumArgs < 1) return FALSE;
    IconBase = OpenLibrary("icon.library", 37);
    if (!IconBase) return FALSE;
    yes = wb_tooltypes(&AmiBackup_WBStartup->sm_ArgList[0]);
    if (AmiBackup_WBStartup->sm_NumArgs > 1 && wb_tooltypes(&AmiBackup_WBStartup->sm_ArgList[1])) yes = TRUE;
    return yes;
}

static int amibackup_main(void)
{
    int result = 0;
    { const char *volatile keep = amibackup_ver; (void)*keep; }

    DOSBase = (struct DosLibrary *)OpenLibrary("dos.library", 37);
    if (!DOSBase) goto cleanup;
    LocaleOpen();
    find_path();

    {
        struct Process *proc = (struct Process *)FindTask(NULL);
        if (proc->pr_CLI) {
            LONG rc = cli_run();
            if (rc != CLI_NO_ARGS) { result = (int)rc; goto cleanup; }
        } else if (wb_scheduler()) {
            Report rep;
            memset(&rep, 0, sizeof(rep));
            rep.quiet = TRUE;                  /* no console: the job logs only */
            result = (int)sched_daemon(&rep, wb_popkey, wb_popup);
            goto cleanup;
        }
    }

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 37);
    GfxBase       = (struct GfxBase *)OpenLibrary("graphics.library", 37);
    GadToolsBase  = OpenLibrary("gadtools.library", 37);
    if (!IntuitionBase || !GfxBase || !GadToolsBase) { result = 20; goto cleanup; }

    result = gui_run();

cleanup:
    xpk_close();
    LocaleClose();
    if (IconBase)      CloseLibrary(IconBase);
    if (GadToolsBase)  CloseLibrary(GadToolsBase);
    if (GfxBase)       CloseLibrary((struct Library *)GfxBase);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
    if (DOSBase)       CloseLibrary((struct Library *)DOSBase);
    return result;
}
