// testdriver.h: a scripted test run of the game (THIEF_TEST_SCRIPT): clicks,
// keys and pictures of the window, timed, with no one at the keyboard --
// for Claude's test agent (test-agent.command) on the Mac, and the Linux
// test runs.
//   THIEF_TEST_SCRIPT  "wait:2 click:960,540 key:Escape shot:menu wait:1 quit"
//                      (x,y on a 1920x1080 picture of the window)
//   THIEF_TEST_DIR     where pictures go (NAME.png) and the run's log
//   THIEF_TEST_WINDOW  WIDTHxHEIGHT: a window that size, never full screen,
//                      that doesn't take the focus from what you're doing
#pragma once
#include <SDL2/SDL.h>

namespace testdriver {

bool Active();
bool Windowed(int &width, int &height);   // THIEF_TEST_WINDOW
void Tick(SDL_Window *window);            // each frame (and while loading)
// What the Remastered menus show (set by their glue): for the log
void SetPageQuery(const char *(*topPage)(void));

}
