// The Thief Gold Remastered's own menus in place of the classic ones, where
// the Remastered's menu files are there (drkkexui.cpp, unixsrc/kexui).
#pragma once
#ifndef __DRKKEXUI_H
#define __DRKKEXUI_H

#include <lg.h>

// Brought up with the classic menus (DarkMenusInit): FALSE if the
// Remastered's menus are not to be had (not built in, files missing, or
// "classic_menus" in the configuration).
EXTERN BOOL DarkKexUIInit(void);
EXTERN void DarkKexUITerm(void);
EXTERN BOOL DarkKexUIOn(void);

// One of their pages ("main.rml") as a menu mode, pushed or switched to;
// FALSE (and nothing done) without them -- the caller shows the classic one.
EXTERN BOOL DarkKexUIShow(const char* page, BOOL push);


// A classic panel run with one of their pages in front (the loading screen,
// the loadout): the panel's own work goes on behind, their page is what's
// seen and what takes the input. Enter: FALSE without them.
EXTERN BOOL DarkKexUIPanelEnter(const char* page);
EXTERN void DarkKexUIPanelFrame(const char* page);   // (the page again, if all were closed)
EXTERN void DarkKexUIPanelSuspend(void);             // (a film on top: the pages kept)
EXTERN void DarkKexUIPanelExit(void);

// The loading screen's state (drkdebrf.cpp): waiting for "Continue" or
// loading, a saved game's; what "Continue" and the difficulty button do.
EXTERN void DarkKexUILoading(BOOL waiting, BOOL savegame, void (*goOn)(void), void (*cycleDifficulty)(void));
// the load's progress (its page redrawn: the load holds the frame loop)
EXTERN void DarkKexUILoadProgress(double fraction);
// thief_goals again (the objectives of the mission loaded, this difficulty)
EXTERN void DarkKexUIRefreshGoals(void);

#endif
