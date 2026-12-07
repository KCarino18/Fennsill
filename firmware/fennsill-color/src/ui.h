#pragma once

typedef void (*UiAction)();

void ui_begin(UiAction yes, UiAction no);
void ui_set_id(const char *device_id);
void ui_show_splash();
void ui_show_update(const char *version);
void ui_pause();
void ui_poll();
