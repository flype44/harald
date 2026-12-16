/* SPDX-License-Identifier: MPL-2.0 */
/*
 * common.h - what Harald's commands share.
 */

#ifndef HARALD_TOOLS_COMMON_H
#define HARALD_TOOLS_COMMON_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <libraries/harald.h>

#define HARALD_LIBRARY_VERSION 0 /* the oldest harald.library the commands work with */

#define TOOL_SERVICES "DEVS:Harald/Services" /* the drawer of the services */

/* What tool_run_services() calls for a service that cannot be run. */
typedef void (*ToolServiceFailed)(CONST_STRPTR name);

extern struct Library *HaraldBase;

BOOL tool_open(void);
void tool_close(void);
const char *tool_error_text(LONG error);
LONG tool_fail(const char *what, LONG error);
BOOL tool_parse_address(CONST_STRPTR text, UBYTE *address);
HaraldHandle tool_first_adapter(HaraldHandle session);
void tool_run_services(ToolServiceFailed failed);

void tool_set_arguments(const char *arguments);
struct RDArgs *tool_read_args(const char *template, LONG *array);
void tool_free_args(struct RDArgs *parsed);

/* The commands of the harald program (tools/harald.c): each reads its arguments with tool_read_args(). */
LONG command_start(void);
LONG command_list(void);
LONG command_pair(void);
LONG command_services(void);
LONG command_trace(void);
LONG command_gatt(void);

#endif /* HARALD_TOOLS_COMMON_H */
