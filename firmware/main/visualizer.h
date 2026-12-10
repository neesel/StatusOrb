#pragma once

#include "lvgl.h"
#include "ui.h"

lv_obj_t *visualizer_create(lv_obj_t *parent);
void visualizer_show(ui_screen_t screen, bool visible);
