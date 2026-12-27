// (natural alignment throughout: this library is built packed, SDL's
// window-system structures and the C++ library are not)
#pragma pack(push, 8)
#include "testdriver.h"

#ifdef __MINGW32__
#include <SDL2/SDL.h>   // (not SDL_syswm.h: <windows.h> can't sit beside the engine's types)
#else
#include <SDL2/SDL_syswm.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <string>
#include <vector>
#ifdef __MINGW32__
#include <win_host.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#endif

#ifdef __APPLE__
// (the Objective-C runtime by hand: its headers' BOOL is not the engine's)
extern "C" void objc_msgSend(void);
extern "C" void *sel_registerName(const char *name);
#endif

#ifndef __MINGW32__
extern char **environ;
#endif

// (rendloop.c, portglw.c)
extern "C" {
void RenderRTTestSet(const char *setting);
extern int g_MantleTrace, g_MantleSurvey;
void CommandExecute(char *command);
extern int g_test_view, g_test_view_cell, g_glw_off, g_MdGlOff;
extern float g_test_view_at[3], g_test_view_face[2];
}

namespace testdriver {

namespace {

using Clock = std::chrono::steady_clock;

struct State
{
   bool parsed = false, on = false;
   std::vector<std::string> steps;
   size_t next = 0;
   Clock::time_point resume;
   Clock::time_point start;
   std::string dir;
   const char *(*page)(void) = nullptr;
   bool (*find)(const char *, float *, float *) = nullptr;
   std::string waitPage, waitText;
   Clock::time_point waitUntil;
};

State &st()
{
   static State s;
   if (!s.parsed) {
      s.parsed = true;
      const char *script = getenv("THIEF_TEST_SCRIPT");
      if (script && *script) {
         s.on = true;
         std::string text = script;
         for (char &c : text)
            if (c == ';' || c == '\n' || c == '\t')
               c = ' ';
         size_t a = 0;
         while (a < text.size()) {
            const size_t b = text.find(' ', a);
            std::string step = text.substr(a, b == std::string::npos ? std::string::npos : b - a);
            if (!step.empty())
               s.steps.push_back(step);
            if (b == std::string::npos)
               break;
            a = b + 1;
         }
         const char *dir = getenv("THIEF_TEST_DIR");
         s.dir = dir && *dir ? dir : ".";
         s.start = s.resume = Clock::now();
      }
   }
   return s;
}

double elapsed()
{
   return std::chrono::duration<double>(Clock::now() - st().start).count();
}

void say(const char *what, const std::string &detail)
{
   const char *page = st().page ? st().page() : nullptr;
   fprintf(stderr, "TEST %7.2f s: %s %s%s%s\n", elapsed(), what, detail.c_str(), page && *page ? "  [page " : "",
           page && *page ? (std::string(page) + "]").c_str() : "");
   fflush(stderr);
}

// x,y on a 1920x1080 picture of the window -> the window's own points
void to_window(SDL_Window *w, float x, float y, int &wx, int &wy)
{
   int ww = 1920, wh = 1080;
   if (w)
      SDL_GetWindowSize(w, &ww, &wh);
   wx = int(x * ww / 1920.0f + 0.5f);
   wy = int(y * wh / 1080.0f + 0.5f);
}

void mouse(SDL_Window *w, const std::string &arg, int clicks, int button = SDL_BUTTON_LEFT)
{
   float x = 0, y = 0;
   if (sscanf(arg.c_str(), "%f,%f", &x, &y) != 2)
      return;
   int wx, wy;
   to_window(w, x, y, wx, wy);
   const Uint32 id = w ? SDL_GetWindowID(w) : 0;
   SDL_Event e = {};
   e.type = SDL_MOUSEMOTION;
   e.motion.windowID = id;
   e.motion.x = wx;
   e.motion.y = wy;
   SDL_PushEvent(&e);
   for (int c = 1; c <= clicks; ++c) {
      for (Uint32 type : {Uint32(SDL_MOUSEBUTTONDOWN), Uint32(SDL_MOUSEBUTTONUP)}) {
         SDL_Event b = {};
         b.type = type;
         b.button.windowID = id;
         b.button.button = Uint8(button);
         b.button.state = type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
         b.button.clicks = Uint8(c);
         b.button.x = wx;
         b.button.y = wy;
         SDL_PushEvent(&b);
      }
   }
}

// which: 1 pressed, 2 let go, 3 both
void key(SDL_Window *w, const std::string &name, int which = 3)
{
   const SDL_Keycode k = SDL_GetKeyFromName(name.c_str());
   if (k == SDLK_UNKNOWN) {
      say("unknown key", name);
      return;
   }
   for (Uint32 type : {Uint32(SDL_KEYDOWN), Uint32(SDL_KEYUP)}) {
      if (!(which & (type == SDL_KEYDOWN ? 1 : 2)))
         continue;
      SDL_Event e = {};
      e.type = type;
      e.key.windowID = w ? SDL_GetWindowID(w) : 0;
      e.key.state = type == SDL_KEYDOWN ? SDL_PRESSED : SDL_RELEASED;
      e.key.keysym.sym = k;
      e.key.keysym.scancode = SDL_GetScancodeFromKey(k);
      SDL_PushEvent(&e);
   }
}

#ifndef __MINGW32__
void run(const std::vector<std::string> &argv)
{
   std::vector<char *> args;
   for (const auto &a : argv)
      args.push_back(const_cast<char *>(a.c_str()));
   args.push_back(nullptr);
   pid_t pid = 0;
   if (posix_spawnp(&pid, args[0], nullptr, nullptr, args.data(), environ) == 0) {
      int status = 0;
      waitpid(pid, &status, 0);
   }
}
#endif

void shot(SDL_Window *w, const std::string &name)
{
   const std::string path = st().dir + "/" + name + ".png";
#ifdef __APPLE__
   // (a display gone to sleep gives no picture: woken for it, a minute)
   run({"/bin/sh", "-c", "/usr/bin/caffeinate -u -t 60 >/dev/null 2>&1 & sleep 0.7"});
   SDL_SysWMinfo info;
   SDL_VERSION(&info.version);
   long number = 0;
   if (w && SDL_GetWindowWMInfo(w, &info) && info.subsystem == SDL_SYSWM_COCOA) {
      void *window = (void *)info.info.cocoa.window;
      number = ((long (*)(void *, void *))objc_msgSend)(window, sel_registerName("windowNumber"));
   }
   if (number > 0)
      run({"/usr/sbin/screencapture", "-x", "-o", "-l" + std::to_string(number), path});
   else
      run({"/usr/sbin/screencapture", "-x", path});
#elif defined(__MINGW32__)
   // (Windows: the window from the screen, as a BMP beside the name asked for)
   std::string bmp = path.substr(0, path.size() - 4) + ".bmp";
   void *instance = nullptr, *hwnd = nullptr;
   if (w && dark_win_sdl_window(w, &instance, &hwnd))
      dark_win_capture_window(hwnd, bmp.c_str());
   say("picture", bmp);
   return;
#else
   (void)w;
   const char *display = getenv("DISPLAY");
   if (display)
      run({"import", "-display", display, "-window", "root", path});
#endif
   say("picture", path);
}

} // namespace

bool Active() { return st().on; }

bool Windowed(int &width, int &height)
{
   const char *size = getenv("THIEF_TEST_WINDOW");
   return size && sscanf(size, "%dx%d", &width, &height) == 2 && width > 0 && height > 0;
}

void SetPageQuery(const char *(*topPage)(void)) { st().page = topPage; }
void SetFinder(bool (*find)(const char *what, float *fx, float *fy)) { st().find = find; }

static bool s_keysHeld = false;
bool KeysHeld() { return s_keysHeld; }

void Tick(SDL_Window *w)
{
   State &s = st();
   if (!s.on || s.next >= s.steps.size() || Clock::now() < s.resume)
      return;
   if (!s.waitText.empty()) {
      float fx, fy;
      const bool there = s.find && s.find(s.waitText.c_str(), &fx, &fy);
      if (!there && Clock::now() < s.waitUntil)
         return;
      say(there ? "text shown" : "text not shown", s.waitText);
      s.waitText.clear();
   }
   if (!s.waitPage.empty()) {
      const char *page = s.page ? s.page() : nullptr;
      if (!(page && s.waitPage == page) && Clock::now() < s.waitUntil)
         return;
      say(page && s.waitPage == page ? "page reached" : "page not reached", s.waitPage);
      s.waitPage.clear();
   }
   // the steps up to the next wait, now
   while (s.next < s.steps.size() && Clock::now() >= s.resume) {
      const std::string step = s.steps[s.next++];
      const size_t colon = step.find(':');
      const std::string verb = step.substr(0, colon);
      const std::string arg = colon == std::string::npos ? "" : step.substr(colon + 1);
      if (verb == "wait") {
         s.resume = Clock::now() + std::chrono::milliseconds(long(atof(arg.c_str()) * 1000));
         return;
      }
      if (verb == "waittext") {
         const size_t c = arg.rfind(':');
         s.waitText = c == std::string::npos ? arg : arg.substr(0, c);
         s.waitUntil = Clock::now() + std::chrono::seconds(c == std::string::npos ? 60 : atoi(arg.c_str() + c + 1));
         return;
      }
      if (verb == "waitpage") {
         const size_t c = arg.rfind(':');
         s.waitPage = c == std::string::npos ? arg : arg.substr(0, c);
         s.waitUntil = Clock::now() + std::chrono::seconds(c == std::string::npos ? 60 : atoi(arg.c_str() + c + 1));
         return;
      }
      if (verb == "clicktext" || verb == "dclicktext") {
         float fx = 0, fy = 0;
         if (s.find && s.find(arg.c_str(), &fx, &fy)) {
            char at[64];
            snprintf(at, sizeof(at), "%.1f,%.1f", fx * 1920.0f, fy * 1080.0f);
            mouse(w, at, verb == "clicktext" ? 1 : 2);
            say(verb.c_str(), arg + " at " + at);
         } else
            say("not found", arg);
         s.resume = Clock::now() + std::chrono::milliseconds(150);
         return;
      }
      if (verb == "click" || verb == "dclick" || verb == "move") {
         mouse(w, arg, verb == "move" ? 0 : verb == "click" ? 1 : 2);
         say(verb.c_str(), arg);
         // (a moment between it and what comes next: the frame to take it in)
         s.resume = Clock::now() + std::chrono::milliseconds(150);
         return;
      }
      if (verb == "rclick") {
         mouse(w, arg, 1, SDL_BUTTON_RIGHT);
         say("rclick", arg);
         s.resume = Clock::now() + std::chrono::milliseconds(150);
         return;
      }
      if (verb == "type") {   // text typed (+ a space)
         std::string text = arg;
         for (char &c : text)
            if (c == '+')
               c = ' ';
         for (size_t i = 0; i < text.size(); i += 16) {
            SDL_Event e = {};
            e.type = SDL_TEXTINPUT;
            e.text.windowID = w ? SDL_GetWindowID(w) : 0;
            strncpy(e.text.text, text.substr(i, 16).c_str(), sizeof(e.text.text) - 1);
            SDL_PushEvent(&e);
         }
         say("type", arg);
         s.resume = Clock::now() + std::chrono::milliseconds(150);
         return;
      }
      if (verb == "key") {
         key(w, arg);
         say("key", arg);
         s.resume = Clock::now() + std::chrono::milliseconds(150);
         return;
      }
      if (verb == "look") {   // the mouse moved in play: look:dx,dy (pixels; up is less than 0)
         SDL_Event e = {};
         e.type = SDL_MOUSEMOTION;
         e.motion.windowID = w ? SDL_GetWindowID(w) : 0;
         sscanf(arg.c_str(), "%d,%d", &e.motion.xrel, &e.motion.yrel);
         SDL_PushEvent(&e);
         say("look", arg);
         return;
      }
      if (verb == "wheel") {   // the mouse wheel a notch: wheel:1 up, wheel:-1 down
         SDL_Event e = {};
         e.type = SDL_MOUSEWHEEL;
         e.wheel.windowID = w ? SDL_GetWindowID(w) : 0;
         e.wheel.y = atoi(arg.c_str());
         e.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
         SDL_PushEvent(&e);
         say("wheel", arg);
         return;
      }
      if (verb == "hold" || verb == "release") {   // a key kept down: hold:w wait:1 release:w
         key(w, arg, verb == "hold" ? 1 : 2);
         s_keysHeld = true;
         say(verb.c_str(), arg);
         return;
      }
      // the scene from x,y,z facing pitch,heading; from a cell's middle
      // (cell,pitch,heading); the walls from OpenGL's buffers or the old way
      if (verb == "view") {
         g_test_view = sscanf(arg.c_str(), "%f,%f,%f,%f,%f", &g_test_view_at[0], &g_test_view_at[1], &g_test_view_at[2],
                              &g_test_view_face[0], &g_test_view_face[1]) == 5;
      } else if (verb == "cell") {
         g_test_view = sscanf(arg.c_str(), "%d,%f,%f", &g_test_view_cell, &g_test_view_face[0],
                              &g_test_view_face[1]) == 3 ? 2 : 0;
      } else if (verb == "buffers")
         g_glw_off = arg == "0";
      else if (verb == "models")
         g_MdGlOff = arg == "0";
      else if (verb == "cmd") {   // a command of the game's: cmd:quick_save, cmd:test_book+m1note,parch
         say("cmd", arg);
         std::string line = arg;
         std::replace(line.begin(), line.end(), '+', ' ');
         CommandExecute(&line[0]);
      }
      else if (verb == "mantlesurvey")   // N ledges of the mission climbed, in the log (drkgame.cpp)
         g_MantleSurvey = std::max(1, atoi(arg.c_str()));
      else if (verb == "mantlelog")   // each step of a climb, in the log (phclimb.cpp)
         g_MantleTrace = arg != "0";
      else if (verb == "rt") {   // a path tracer's setting: rt:reach=20
         RenderRTTestSet(arg.c_str());
         say("rt", arg);
      }
      else if (verb == "shot")
         shot(w, arg.empty() ? "shot" : arg);
      else if (verb == "log")
         say("note", arg);
      else if (verb == "quit") {
         say("quit", "");
         SDL_Event q = {};
         q.type = SDL_QUIT;
         SDL_PushEvent(&q);
      } else
         say("unknown step", step);
   }
   if (s.next >= s.steps.size())
      say("script done", "");
}

} // namespace testdriver
#pragma pack(pop)
