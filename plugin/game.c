#include <pspkernel.h>
#include <string.h>
#include "../protocol/pspprojector_proto.h"
#include "sysctrl.h"
#include "game.h"

#if PPJ_GAME_REPORT     /* without it this file is empty: see the protocol */

/*
 * sceKernelBootFrom, in the module manager's library InitForKernel: what the
 * running program was started from.
 */
#define NID_BOOT_FROM       0x27932388
#define BOOT_FROM_DISC      0x20        /* a UMD or a disc image            */

/*
 * sceKernelGetGameInfo, in the system memory manager, under the number that
 * firmware 6.60 and 6.61 export it by. It only returns the address of the
 * firmware's own record of the game, in which the product code is text at
 * GAME_INFO_CODE. ARK-4 finds the function and reads the code the same way.
 */
#define NID_GAME_INFO       0xEF29061C
#define GAME_INFO_CODE      0x44
#define CODE_BYTES          12          /* of the 16 the code has there     */

static int g_looked;                        /* the look-up below was done   */
static const char *(*g_game_info)(void);    /* NULL: there is no code       */

static void look_up(void)
{
    int (*boot_from)(void);

    /* Where the code is in the record is known for these firmwares only. */
    if (((u32)sceKernelDevkitVersion() >> 16) != 0x0606)
        return;
    boot_from = (int (*)(void))sctrlHENFindFunction("sceModuleManager", "InitForKernel",
                                                    NID_BOOT_FROM);
    if (boot_from == NULL || boot_from() != BOOT_FROM_DISC)
        return;
    g_game_info = (const char *(*)(void))sctrlHENFindFunction("sceSystemMemoryManager",
                                                              "SysMemForKernel", NID_GAME_INFO);
}

void game_code(u32 *prefix, u32 *number)
{
    char text[CODE_BYTES];
    const char *info;

    *prefix = 0;
    *number = 0;
    if (!g_looked) {
        g_looked = 1;
        look_up();
    }
    if (g_game_info == NULL)
        return;
    info = g_game_info();
    if (info == NULL)
        return;
    /* A copy first: the firmware may write the code while it is read here,
       and what is checked must be what is sent. */
    memcpy(text, info + GAME_INFO_CODE, sizeof(text));
    ppj_game_parse(text, sizeof(text), prefix, number);
}

#endif
