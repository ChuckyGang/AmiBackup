#ifndef CLI_H
#define CLI_H
#include "abtypes.h"

#define CLI_NO_ARGS (-1)    /* no arguments: open the window */

/* The Shell interface; returns a DOS return code or CLI_NO_ARGS. */
LONG cli_run(void);

#endif
