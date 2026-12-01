#pragma once
#include "input/xinput_xbox.h"

#ifdef __cplusplus
extern "C" {
#endif
/* An XR session owns port zero even while unfocused: never fall through to
 * Steam's virtual SDL pad and leak dashboard input into the game. */
int ngb_vr_input_owned(void);
int ngb_vr_input_read(XBOX_INPUT_STATE *state);
void ngb_vr_input_rumble(const XBOX_VIBRATION *vibration);
void ngb_vr_input_observe(const XBOX_INPUT_STATE *state, int raw);
#ifdef __cplusplus
}
#endif
