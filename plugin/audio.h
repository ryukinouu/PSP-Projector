/*
 * Audio capture.
 *
 * The PSP has no "what is playing" tap, so the plugin watches the calls a
 * game makes to hand sound to the audio driver. The calls are intercepted
 * with the custom firmware's own syscall-patching service; no code in the
 * firmware is modified. Each hook calls the real function first and only
 * then, if the driver accepted the buffer and a PC is listening, copies the
 * samples into a ring buffer. While no PC is streaming a hook costs one
 * extra function call and one test.
 */
#ifndef PSPPROJECTOR_AUDIO_H
#define PSPPROJECTOR_AUDIO_H

/*
 * Find and hook the audio output functions. 0 on success (or if already
 * done). May be called again after a failure; nothing is hooked unless
 * every function was found.
 */
int audio_install_hooks(void);

/*
 * Allocate the ring and start capturing. `allow_user` permits taking the
 * ring out of the game's own memory when the spare and kernel memory are
 * full. Returns the PPJ_AUDIO_* state.
 */
int audio_start(int allow_user);

/* Stop capturing. Memory stays allocated. */
void audio_disable(void);

/* Free the ring. Capture must be disabled. */
void audio_release(void);

int audio_state(void);          /* PPJ_AUDIO_*                             */
int audio_partition(void);      /* partition of the ring, 0 if none         */
unsigned int audio_records(void);
unsigned int audio_dropped(void);

/*
 * Move captured records into a ready-to-send AUDIO packet. Returns the
 * packet (64-byte aligned) and its transfer size, or NULL if nothing is
 * waiting. `seq` is stored in the packet header.
 */
void *audio_build_packet(unsigned int seq, int *size);

#endif
