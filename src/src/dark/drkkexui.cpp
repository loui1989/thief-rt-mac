// The Thief Gold Remastered's own menus in place of the classic ones
// (drkkexui.h). Their pages and scripts (unixsrc/kexui) ask the KEX engine
// for things -- thief.start_game, the missions to choose from, saved games --
// and this is where the Dark engine answers.
#ifndef DARK_KEXUI
#include <drkkexui.h>

BOOL DarkKexUIInit(void) { return FALSE; }
void DarkKexUITerm(void) {}
BOOL DarkKexUIOn(void) { return FALSE; }
BOOL DarkKexUIShow(const char*, BOOL) { return FALSE; }

#else

// (No RmlUi here: the game's sources pack their structures (-fpack-struct=1)
// and RmlUi's must not be; its side is in unixsrc/kexui, behind plain calls.)
#include "../../unixsrc/kexui/kexui.h"
extern "C" {
#include <lauxlib.h>
#include <lua.h>
}
#include <drkkexui.h>

#include <appagg.h>
#include <appapi.h>
#include <campaign.h>
#include <config.h>
#include <contentctx.h>
#include <drkdiff.h>
#include <drkmislp.h>
#include <drkpanl.h>
#include <drkuires.h>
#include <gamestr.h>
#include <loopapi.h>
#include <loopmsg.h>
#include <metasnd.h>
#include <mprintf.h>
#include <panlmode.h>
#include <questapi.h>
#include <schema.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// (unixsrc/render/runtime.h)
void DarkRenderSetUIFrame(const void* rgba, int width, int height);
void DarkRenderSetUIEventHook(bool (*hook)(const void* sdlEvent));
void DarkRenderGetDrawableSize(int* width, int* height);
void DarkRenderGetWindowSize(int* width, int* height);

namespace {

bool g_on = false;
const auto g_start = std::chrono::steady_clock::now();

double seconds_now()
{
   return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
}

std::string mission_title(int mission)
{
   char buf[32];
   sprintf(buf, "title_%d", mission);
   cStr t = FetchUIString("titles", buf, "strings");
   std::string s = (const char*)t;
   if (s.empty() || s == buf) {
      sprintf(buf, "Mission %d", mission);
      s = buf;
   }
   return s;
}

// The campaign's missions in order: from 1, each one's "next" in missflag.str
// (or the one after), the ones flagged "skip" left out, to the "end".
void send_campaign()
{
   std::vector<int> missions;
   std::vector<std::string> titles;
   AutoAppIPtr(GameStrings);
   int mission = 1;
   for (int guard = 0; guard < 64 && mission > 0 && mission <= 40; ++guard) {
      char key[48];
      sprintf(key, "miss_%d", mission);
      cStr flags = pGameStrings->FetchString("missflag", key);
      const std::string f = (const char*)flags;
      if (f.find("skip") == std::string::npos) {
         missions.push_back(mission);
         titles.push_back(mission_title(mission));
      }
      if (f.find("end") != std::string::npos)
         break;
      sprintf(key, "miss_%d_next", mission);
      cStr nextstr = pGameStrings->FetchString("missflag", key);
      int next = 0;
      sscanf((const char*)nextstr, "%d", &next);
      mission = next ? next : mission + 1;
   }
   std::vector<const char*> names;
   for (const std::string& t : titles)
      names.push_back(t.c_str());
   kexui::ThiefSetCampaign(int(missions.size()), missions.data(), names.data());
   mprintf("Remastered menus: the campaign's %d missions\n", int(missions.size()));
}

//------------------------------------------------------------
// thief.* -- what the pages ask of the game
//

int thief_meta_snd_play(lua_State* l)
{
   const char* what = luaL_optstring(l, 1, "select");
   metaSndPlayGUICallback(!strcmp(what, "tick") ? StyleSoundTick : StyleSoundSelect);
   return 0;
}

int thief_sfx_play(lua_State* l)
{
   const char* what = luaL_checkstring(l, 1);
   SchemaPlay((Label*)what, NULL);
   return 0;
}

// A new game, at that mission and difficulty (the classic New Game's start).
int thief_start_game(lua_State* l)
{
   const int mission = int(lua_tointeger(l, 1)) > 0 ? int(lua_tointeger(l, 1)) : atoi(luaL_optstring(l, 1, "2"));
   const int diff = int(luaL_optinteger(l, 2, 0));
   mprintf("Remastered menus: new game at mission %d, difficulty %d\n", mission, diff);
   AutoAppIPtr(Campaign);
   pCampaign->New();
   AutoAppIPtr(QuestData);
   pQuestData->Create(DIFF_QVAR, diff, kQuestDataCampaign);
   SetNextMission(mission > 0 ? mission : 2);
   kexui::CloseAll();
   MissionLoopReset(kMissLoopStartLoop);
   UnwindToMissionLoop();
   return 0;
}

int thief_intro(lua_State*)
{
   PushMovieOrBookMode("intro");
   return 0;
}

int kex_execute(lua_State* l)
{
   const char* what = luaL_checkstring(l, 1);
   if (!strcmp(what, "quit")) {
      AutoAppIPtr_(Application, pApp);
      pApp->Quit();
   }
   return 0;
}

void register_functions()
{
   kexui::Register("kex", "execute", kex_execute);
   kexui::Register("thief", "meta_snd_play", thief_meta_snd_play);
   kexui::Register("thief", "sfx_play", thief_sfx_play);
   kexui::Register("thief", "start_game", thief_start_game);
   kexui::Register("thief", "intro", thief_intro);
}

//------------------------------------------------------------
// The menu mode: a Dark panel with no buttons of its own, whose picture is
// their pages'
//

bool ui_event_hook(const void* ev)
{
   return kexui::HandleSDLEvent(ev);
}

class cKexUIPanel : public cDarkPanel
{
public:
   static sDarkPanelDesc gDesc;
   std::string mStart;
   bool mHasPages = false;

   cKexUIPanel() : cDarkPanel(&gDesc) {}

   void OnButtonList(ushort, int) {}

protected:
   void OnEscapeKey() {}   // (their pages take Escape)

   void Frame()
   {
      int dw = 0, dh = 0, ww = 0, wh = 0, w = 0, h = 0;
      DarkRenderGetDrawableSize(&dw, &dh);
      DarkRenderGetWindowSize(&ww, &wh);
      kexui::FrameSize(dw, dh, w, h);
      kexui::SetFrameGeometry(w, h, ww, wh);
      const uint32_t* px = kexui::Render(w, h, seconds_now());
      DarkRenderSetUIFrame(px, w, h);
   }

   void OnLoopMsg(eLoopMessage msg, tLoopMessageData data)
   {
      cDarkPanel::OnLoopMsg(msg, data);
      switch (msg) {
         case kMsgEnterMode:
            kexui::CloseAll();
            kexui::PushMenu(mStart.c_str());
            DarkRenderSetUIEventHook(ui_event_hook);
            Frame();
            break;
         case kMsgResumeMode:
            if (!kexui::Showing())
               kexui::PushMenu(mStart.c_str());
            DarkRenderSetUIEventHook(ui_event_hook);
            Frame();
            break;
         case kMsgNormalFrame:
            if (!kexui::Showing()) {
               // (the last page closed: back to whatever was before)
               cAutoIPtr<IPanelMode> mode = GetPanelMode();
               mode->Exit();
               break;
            }
            Frame();
            break;
         case kMsgSuspendMode:
         case kMsgExitMode:
            DarkRenderSetUIEventHook(nullptr);
            DarkRenderSetUIFrame(nullptr, 0, 0);
            if (msg == kMsgExitMode)
               kexui::CloseAll();
            break;
         default:
            break;
      }
   }
};

sDarkPanelDesc cKexUIPanel::gDesc = {
   "main", 0, 0, 0, nullptr, nullptr, 0, kMetaSndPanelMain,
};

cKexUIPanel* g_panel = nullptr;

} // namespace

BOOL DarkKexUIInit(void)
{
   if (g_on)
      return TRUE;
   if (config_is_defined("classic_menus") || getenv("THIEF_CLASSIC_MENUS"))
      return FALSE;
   const char* base = DarkContentBasePath();
   if (!base || !*base)
      return FALSE;
   std::string root = std::string(base) + "/kexui";
   if (!kexui::Init(root.c_str()))
      return FALSE;
   kexui::ThiefModelsInit();
   send_campaign();
   register_functions();
   g_panel = new cKexUIPanel;
   g_on = true;
   mprintf("Remastered menus: on (%s)\n", root.c_str());
   return TRUE;
}

void DarkKexUITerm(void)
{
   delete g_panel;
   g_panel = nullptr;
   kexui::Shutdown();
   g_on = false;
}

BOOL DarkKexUIOn(void)
{
   return g_on;
}

BOOL DarkKexUIShow(const char* page, BOOL push)
{
   if (!g_on || !g_panel)
      return FALSE;
   g_panel->mStart = page;
   cAutoIPtr<IPanelMode> panel = g_panel->GetPanelMode();
   panel->Switch(push ? kLoopModePush : kLoopModeSwitch);
   return TRUE;
}

#endif // DARK_KEXUI
