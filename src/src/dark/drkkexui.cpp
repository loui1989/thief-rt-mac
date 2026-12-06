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
#include <drkgoalr.h>
#include <drkgoalt.h>
#include <drkmiss.h>
#include <drksave.h>
#include <simtime.h>
#include <tagfile.h>

#include <sys/stat.h>
#include <unistd.h>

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
   // (the pages close as the mode is left: closed now, the panel would leave
   // the mode itself at its next frame, one too many)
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


//------------------------------------------------------------
// The in-game menu: back to the game, restart, end; the objectives
//

void exit_panel();

int thief_continue(lua_State*)
{
   kexui::CloseAll();
   exit_panel();
   return 0;
}

int thief_restart(lua_State*)
{
   MissionLoopReset(kMissLoopRestartMission);
   UnwindToMissionLoop();
   return 0;
}

int thief_restart_diff(lua_State* l)
{
   // (the difficulty dialog: the mission again, at the difficulty chosen)
   lua_getglobal(l, "kexdata");
   lua_getfield(l, -1, "get");
   lua_pushstring(l, "difficulty");
   int diff = -1;
   if (lua_pcall(l, 1, 1, 0) == 0 && lua_isnumber(l, -1))
      diff = int(lua_tointeger(l, -1));
   lua_settop(l, 0);
   if (diff >= 0) {
      AutoAppIPtr(QuestData);
      pQuestData->Set(DIFF_QVAR, diff);
   }
   return thief_restart(l);
}

int thief_end_game(lua_State*)
{
   MissionLoopReset(kMissLoopMainMenu);
   UnwindToMissionLoop();
   return 0;
}

int current_mission()
{
   const sMissionData* m = GetMissionData();
   return m && m->num > 0 ? m->num : GetNextMission();
}

int current_difficulty()
{
   AutoAppIPtr(QuestData);
   return pQuestData->Exists(DIFF_QVAR) ? pQuestData->Get(DIFF_QVAR) : 0;
}

// The objectives the classic screen would show (the visible ones, for this
// difficulty), to thief_goals.
int thief_refresh_objectives(lua_State*)
{
   AutoAppIPtr(QuestData);
   const int diff = current_difficulty();
   std::vector<std::string> descs, fictions;
   std::vector<int> states;
   for (int i = 0; i < 64; ++i) {
      cStr var = GoalStateVarName(i);
      if (!pQuestData->Exists(var))
         break;
      if (!pQuestData->Get(GoalVisibleVarName(i)))
         continue;
      cStr minvar = GoalMinDiffVarName(i), maxvar = GoalMaxDiffVarName(i);
      if (pQuestData->Exists(minvar) && diff < pQuestData->Get(minvar))
         continue;
      if (pQuestData->Exists(maxvar) && diff > pQuestData->Get(maxvar))
         continue;
      descs.push_back((const char*)GoalDescription(i));
      cStr fic = GoalFiction(i);
      fictions.push_back(((const char*)fic)[0] ? (const char*)fic : descs.back());
      states.push_back(pQuestData->Get(var));
   }
   std::vector<const char*> d, f;
   for (size_t i = 0; i < descs.size(); ++i) {
      d.push_back(descs[i].c_str());
      f.push_back(fictions[i].c_str());
   }
   const std::string title = mission_title(current_mission());
   kexui::ThiefSetGoals(title.c_str(), diff, 0, int(states.size()), d.data(), f.data(), states.data());
   return 0;
}

//------------------------------------------------------------
// Saved games: slots 0-14 (game0000.sav ...) and 15, the quick save
// (quick.sav), as the classic panels have them. Beside each, a few lines the
// pages show and the save file doesn't keep (gameNNNN.sav.kex).
//

std::string slot_name(int slot)
{
   if (slot == 15)
      return QUICK_SAVE;
   char name[32];
   sprintf(name, "game%04d.sav", slot);
   return name;
}

std::string slot_load_path(int slot)
{
   char buf[DARK_CONTENT_MAX_PATH];
   DarkContentMakeLoadPath(buf, sizeof(buf), slot_name(slot).c_str());
   return buf;
}

std::string slot_save_path(int slot)
{
   char buf[DARK_CONTENT_MAX_PATH];
   DarkContentMakeSavePath(buf, sizeof(buf), slot_name(slot).c_str());
   return buf;
}

int thief_refresh_save_slots(lua_State*)
{
   std::vector<int> slots, exists, times, stamps, diffs;
   std::vector<std::string> missions;
   int recent = -1;
   long newest = 0;
   for (int slot = 0; slot <= 15; ++slot) {
      const std::string path = slot_load_path(slot);
      struct stat st;
      bool there = stat(path.c_str(), &st) == 0;
      char desc[256] = "";
      if (there) {
         ITagFile* file = TagFileOpen(path.c_str(), kTagOpenRead);
         there = file && DarkLoadGameDescription(file, desc, sizeof(desc));
         SafeRelease(file);
      }
      int simTime = 0, diff = 0, mission = 0;
      if (there) {
         if (FILE* f = fopen((path + ".kex").c_str(), "r")) {
            char line[128];
            while (fgets(line, sizeof(line), f)) {
               sscanf(line, "sim_time=%d", &simTime);
               sscanf(line, "difficulty=%d", &diff);
               sscanf(line, "mission=%d", &mission);
            }
            fclose(f);
         }
      }
      slots.push_back(slot);
      exists.push_back(there ? 1 : 0);
      missions.push_back(there ? (mission > 0 ? mission_title(mission) : std::string(desc)) : std::string());
      times.push_back(simTime);
      stamps.push_back(there ? int(st.st_mtime) : 0);
      diffs.push_back(diff);
      if (there && long(st.st_mtime) > newest) {
         newest = long(st.st_mtime);
         recent = int(slots.size()) - 1;
      }
   }
   std::vector<const char*> names;
   for (const std::string& m : missions)
      names.push_back(m.c_str());
   kexui::ThiefSetSaves(int(slots.size()), slots.data(), exists.data(), names.data(), times.data(), stamps.data(),
                        diffs.data(), recent);
   return 0;
}

int thief_save_game(lua_State* l)
{
   const int slot = int(luaL_checkinteger(l, 1));
   const std::string path = slot_save_path(slot);
   const int mission = current_mission();
   // (the description the classic panels show: the mission and the time)
   char shortKey[32];
   sprintf(shortKey, "short_%d", mission);
   std::string desc = (const char*)FetchUIString("titles", shortKey, "strings");
   if (desc.empty() || desc == shortKey)
      desc = mission_title(mission);
   const int secs = int(GetSimTime() / 1000);
   char clock[32];
   sprintf(clock, " %d:%02d:%02d", secs / 3600, (secs / 60) % 60, secs % 60);
   desc += clock;
   HRESULT result = E_FAIL;
   if (ITagFile* file = TagFileOpen(path.c_str(), kTagOpenWrite)) {
      result = DarkSaveGame(desc.c_str(), file);
      SafeRelease(file);
   }
   if (SUCCEEDED(result)) {
      if (FILE* f = fopen((path + ".kex").c_str(), "w")) {
         fprintf(f, "mission=%d\nsim_time=%d\ndifficulty=%d\n", mission, int(GetSimTime()), current_difficulty());
         fclose(f);
      }
   }
   mprintf("Remastered menus: saved slot %d (%s): %s\n", slot, desc.c_str(), SUCCEEDED(result) ? "done" : "FAILED");
   lua_pushboolean(l, SUCCEEDED(result));
   return 1;
}

int thief_load_game(lua_State* l)
{
   const int slot = int(luaL_checkinteger(l, 1));
   const std::string path = slot_load_path(slot);
   mprintf("Remastered menus: loading slot %d (%s)\n", slot, path.c_str());
   const long result = DarkQuickLoadGameFile(path.c_str());
   if (FAILED(result))
      mprintf("Remastered menus: slot %d did not load\n", slot);
   return 0;
}

int thief_delete_game(lua_State* l)
{
   const int slot = int(luaL_checkinteger(l, 1));
   const std::string path = slot_save_path(slot);
   unlink(path.c_str());
   unlink((path + ".kex").c_str());
   return 0;
}

int thief_map_get_player_page(lua_State* l) { lua_pushnil(l); return 1; }
int thief_map_get_page(lua_State* l) { lua_pushinteger(l, 0); return 1; }
int thief_map_get_page_range(lua_State* l) { lua_pushinteger(l, 0); lua_pushinteger(l, 0); return 2; }
int thief_map_set_page(lua_State* l) { lua_pushboolean(l, 0); return 1; }
int thief_map_refresh(lua_State*) { return 0; }

void register_functions()
{
   kexui::Register("kex", "execute", kex_execute);
   kexui::Register("thief", "meta_snd_play", thief_meta_snd_play);
   kexui::Register("thief", "sfx_play", thief_sfx_play);
   kexui::Register("thief", "start_game", thief_start_game);
   kexui::Register("thief", "intro", thief_intro);
   kexui::Register("thief", "continue", thief_continue);
   kexui::Register("thief", "restart", thief_restart);
   kexui::Register("thief", "restart_diff", thief_restart_diff);
   kexui::Register("thief", "end_game", thief_end_game);
   kexui::Register("thief", "refresh_objectives", thief_refresh_objectives);
   kexui::Register("thief", "refresh_save_slots", thief_refresh_save_slots);
   kexui::Register("thief", "save_game", thief_save_game);
   kexui::Register("thief", "load_game", thief_load_game);
   kexui::Register("thief", "delete_game", thief_delete_game);
   kexui::Register("thief", "map_get_player_page", thief_map_get_player_page);
   kexui::Register("thief", "map_get_page", thief_map_get_page);
   kexui::Register("thief", "map_get_page_range", thief_map_get_page_range);
   kexui::Register("thief", "map_set_page", thief_map_set_page);
   kexui::Register("thief", "map_refresh", thief_map_refresh);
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
      if (msg != kMsgNormalFrame && msg != kMsgPauseFrame && getenv("KEXUI_TRACE"))
         mprintf("Remastered menus: panel message 0x%x (pages %d, top %s)\n", unsigned(msg), kexui::MenuDepth(),
                 kexui::TopPath());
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

void exit_panel()
{
   if (g_panel) {
      cAutoIPtr<IPanelMode> mode = g_panel->GetPanelMode();
      mode->Exit();
   }
}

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
   if (getenv("KEXUI_TRACE"))
      mprintf("Remastered menus: show %s (%s)\n", page, push ? "pushed" : "switched to");
   cAutoIPtr<IPanelMode> panel = g_panel->GetPanelMode();
   panel->Switch(push ? kLoopModePush : kLoopModeSwitch);
   return TRUE;
}

#endif // DARK_KEXUI
