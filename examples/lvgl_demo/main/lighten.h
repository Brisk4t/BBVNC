#pragma once

#include "lvgl.h"

// Removes shadows, transitions and scroll coasting/bouncing from `root` and
// everything below it, and from the (shared) styles they use: each costs
// extra pixels or frames over the phone link. No-op unless CONFIG_DEMO_LIGHT_UI.
void lighten_tree(lv_obj_t *root);
