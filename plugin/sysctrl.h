/*
 * The two functions of the custom firmware's SystemCtrlForKernel library that the plugin
 * uses, to find sceAudio's functions and to put its hooks in their place. ARK-4, PRO and ME
 * all export them. They are imported by the stubs in sysctrl.S.
 */
#ifndef PPJ_SYSCTRL_H
#define PPJ_SYSCTRL_H

#include <psptypes.h>

/* The address of the function `nid` that the module `mod_name` exports in its library
   `library`, or 0 when there is none. */
u32 sctrlHENFindFunction(const char *mod_name, const char *library, u32 nid);

/* Sends every system call of the function at `addr` to `newaddr` from now on. */
void sctrlHENPatchSyscall(void *addr, void *newaddr);

#endif
