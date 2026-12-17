/* MyStats: the sound system, as the sound server (PipeWire or PulseAudio) tells it. */
#ifndef MYSTATS_SOUND_H
#define MYSTATS_SOUND_H
#include "model.h"

void sound_start(void);                 /* connects to the sound server, once; later calls ask again for one that went away */
gboolean sound_read(Sound *out);        /* the newest answer; FALSE while the server has not answered yet */
void sound_wait(int ms);                /* the command line: wait this long at most for the first answer */
void sound_notify(void (*fn)(gpointer), gpointer data); /* called on the main loop whenever the sound changed */
gboolean sound_from_file(const char *file, Sound *out); /* tests: the server's answers, made up */
void sound_form(char *out, gsize n, int rate, int bits, int channels, gboolean is_float);
const char *sound_codec(const char *id);
#endif
