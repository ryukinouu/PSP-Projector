/*
 * Which game is running: its product code (such as ULUS10391), which the PC
 * is told in every INFO packet.
 *
 * The firmware keeps the code of the program it started (the DISC_ID of its
 * PARAM.SFO) in memory, and that is where it is read: no file is opened and
 * the disc is not touched. The two firmware functions this takes are not
 * imported, because an import that a firmware cannot resolve would keep the
 * whole plugin from loading. They are looked up once through the custom
 * firmware, when the code is first asked for, and if either is not there the
 * code stays "not known" for good.
 *
 * Only a game started from a UMD or a disc image has a code here. Homebrew
 * has none: most of it carries the code its build tools put in, which is the
 * code of a real game.
 */
#ifndef PSPPROJECTOR_GAME_H
#define PSPPROJECTOR_GAME_H

#include <psptypes.h>

/*
 * The code as ppj_info carries it (ppj_game_parse); both fields are 0 while
 * it is not known. Costs two calls and a few bytes read. Sender thread only.
 */
void game_code(u32 *prefix, u32 *number);

#endif
