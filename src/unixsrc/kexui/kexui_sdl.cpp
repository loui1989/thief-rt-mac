// The Remastered menus' input from SDL, and their frame at the window's size.
#include "kexui.h"

#include <SDL.h>
#include <algorithm>

namespace kexui {

namespace {

int g_renderW = 0, g_renderH = 0;   // the menus' picture (drawable pixels, capped)
int g_windowW = 1, g_windowH = 1;   // SDL's window size (points)

int modifiers_now()
{
   const SDL_Keymod m = SDL_GetModState();
   int r = 0;
   if (m & KMOD_CTRL) r |= 1;
   if (m & KMOD_SHIFT) r |= 2;
   if (m & KMOD_ALT) r |= 4;
   if (m & KMOD_GUI) r |= 8;
   return r;
}

void to_render(int x, int y, int &rx, int &ry)
{
   rx = g_windowW > 0 ? x * g_renderW / g_windowW : x;
   ry = g_windowH > 0 ? y * g_renderH / g_windowH : y;
}

} // namespace

void SetFrameGeometry(int renderW, int renderH, int windowW, int windowH)
{
   g_renderW = renderW;
   g_renderH = renderH;
   g_windowW = std::max(1, windowW);
   g_windowH = std::max(1, windowH);
}

// The menus' size for a drawable of that size: at most 1440 lines (a menu
// drawn on the processor; the picture is scaled up to the window).
void FrameSize(int drawableW, int drawableH, int &w, int &h)
{
   w = std::max(1, drawableW);
   h = std::max(1, drawableH);
   if (h > 1440) {
      w = int(int64_t(w) * 1440 / h);
      h = 1440;
   }
}

bool HandleSDLEvent(const void *ev)
{
   if (!Ready() || !Showing())
      return false;
   const SDL_Event &e = *static_cast<const SDL_Event *>(ev);
   const int mods = modifiers_now();
   switch (e.type) {
      case SDL_MOUSEMOTION: {
         int x, y;
         to_render(e.motion.x, e.motion.y, x, y);
         MouseMove(x, y, mods);
         return true;
      }
      case SDL_MOUSEBUTTONDOWN:
      case SDL_MOUSEBUTTONUP: {
         int x, y;
         to_render(e.button.x, e.button.y, x, y);
         MouseMove(x, y, mods);
         const int b = e.button.button == SDL_BUTTON_LEFT ? 0 : e.button.button == SDL_BUTTON_RIGHT ? 1 : 2;
         MouseButton(b, e.type == SDL_MOUSEBUTTONDOWN, mods);
         return true;
      }
      case SDL_MOUSEWHEEL: {
         const float dy = float(e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? e.wheel.y : -e.wheel.y);
         MouseWheel(dy, mods);
         return true;
      }
      case SDL_KEYDOWN:
      case SDL_KEYUP:
         Key(int(e.key.keysym.scancode), e.type == SDL_KEYDOWN, mods);
         return true;   // (none reach the game while the menus are up)
      case SDL_TEXTINPUT:
         Text(e.text.text);
         return true;
      default:
         return false;
   }
}

} // namespace kexui
