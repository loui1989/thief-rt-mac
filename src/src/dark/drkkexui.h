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

#endif
