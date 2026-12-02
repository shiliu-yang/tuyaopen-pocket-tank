#ifndef POCKET_TANK_AUDIO_H
#define POCKET_TANK_AUDIO_H

#include <stdbool.h>

bool pocket_tank_audio_init(int volume);
void pocket_tank_audio_volume(int volume);
void pocket_tank_audio_play(int cue);
void pocket_tank_audio_stop(int cue);
void pocket_tank_audio_suspend(void);

#endif
