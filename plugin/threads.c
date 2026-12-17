#include <pspkernel.h>
#include <pspsdk.h>
#include <string.h>
#include "threads.h"

#define MAX_IDS         64
#define MAX_TRACKED     48

typedef struct {
    SceUID id;
    u32 clocks;             /* processor time used so far, microseconds     */
} used_t;

static SceUID g_ids[MAX_IDS];
static used_t g_prev[MAX_TRACKED], g_now[MAX_TRACKED];
static int g_nprev;
static int g_have;          /* g_prev holds a measurement                   */
static u32 g_prev_time;
static u32 g_prev_capture;

void threads_reset(void)
{
    g_nprev = 0;
    g_have = 0;
}

static u8 percent(u32 used, u32 period)
{
    u32 p;

    if (period == 0)
        return 0;
    /* (both are about a second in microseconds at most: no overflow) */
    p = (used > 0x01000000 ? 0x01000000 : used) * 100 / period;
    return (u8)(p > 100 ? 100 : p);
}

void threads_measure(SceUID capture_thid, threads_report *out)
{
    SceKernelThreadInfo info;
    u32 now = sceKernelGetSystemTimeLow();
    u32 period = now - g_prev_time;
    u32 best[2] = { 0, 0 }, capture = g_prev_capture;
    u8 best_prio[2] = { 0, 0 };
    int count = 0, i, j, n = 0;

    memset(out, 0, sizeof(*out));
    if (sceKernelGetThreadmanIdList(SCE_KERNEL_TMID_Thread, g_ids, MAX_IDS, &count) < 0)
        return;
    if (count > MAX_IDS)
        count = MAX_IDS;

    for (i = 0; i < count; i++) {
        u32 clocks, used = 0;
        u8 prio;

        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (sceKernelReferThreadStatus(g_ids[i], &info) < 0)
            continue;
        clocks = info.runClocks.low;
        if (g_ids[i] == capture_thid) {
            capture = clocks;
            continue;
        }
        /* The game's threads are the user-mode ones. */
        if (!(info.attr & PSP_THREAD_ATTR_USER) || n >= MAX_TRACKED)
            continue;
        g_now[n].id = g_ids[i];
        g_now[n].clocks = clocks;
        n++;

        for (j = 0; j < g_nprev; j++) {
            if (g_prev[j].id == g_ids[i]) {
                used = clocks - g_prev[j].clocks;
                break;
            }
        }
        prio = (u8)(info.currentPriority < 0 ? 0 :
                    info.currentPriority > 255 ? 255 : info.currentPriority);
        if (used > best[0]) {
            best[1] = best[0];
            best_prio[1] = best_prio[0];
            best[0] = used;
            best_prio[0] = prio;
        } else if (used > best[1]) {
            best[1] = used;
            best_prio[1] = prio;
        }
    }

    if (g_have) {
        for (i = 0; i < 2; i++) {
            out->busy_prio[i] = best_prio[i];
            out->busy_share[i] = percent(best[i], period);
        }
        out->capture_share = percent(capture - g_prev_capture, period);
    }
    out->threads = (u8)n;

    memcpy(g_prev, g_now, sizeof(used_t) * (u32)n);
    g_nprev = n;
    g_prev_time = now;
    g_prev_capture = capture;
    g_have = 1;
}
