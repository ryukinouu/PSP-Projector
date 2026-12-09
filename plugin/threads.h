/*
 * Which of the game's threads use the processor, and how much of it the
 * capture thread takes: told to the PC with the statistics. The capture
 * thread is meant to run behind the game's work; this shows whether it does
 * (a game may do its work in threads of a lower priority than expected).
 *
 * Nothing is changed by looking: the thread manager is only asked for each
 * thread's priority and the processor time it has used.
 */
#ifndef PSPPROJECTOR_THREADS_H
#define PSPPROJECTOR_THREADS_H

#include <pspkernel.h>

typedef struct {
    u8 busy_prio[2];        /* priorities of the two game threads that used
                               the most processor time since the last call */
    u8 busy_share[2];       /* and how much of that time, in percent        */
    u8 capture_share;       /* the capture thread's part of it, in percent  */
    u8 threads;             /* game threads looked at                       */
} threads_report;

/* Forget what was measured (a new stream). Sender thread only. */
void threads_reset(void);

/* Measure since the last call (about a second). Sender thread only. */
void threads_measure(SceUID capture_thid, threads_report *out);

#endif
