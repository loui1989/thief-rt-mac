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
BOOL DarkKexUIPanelEnter(const char*) { return FALSE; }
void DarkKexUIPanelFrame(const char*) {}
void DarkKexUIPanelSuspend(void) {}
void DarkKexUIPanelExit(void) {}
void DarkKexUILoading(BOOL, BOOL, void (*)(void), void (*)(void)) {}
void DarkKexUILoadProgress(double) {}
void DarkKexUIRefreshGoals(void) {}
void DarkKexUIOptionsReady(void) {}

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

#pragma pack(push, 8)
#include <SDL2/SDL_events.h>
#pragma pack(pop)
#include <appsfx.h>
#include <contexts.h>
#include <gamescrn.h>
#include <init.h>
#include <port.h>
#include <render_backend.h>
#include <scrnmode.h>
#include <skyrend.h>
#include <weather.h>
#include <drkamap.h>
#include <movie_backend.h>
#include <panltool.h>
#include <platform_services.h>
#include <drkcampaigns.h>
#include <drksound.h>
#include <gamma.h>
#include <gen_bind.h>
#include <inpbnd_i.h>
#include <resapp.h>
#include <gamepad.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// (unixsrc/render/runtime.h)
int DarkRenderOptionRows(void);
const char* DarkRenderOptionLabel(int row);
const char* DarkRenderOptionValue(int row);
void DarkRenderOptionChange(int row, int dir);
const char* DarkRenderOptionsTitle(void);
void DarkRenderSetUIFrame(const void* rgba, int width, int height);
void DarkRenderSetTestPageQuery(const char* (*topPage)(void));
void DarkRenderSetTestFinder(bool (*find)(const char* what, float* fx, float* fy));
void DarkRenderSetFocusHook(void (*hook)(bool focused));
bool DarkRenderSetFullscreen(bool enabled);
void DarkRenderSetUIEventHook(bool (*hook)(const void* sdlEvent));
void DarkRenderGetDrawableSize(int* width, int* height);
void DarkRenderGetWindowSize(int* width, int* height);

// the Remastered's Game, Audio and Controls options that reach into the game
extern "C" float g_PlayerBobFactor;                                          // phmotion.cpp
void DarkSubtitlesSetOptions(bool dialogue, bool monologue, bool barks, bool nonverbal,
                             bool cutscenes);                                // drksubtl.cpp
void DarkHudSetReticle(bool on);                                             // drksubtl.cpp
const char* GenBindGamepadDefault(const char* command, int index);           // gen_bind.cpp
void GenBindSetGamepadLook(float turnScale, float lookScale, int invertTurn, int invertLook);
extern "C" BOOL g_GamepadMenuLeftStickNav;                                   // joypoll.cpp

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
   // (complete: the pages after a mission, "Continue" and "Save Game" for one
   // done, "Restart" and "Load Game" for one failed)
   kexui::ThiefSetGoals(title.c_str(), diff, pQuestData->Get(MISSION_COMPLETE_VAR), int(states.size()), d.data(),
                        f.data(), states.data());
   return 0;
}

// The stats of the mission just over (post_stats.rml): the page names the
// quest variables it wants, in the order it shows them.
std::vector<int> g_stats;

int thief_clear_stats(lua_State*)
{
   g_stats.clear();
   return 0;
}

int thief_push_stat(lua_State* l)
{
   const char* name = luaL_checkstring(l, 1);
   AutoAppIPtr(QuestData);
   g_stats.push_back(pQuestData->Exists(name) ? pQuestData->Get(name) : 0);
   return 0;
}

int thief_refresh_stats(lua_State*)
{
   kexui::ThiefSetStats(int(g_stats.size()), g_stats.data());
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

// A saved game's campaign so far (its quest data: the campaign's, QUEST_CMP,
// the missions before -- DarkStatFinishMission -- and the mission's,
// QUEST_DB, the one it is in)
namespace
{
struct sSaveQVar
{
   char name[64];
   int value;
};

void read_quest_block(ITagFile* file, const char* tagName, std::vector<sSaveQVar>& out)
{
   TagFileTag tag;
   memset(&tag, 0, sizeof(tag));
   strncpy(tag.label, tagName, sizeof(tag.label) - 1);
   TagVersion v = {0, 1};
   if (FAILED(file->OpenBlock(&tag, &v)))
      return;
   for (;;) {
      int len = 0, value = 0;
      if (file->Read((char*)&len, sizeof(len)) != sizeof(len) || len <= 0 || len > 1024)
         break;
      std::string name(size_t(len), '\0');
      if (file->Read(&name[0], len) != len || file->Read((char*)&value, sizeof(value)) != sizeof(value))
         break;
      sSaveQVar q;
      memset(&q, 0, sizeof(q));
      strncpy(q.name, name.c_str(), sizeof(q.name) - 1);
      q.value = value;
      out.push_back(q);
   }
   file->CloseBlock();
}

int qvar(const std::vector<sSaveQVar>& vars, const char* name)
{
   for (const sSaveQVar& q : vars)
      if (!strcasecmp(q.name, name))
         return q.value;
   return 0;
}

kexui::ThiefSaveStats save_stats(ITagFile* file, int simTime)
{
   std::vector<sSaveQVar> camp, miss;
   read_quest_block(file, "QUEST_CMP", camp);
   read_quest_block(file, "QUEST_DB", miss);
   kexui::ThiefSaveStats t;
   memset(&t, 0, sizeof(t));
   // (the mission it is in: its own so far, its time the save's)
   t.time = qvar(camp, "DrSCmTime") + simTime;
   t.loot = qvar(camp, "DrSCmLoot") + qvar(miss, "TOTAL_LOOT");
   t.spent = qvar(camp, "DrSCmSpent");
   t.kills = qvar(camp, "DrSCmKills") + qvar(miss, "DrSKills");
   t.knockouts = qvar(camp, "DrSCmKnock") + qvar(miss, "DrSKnockout");
   t.dealt = qvar(camp, "DrSCmDmgDeal") + qvar(miss, "DrSDmgDealt");
   t.taken = qvar(camp, "DrSCmDmgTake") + qvar(miss, "DrSDmgTaken");
   t.lockpick = qvar(camp, "DrSCmLockPk") + qvar(miss, "DrSLockPick");
   t.pickpocket = qvar(camp, "DrSCmPocket") + qvar(miss, "DrSPocketOK");
   t.aerials = qvar(camp, "DrSCmAerial") + qvar(miss, "DrSAerials");
   return t;
}
} // namespace

int thief_refresh_save_slots(lua_State*)
{
   std::vector<kexui::ThiefSaveStats> stats;
   std::vector<int> slots, exists, times, stamps, diffs;
   std::vector<std::string> missions;
   int recent = -1;
   long newest = 0;
   for (int slot = 0; slot <= 15; ++slot) {
      const std::string path = slot_load_path(slot);
      struct stat st;
      bool there = stat(path.c_str(), &st) == 0;
      char desc[256] = "";
      ITagFile* file = nullptr;
      if (there) {
         file = TagFileOpen(path.c_str(), kTagOpenRead);
         there = file && DarkLoadGameDescription(file, desc, sizeof(desc));
      }
      sDarkCampaign owner;
      const eDarkSaveOwner whose = there ? DarkSaveOwner(file, owner) : kSaveOwnerCurrent;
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
      {
         kexui::ThiefSaveStats t;
         memset(&t, 0, sizeof(t));
         if (there && file)
            t = save_stats(file, simTime);
         stats.push_back(t);
      }
      SafeRelease(file);
      slots.push_back(slot);
      exists.push_back(there ? 1 : 0);
      std::string title = there ? (mission > 0 ? mission_title(mission) : std::string(desc)) : std::string();
      if (whose != kSaveOwnerCurrent) {
         // (another campaign's: its missions' titles aren't at hand; the
         // save's own line has it, with the time after)
         title = desc;
         const size_t space = title.find_last_of(' ');
         if (space != std::string::npos && title.find(':', space) != std::string::npos)
            title.erase(space);
         if (whose == kSaveOwnerMissing)
            title += " (" + owner.fmName + ": not installed)";
      }
      missions.push_back(title);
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
                        diffs.data(), recent, stats.data());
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

// The map (pre_map.rml, sim_map.rml): the mission's pages, as the classic
// map has them (drkamap.cpp), one shown at a time.
int g_mapPage = -1;

bool map_range(int& lo, int& hi)
{
   lo = hi = 0;
   return DarkAutomapPageRange(&lo, &hi) != FALSE;
}

int thief_map_get_player_page(lua_State* l)
{
   int lo, hi;
   const int page = DarkAutomapPlayerPage();
   if (page >= 0 && map_range(lo, hi) && page >= lo && page <= hi)
      lua_pushinteger(l, page);
   else
      lua_pushnil(l);
   return 1;
}

int thief_map_get_page(lua_State* l)
{
   int lo, hi;
   if (!map_range(lo, hi))
      lo = hi = 0;
   if (g_mapPage < lo || g_mapPage > hi)
      g_mapPage = lo;
   lua_pushinteger(l, g_mapPage);
   return 1;
}

int thief_map_get_page_range(lua_State* l)
{
   int lo, hi;
   if (!map_range(lo, hi))
      lo = hi = 0;
   lua_pushinteger(l, lo);
   lua_pushinteger(l, hi);
   return 2;
}

int thief_map_set_page(lua_State* l)
{
   int lo, hi;
   const int page = (int)luaL_optinteger(l, 1, 0);
   // (their "page 1" for the first: the classic mission's first page may be 0 or 1)
   const bool ok = map_range(lo, hi) && page >= lo && page <= hi;
   if (ok)
      g_mapPage = page;
   else if (map_range(lo, hi) && (g_mapPage < lo || g_mapPage > hi))
      g_mapPage = lo;
   lua_pushboolean(l, ok);
   return 1;
}

int thief_map_refresh(lua_State*)
{
   int lo, hi;
   if (!map_range(lo, hi)) {
      kexui::ThiefSetMapPages(0, 1);
      kexui::ThiefSetMapPicture(nullptr, 0, 0);
      return 0;
   }
   if (g_mapPage < lo || g_mapPage > hi)
      g_mapPage = lo;
   int w = 0, h = 0;
   unsigned int* px = nullptr;
   if (DarkAutomapPicture(g_mapPage, &w, &h, &px))
      kexui::ThiefSetMapPicture(px, w, h);
   else
      kexui::ThiefSetMapPicture(nullptr, 0, 0);
   kexui::ThiefSetMapPages(g_mapPage - lo, hi - lo + 1);
   kexui::ThiefSetMapNotesPage(g_mapPage);
   return 0;
}


//------------------------------------------------------------
// Their options, the game's settings: what each does here (the ones the
// classic options had: the input binder's variables, the gamma, the
// volumes), and the rest kept for the pages. All kept in kexui_options.cfg
// (the game's folder), and put in force when the game starts.
//

std::map<std::string, std::string> g_optionValues;
bool g_muteOnFocusLost = true, g_windowFocused = true;
bool g_binderReady = false;   // (the input binder's variables: once the game is up, options_ready)

extern "C" float game_zoom_factor;   // (rendloop.c: 1 = 90 degrees across)
EXTERN void DarkInvSetItemTimeout(int ms);
EXTERN int DarkInvGetItemTimeout(void);

void apply_master_volume();
void apply_subtitle_options();
void apply_pad_options();

// the renderer for the next start (renderer.txt beside rt/, as run.sh reads it)
std::string renderer_file()
{
   const char* rt = getenv("THIEF_RT_DIR");
   return std::string(rt && *rt ? rt : "rt") + "/../renderer.txt";
}
float g_masterVolume = 1.0f, g_effectsVolume = 1.0f;

const char* const kBinderOptions[] = {"climb_touch", "auto_search", "bow_zoom", "goal_notify", "auto_equip",
                                      "mouse_invert", "mouse_sensitivity"};

bool is_binder_option(const char* name)
{
   for (const char* b : kBinderOptions)
      if (!strcmp(b, name))
         return true;
   return false;
}

// a fraction (0..1) as hundredths of a decibel, the sound system's, and back
int to_millibels(float f)
{
   return f <= 0.001f ? -10000 : std::max(-10000, int(2000.0f * std::log10(f)));
}

float from_millibels(int mb)
{
   return mb <= -10000 ? 0.0f : std::min(1.0f, std::pow(10.0f, float(mb) / 2000.0f));
}

std::string num(double v, int decimals = 2)
{
   char buf[32];
   snprintf(buf, sizeof(buf), "%.*f", decimals, v);
   return buf;
}


// "Remastered Graphics" / "Remastered Sound": their mods (thiefee, t1rsfx) in
// cam_mod.ini's mod_path or not -- from the next start of the game
std::string cam_mod_path()
{
   const char* base = DarkContentBasePath();
   return std::string(base ? base : ".") + "/cam_mod.ini";
}

bool mod_enabled(const char* mod)
{
   FILE* f = fopen(cam_mod_path().c_str(), "rb");
   if (!f)
      return true;
   char line[1024];
   bool on = false, seen = false;
   const std::string want = std::string("mods/") + mod;
   while (fgets(line, sizeof(line), f))
      if (!strncmp(line, "mod_path ", 9)) {
         seen = true;
         std::string l = line;
         size_t at = l.find(want);
         on = at != std::string::npos &&
              (at + want.size() >= l.size() || strchr("+\r\n \t", l[at + want.size()]));
      }
   fclose(f);
   return seen ? on : false;
}

void set_mod(const char* mod, bool on)
{
   const std::string path = cam_mod_path();
   FILE* f = fopen(path.c_str(), "rb");
   if (!f)
      return;
   std::string text;
   char buf[4096];
   size_t n;
   while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
      text.append(buf, n);
   fclose(f);
   static const char* const kOrder[] = {"t1rsfx", "thiefee", "t1fixed"};
   std::string out;
   size_t pos = 0;
   while (pos < text.size()) {
      size_t end = text.find('\n', pos);
      std::string line = text.substr(pos, end == std::string::npos ? std::string::npos : end - pos + 1);
      pos = end == std::string::npos ? text.size() : end + 1;
      const bool modLine = !line.compare(0, 9, "mod_path ");
      const bool fmLine = !line.compare(0, 12, "fm_mod_path ");
      if ((modLine || fmLine) && strcmp(mod, "t1fixed")) {
         const size_t key = line.find(' ');
         std::string list = line.substr(key + 1);
         std::string eol;
         while (!list.empty() && (list.back() == '\n' || list.back() == '\r')) {
            eol.insert(0, 1, list.back());
            list.pop_back();
         }
         // the entries, this one in or out, ours in their order and the rest after
         std::vector<std::string> items, others;
         size_t a = 0;
         while (a <= list.size()) {
            size_t b = list.find('+', a);
            std::string it = list.substr(a, b == std::string::npos ? std::string::npos : b - a);
            if (!it.empty())
               items.push_back(it);
            if (b == std::string::npos)
               break;
            a = b + 1;
         }
         std::vector<std::string> result;
         for (const char* o : kOrder) {
            const std::string m = std::string("mods/") + o;
            const bool has = std::find(items.begin(), items.end(), m) != items.end();
            if (!strcmp(o, mod) ? on : has)
               result.push_back(m);
         }
         for (const auto& it : items) {
            bool ours = false;
            for (const char* o : kOrder)
               ours = ours || it == std::string("mods/") + o;
            if (!ours)
               result.push_back(it);
         }
         std::string joined;
         for (const auto& r : result)
            joined += (joined.empty() ? "" : "+") + r;
         line = line.substr(0, key + 1) + joined + eol;
      }
      out += line;
   }
   if (out != text)
      if (FILE* w = fopen(path.c_str(), "wb")) {
         fwrite(out.data(), 1, out.size(), w);
         fclose(w);
      }
}

const char* option_get(const char* name)
{
   static std::string text;
   if (is_binder_option(name) && g_pInputBinder && g_binderReady) {
      char cmd[96];
      snprintf(cmd, sizeof(cmd), "echo $%s", name);
      const char* v = g_pInputBinder->ProcessCmd(cmd);
      text = v ? v : "0";
      // (the binder's numbers come as "1.000000": the pages compare them as numbers)
      char* end = nullptr;
      const double d = strtod(text.c_str(), &end);
      if (end && end != text.c_str())
         text = !strcmp(name, "mouse_sensitivity") ? num(d, 2) : num(d, 0);
      return text.c_str();
   }
   if (!strcmp(name, "gamma"))
      return (text = num(g_gamma)).c_str();
   if (!strcmp(name, "thiefee") || !strcmp(name, "t1rsfx"))
      return mod_enabled(name) ? "1" : "0";
   if (!strcmp(name, "snd_mastervolume"))
      return (text = num(g_masterVolume)).c_str();
   if (!strcmp(name, "snd_volume"))
      return (text = num(g_effectsVolume)).c_str();
   if (!strcmp(name, "snd_ambientvolume"))
      return (text = num(from_millibels(DarkSoundGetAmbientVolume()))).c_str();
   if (!strcmp(name, "snd_movievolume")) {
      float f = 1.0f;
      config_get_float("movie_volume_factor", &f);
      return (text = num(f)).c_str();
   }
   if (!strcmp(name, "inv_item_timeout"))
      return (text = std::to_string(DarkInvGetItemTimeout())).c_str();
   if (!strcmp(name, "fogging"))
      return portal_fog_on ? "1" : "0";
   if (!strcmp(name, "render_weather"))
      return WeatherIsAllowed() ? "1" : "0";
   if (!strcmp(name, "enhanced_sky"))
      return SkyRendererTryEnhanced() ? "1" : "0";
   if (!strcmp(name, "fov")) {
      // game_zoom_factor 1 is 90 degrees across: zoom = 1 / tan(fov / 2)
      const double z = game_zoom_factor > 0.01f ? game_zoom_factor : 1.0;
      const double fov = 2.0 * std::atan(1.0 / z) * 180.0 / 3.14159265358979;
      return (text = std::to_string(int(std::lround(fov / 5.0) * 5))).c_str();
   }
   if (!strcmp(name, "window_mode")) {
      const sScrnMode* mode = GetGameScreenMode();
      return mode && (mode->flags & kScrnModeWindowed) ? "0" : "1";
   }
   if (!strcmp(name, "renderer")) {
      std::string r;
      if (FILE* f = fopen(renderer_file().c_str(), "r")) {
         char buf[16] = "";
         if (fgets(buf, sizeof(buf), f))
            r = buf;
         fclose(f);
      }
      if (r.empty()) {
         const char* v = getenv("THIEF_RT");
         return v && *v != '0' ? "rt" : "gl";
      }
      return r.compare(0, 2, "gl") == 0 ? "gl" : "rt";
   }
   if (!strcmp(name, "g_muteOnFocusLost"))
      return g_muteOnFocusLost ? "1" : "0";
   auto it = g_optionValues.find(name);
   if (it != g_optionValues.end())
      return it->second.c_str();
   // (the rest: as the Remastered starts)
   static const struct { const char* name; const char* value; } kDefaults[] = {
      {"g_language", "english"}, {"snd_voice_language", "english"}, {"thiefee", "1"}, {"t1rsfx", "1"},
      {"fov", "90"}, {"bob_factor", "1.0"}, {"reticule_enabled", "0"}, {"mouse_sensitivity_y_scale", "1.0"},
      {"joystick_sensitivity_x", "2.0"}, {"joystick_sensitivity_y", "1.5"}, {"joystick_deadzone_left", "0.15"},
      {"joystick_deadzone_right", "0.15"}, {"g_vibration", "1"}, {"g_vibrationVolume", "1.0"},
      {"antialiasing", "7"}, {"postprocess", "1"}, {"ambient_occlusion", "2"}, {"snd_driver", "openal"},
      {"snd_speaker_mode", "2"}, {"rml_reverb", "1"}, {"enable_subtitles", "0"}, {"enable_sub_bark", "0"},
      {"enable_sub_info", "0"}, {"enable_nonverbal", "0"}, {"cc_enable", "0"}, {"g_muteOnFocusLost", "1"},
   };
   for (const auto& d : kDefaults)
      if (!strcmp(d.name, name))
         return d.value;
   return "0";
}

void option_set(const char* name, const char* value)
{
   // (the mods' switches live in cam_mod.ini, not here)
   if (strcmp(name, "thiefee") && strcmp(name, "t1rsfx") && strcmp(name, "window_mode") && strcmp(name, "renderer"))
      g_optionValues[name] = value;
   const float f = float(atof(value));
   if (is_binder_option(name) && g_pInputBinder && g_binderReady) {
      char cmd[128];
      snprintf(cmd, sizeof(cmd), "%s %s", name, value);
      g_pInputBinder->ProcessCmd(cmd);
   } else if (!strcmp(name, "thiefee") || !strcmp(name, "t1rsfx")) {
      if (mod_enabled(name) != (atoi(value) != 0))
         set_mod(name, atoi(value) != 0);
   } else if (!strcmp(name, "gamma")) {
      g_gamma = std::clamp(f, float(MIN_GAMMA), float(MAX_GAMMA));
      gamma_update();
   } else if (!strcmp(name, "snd_mastervolume") || !strcmp(name, "snd_volume")) {
      (!strcmp(name, "snd_mastervolume") ? g_masterVolume : g_effectsVolume) = std::clamp(f, 0.0f, 1.0f);
      apply_master_volume();
   } else if (!strcmp(name, "snd_ambientvolume"))
      DarkSoundSetAmbientVolume(to_millibels(std::clamp(f, 0.0f, 1.0f)));
   else if (!strcmp(name, "snd_movievolume"))
      config_set_string("movie_volume_factor", num(std::clamp(f, 0.0f, 1.0f)).c_str());
   else if (!strcmp(name, "inv_item_timeout")) {
      DarkInvSetItemTimeout(atoi(value));
      config_set_string(name, std::to_string(atoi(value)).c_str());
   } else if (!strcmp(name, "fogging")) {
      portal_fog_on = atoi(value) != 0;
      config_set_string(name, portal_fog_on ? "1" : "0");
   } else if (!strcmp(name, "render_weather"))
      WeatherSetAllowed(atoi(value) != 0);
   else if (!strcmp(name, "enhanced_sky"))
      SkyRendererSetEnhanced(atoi(value) != 0);
   else if (!strcmp(name, "fov")) {
      const double fov = std::clamp(atof(value), 40.0, 140.0);
      game_zoom_factor = float(1.0 / std::tan(fov * 3.14159265358979 / 360.0));
   } else if (!strcmp(name, "window_mode")) {
      // full screen or a window: now, and the game's own setting kept
      const bool full = atoi(value) != 0;
      if (const sScrnMode* cur = GetGameScreenMode()) {
         sScrnMode mode = *cur;
         mode.flags &= ~(kScrnModeWindowed | kScrnModeFullScreen);
         mode.flags |= (full ? kScrnModeFullScreen : kScrnModeWindowed) | kScrnMode2dDriver;
         config_set_int("game_screen_fit", full ? 0 : 1);
         RenderBackendSetFitToViewport(full ? 0 : 1);
         SetGameScreenMode(&mode);
         ScrnModeSetConfig(GetGameScreenMode(), "game_");
         CoreEngineSaveVideoSettings();
      }
      DarkRenderSetFullscreen(full);
   } else if (!strcmp(name, "renderer")) {
      if (FILE* f = fopen(renderer_file().c_str(), "w")) {
         fputs(!strcmp(value, "gl") ? "gl\n" : "rt\n", f);
         fclose(f);
      }
   } else if (!strcmp(name, "g_muteOnFocusLost")) {
      g_muteOnFocusLost = atoi(value) != 0;
      apply_master_volume();
   } else if (!strcmp(name, "bob_factor"))
      g_PlayerBobFactor = std::clamp(f, 0.0f, 1.0f);
   else if (!strcmp(name, "reticule_enabled"))
      DarkHudSetReticle(atoi(value) != 0);
   else if (!strcmp(name, "snd_voice_language")) {
      // (the Remastered's French and German speech: snd/<voice>/French, German)
      const char* v = !_stricmp(value, "french") ? "french" : !_stricmp(value, "german") ? "german" : "english";
      ResSysSetVoiceLanguage(v);
   } else if (!strcmp(name, "enable_subtitles") || !strcmp(name, "enable_nonverbal") ||
              !strcmp(name, "enable_sub_bark") || !strcmp(name, "enable_sub_info") || !strcmp(name, "cc_enable"))
      apply_subtitle_options();
   else if (!strncmp(name, "joystick_", 9) || !strncmp(name, "g_vibration", 11))
      apply_pad_options();
}

// the subtitles' kinds, as the Audio page has them
void apply_subtitle_options()
{
   auto on = [](const char* n) { return atoi(option_get(n)) != 0; };
   DarkSubtitlesSetOptions(on("enable_subtitles"), on("enable_sub_info"), on("enable_sub_bark"),
                           on("enable_nonverbal"), on("cc_enable"));
}

// the controller's options, as the Controls page has them (the Remastered's
// look speeds 0.5..4, 2 across and 1.5 up and down as they come: the
// engine's own speed at 2)
void apply_pad_options()
{
   auto get = [](const char* n) { return float(atof(option_get(n))); };
   GenBindSetGamepadLook(get("joystick_sensitivity_x") / 2.0f, get("joystick_sensitivity_y") / 2.0f,
                         get("joystick_invert_turn") != 0.0f, get("joystick_invert_look") != 0.0f);
   GamepadSetMenuOptions(get("joystick_deadzone_left"), get("joystick_deadzone_right"),
                         get("joystick_swapsticks") != 0.0f, get("g_vibration") != 0.0f, get("g_vibrationVolume"));
}

// the master volume as set, or none while the window is out of focus (if so asked)
void apply_master_volume()
{
   const bool silent = g_muteOnFocusLost && !g_windowFocused;
   SFX_SetMasterVolume(silent ? -10000 : to_millibels(g_masterVolume * g_effectsVolume));
   kexui::SetAudioVolumes(silent ? 0.0f : 0.8f * g_masterVolume, silent ? 0.0f : g_masterVolume * g_effectsVolume);
}

const char* options_file()
{
   static std::string path;
   const char* base = DarkContentBasePath();
   path = std::string(base ? base : ".") + "/kexui_options.cfg";
   return path.c_str();
}

void options_load()
{
   FILE* f = fopen(options_file(), "r");
   if (!f)
      return;
   char line[256];
   while (fgets(line, sizeof(line), f)) {
      char name[96], value[128];
      if (sscanf(line, "%95s %127s", name, value) == 2)
         option_set(name, value);
   }
   fclose(f);
}

// (once the input binder is up: the first time the menus show)
void options_ready()
{
   static bool done = false;
   if (done || !g_pInputBinder)
      return;
   done = true;
   g_binderReady = true;
   options_load();
   apply_subtitle_options();   // (the films' overlay set up, whatever was kept)
   kexui::ThiefOptionsRefresh();
}

// the loading screen's "Continue" and difficulty (drkdebrf.cpp's, DarkKexUILoading)
void (*g_loaderGoOn)(void) = nullptr;
void (*g_loaderCycle)(void) = nullptr;

int thief_loader_continue(lua_State*)
{
   if (g_loaderGoOn)
      g_loaderGoOn();
   return 0;
}

int thief_loader_cycle_diff(lua_State*)
{
   if (g_loaderCycle)
      g_loaderCycle();
   thief_refresh_objectives(nullptr);
   return 0;
}

int thief_loader_reset(lua_State*)
{
   thief_refresh_objectives(nullptr);
   return 0;
}

//------------------------------------------------------------
// The Controls pages' keys (kexui_binds.cpp): the input binder's, in the
// game's context, as the classic options had them; kept in user.bnd.
//

bool g_trapping = false;
ulong g_trapOldContext = 0;
std::string g_trapCommand;

bool lr_modifier(const char* c)
{
   return !strcmp(c, "lalt") || !strcmp(c, "ralt") || !strcmp(c, "lctrl") || !strcmp(c, "rctrl") ||
          !strcmp(c, "lshift") || !strcmp(c, "rshift");
}

// a control as people call it: "mouse1" Left Mouse, "keypad_up" Keypad Up, "w" W
bool pad_control(const std::string& c)
{
   return !c.compare(0, 4, "pad_");
}

std::string pretty_control(const std::string& c)
{
   static const struct { const char* name; const char* shown; } kNames[] = {
      // (the pad's, by where they are: A the bottom face button, Y the top --
      // Cross and Triangle on a PlayStation pad, B and X on a Switch's)
      {"pad_a", "A"}, {"pad_b", "B"}, {"pad_x", "X"}, {"pad_y", "Y"}, {"pad_lb", "LB"}, {"pad_rb", "RB"},
      {"pad_lt", "LT"}, {"pad_rt", "RT"}, {"pad_view", "View"}, {"pad_menu", "Menu"},
      {"pad_leftstick", "Left Stick"}, {"pad_rightstick", "Right Stick"}, {"pad_dpad_up", "D-pad Up"},
      {"pad_dpad_down", "D-pad Down"}, {"pad_dpad_left", "D-pad Left"}, {"pad_dpad_right", "D-pad Right"},
      {"pad_weapon_toggle", "Y (tap)"}, {"pad_drop_item", "Y (hold)"}, {"pad_speed_toggle", "Left Stick (tap)"},
      {"pad_quick_save", "Left Stick+Y"}, {"pad_quick_load", "Left Stick+B"}, {"pad_left_x", "Left Stick"},
      {"pad_left_y", "Left Stick"}, {"pad_right_x", "Right Stick"}, {"pad_right_y", "Right Stick"},
      {"mouse1", "Left Mouse"}, {"mouse2", "Right Mouse"}, {"mouse3", "Middle Mouse"}, {"mouse4", "Mouse 4"},
      {"mouse_wheel", "Mouse Wheel"},
      {"mouse_wheel_up", "Wheel Up"}, {"mouse_wheel_down", "Wheel Down"}, {"mousedouble1", "Double Left Mouse"}, {"mousedouble2", "Double Right Mouse"},
      {"shift", "Shift"}, {"ctrl", "Ctrl"}, {"alt", "Alt"}, {"esc", "Esc"}, {"enter", "Enter"},
      {"space", "Space"}, {"backspace", "Backspace"}, {"tab", "Tab"}, {"ins", "Insert"}, {"del", "Delete"},
      {"home", "Home"}, {"end", "End"}, {"pgup", "Page Up"}, {"pgdn", "Page Down"}, {"up", "Up"}, {"down", "Down"},
      {"left", "Left"}, {"right", "Right"}, {"caps_lock", "Caps Lock"},
   };
   for (const auto& n : kNames)
      if (c == n.name)
         return n.shown;
   std::string out = c;
   if (!out.compare(0, 7, "keypad_"))
      out = "Keypad " + out.substr(7);
   bool start = true;
   for (char& ch : out) {
      if (ch == '_')
         ch = ' ';
      if (start)
         ch = char(toupper((unsigned char)ch));
      start = ch == ' ';
   }
   return out;
}

std::vector<std::string> controls_for(const char* cmd)
{
   std::vector<std::string> out;
   if (!g_pInputBinder || !g_binderReady || !cmd || !*cmd)
      return out;
   ulong old = 0;
   g_pInputBinder->GetContext(&old);
   g_pInputBinder->SetContext(HK_GAME_MODE, FALSE);
   char control[64] = "";
   g_pInputBinder->GetControlFromCmdStart((char*)cmd, control);
   for (int guard = 0; *control && guard < 32; ++guard) {
      out.push_back(control);
      g_pInputBinder->GetControlFromCmdNext(control);
   }
   g_pInputBinder->SetContext(old, FALSE);
   return out;
}

const char* bind_keys(const char* cmd, bool pad)
{
   static std::string text;
   text.clear();
   for (const std::string& control : controls_for(cmd)) {
      if (pad_control(control) != pad || control == "pad_console")
         continue;
      char parts[4][32];
      long n = 0;
      std::string copy = control;
      g_pInputBinder->DecomposeControl(&copy[0], parts, &n);
      bool skip = false;
      std::string shown;
      for (long i = 0; i < n; ++i) {
         skip = skip || lr_modifier(parts[i]);
         shown += (i ? "+" : "") + pretty_control(parts[i]);
      }
      if (!skip && !shown.empty() && text.find(shown + "\n") == std::string::npos)
         text += shown + "\n";
   }
   return text.c_str();
}

void bind_clear(const char* cmd, bool pad)
{
   if (!g_pInputBinder || !g_binderReady)
      return;
   ulong old = 0;
   g_pInputBinder->GetContext(&old);
   g_pInputBinder->SetContext(HK_GAME_MODE, FALSE);
   for (const std::string& control : controls_for(cmd)) {
      if (pad_control(control) != pad)
         continue;
      std::string line = "unbind " + control;
      g_pInputBinder->ProcessCmd(line.c_str());
   }
   g_pInputBinder->SetContext(old, FALSE);
}

// its keys as dark.bnd (the game's own defaults) has them; its pad buttons
// as the engine's pad layout has them
void bind_reset(const char* cmd, bool pad)
{
   if (!g_pInputBinder || !g_binderReady || !cmd)
      return;
   bind_clear(cmd, pad);
   if (pad) {
      ulong old = 0;
      g_pInputBinder->GetContext(&old);
      g_pInputBinder->SetContext(HK_GAME_MODE, FALSE);
      for (int i = 0; const char* control = GenBindGamepadDefault(cmd, i); ++i)
         g_pInputBinder->Bind((char*)control, (char*)cmd);
      g_pInputBinder->SetContext(old, FALSE);
      return;
   }
   const char* base = DarkContentBasePath();
   FILE* f = fopen((std::string(base ? base : ".") + "/dark.bnd").c_str(), "r");
   if (!f)
      return;
   ulong old = 0;
   g_pInputBinder->GetContext(&old);
   g_pInputBinder->SetContext(HK_GAME_MODE, FALSE);
   char line[256];
   while (fgets(line, sizeof(line), f)) {
      char control[64], rest[192];
      if (sscanf(line, " bind %63s %191[^\r\n]", control, rest) != 2)
         continue;
      std::string what = rest;
      while (!what.empty() && isspace((unsigned char)what.back()))
         what.pop_back();
      if (what.size() >= 2 && what.front() == '"' && what.back() == '"')
         what = what.substr(1, what.size() - 2);
      if (what == cmd && !pad_control(control)) {
         const std::string bind = std::string("bind ") + control + " " + rest;
         g_pInputBinder->ProcessCmd(bind.c_str());
      }
   }
   fclose(f);
   g_pInputBinder->SetContext(old, FALSE);
}

bool g_trapPad = false;

BOOL bind_filter(char* control, const char*, void*)
{
   // Escape: never mind (as the classic options had it); and the pad page
   // takes the pad's buttons only, the keyboard's page none of them
   if (!strcmp(control, "esc") || !strcmp(control, "joy_move") || !strcmp(control, "scroll_lock"))
      return FALSE;
   const bool pad = pad_control(control);
   if (pad != g_trapPad || !strcmp(control, "pad_console") || !strcmp(control, "pad_menu"))
      return FALSE;
   // (the sticks: steering, not buttons)
   const size_t n = strlen(control);
   if (pad && n > 2 && control[n - 2] == '_' && (control[n - 1] == 'x' || control[n - 1] == 'y'))
      return FALSE;
   return TRUE;
}

void bind_done(BOOL)
{
   g_trapping = false;
   if (g_pInputBinder)
      g_pInputBinder->SetContext(g_trapOldContext, TRUE);
   kexui::BindCaptureDone();
}

void bind_start(const char* cmd, bool pad)
{
   g_trapPad = pad;
   if (!g_pInputBinder || !g_binderReady || g_trapping || !cmd) {
      kexui::BindCaptureDone();
      return;
   }
   g_trapCommand = cmd;   // (the binder keeps the pointer until it's done)
   g_pInputBinder->GetContext(&g_trapOldContext);
   g_pInputBinder->SetContext(HK_GAME_MODE, TRUE);
   g_trapping = true;
   g_pInputBinder->TrapBind(g_trapCommand.c_str(), bind_filter, bind_done, nullptr);
}

void binds_save()
{
   if (!g_pInputBinder || !g_binderReady)
      return;
   ulong old = 0;
   g_pInputBinder->GetContext(&old);
   g_pInputBinder->SetContext(HK_GAME_MODE, TRUE);
   g_pInputBinder->SaveBndFile("user.bnd", (char*)"; Thief RT: your controls (the Remastered menus), 2");
   // (2: the mouse wheel known each way -- gen_bind.cpp gives a file from
   // before that the Remastered's, once)
   g_pInputBinder->SetContext(old, TRUE);
}

int thief_save_config(lua_State*)
{
   binds_save();
   if (FILE* f = fopen(options_file(), "w")) {
      for (const auto& kv : g_optionValues)
         fprintf(f, "%s %s\n", kv.first.c_str(), kv.second.c_str());
      fclose(f);
   }
   return 0;
}

int thief_reset_config(lua_State*)
{
   // (back to how they were when the page was opened: read again)
   kexui::ThiefOptionsRefresh();
   return 0;
}

//------------------------------------------------------------
// The Campaign page: the original campaign (as the Remastered has it, and
// with the base resources only) and the fan missions installed, as the
// content picker offers them; choosing another starts the game again with it.
//

std::vector<sDarkCampaign> g_campaignList;

std::string json_string(const std::string& text, const char* key, size_t from = 0)
{
   const std::string k = std::string("\"") + key + "\"";
   size_t p = text.find(k, from);
   if (p == std::string::npos)
      return "";
   p = text.find('"', text.find(':', p + k.size()) + 1);
   if (p == std::string::npos)
      return "";
   std::string out;
   for (size_t i = p + 1; i < text.size() && text[i] != '"'; ++i) {
      if (text[i] == '\\' && i + 1 < text.size()) {
         ++i;
         out += text[i] == 'n' ? '\n' : text[i];
      } else
         out += text[i];
   }
   return out;
}

int thief_build_campaign_list(lua_State*)
{
   DarkCampaignList(g_campaignList);
   std::string info;
   if (const char* root = kexui::Root()) {
      if (FILE* f = fopen((std::string(root) + "/campaigninfo.json").c_str(), "rb")) {
         char buf[4096];
         size_t n;
         while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
            info.append(buf, n);
         fclose(f);
      }
   }
   const std::string title = json_string(info, "title");
   const size_t descAt = info.find("\"description\"");
   const std::string desc = descAt == std::string::npos ? "" : json_string(info, "en", descAt);

   const char* mode = DarkContentMode();
   const char* fm = DarkContentFMName();
   const bool vanillaNow = mode && !_stricmp(mode, "vanilla");
   std::vector<std::string> ids, titles, descs, images;
   int selected = -1;
   for (size_t i = 0; i < g_campaignList.size(); ++i) {
      const sDarkCampaign& c = g_campaignList[i];
      ids.push_back("c" + std::to_string(i));
      if (c.fmName.empty() && !c.vanilla && !title.empty()) {
         titles.push_back(title);
         descs.push_back(desc.empty() ? c.description : desc);
         images.push_back("/campaignimage.png");
      } else if (c.fmName.empty() && c.vanilla && !title.empty()) {
         titles.push_back("Classic (no mods)");
         descs.push_back(c.description);
         images.push_back("/campaignimage.png");
      } else {
         titles.push_back(c.name);
         descs.push_back(c.description);
         images.push_back("");
      }
      const bool current = c.fmName.empty() ? !(fm && *fm) && c.vanilla == vanillaNow
                                            : fm && !_stricmp(fm, c.fmName.c_str());
      if (current && selected < 0)
         selected = int(i);
   }
   std::vector<const char*> pi, pt, pd, pm;
   for (size_t i = 0; i < ids.size(); ++i) {
      pi.push_back(ids[i].c_str());
      pt.push_back(titles[i].c_str());
      pd.push_back(descs[i].c_str());
      pm.push_back(images[i].c_str());
   }
   kexui::ThiefSetCampaigns(int(ids.size()), pi.data(), pt.data(), pd.data(), pm.data(), selected);
   return 0;
}

int thief_load_campaign(lua_State*)
{
   const char* id = kexui::ThiefSelectedCampaign();
   if (!id || id[0] != 'c')
      return 0;
   const int i = atoi(id + 1);
   if (i < 0 || i >= int(g_campaignList.size()))
      return 0;
   const sDarkCampaign& c = g_campaignList[i];
   const char* mode = DarkContentMode();
   const char* fm = DarkContentFMName();
   const bool vanillaNow = mode && !_stricmp(mode, "vanilla");
   const bool current = c.fmName.empty() ? !(fm && *fm) && c.vanilla == vanillaNow
                                         : fm && !_stricmp(fm, c.fmName.c_str());
   if (current)
      return 0;
   DarkCampaignLaunch(c);
   return 0;
}

//------------------------------------------------------------
// The Mods page (Extras): the folders in mods/ (but Nightdive's own, which
// their modinfo.json hides: the Game options' switches are theirs), on in
// cam_mod.ini's mod_path in the order shown -- from the next start.
//

struct sModState
{
   std::string name, title, author, version, description;
   bool installed = false, enabled = false;
};
std::vector<sModState> g_mods;
const char* const kModsOff = "; Thief RT menus, mods switched off: ";

std::string read_text(const std::string& path)
{
   std::string text;
   if (FILE* f = fopen(path.c_str(), "rb")) {
      char buf[4096];
      size_t n;
      while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
         text.append(buf, n);
      fclose(f);
   }
   return text;
}

std::vector<std::string> split_plus(std::string list)
{
   while (!list.empty() && strchr("\r\n \t", list.back()))
      list.pop_back();
   std::vector<std::string> out;
   size_t a = 0;
   while (a <= list.size()) {
      const size_t b = list.find('+', a);
      std::string it = list.substr(a, b == std::string::npos ? std::string::npos : b - a);
      while (!it.empty() && isspace((unsigned char)it[0]))
         it.erase(0, 1);
      if (!it.empty())
         out.push_back(it);
      if (b == std::string::npos)
         break;
      a = b + 1;
   }
   return out;
}

std::string ini_line(const std::string& text, const char* prefix)
{
   size_t pos = 0;
   while (pos < text.size()) {
      size_t end = text.find('\n', pos);
      std::string line = text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
      if (!line.compare(0, strlen(prefix), prefix))
         return line.substr(strlen(prefix));
      pos = end == std::string::npos ? text.size() : end + 1;
   }
   return "";
}

void mods_scan()
{
   const char* base = DarkContentBasePath();
   const std::string root = std::string(base ? base : ".") + "/mods";
   const std::string ini = read_text(cam_mod_path());
   const std::vector<std::string> on = split_plus(ini_line(ini, "mod_path ")),
                                  off = split_plus(ini_line(ini, kModsOff));
   std::vector<sModState> found;
   sPlatformFileFind find = {};
   if (PlatformFindFirst((root + "/*").c_str(), &find)) {
      do {
         if (!(find.attributes & kPlatformFileDirectory) || find.name[0] == '.')
            continue;
         const std::string info = read_text(root + "/" + find.name + "/modinfo.json");
         if (info.find("\"hidden\"") != std::string::npos && info.find("true") != std::string::npos)
            continue;
         sModState m;
         m.name = find.name;
         m.title = json_string(info, "title");
         m.author = json_string(info, "author");
         m.version = json_string(info, "version");
         m.description = json_string(info, "description");
         const std::string entry = "mods/" + m.name;
         m.enabled = std::find(on.begin(), on.end(), entry) != on.end();
         m.installed = m.enabled || std::find(off.begin(), off.end(), entry) != off.end();
         found.push_back(m);
      } while (PlatformFindNext(&find));
      PlatformFindClose(&find);
   }
   // in the mod_path's order, then those switched off, then the rest by name
   auto rank = [&](const sModState& m) {
      const std::string entry = "mods/" + m.name;
      auto a = std::find(on.begin(), on.end(), entry);
      if (a != on.end())
         return int(a - on.begin());
      auto b = std::find(off.begin(), off.end(), entry);
      if (b != off.end())
         return 1000 + int(b - off.begin());
      return 100000;
   };
   std::stable_sort(found.begin(), found.end(), [&](const sModState& x, const sModState& y) {
      const int rx = rank(x), ry = rank(y);
      return rx != ry ? rx < ry : x.name < y.name;
   });
   g_mods.swap(found);
}

void mods_send()
{
   std::vector<kexui::ModInfo> infos;
   for (const sModState& m : g_mods)
      infos.push_back(kexui::ModInfo{m.name.c_str(), m.title.c_str(), m.author.c_str(), m.version.c_str(),
                                     m.description.c_str(), "", m.installed, m.enabled});
   kexui::ThiefSetMods(int(infos.size()), infos.data());
}

sModState* mod_named(lua_State* L)
{
   const char* name = luaL_optstring(L, 1, "");
   for (sModState& m : g_mods)
      if (m.name == name)
         return &m;
   return nullptr;
}

int mods_add(lua_State* L)
{
   if (sModState* m = mod_named(L)) {
      // (to the end of those on)
      sModState copy = *m;
      copy.installed = copy.enabled = true;
      g_mods.erase(g_mods.begin() + (m - g_mods.data()));
      size_t at = 0;
      while (at < g_mods.size() && g_mods[at].installed)
         ++at;
      g_mods.insert(g_mods.begin() + at, copy);
   }
   mods_send();
   return 0;
}

int mods_remove(lua_State* L)
{
   if (sModState* m = mod_named(L))
      m->installed = m->enabled = false;
   mods_send();
   return 0;
}

int mods_enable(lua_State* L)
{
   if (sModState* m = mod_named(L))
      m->enabled = true;
   mods_send();
   return 0;
}

int mods_disable(lua_State* L)
{
   if (sModState* m = mod_named(L))
      m->enabled = false;
   mods_send();
   return 0;
}

int mods_move(lua_State* L, int dir)
{
   if (sModState* m = mod_named(L)) {
      const int i = int(m - g_mods.data()), j = i + dir;
      if (j >= 0 && j < int(g_mods.size()) && g_mods[j].installed)
         std::swap(g_mods[i], g_mods[j]);
   }
   mods_send();
   return 0;
}
int mods_sort_up(lua_State* L) { return mods_move(L, -1); }
int mods_sort_down(lua_State* L) { return mods_move(L, 1); }

int mods_apply(lua_State*)
{
   const std::string path = cam_mod_path();
   const std::string text = read_text(path);
   std::vector<std::string> on, off;
   for (const sModState& m : g_mods)
      if (m.installed)
         (m.enabled ? on : off).push_back("mods/" + m.name);
   // the rest of the mod_path (Nightdive's, anything not a folder here) after ours
   for (const std::string& e : split_plus(ini_line(text, "mod_path "))) {
      bool ours = false;
      for (const sModState& m : g_mods)
         ours = ours || e == "mods/" + m.name;
      if (!ours)
         on.push_back(e);
   }
   auto join = [](const std::vector<std::string>& v) {
      std::string j;
      for (const auto& e : v)
         j += (j.empty() ? "" : "+") + e;
      return j;
   };
   const std::string eol = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
   std::string out;
   bool sawOn = false, sawOff = false;
   size_t pos = 0;
   while (pos < text.size()) {
      size_t end = text.find('\n', pos);
      std::string line = text.substr(pos, end == std::string::npos ? std::string::npos : end - pos + 1);
      pos = end == std::string::npos ? text.size() : end + 1;
      if (!line.compare(0, 9, "mod_path ")) {
         line = "mod_path " + join(on) + eol;
         sawOn = true;
      } else if (!line.compare(0, strlen(kModsOff), kModsOff)) {
         sawOff = true;
         if (off.empty())
            continue;
         line = kModsOff + join(off) + eol;
      }
      out += line;
   }
   if (!sawOn && !on.empty())
      out += "mod_path " + join(on) + eol;
   if (!sawOff && !off.empty())
      out += kModsOff + join(off) + eol;
   if (out != text)
      if (FILE* w = fopen(path.c_str(), "wb")) {
         fwrite(out.data(), 1, out.size(), w);
         fclose(w);
      }
   mods_scan();
   mods_send();
   return 0;
}

int mods_refresh(lua_State*)
{
   mods_scan();
   mods_send();
   return 0;
}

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
   kexui::Register("thief", "clear_stats", thief_clear_stats);
   kexui::Register("thief", "push_stat", thief_push_stat);
   kexui::Register("thief", "refresh_stats", thief_refresh_stats);
   kexui::Register("thief", "refresh_save_slots", thief_refresh_save_slots);
   kexui::Register("thief", "save_game", thief_save_game);
   kexui::Register("thief", "load_game", thief_load_game);
   kexui::Register("thief", "delete_game", thief_delete_game);
   kexui::Register("thief", "map_get_player_page", thief_map_get_player_page);
   kexui::Register("thief", "map_get_page", thief_map_get_page);
   kexui::Register("thief", "map_get_page_range", thief_map_get_page_range);
   kexui::Register("thief", "map_set_page", thief_map_set_page);
   kexui::Register("thief", "map_refresh", thief_map_refresh);
   kexui::Register("thief", "save_config", thief_save_config);
   kexui::Register("thief", "loader_continue", thief_loader_continue);
   kexui::Register("thief", "loader_cycle_diff", thief_loader_cycle_diff);
   kexui::Register("thief", "loader_reset", thief_loader_reset);
   kexui::Register("thief", "build_campaign_list", thief_build_campaign_list);
   kexui::Register("shock2", "mods_add", mods_add);
   kexui::Register("shock2", "mods_remove", mods_remove);
   kexui::Register("shock2", "mods_enable", mods_enable);
   kexui::Register("shock2", "mods_disable", mods_disable);
   kexui::Register("shock2", "mods_sort_up", mods_sort_up);
   kexui::Register("shock2", "mods_sort_down", mods_sort_down);
   kexui::Register("shock2", "mods_apply", mods_apply);
   kexui::Register("shock2", "mods_refresh", mods_refresh);
   kexui::Register("thief", "load_campaign", thief_load_campaign);
   kexui::Register("thief", "reset_config", thief_reset_config);
}

//------------------------------------------------------------
// The menu mode: a Dark panel with no buttons of its own, whose picture is
// their pages'
//

bool ui_event_hook(const void* ev)
{
   // (a key being bound: the binder has the next key or button, not the pages)
   if (g_trapping) {
      const SDL_Event* e = static_cast<const SDL_Event*>(ev);
      if (e->type == SDL_KEYDOWN || e->type == SDL_KEYUP || e->type == SDL_MOUSEBUTTONDOWN ||
          e->type == SDL_MOUSEBUTTONUP || e->type == SDL_MOUSEWHEEL || e->type == SDL_TEXTINPUT)
         return false;
   }
   return kexui::HandleSDLEvent(ev);
}

// A game pad in the menus: the D-pad (and the left stick, a step at a time)
// moves between the page's items, A presses (or clicks where the pointer is,
// if a stick moved the pointer since), B goes back, the rest are KEX's own
// buttons for the pages (X, Y, the shoulders and triggers, Start, View).
void pad_frame()
{
   struct sPadMap { int bit; const char* kex; int scancode; };
   static const sPadMap kMap[] = {
      {kGamepadButtonDpadUp, nullptr, SDL_SCANCODE_UP},       {kGamepadButtonDpadDown, nullptr, SDL_SCANCODE_DOWN},
      {kGamepadButtonDpadLeft, nullptr, SDL_SCANCODE_LEFT},   {kGamepadButtonDpadRight, nullptr, SDL_SCANCODE_RIGHT},
      {kGamepadButtonA, nullptr, SDL_SCANCODE_RETURN},        {kGamepadButtonB, nullptr, SDL_SCANCODE_ESCAPE},
      {kGamepadButtonX, "face_left", 0},                      {kGamepadButtonY, "face_up", 0},
      {kGamepadButtonLeftShoulder, "leftshoulder", 0},        {kGamepadButtonRightShoulder, "rightshoulder", 0},
      {kGamepadButtonLeftTrigger, "lefttrigger", 0},          {kGamepadButtonRightTrigger, "righttrigger", 0},
      {kGamepadButtonMenu, "start", 0},                       {kGamepadButtonView, "back", 0},
   };
   static uint32_t s_prev = 0;
   static double s_repeat[4] = {0, 0, 0, 0};
   static bool s_pointer = false, s_clicking = false;
   const sGamepadState* st = GamepadGetState(GamepadGetActiveIndex());
   uint32_t b = st && st->connected ? st->buttons : 0;
   if (g_trapping || kexui::BindCapturing()) {
      // (the binder has the pad's next button)
      s_prev = b;
      return;
   }
   if (st && st->connected) {
      if (std::fabs(st->right_x) + std::fabs(st->right_y) > 0.25f)
         s_pointer = true;
      // the left stick as the D-pad
      if (st->left_y > 0.6f) b |= 1u << kGamepadButtonDpadUp;
      if (st->left_y < -0.6f) b |= 1u << kGamepadButtonDpadDown;
      if (st->left_x < -0.6f) b |= 1u << kGamepadButtonDpadLeft;
      if (st->left_x > 0.6f) b |= 1u << kGamepadButtonDpadRight;
   }
   const double now = seconds_now();
   for (int i = 0; i < int(sizeof(kMap) / sizeof(kMap[0])); ++i) {
      const uint32_t bit = 1u << kMap[i].bit;
      const bool down = (b & bit) != 0, was = (s_prev & bit) != 0;
      if (down == was) {
         // (the D-pad held: again, a little later, then quickly)
         if (down && i < 4 && now >= s_repeat[i]) {
            s_repeat[i] = now + 0.09;
            kexui::Key(kMap[i].scancode, true, 0);
            kexui::Key(kMap[i].scancode, false, 0);
         }
         continue;
      }
      if (i < 4) {
         s_pointer = false;
         s_repeat[i] = now + 0.4;
      }
      if (kMap[i].bit == kGamepadButtonA && (down ? s_pointer : s_clicking)) {
         s_clicking = down;
         kexui::MouseButton(0, down, 0);
      } else if (kMap[i].kex)
         kexui::PadButton(kMap[i].kex, down);
      else
         kexui::Key(kMap[i].scancode, down, 0);
   }
   s_prev = b;
}

void ui_frame()
{
   pad_frame();
   int dw = 0, dh = 0, ww = 0, wh = 0, w = 0, h = 0;
   DarkRenderGetDrawableSize(&dw, &dh);
   DarkRenderGetWindowSize(&ww, &wh);
   kexui::FrameSize(dw, dh, w, h);
   kexui::SetFrameGeometry(w, h, ww, wh);
   const uint32_t* px = kexui::Render(w, h, seconds_now());
   DarkRenderSetUIFrame(px, w, h);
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

   void Frame() { ui_frame(); }

   void OnLoopMsg(eLoopMessage msg, tLoopMessageData data)
   {
      cDarkPanel::OnLoopMsg(msg, data);
      if (msg != kMsgNormalFrame && msg != kMsgPauseFrame && getenv("KEXUI_TRACE"))
         mprintf("Remastered menus: panel message 0x%x (pages %d, top %s)\n", unsigned(msg), kexui::MenuDepth(),
                 kexui::TopPath());
      switch (msg) {
         case kMsgEnterMode:
            options_ready();
            kexui::ThiefOptionsRefresh();
            kexui::CloseAll();
            kexui::PushMenu(mStart.c_str());
            DarkRenderSetUIEventHook(ui_event_hook);
            g_GamepadMenuLeftStickNav = TRUE;
            Frame();
            break;
         case kMsgResumeMode:
            if (!kexui::Showing())
               kexui::PushMenu(mStart.c_str());
            DarkRenderSetUIEventHook(ui_event_hook);
            g_GamepadMenuLeftStickNav = TRUE;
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
            g_GamepadMenuLeftStickNav = FALSE;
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
   mods_scan();
   mods_send();
   DarkRenderSetTestPageQuery([]() -> const char* { return kexui::Showing() ? kexui::TopPath() : ""; });
   DarkRenderSetTestFinder(kexui::TestFindElement);
   DarkRenderSetFocusHook([](bool focused) {
      g_windowFocused = focused;
      apply_master_volume();
   });
   kexui::ThiefOptionsInit(option_get, option_set);
   kexui::SetBindHooks(kexui::BindHooks{bind_keys, bind_start, bind_reset, bind_clear});
   kexui::SetVideoDecoder(MovieBackendLoopOpen, MovieBackendLoopFrame, MovieBackendLoopClose);
   kexui::SetMoviePlayer([](const char* path) { MoviePanelPath(path); });
   kexui::SetMapNoteHooks(kexui::MapNoteHooks{DarkAutomapNoteCount, DarkAutomapNoteGet, DarkAutomapNoteAdd,
                                              DarkAutomapNoteText, DarkAutomapNoteDelete});
   kexui::SetPortOptions(DarkRenderOptionsTitle(), DarkRenderOptionRows, DarkRenderOptionLabel,
                         DarkRenderOptionValue, DarkRenderOptionChange);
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

// (play started with no menu before it -- quickstart, a test run: the
// options kept are applied all the same)
void DarkKexUIOptionsReady(void)
{
   if (g_on)
      options_ready();
}

BOOL DarkKexUIPanelEnter(const char* page)
{
   if (!g_on)
      return FALSE;
   options_ready();
   kexui::CloseAll();
   kexui::PushMenu(page);
   DarkRenderSetUIEventHook(ui_event_hook);
   ui_frame();
   return TRUE;
}

void DarkKexUIPanelFrame(const char* page)
{
   if (!g_on)
      return;
   if (!kexui::Showing() && page)
      kexui::PushMenu(page);
   DarkRenderSetUIEventHook(ui_event_hook);
   ui_frame();
}

void DarkKexUIPanelSuspend(void)
{
   if (!g_on)
      return;
   DarkRenderSetUIEventHook(nullptr);
   DarkRenderSetUIFrame(nullptr, 0, 0);
}

void DarkKexUIPanelExit(void)
{
   if (!g_on)
      return;
   DarkRenderSetUIEventHook(nullptr);
   DarkRenderSetUIFrame(nullptr, 0, 0);
   kexui::CloseAll();
}

void DarkKexUILoading(BOOL waiting, BOOL savegame, void (*goOn)(void), void (*cycleDifficulty)(void))
{
   if (!g_on)
      return;
   g_loaderGoOn = goOn;
   g_loaderCycle = cycleDifficulty;
   kexui::ThiefSetLoading(waiting, savegame, 0, 0);
}

void DarkKexUILoadProgress(double fraction)
{
   if (!g_on)
      return;
   kexui::ThiefSetLoadProgress(float(std::clamp(fraction, 0.0, 1.0)), 1.0f);
   ui_frame();
}

void DarkKexUIRefreshGoals(void)
{
   if (g_on)
      thief_refresh_objectives(nullptr);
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
