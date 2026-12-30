// What app.c gives to the others, for tests that link the views without it. A new function in app.c needs one line
// here, not one in every test. With OWN_APP the test draws its frames itself, and sees who asks for the theme, for the
// window or to quit.
#pragma once
#include "app/shell.h"
App app;
AppRun app_run = {.w = 1280, .h = 800, .scale = 1, .tray_unread = -1};
bool app_in_front(void) { return true; }
void app_lock(void) { app.locked = true; }
void app_close(void) {}
#ifndef OWN_APP
bool app_dark(void) { return true; }
void app_theme_apply(void) {}
void app_raise(const char *token) { (void)token; }
void app_quit(void) {}
void app_quit_sure(bool nobody) { (void)nobody; }
void frame_draw(void) {}
#endif
