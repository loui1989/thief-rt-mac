/*
@Copyright Looking Glass Studios, Inc.
1996,1997,1998,1999,2000 Unpublished Work.
*/

// $Header: r:/t2repos/thief2/src/dark/drkgame.cpp,v 1.106 2000/03/09 16:16:14 toml Exp $
// dark specific game features

#include <string.h>
#include <math.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include <2d.h>
#include <mprintf.h>

#include <config.h>
#include <command.h>

#include <init.h>
#include <appname.h>
#include <drkgame.h>
#include <missiondiag.h>
#include <contentctx.h>
#include <metagame.h>
#include <drkdebrf.h>
#include <bugterm.h>

#include <rect.h>
#include <kbcook.h>
#include <keydefs.h>
#include <res.h>

#include <types.h>
#include <lresname.h>

#include <editor.h>
#include <camera.h>
#include <headmove.h>
#include <player.h>
#include <playrobj.h>
#include <editobj.h>

#include <objsys.h>
#include <osysbase.h>
#include <objquery.h>
#include <traitman.h>
#include <wrfunc.h>
#include <port.h>
#include <objpos.h>
#include <wrtype.h>
#include <lnkquery.h>

#include <scrnman.h>
#include <scrnovls.h>
#include <partprop.h>
#include <objshape.h>
#include <objmodel.h>
#include <texmem.h>
#include <gen_bind.h>

#include <drkcret.h>
#include <drkinvui.h>
#include <drkloop.h>
#include <simman.h>
#include <simdef.h>
#include <dspchdef.h>
#include <contain.h>
#include <rendprop.h>
#include <physapi.h>
#include <physcast.h>
#include <phclimb.h>
#include <plyrmode.h>
#include <mnamprop.h>
#include <mnumprop.h>
#include <darkai.h>
#include <aiprcore.h>
#include <drkbook.h>
#include <pgrpprop.h>
#include <drkuires.h>
#include <scrnloop.h>
#include <drkfixpr.h>

#include <drksound.h>

#include <drkbreth.h>

#include <event.h>
#include <gadbox.h>

#include <prjctile.h>

#include <guistyle.h>
#include <cmdterm.h>
#include <simtime.h>
#include <pick.h>
#include <objcast.h>
#include <port.h>
#include <wr.h>
#include <wrdbrend.h>

#include <drk_bind.h>
#include <drkreact.h>
#include <drkinv.h>
#include <drklinks.h>
#include <drkwbow.h>
#include <drkwbdy.h>
#include <drkloot.h>
#include <drkmiss.h>
#include <drkamap.h>
#include <drkldout.h>
#include <drkdiff.h>
#include <drkmislp.h>
#include <drkvo.h>
#include <drkmenu.h>
#include <drksave.h>
#include <drksavui.h>
#include <drkreprt.h>
#include <drkscrm.h> //enter/exit script
#include <drkstats.h>
#include <drkcolor.h>
#include <gamescrn.h>
#include <scrnmode.h>
#include <meshprop.h>

#include <gametool.h>

// for player creation
#include <linkman.h>
#include <relation.h>
#include <linkbase.h>
#include <contain.h>
#include <drkplinv.h>

#include <picklock.h>
#include <drkpwups.h>

#include <drkcmbat.h>
#include <drkmsg.h>

#include <culpable.h>

#include <questapi.h>
#include <campaign.h>
#include <drkgoalt.h>

// Goofy alpha hack
#include <imgsrc.h>

// scriptman
#include <scrptbas.h>
#include <scrptapi.h>

// E3 HACKS
#include <propface.h>
#include <propbase.h>
#include <plycbllm.h>
#include <anim_txt.h>
#include "../../libsrc/script/squirrel/squirrelhost.h"

#ifdef NEW_NETWORK_ENABLED
#include <netman.h>
#endif

#include <drkpanl.h>

#include <allocapi.h>

//guns
#include <gunprop.h>
#include <projlink.h>
#include <projprop.h>
#include <gunflash.h>
#include <gunproj.h>

#include <dbmem.h> // must be last included header

#define E398_HACK

// this is the default memory allocation limit
#ifdef EDITOR
#define DEFAULT_MEMORY_CAP (56*1024*1024)
#else
#define DEFAULT_MEMORY_CAP (48*1024*1024)
#endif

static void DarkScriptChangeMode(boolean resuming, boolean suspending);

#ifdef THIEF2_GAME
static BOOL gConsoleRetinfoHUD = FALSE;
static BOOL gTextureAuditDone = FALSE;
static void console_format_retinfo(char* message, int size);
static void console_texture_audit(char* value);
static void run_survey(const char* path);
static void rt_test_frame(void);
#endif

////////////////////////////////////////////////////////////
// PER-FRAME GAME EXECUTION
//

//
// Sim frame update, called before rendering 
//
void dark_sim_update_frame(void)
{
   int ms=GetSimFrameTime();
   

   ectsAnimTxtTime=GetSimTime();
   ectsAnimTxtUpdateAll();

   headmoveCheck(PlayerCamera(),ms);
   playerHeadControl();
   drkCheckHeadFocus();
   PickFrameUpdate();
   BreathSimUpdateFrame(ms); 

   PlayerCbllmUpdate(ms);

}

static IImageSource* greek_letter = NULL; 

//
// post render frame updates
//
void dark_rend_update_frame(void)
{
   // NewDark Squirrel overlays draw into the same retained software canvas as
   // the stock HUD, before the presenter uploads it for this hardware frame.
   ScrnLockDrawCanvas();
   SquirrelRenderOverlays();
   ScrnUnlockDrawCanvas();

   // display the greek letter
#ifdef PLAYTEST
   if (greek_letter)
   {
      grs_bitmap* bm = (grs_bitmap*)greek_letter->Lock(); 
      int x = grd_canvas->bm.w - bm->w; 
      int y = 0 ;
      ScrnLockDrawCanvas();
      gr_bitmap(bm,x,y); 
      ScrnUnlockDrawCanvas();
      greek_letter->Unlock(); 
   }
#endif //   

#ifdef THIEF2_GAME
   if (DarkConsoleReticleEnabled())
   {
      int old_color = gr_get_fcolor();
      int x = grd_canvas->bm.w / 2;
      int y = grd_canvas->bm.h / 2;

      ScrnLockDrawCanvas();
      gr_set_fcolor(guiStyleGetColor(NULL, StyleColorFG));
      gr_hline(x - 5, y, x - 2);
      gr_hline(x + 2, y, x + 5);
      gr_vline(x, y - 5, y - 2);
      gr_vline(x, y + 2, y + 5);
      gr_set_fcolor(old_color);
      ScrnUnlockDrawCanvas();
   }
#endif

#ifdef THIEF2_GAME
   if (!gTextureAuditDone)
   {
      char auditPath[260] = "";
      if (wr_num_cells > 0 &&
          config_get_raw("texture_audit", auditPath, sizeof(auditPath)))
      {
         gTextureAuditDone = TRUE;
         console_texture_audit(auditPath);
      }
   }

   rt_test_frame();
   {
      // (a survey for testing: every object and the glowing terrain, with where
      // they are, written once the mission is in; then the game quits)
      static BOOL s_surveyed = FALSE;
      char surveyPath[260] = "";
      if (!s_surveyed && wr_num_cells > 0 && PlayerObjectExists() &&
          config_get_raw("rt_survey", surveyPath, sizeof(surveyPath)))
      {
         s_surveyed = TRUE;
         run_survey(surveyPath);
         exit(0);
      }
   }

   if (gConsoleRetinfoHUD)
   {
      char message[256];
      console_format_retinfo(message, sizeof(message));
      DarkMessageParams(message, 100, kDefaultMsgColor);
   }
#endif

   DarkMessageUpdateFrame();

#ifdef THIEF2_GAME
   // Gameplay clears and rebuilds its software overlay every hardware frame.
   // A focused terminal therefore has to participate in that frame pass;
   // event-only redraws disappear behind the following 3D frame and flicker
   // back only while the user is typing.
   cmdterm_redraw();
#endif
}



////////////////////////////////////////////////////////////
// GAME UI 
//

//
// In-game command terminal
//

#define NUM_BUG_TERM_LINES 10
#define CMD_Y_MARGIN 2

static void build_cmd_term(LGadRoot* root)
{
   Rect r = *LGadBoxRect(root);
   short w,h;

   guiStyleSetupFont(NULL,StyleFontNormal);
   gr_string_size("X",&w,&h);
   guiStyleCleanupFont(NULL,StyleFontNormal);

   // Give the larger in-game message font enough room for useful scrollback.
   // A proportional height also remains usable across the supported modes.
   r.lr.y = (short)(r.ul.y + RectHeight(&r) / 3);
   CreateCommandTerminal(root,&r,
                         kCmdTermHideUnfocused | kCmdTermScrollable);

   r = *LGadBoxRect(root);
   r.lr.y = h * NUM_BUG_TERM_LINES + CMD_Y_MARGIN;
   CreateBugTerminal(root,&r,kCmdTermHideUnfocused);
}

//
// Custom game input handlers
//

// parse the key
static bool game_key_parse(int keycode)
{
   return FALSE;
}

static BOOL key_handler_func(uiEvent* ev, Region* r, void* data)
{
   uiCookedKeyEvent* kev = (uiCookedKeyEvent*)ev;
   return game_key_parse(kev->code);
}


static int key_handler_id;

//
// Game mode initialization
//

// (a creature dead or knocked out: pick.cpp's BodyInReach)
extern BOOL (*g_PickIsBody)(ObjID obj);
static BOOL pick_is_body(ObjID obj)
{
   return AIGetMode(obj) == kAIM_Dead;
}

void dark_start_gamemode(BOOL resuming)
{
   LGadRoot* root = LGadCurrentRoot();

   uiInstallRegionHandler(LGadBoxRegion(root),UI_EVENT_KBD_COOKED,key_handler_func,NULL,&key_handler_id);
   build_cmd_term(root);

   PickSetFocus(fix_make(grd_canvas->bm.w >> 1, 0),
                fix_make(grd_canvas->bm.h >> 1, 0),
                head_focus_dist2_tol);
   PickSetCanvas();
   g_PickIsBody = pick_is_body;

   DarkScriptChangeMode(resuming,FALSE);
   InvUIEnterMode(resuming); 

#ifdef PLAYTEST
   if (!config_is_defined("herr_rockmusiker"))
      greek_letter = CreateResourceImageSource("intrface\\","greekltr.pcx"); 
#endif // PLAYTEST

   if (gScrnLoopSetModeFailed)
   {
      DarkMessage(FetchUIString("misc","set_mode_failed")); 
   }
}

////////////////////////////////////////////////////////////
// GAME MODE SETUP/CLEANUP
//

//
// Game mode termination
//

void dark_end_gamemode(BOOL suspending)
{
   LGadRoot* root = LGadCurrentRoot();
   uiRemoveRegionHandler(LGadBoxRegion(root),key_handler_id);

   DestroyCommandTerminal();
   DestroyBugTerminal();
   SafeRelease(greek_letter); 
   DarkScriptChangeMode(FALSE,suspending);
   InvUIExitMode(suspending); 
}

//////////////////////////////////////////////////////////////
// COMMANDS
//

int master_overlay=0;

static void drkgame_OverlayToggle(int which)
{
   ScreenOverlaysChange(which,kScreenOverlaysToggle);
}


#ifndef SHIP 
// @HACK: this is for fixing up players with an "old" player object
static void fixup_player(void)
{
   AutoAppIPtr_(ObjectSystem,pObjSys); 
   ObjID old = pObjSys->GetObjectNamed("OldPlayer"); 
   if (old == OBJ_NULL)
   {
      mprintf("No old player object"); 
      return; 
   }

   ObjID marker_arch = pObjSys->GetObjectNamed("Marker"); 

   if (marker_arch == OBJ_NULL) 
      marker_arch = ROOT_ARCHETYPE; 

   ObjID start = pObjSys->BeginCreate(marker_arch,kObjectConcrete); 

   // move to player position 
   ObjPos* pos = ObjPosGet(old); 
   ObjPosCopyUpdate(start,pos); 

   // set up the "PlayerFactory" link to the "garrett" archetype
   ObjID garrett = pObjSys->GetObjectNamed("Garrett"); 
   if (garrett == OBJ_NULL) garrett = ROOT_ARCHETYPE; 

   AutoAppIPtr_(LinkManager,pLinkMan);
   cAutoIPtr<IRelation> pRel ( pLinkMan->GetRelationNamed("PlayerFactory") );
   pRel->Add(start,garrett); 

   // Name the starting point
   pObjSys->NameObject(start,"Starting Point"); 
   
   // move the old player's contents over to the marker
   AutoAppIPtr(ContainSys);
   sContainIter* iter;
   for (iter = pContainSys->IterStart(old); !iter->finished; pContainSys->IterNext(iter))
      pContainSys->Add(start,iter->containee,iter->type,CTF_NONE); 
   pContainSys->IterEnd(iter); 

   pObjSys->EndCreate(start);
   mprintf("Player Starting Point Created"); 
}
#endif /* SHIP */

static void do_version()
{
   DarkMessage(AppName()); 
}

static void win_mission()
{
  AutoAppIPtr(QuestData);
  pQuestData->Set(MISSION_COMPLETE_VAR,1);
  UnwindToMissionLoop();
}

extern int g_PickReport;   // (pick.cpp)
static void pick_report()
{
  fprintf(stderr, "Pick: what is in view and near, to pick:\n");
  g_PickReport = 1;
  ObjID me = PlayerObject();
  const mxs_vector at = ObjPosGet(me)->loc.vec;
  mxs_vector head;
  PhysGetSubModLocation(me, 0, &head);
  Location from, to, hit;
  MakeLocationFromVector(&from, &at);
  mxs_vector down = at;
  down.z -= 20;
  MakeLocationFromVector(&to, &down);
  ComputeCellForLocation(&from);
  const BOOL floor = PortalRaycast(&from, &to, &hit, 0);
  fprintf(stderr, "Pick: you at (%.2f %.2f %.2f), head %.2f, floor %.2f\n", at.x, at.y, at.z, head.z, floor ? hit.vec.z : -999.0f);
}

// (to test what comes after: death as in play, by way of the damage model)
static void die()
{
  AutoAppIPtr(DamageModel);
  pDamageModel->SlayObject(PlayerObject(),OBJ_NULL,NULL);
}

#ifdef THIEF2_GAME

struct sConsoleMission
{
   int number;
   const char* short_name;
   const char* title;
};

static const sConsoleMission gConsoleMissions[] =
{
   { 0,  "training",     "Training" },
   { 1,  "interference", "Running Interference" },
   { 2,  "shipping",     "Shipping... and Receiving" },
   { 4,  "framed",       "Framed" },
   { 5,  "ambush",       "Ambush!" },
   { 6,  "eavesdropping", "Eavesdropping" },
   { 7,  "bank",         "First City Bank and Trust" },
   { 8,  "blackmail",    "Blackmail" },
   { 9,  "courier",      "Trace the Courier" },
   { 10, "trail",        "Trail of Blood" },
   { 11, "party",        "Life of the Party" },
   { 12, "cargo",        "Precious Cargo" },
   { 13, "kidnap",       "Kidnap" },
   { 14, "casing",       "Casing the Joint" },
   { 15, "masks",        "Masks" },
   { 16, "soulforge",    "Sabotage at Soulforge" },
};

static BOOL gConsoleImmune = FALSE;
static BOOL gConsoleFlying = FALSE;
static BOOL gConsolePlayerPhysics = TRUE;
static BOOL gConsoleInvisible = FALSE;
static BOOL gConsoleReticle = FALSE;

static void console_message(const char* format, ...)
{
   char message[256];
   va_list args;

   va_start(args, format);
   _vsnprintf(message, sizeof(message) - 1, format, args);
   va_end(args);
   message[sizeof(message) - 1] = '\0';

   mprintf("%s\n", message);
}

static int console_on_off(const char* value, BOOL current)
{
   while (value && isspace((unsigned char)*value))
      ++value;

   if (!value || !*value)
      return current;
   if (!_stricmp(value, "on") || !_stricmp(value, "1") || !_stricmp(value, "true"))
      return TRUE;
   if (!_stricmp(value, "off") || !_stricmp(value, "0") || !_stricmp(value, "false"))
      return FALSE;
   return -1;
}

static const sConsoleMission* console_find_mission(const char* value)
{
   char normalized[64];
   int output = 0;
   int i;

   if (!value)
      return NULL;
   while (*value && isspace((unsigned char)*value))
      ++value;

   if (isdigit((unsigned char)*value))
   {
      int number = atoi(value);
      for (i = 0; i < (int)(sizeof(gConsoleMissions) / sizeof(gConsoleMissions[0])); ++i)
         if (gConsoleMissions[i].number == number)
            return &gConsoleMissions[i];
      return NULL;
   }

   while (*value && output < (int)sizeof(normalized) - 1)
   {
      if (isalnum((unsigned char)*value))
         normalized[output++] = (char)tolower((unsigned char)*value);
      ++value;
   }
   normalized[output] = '\0';

   for (i = 0; i < (int)(sizeof(gConsoleMissions) / sizeof(gConsoleMissions[0])); ++i)
      if (!_stricmp(normalized, gConsoleMissions[i].short_name))
         return &gConsoleMissions[i];
   return NULL;
}

static void console_open_mission(char* value)
{
   const sConsoleMission* mission = console_find_mission(value);
   // (Thief Gold's missions, and any other installed, by number)
   static sConsoleMission s_byNumber;
   if (!mission && value)
   {
      while (*value && isspace((unsigned char)*value))
         ++value;
      if (isdigit((unsigned char)*value))
      {
         char filename[32];
         s_byNumber.number = atoi(value);
         s_byNumber.short_name = "";
         s_byNumber.title = "";
         _snprintf(filename, sizeof(filename), "miss%d.mis", s_byNumber.number);
         FILE* f = fopen(filename, "rb");
         if (f)
         {
            fclose(f);
            mission = &s_byNumber;
         }
      }
   }
   if (!mission)
   {
      console_message("Unknown mission. Use list_missions for valid numbers and short names.");
      return;
   }

   AutoAppIPtr(Campaign);
   pCampaign->New();

   AutoAppIPtr(QuestData);
   pQuestData->Create(DIFF_QVAR, 0, kQuestDataCampaign);

   SetNextMission(mission->number);
   MissionLoopReset(kMissLoopStartLoop);
   UnwindToMissionLoop();
}

static void console_list_missions(void)
{
   FILE* log = fopen("thief-console.log", "a");
   int available = 0;
   int i;

   if (log)
      fprintf(log, "\nAvailable missions:\n");

   for (i = 0; i < (int)(sizeof(gConsoleMissions) / sizeof(gConsoleMissions[0])); ++i)
   {
      char filename[32];
      FILE* mission_file;
      _snprintf(filename, sizeof(filename), "miss%d.mis", gConsoleMissions[i].number);
      mission_file = fopen(filename, "rb");
      if (!mission_file)
         continue;
      fclose(mission_file);
      ++available;

      mprintf("%2d %-14s %s\n", gConsoleMissions[i].number,
              gConsoleMissions[i].short_name, gConsoleMissions[i].title);
      if (log)
         fprintf(log, "%2d %-14s %s\n", gConsoleMissions[i].number,
                 gConsoleMissions[i].short_name, gConsoleMissions[i].title);
   }

   if (log)
      fclose(log);
   console_message("Listed %d installed missions in thief-console.log.", available);
}

static void console_immunity(char* value)
{
   int state = console_on_off(value, gConsoleImmune);
   if (state < 0)
   {
      console_message("Usage: immunity [on/off]");
      return;
   }
   gConsoleImmune = state;
   console_message("Immunity %s.", state ? "on" : "off");
}

static void console_flying(char* value)
{
   int state = console_on_off(value, gConsoleFlying);
   BOOL freeFlight;
   if (state < 0)
   {
      console_message("Usage: flying [on/off]");
      return;
   }

   gConsoleFlying = state;
   freeFlight = state || !gConsolePlayerPhysics;
   if (PlayerObjectExists())
   {
      PhysSetGravity(PlayerObject(), freeFlight ? 0.0f : 1.0f);
      PhysSetBaseFriction(PlayerObject(), freeFlight ? 320.0f : 0.0f);
      if (!freeFlight)
         PhysStopAxisControlVelocity(PlayerObject(), 2);
   }
   console_message("Flying %s.", state ? "on" : "off");
}

static void console_player_physics(char* value)
{
   int state = console_on_off(value, gConsolePlayerPhysics);
   BOOL freeFlight;

   if (state < 0)
   {
      console_message("Usage: player_physics [on/off]");
      return;
   }

   gConsolePlayerPhysics = state;
   PhysSetPlayerPhysicsEnabled(state);
   freeFlight = gConsoleFlying || !state;
   if (PlayerObjectExists())
   {
      PhysSetGravity(PlayerObject(), freeFlight ? 0.0f : 1.0f);
      PhysSetBaseFriction(PlayerObject(), freeFlight ? 320.0f : 0.0f);
      if (!freeFlight)
         PhysStopAxisControlVelocity(PlayerObject(), 2);
   }
   console_message("Player physics %s%s", state ? "on." : "off: ",
                   state ? "" : "collision and gravity disabled.");
}

static void console_invisible(char* value)
{
   int state = console_on_off(value, gConsoleInvisible);
   if (state < 0)
   {
      console_message("Usage: invisible [on/off]");
      return;
   }

   gConsoleInvisible = state;
   if (PlayerObjectExists() && g_pIsInvisibleProperty)
      g_pIsInvisibleProperty->Set(PlayerObject(), state ? 0 : -1);
   console_message("Invisibility %s.", state ? "on" : "off");
}

static void console_reticle(char* value)
{
   int state = console_on_off(value, gConsoleReticle);
   if (state < 0)
   {
      console_message("Usage: reticle [on/off]");
      return;
   }
   gConsoleReticle = state;
   console_message("Reticle %s.", state ? "on" : "off");
}

static void console_format_retinfo(char* message, int size)
{
   const float rayDistance = 1000.0f;
   mxs_vector cameraPosition;
   mxs_angvec cameraFacing;
   mxs_matrix cameraMatrix;
   mxs_vector cameraForward;
   mxs_vector forward;
   mxs_vector endPosition;
   Location startLocation;
   Location endLocation;
   Location hitLocation;
   eObjCastResult hitType;
   ObjID target;
   char model[64] = "(none)";
   const char* name;

   CameraGetLocation(PlayerCamera(), &cameraPosition, &cameraFacing);
   mx_ang2mat(&cameraMatrix, &cameraFacing);
   mx_mk_vec(&cameraForward, 1.0f, 0.0f, 0.0f);
   mx_mat_mul_vec(&forward, &cameraMatrix, &cameraForward);
   mx_scale_add_vec(&endPosition, &cameraPosition, &forward, rayDistance);
   MakeLocationFromVector(&startLocation, &cameraPosition);
   MakeLocationFromVector(&endLocation, &endPosition);

   hitType = ObjRaycast(&startLocation, &endLocation, &hitLocation, FALSE);
   if (hitType == kObjCastTerrain)
   {
      int polygon = PortalRaycastFindPolygon();
      int texture = -1;
      int flags = -1;
      int lightWidth = 0;
      int lightHeight = 0;
      int lightRow = 0;
      int lightMin = 31;
      int lightMax = 0;
      int lightAverage = 0;
      if (PortalRaycastCell != CELL_INVALID && polygon != POLY_INVALID)
      {
         PortalCell* cell = WR_CELL(PortalRaycastCell);
         PortalLightMap* lightmap = &cell->light_list[polygon];
         int lightSamples = 0;
         int lightTotal = 0;
         texture = cell->render_list[polygon].texture_id;
         flags = cell->poly_list[polygon].flags;
         lightWidth = lightmap->w;
         lightHeight = lightmap->h;
         lightRow = lightmap->pixel_row;
         for (int y = 0; lightmap->data && y < lightHeight; ++y)
            for (int x = 0; x < lightWidth; ++x)
            {
               int sample = lightmap->data[y * lightRow + x] & 0x1f;
               if (sample < lightMin) lightMin = sample;
               if (sample > lightMax) lightMax = sample;
               lightTotal += sample;
               ++lightSamples;
            }
         if (lightSamples)
            lightAverage = lightTotal / lightSamples;
      }
      _snprintf(message, size - 1,
                "Terrain: cell %d, polygon %d, texture %d, flags %d, lightmap %dx%d/%d RGB5 %d-%d avg %d",
                PortalRaycastCell, polygon, texture, flags,
                lightWidth, lightHeight, lightRow,
                lightMin, lightMax, lightAverage);
      message[size - 1] = '\0';
      return;
   }

   if (hitType != kObjCastMD && hitType != kObjCastMesh)
   {
      _snprintf(message, size - 1,
                "Reticle target: none within %.0f units", rayDistance);
      message[size - 1] = '\0';
      return;
   }

   target = g_ObjCastObjID;
   if (target == OBJ_NULL)
   {
      _snprintf(message, size - 1,
                "Reticle target: raycast returned no object");
      message[size - 1] = '\0';
      return;
   }

   AutoAppIPtr_(ObjectSystem, pObjectSystem);
   name = pObjectSystem->GetName(target);
   ObjGetModelName(target, model);
   _snprintf(message, size - 1, "%s object %d: %s, model %s",
             hitType == kObjCastMesh ? "Mesh" : "MD",
             target, name && *name ? name : "(unnamed)", model);
   message[size - 1] = '\0';
}

static void console_retinfo(char* value)
{
   while (value && isspace((unsigned char)*value))
      ++value;

   if (value && *value)
   {
      int state = console_on_off(value, gConsoleRetinfoHUD);
      if (state < 0)
      {
         console_message("Usage: reticle_info [on/off]");
         return;
      }
      gConsoleRetinfoHUD = state;
      console_message("Reticle info HUD %s.", state ? "on" : "off");
      return;
   }

   char message[256];
   console_format_retinfo(message, sizeof(message));
   console_message("%s", message);
}

static const char* audit_texture_status(int texture, IRes** resource)
{
   *resource = NULL;
   if (texture == 0)
      return "default-or-sky";
   if (texture < 0 || texture >= TEXMEM_MAX)
      return "INVALID";
   *resource = texmemGetHandle(texture);
   if (*resource)
      return "ok";
   if (TEXMEM_IS_RESERVED(texture))
      return "reserved";
   return "MISSING";
}

static void run_texture_audit(const char* requestedPath)
{
   char path[260] = "texture-audit.log";
   int* terrainCounts;
   int terrainSurfaces = 0;
   int terrainMissing = 0;
   int objectCount = 0;
   int objectModelsMissing = 0;
   int objectMissing;
   int objectCheckerboards = 0;
   int objectReplacementsMissing = 0;
   int objectReplacementCheckerboards = 0;
   int cellIndex;
   FILE* log;

   if (requestedPath && requestedPath[0])
   {
      strncpy(path, requestedPath, sizeof(path));
      path[sizeof(path) - 1] = '\0';
   }

   log = fopen(path, "w");
   if (!log)
   {
      console_message("Could not create texture audit: %s", path);
      MissionDiagnosticsIssue("ERROR","texture-audit",
                              "Could not create texture-audit.log");
      return;
   }

   terrainCounts = (int*)calloc(TEXMEM_MAX, sizeof(*terrainCounts));
   if (!terrainCounts)
   {
      fclose(log);
      console_message("Could not allocate texture audit inventory.");
      MissionDiagnosticsIssue("ERROR","texture-audit",
                              "Could not allocate texture audit inventory");
      return;
   }

   fprintf(log, "TEXTURE_AUDIT version=1 cells=%d loaded_terrain_slots=%d\n",
           wr_num_cells, texmemGetMax());
   for (cellIndex = 0; cellIndex < wr_num_cells; ++cellIndex)
   {
      PortalCell* cell = WR_CELL(cellIndex);
      int polygon;
      if (!cell || !cell->render_list)
         continue;
      for (polygon = 0; polygon < cell->num_render_polys; ++polygon)
      {
         int texture = cell->render_list[polygon].texture_id;
         IRes* resource;
         const char* status = audit_texture_status(texture, &resource);
         ++terrainSurfaces;
         if (texture >= 0 && texture < TEXMEM_MAX)
            ++terrainCounts[texture];
         if (!strcmp(status, "MISSING") || !strcmp(status, "INVALID"))
         {
            ++terrainMissing;
            fprintf(log,
                    "TERRAIN_SURFACE cell=%d polygon=%d texture=%d status=%s\n",
                    cellIndex, polygon, texture, status);
         }
      }
   }

   for (int texture = 0; texture < TEXMEM_MAX; ++texture)
   {
      IRes* resource;
      char* canonical = NULL;
      grs_bitmap* bitmap = NULL;
      const char* status;
      if (!terrainCounts[texture])
         continue;
      status = audit_texture_status(texture, &resource);
      if (resource)
      {
         IRes_GetCanonPathName(resource, &canonical);
         bitmap = (grs_bitmap*)IRes_DataPeek(resource);
      }
      fprintf(log,
              "TERRAIN_TEXTURE id=%d surfaces=%d status=%s resource=\"%s\" "
              "width=%d height=%d\n",
              texture, terrainCounts[texture], status,
              canonical ? canonical : "", bitmap ? bitmap->w : 0,
              bitmap ? bitmap->h : 0);
      if (canonical)
         free(canonical);
   }
   free(terrainCounts);

   {
      AutoAppIPtr_(ObjectSystem, pObjectSystem);
      IObjectQuery* objects = pObjectSystem->Iter(kObjectConcrete);
      for (; !objects->Done(); objects->Next())
      {
         ObjID object = objects->Object();
         char model[64] = "";
         int handle = MIDX_INVALID;
         const char* name;
         ObjPos* objectPosition;
         mxs_vector* position;
         if (!ObjGetModelName(object, model) || !model[0])
            continue;
         ObjGetModelNumber(object, &handle);
         name = pObjectSystem->GetName(object);
         objectPosition = ObjPosGet(object);
         position = ObjPosGetLocVector(object);
         fprintf(log,
                 "OBJECT_INSTANCE object=%d name=\"%s\" model=\"%s\" "
                 "model_handle=%d status=%s position=%.3f,%.3f,%.3f "
                 "cell=%d hint=%d\n",
                 object, name && *name ? name : "(unnamed)", model, handle,
                 handle == MIDX_INVALID ? "MISSING" : "ok",
                 position ? position->x : 0.0f,
                 position ? position->y : 0.0f,
                 position ? position->z : 0.0f,
                 objectPosition ? objectPosition->loc.cell : CELL_INVALID,
                 objectPosition ? objectPosition->loc.hint : CELL_INVALID);
         if (handle != MIDX_INVALID)
            objectReplacementsMissing +=
               objmodelAuditObjectTextures(log, object, handle,
                                           &objectReplacementCheckerboards);
         else
            ++objectModelsMissing;
         ++objectCount;
      }
      objects->Release();
   }

   objectMissing = objmodelAuditTextures(log, &objectCheckerboards);
   fprintf(log,
           "SUMMARY terrain_surfaces=%d terrain_missing=%d "
            "object_instances=%d object_models_missing=%d "
            "object_textures_missing=%d object_textures_checkerboard=%d "
           "object_replacements_missing=%d "
           "object_replacements_checkerboard=%d\n",
           terrainSurfaces, terrainMissing, objectCount, objectModelsMissing,
           objectMissing, objectCheckerboards, objectReplacementsMissing,
           objectReplacementCheckerboards);
   fclose(log);
   char summary[512];
   _snprintf(summary,sizeof(summary)-1,
             "Texture preflight wrote %s: %d terrain surface%s missing, "
             "%d object model%s missing, %d object texture%s missing, "
             "%d object texture checkerboard%s, %d replacement%s missing, "
             "%d replacement checkerboard%s",
             path,terrainMissing,terrainMissing == 1 ? "" : "s",
             objectModelsMissing,objectModelsMissing == 1 ? "" : "s",
             objectMissing,objectMissing == 1 ? "" : "s",
             objectCheckerboards,objectCheckerboards == 1 ? "" : "s",
             objectReplacementsMissing,
             objectReplacementsMissing == 1 ? "" : "s",
             objectReplacementCheckerboards,
             objectReplacementCheckerboards == 1 ? "" : "s");
   summary[sizeof(summary)-1] = '\0';
   MissionDiagnosticsIssue(
      terrainMissing || objectModelsMissing || objectMissing ||
         objectCheckerboards || objectReplacementsMissing ||
         objectReplacementCheckerboards
         ? "ERROR" : "INFO", "texture-audit", summary);
   console_message("%s.",summary);
}

static void run_survey(const char* path)
{
   FILE* log = fopen(path, "w");
   if (!log)
      return;
   AutoAppIPtr_(ObjectSystem, pObjectSystem);
   AutoAppIPtr(TraitManager);
   IObjectQuery* objects = pObjectSystem->Iter(kObjectConcrete);
   for (; !objects->Done(); objects->Next())
   {
      ObjID object = objects->Object();
      char model[64] = "";
      ObjGetModelName(object, model);
      const char* name = pObjectSystem->GetName(object);
      ObjID arch = pTraitManager->GetArchetype(object);
      const char* archName = arch ? pObjectSystem->GetName(arch) : NULL;
      mxs_vector* position = ObjPosGetLocVector(object);
      if (!position)
         continue;
      AutoAppIPtr(ContainSys);
      fprintf(log, "OBJ %d \"%s\" \"%s\" \"%s\" %.1f %.1f %.1f%s\n", object,
              name ? name : "", archName ? archName : "", model,
              position->x, position->y, position->z,
              pContainSys->GetContainer(object) != OBJ_NULL ? " contained" : "");
   }
   objects->Release();
   // the particle groups' kinds (archetypes too: a gas cloud is made when a
   // gas arrow or mine goes off): how each is drawn, its colour, its picture
   objects = pObjectSystem->Iter(kObjectAll);
   for (; !objects->Done(); objects->Next())
   {
      ObjID object = objects->Object();
      ParticleGroup* group = ObjGetParticleGroup(object);
      const char* name = pObjectSystem->GetName(object);
      if (group)
         fprintf(log, "PGRP %d \"%s\" type %d colour %d %d %d alpha %d size %.2f bitmap \"%.16s\" n %d\n",
                 object, name ? name : "", int(group->render_type), group->cr, group->cg, group->cb,
                 group->ca, group->size, group->modelname, group->n);
   }
   objects->Release();
   for (int c = 0; c < wr_num_cells; ++c)
   {
      PortalCell* cell = WR_CELL(c);
      if (!cell || !cell->render_list)
         continue;
      int voff = 0;
      for (int p = 0; p < cell->num_polys; ++p)
      {
         const int n = cell->poly_list[p].num_vertices;
         if (p < cell->num_render_polys)
         {
            const int texture = cell->render_list[p].texture_id;
            IRes* resource = (texture > 0 && texture < TEXMEM_MAX) ? texmemGetHandle(texture) : NULL;
            char* canonical = NULL;
            if (resource)
               IRes_GetCanonPathName(resource, &canonical);
            if (!canonical && texture == 0)
               canonical = strdup("(sky)");
            if (canonical)
            {
               mxs_vector sum = { 0, 0, 0 };
               for (int k = 0; k < n; ++k)
               {
                  mxs_vector* v = &cell->vpool[cell->vertex_list[voff + k]];
                  sum.x += v->x; sum.y += v->y; sum.z += v->z;
               }
               fprintf(log, "TERR %d \"%s\" %.1f %.1f %.1f medium %d\n", texture, canonical,
                       sum.x / n, sum.y / n, sum.z / n, (int)cell->medium);
               free(canonical);
            }
         }
         voff += n;
      }
   }
   fclose(log);
}

static void console_texture_audit(char* value)
{
   while (value && isspace((unsigned char)*value))
      ++value;
   run_texture_audit(value && *value ? value : "texture-audit.log");
}

// ---- testing: god mode, noclip, teleport, and the ray tracer's test sites ----

static void console_god(char* value)
{
   int state = console_on_off(value, !gConsoleImmune);
   if (state < 0)
   {
      console_message("Usage: god [on/off]");
      return;
   }
   gConsoleImmune = state;
   console_message("God mode %s.", state ? "on (no damage)" : "off");
}

static void console_noclip(char* value)
{
   static BOOL s_noclip = FALSE;
   int state = console_on_off(value, !s_noclip);
   if (state < 0)
   {
      console_message("Usage: noclip [on/off]");
      return;
   }
   s_noclip = state;
   char on[] = "on", off[] = "off";
   console_flying(state ? on : off);
   console_player_physics(state ? off : on);
   console_message("Noclip %s.", state ? "on: fly through walls (jump/crouch: up/down)" : "off");
}

static void place_player(const mxs_vector* pos, float heading)
{
   if (!PlayerObjectExists())
      return;
   mxs_angvec fac;
   fac.tx = 0;
   fac.ty = 0;
   fac.tz = (mxs_ang)(int)(heading * 65536.0f / 360.0f);
   AutoAppIPtr(GameTools);
   pGameTools->TeleportObject(PlayerObject(), pos, &fac, OBJ_NULL);
}

// (testing: a survey of the mission's ledges, mantlesurvey:N in a test script --
// N places in front of a ledge 1.5 to 6 ft up, the same ones every time; at
// each he jumps, jump held for two seconds, and the log says how far up he
// ended. DARK_TEST_OLD_MANTLE=1: as climbing was before, to compare.)
extern "C" int g_MantleSurvey;
int g_MantleSurvey = 0;
void MantleSurveyTick(void)
{
   struct Site { float x, y, z, h, ledge; };
   constexpr size_t kMost = 20000;
   static Site s_sites[kMost];
   static size_t s_n = 0;
   static size_t s_at = 0;
   static int s_state = -1, s_up = 0;
   static tSimTime s_since = 0;
   if (!g_MantleSurvey || !PlayerObjectExists())
      return;
   const ObjID me = PlayerObject();
   const tSimTime now = GetSimTime();
   auto cast = [](float ax, float ay, float az, float bx, float by, float bz, mxs_vector* at) {
      mxs_vector a = {ax, ay, az}, b = {bx, by, bz};
      Location la, lb, h;
      ObjID o = 0;
      MakeLocationFromVector(&la, &a);
      ComputeCellForLocation(&la);
      MakeLocationFromVector(&lb, &b);
      const int what = PhysRaycast(la, lb, &h, &o, 0, kCollideOBB | kCollideTerrain);
      *at = h.vec;
      return what == kCollideInvalid ? -1 : what == kCollideNone ? 0 : 1;
   };
   if (s_state < 0)
   {
      const mxs_vector here = ObjPosGet(me)->loc.vec;
      for (int c = 0; c < wr_num_cells; ++c)
      {
         const mxs_vector m = WR_CELL(c)->sphere_center;
         mxs_vector f, w, l;
         if (WR_CELL(c)->medium != 1 || cast(m.x, m.y, m.z, m.x, m.y, m.z - 20.0f, &f) != 1)
            continue;
         for (int k = 0; k < 8; ++k)
         {
            const float a = k * 45.0f, dx = cosf(a * 0.0174533f), dy = sinf(a * 0.0174533f);
            const float low = f.z + 1.3f;
            if (cast(f.x, f.y, low, f.x + dx * 8, f.y + dy * 8, low, &w) != 1)
               continue;
            const float px = w.x - dx * 1.4f, py = w.y - dy * 1.4f;
            mxs_vector g;
            if (cast(px, py, low, px, py, low - 3.0f, &g) != 1 || fabsf(g.z - f.z) > 0.1f)
               continue;
            mxs_vector d = {px - here.x, py - here.y, g.z + 3.05f - here.z};
            if (!PhysObjValidPos(me, &d))
               continue;
            const float in = 0.5f;
            if (cast(px, py, g.z + 6.5f, w.x + dx * in, w.y + dy * in, g.z + 6.5f, &l) != 0 ||
                cast(w.x + dx * in, w.y + dy * in, g.z + 6.5f, w.x + dx * in, w.y + dy * in, g.z + 1.5f, &l) != 1)
               continue;
            // (with room to be on it, near its edge or a little further on)
            BOOL room = FALSE;
            for (float on = 0.4f; on < 2.0f && !room; on += 0.4f)
            {
               mxs_vector r = {w.x + dx * on - here.x, w.y + dy * on - here.y, l.z + 3.1f - here.z};
               room = PhysObjValidPos(me, &r) || PhysPlayerValidPosCrouched(me, &r);
            }
            if (!room)
               continue;
            if (s_n < kMost)
               s_sites[s_n++] = {px, py, g.z + 3.05f, a, l.z - g.z};
         }
      }
      unsigned seed = 12345;
      for (size_t i = s_n; i > 1; --i)
      {
         seed = seed * 1103515245u + 12345u;
         const size_t j = (seed >> 8) % i;
         const Site s = s_sites[i - 1];
         s_sites[i - 1] = s_sites[j];
         s_sites[j] = s;
      }
      fprintf(stderr, "Survey: %d ledges found\n", (int)s_n);
      // (DARK_TEST_SITES=7,54,60: only those of them)
      if (const char* only = getenv("DARK_TEST_SITES"))
      {
         static Site s_some[64];
         size_t n = 0;
         for (const char* p = only; *p && n < 64; p += strcspn(p, ","), p += *p == ',')
            if ((size_t)atoi(p) < s_n)
               s_some[n++] = s_sites[atoi(p)];
         memcpy(s_sites, s_some, n * sizeof(Site));
         s_n = n;
      }
      s_state = 0;
   }
   if (s_at >= s_n || s_at >= (size_t)g_MantleSurvey)
   {
      fprintf(stderr, "Survey: done, %d of %d up\n", s_up, (int)s_at);
      g_MantleSurvey = 0;
      return;
   }
   const Site& s = s_sites[s_at];
   if (s_state == 0)
   {
      mxs_vector p = {s.x, s.y, s.z};
      mxs_vector zero = {0, 0, 0};
      PhysSetVelocity(me, &zero);
      place_player(&p, s.h);
      s_state = 1;
      s_since = now;
   }
   else if (s_state == 1 && now - s_since > 500)
   {
      SetJumpState(TRUE);
      PhysPlayerJump(me, 14.0f);   // (JUMP_SPEED, plyrspd.h)
      s_state = 2;
      s_since = now;
   }
   else if (s_state == 2 && now - s_since > 2000)
   {
      SetJumpState(FALSE);
      if (PhysObjIsMantling(me))
         BreakMantle(me);
      s_state = 3;
      s_since = now;
   }
   else if (s_state == 3 && now - s_since > 600)
   {
      const mxs_vector& at = ObjPosGet(me)->loc.vec;
      const float up = at.z - s.z;
      const bool ok = up > 1.2f && PhysObjValidPos(me, NULL);
      s_up += ok;
      fprintf(stderr, "Survey %d: at %.1f %.1f %.1f heading %.0f, ledge %.2f ft: %s, %.2f ft up, %.2f ft on\n", (int)s_at, s.x, s.y,
              s.z, s.h, s.ledge, ok ? "UP" : "no", up,
              (at.x - s.x) * cosf(s.h * 0.0174533f) + (at.y - s.y) * sinf(s.h * 0.0174533f));
      ++s_at;
      s_state = 0;
   }
}

static void console_teleport(char* value)
{
   float x, y, z, h = -1000.0f;
   if (!value || (sscanf(value, "%f %f %f %f", &x, &y, &z, &h) < 3 &&
                  sscanf(value, "%f,%f,%f,%f", &x, &y, &z, &h) < 3))
   {
      console_message("Usage: teleport x y z [heading]   (feet, as whereami gives them)");
      return;
   }
   mxs_vector pos;
   mx_mk_vec(&pos, x, y, z);
   if (h < -999.0f)
   {
      ObjPos* now = PlayerObjectExists() ? ObjPosGet(PlayerObject()) : NULL;
      h = now ? now->fac.tz * (360.0f / 65536.0f) : 0.0f;
   }
   place_player(&pos, h);
   console_message("Teleported to %.1f %.1f %.1f.", x, y, z);
}

static void console_whereami(void)
{
   if (!PlayerObjectExists())
      return;
   ObjPos* pos = ObjPosGet(PlayerObject());
   if (!pos)
      return;
   const sMissionData* mission = GetMissionData();
   char line[160];
   _snprintf(line, sizeof(line) - 1, "Mission %d, at %.1f %.1f %.1f, heading %.0f",
             mission ? mission->num : 0, pos->loc.vec.x, pos->loc.vec.y, pos->loc.vec.z,
             pos->fac.tz * (360.0f / 65536.0f));
   line[sizeof(line) - 1] = '\0';
   console_message("%s (teleport %.1f %.1f %.1f)", line, pos->loc.vec.x, pos->loc.vec.y, pos->loc.vec.z);
   FILE* log = fopen("thief-console.log", "a");
   if (log)
   {
      fprintf(log, "%s\n", line);
      fclose(log);
   }
}

// Where to see the ray tracer's effects (Thief Gold, its HD Mod's missions;
// Thief II's, marked t2): the mission, and an object of an archetype in it,
// or a texture on its walls
struct sRtTestSite
{
   const char* name;
   int mission;
   char kind;            // 'o' an object of this archetype, 't' a wall or floor with this texture
   const char* match;
   const char* what;
   BOOL t2;              // a Thief II site
};

static const sRtTestSite gRtTestSites[] =
{
   { "lava",          9,  't', "waterhw\\l3out", "The Lost City: lava (glow, flow, its light)" },
   { "elemental",     9,  'o', "FireElement",    "The Lost City: a fire elemental" },
   { "firemage",      9,  'o', "FireMage",       "The Lost City: a fire mage (his fireballs)" },
   { "magetowers",    16, 'o', "FireMage",       "The Mage Towers: a fire mage (his fireballs)" },
   { "priest",        3,  'o', "ham priest",     "Cragscleft: a Hammerite priest (his fireballs)" },
   { "firearrow",     4,  'o', "firearr",        "The Bonehoard: fire arrows (shoot one)" },
   { "flash",         5,  'o', "Flashbomb",      "Assassins: flash bombs (throw one)" },
   { "mine",          15, 'o', "Mine",           "The Thieves' Guild: explosive mines (throw or trip one)" },
   { "gasmine",       12, 'o', "GasMine",        "Escape!: gas mines (the gas cloud)" },
   { "gasarrow",      17, 'o', "GasArrow",       "Song of the Caverns: a gas arrow (shoot it: the gas cloud)" },
   { "moss",          13, 'o', "mosslump",       "Strange Bedfellows: moss (as a moss arrow leaves it)" },
   { "coals",         5,  't', "firepl02",       "Assassins: a fireplace with its fire" },
   { "firecrystal",   4,  'o', "FireCrystal",    "The Bonehoard: a fire crystal" },
   { "watercrystal",  4,  'o', "WaterCrystal",   "The Bonehoard: a water crystal" },
   { "earthcrystal",  3,  'o', "EarthCrystal",   "Cragscleft: an earth crystal" },
   { "aircrystal",    12, 'o', "AirCrystal",     "Escape!: an air crystal" },
   { "talisman",      9,  'o', "FireTalisman",   "The Lost City: the Talisman of Fire" },
   { "watertalisman", 17, 'o', "H2OTalisman",    "Song of the Caverns: the Talisman of Water" },
   { "airtalisman",   10, 'o', "AirTalisman",    "Undercover: the Talisman of Air" },
   { "earthtalisman", 11, 'o', "EarthTalisman",  "Return to the Cathedral: the Talisman of Earth" },
   { "portal",        14, 'o', "MawPortal",      "The Maw of Chaos: the Trickster's portal" },
   { "eye",           7,  'o', "TheEye",         "The Haunted Cathedral: the Eye" },
   { "gem",           9,  'o', "LC_Gem",         "The Lost City: its gems" },
   { "arc",           3,  'o', "BigZapArc",      "Cragscleft: the electric arc" },
   { "lamp",          3,  'o', "HangSpotFlush",  "Cragscleft: a flickering lamp" },
   { "torch",         2,  'o', "torch",          "Lord Bafford's Manor: a wall torch (its flicker)" },
   { "water",         2,  't', "waterhw\\",      "water (any mission: rt_test water,n)" },
   // Thief II: its own surfaces (the material table's Thief II rules)
   { "marble",        7,  't', "mbfloor\\",          "First City Bank and Trust: marble floors", TRUE },
   { "parquet",       9,  't', "wdfloor\\",          "Blackmail: parquet floors", TRUE },
   { "wallpaper",     9,  't', "vicm09\\wall",       "Blackmail: damask wallpaper", TRUE },
   { "columns",       9,  't', "vic61co",             "Blackmail: marble columns", TRUE },
   { "solwin",        9,  't', "vicwood\\solwin",     "Blackmail: the mansion's windows (lit panes glow)", TRUE },
   { "saintglass",    9,  't', "rescor_2\\stain",     "Blackmail: stained glass", TRUE },
   { "mechglass",     6,  't', "stainglass\\",        "Eavesdropping: the Mechanists' stained glass", TRUE },
   { "bankwindows",   7,  't', "civicb2\\awin",       "First City Bank and Trust: the city's windows (lit panes glow)", TRUE },
   { "ceiling",       7,  't', "ceilpain\\",          "First City Bank and Trust: painted ceilings", TRUE },
   { "hothouse",      7,  't', "rescor_1\\hothou",    "First City Bank and Trust: hothouse glass", TRUE },
   { "decowindows",   11, 't', "artdmisc\\adwin",     "Life of the Party: Art Deco windows", TRUE },
   { "machines",      16, 't', "mech\\gwal",          "Sabotage at Soulforge: the Mechanists' machinery (painted iron)", TRUE },
};

static const sRtTestSite* gRtTestPending = NULL;
static int gRtTestPendingIndex = 1;
static int gRtTestPendingFrames = 0;

static BOOL rt_test_target(const sRtTestSite* site, int index, mxs_vector* target, mxs_vector* normal, int* count)
{
   mx_mk_vec(normal, 0.0f, 0.0f, 1.0f);
   int n = 0;
   BOOL found = FALSE;
   *count = 0;
   if (site->kind == 'o')
   {
      AutoAppIPtr_(ObjectSystem, pObjectSystem);
      AutoAppIPtr(TraitManager);
      AutoAppIPtr(ContainSys);
      IObjectQuery* objects = pObjectSystem->Iter(kObjectConcrete);
      for (; !objects->Done(); objects->Next())
      {
         ObjID object = objects->Object();
         ObjID arch = pTraitManager->GetArchetype(object);
         const char* archName = arch ? pObjectSystem->GetName(arch) : NULL;
         if (!archName || _stricmp(archName, site->match))
            continue;
         if (pContainSys->GetContainer(object) != OBJ_NULL)
            continue;
         mxs_vector* position = ObjPosGetLocVector(object);
         if (!position)
            continue;
         ++n;
         if (n == index)
         {
            *target = *position;
            found = TRUE;
         }
      }
      objects->Release();
   }
   else
   {
      for (int c = 0; c < wr_num_cells; ++c)
      {
         PortalCell* cell = WR_CELL(c);
         if (!cell || !cell->render_list)
            continue;
         int voff = 0;
         for (int p = 0; p < cell->num_polys; ++p)
         {
            const int nv = cell->poly_list[p].num_vertices;
            if (p < cell->num_render_polys)
            {
               const int texture = cell->render_list[p].texture_id;
               IRes* resource = (texture > 0 && texture < TEXMEM_MAX) ? texmemGetHandle(texture) : NULL;
               char* canonical = NULL;
               if (resource)
                  IRes_GetCanonPathName(resource, &canonical);
               if (canonical)
               {
                  for (char* ch = canonical; *ch; ++ch)
                     *ch = (char)tolower((unsigned char)*ch);
                  char want[64];
                  _snprintf(want, sizeof(want) - 1, "%s", site->match);
                  want[sizeof(want) - 1] = '\0';
                  for (char* ch = want; *ch; ++ch)
                     *ch = (char)tolower((unsigned char)*ch);
                  if (strstr(canonical, want))
                  {
                     ++n;
                     if (getenv("DBG_SITES") && index == 1)
                     {
                        mxs_vector* v0 = &cell->vpool[cell->vertex_list[voff]];
                        fprintf(stderr, "DBGSITE %s cell %d at %.0f %.0f %.0f\n", canonical, c, v0->x, v0->y, v0->z);
                     }
                     // (one face in each ten: a wall or a river is many faces)
                     if (n == 1 + (index - 1) * 10)
                     {
                        mxs_vector sum = { 0, 0, 0 };
                        for (int k = 0; k < nv; ++k)
                        {
                           mxs_vector* v = &cell->vpool[cell->vertex_list[voff + k]];
                           sum.x += v->x; sum.y += v->y; sum.z += v->z;
                        }
                        mx_scale_vec(target, &sum, 1.0f / nv);
                        *normal = cell->plane_list[cell->poly_list[p].planeid].normal;
                        // (its normal turned toward the cell the face belongs to:
                        // the side it is seen from)
                        mxs_vector probe = *target;
                        mx_scale_addeq_vec(&probe, normal, 0.5f);
                        Location probeLoc;
                        MakeLocationFromVector(&probeLoc, &probe);
                        if (CellFromLoc(&probeLoc) != c)
                           mx_scaleeq_vec(normal, -1.0f);
                        found = TRUE;
                     }
                  }
                  free(canonical);
               }
            }
            voff += nv;
         }
      }
      n = (n + 9) / 10;
   }
   *count = n;
   return found;
}

// a place to stand a little way from it, on a floor, with nothing between
// (1 placed, 0 none found there, -1 none of them in the mission at all)
static int rt_test_spot(const sRtTestSite* site, int index, int* count, BOOL lastTry)
{
   mxs_vector target;
   mxs_vector normal;
   *count = 0;
   if (!rt_test_target(site, index, &target, &normal, count))
      return -1;
   const BOOL overLiquid = site->kind == 't' && strstr(site->match, "waterhw");
   static const float radii[] = { 8.0f, 11.0f, 6.0f, 14.0f, 4.0f };
   // (a wall's or floor's face: from a little way out of it)
   mxs_vector from = target;
   if (site->kind == 't')
      mx_scale_addeq_vec(&from, &normal, overLiquid ? 4.0f : 2.0f);
   else
      from.z += 1.0f;
   Location fromLoc;
   MakeLocationFromVector(&fromLoc, &from);
   for (int r = 0; r < (int)(sizeof(radii) / sizeof(radii[0])); ++r)
      for (int d = 0; d < 8; ++d)
      {
         const float a = d * 3.14159265f / 4.0f;
         mxs_vector spot = from;
         spot.x += radii[r] * cosf(a);
         spot.y += radii[r] * sinf(a);
         Location spotLoc, hit;
         MakeLocationFromVector(&spotLoc, &spot);
         if (CellFromLoc(&spotLoc) == CELL_INVALID)
            continue;
         if (!PortalRaycast(&fromLoc, &spotLoc, &hit, 0))
            continue;   // (a wall between)
         mxs_vector below = spot;
         below.z -= 30.0f;
         Location belowLoc;
         MakeLocationFromVector(&belowLoc, &below);
         if (PortalRaycast(&spotLoc, &belowLoc, &hit, 0))
            continue;   // (no floor under it)
         if (overLiquid && hit.vec.z < target.z + 0.5f)
            continue;   // (the lava itself)
         mxs_vector stand = hit.vec;
         stand.z += 3.5f;
         const float heading = atan2f(target.y - stand.y, target.x - stand.x) * 180.0f / 3.14159265f;
         place_player(&stand, heading);
         console_message("%s (%d of %d): at %.0f %.0f %.0f.", site->what, index, *count,
                         target.x, target.y, target.z);
         return 1;
      }
   if (!lastTry)
      return 0;
   // (nowhere to stand found: over it, flying)
   mxs_vector over = target;
   over.z += 5.0f;
   char on[] = "on";
   console_flying(on);
   place_player(&over, 0.0f);
   console_message("%s (%d of %d): over it, flying (flying off to land).", site->what, index, *count);
   return 1;
}

// the one asked for, or the next with somewhere to stand
static void rt_test_place(const sRtTestSite* site, int index)
{
   int count = 0;
   const int got = rt_test_spot(site, index, &count, FALSE);
   if (got == 1)
      return;
   if (got < 0)
   {
      if (count)
         console_message("%s: there are %d of them here (rt_test %s 1..%d).", site->what, count, site->name, count);
      else
         console_message("%s: none found in this mission.", site->what);
      return;
   }
   for (int k = 1; k < count && k < 40; ++k)
   {
      int c = 0;
      if (rt_test_spot(site, (index - 1 + k) % count + 1, &c, FALSE) == 1)
         return;
   }
   rt_test_spot(site, index, &count, TRUE);
}

static void console_rt_test(char* value)
{
   char name[64] = "";
   int index = 1;
   if (value)
      sscanf(value, "%63s %d", name, &index);
   if (index < 1)
      index = 1;
   if (!name[0])
   {
      FILE* log = fopen("thief-console.log", "a");
      if (log)
         fprintf(log, "\nRay tracing test sites (rt_test <name> [number]):\n");
      for (int i = 0; i < (int)(sizeof(gRtTestSites) / sizeof(gRtTestSites[0])); ++i)
      {
         mprintf("%-14s %s (%s mission %d)\n", gRtTestSites[i].name, gRtTestSites[i].what,
                 gRtTestSites[i].t2 ? "Thief II" : "Thief Gold", gRtTestSites[i].mission);
         if (log)
            fprintf(log, "%-14s %s (%s mission %d)\n", gRtTestSites[i].name, gRtTestSites[i].what,
                    gRtTestSites[i].t2 ? "Thief II" : "Thief Gold", gRtTestSites[i].mission);
      }
      if (log)
         fclose(log);
      console_message("rt_test <name> [number]: lava, elemental, firemage, priest, firearrow, flash, mine, "
                      "gasmine, gasarrow, moss, coals, watercrystal, talisman, portal, eye, gem, arc...; Thief II: marble, "
                      "parquet, wallpaper, columns, solwin, saintglass, mechglass, bankwindows, ceiling, hothouse, "
                      "decowindows, machines (all in thief-console.log)");
      return;
   }
   const sRtTestSite* site = NULL;
   for (int i = 0; i < (int)(sizeof(gRtTestSites) / sizeof(gRtTestSites[0])); ++i)
      if (!_stricmp(name, gRtTestSites[i].name))
         site = &gRtTestSites[i];
   if (!site)
   {
      console_message("No test site %s (rt_test alone lists them).", name);
      return;
   }
   // (a Thief II site in Thief II only, a Thief Gold one in Thief Gold: the
   // missions are numbered alike)
   const BOOL playingT2 = _stricmp(DarkContentProfile(), "thief2") == 0;
   if (site->t2 != playingT2)
   {
      console_message("%s is a %s test site: start %s for it.", site->name, site->t2 ? "Thief II" : "Thief Gold",
                      site->t2 ? "Thief II" : "Thief Gold");
      return;
   }
   const sMissionData* mission = GetMissionData();
   if (mission && mission->num == site->mission)
   {
      rt_test_place(site, index);
      return;
   }
   // the mission first: there once it has loaded
   gRtTestPending = site;
   gRtTestPendingIndex = index;
   gRtTestPendingFrames = 0;
   char number[16];
   _snprintf(number, sizeof(number), "%d", site->mission);
   console_message("%s: opening mission %d...", site->what, site->mission);
   console_open_mission(number);
}

static void rt_test_frame(void)
{
   // (rt_test=<name> on the command line: once the mission is in)
   static BOOL s_startTried = FALSE;
   if (!s_startTried && PlayerObjectExists() && wr_num_cells > 0)
   {
      char start[80];
      s_startTried = TRUE;
      if (config_get_raw("rt_test", start, sizeof(start)))
      {
         start[sizeof(start) - 1] = '\0';
         for (char* ch = start; *ch; ++ch)
            if (*ch == ',')
               *ch = ' ';
         // (a test run: the player can't be killed while it looks round)
         gConsoleImmune = TRUE;
         console_rt_test(start);
      }
   }
   // (DARK_TEST_AT="x y z heading pitch": the player set there, the view
   // tipped by pitch degrees, down positive, 20 frames in -- for a capture)
   {
      static int s_atFrames = 0;
      const char* at = getenv("DARK_TEST_AT");
      float x, y, z, h = 0.0f, pitch = 0.0f;
      if (at && PlayerObjectExists() && wr_num_cells > 0 && ++s_atFrames >= 20 && s_atFrames <= 22 &&
          sscanf(at, "%f %f %f %f %f", &x, &y, &z, &h, &pitch) >= 3)
      {
         mxs_vector pos;
         mx_mk_vec(&pos, x, y, z);
         mxs_angvec fac;
         fac.tx = 0;
         fac.ty = (mxs_ang)(int)(pitch * 65536.0f / 360.0f);
         fac.tz = (mxs_ang)(int)(h * 65536.0f / 360.0f);
         AutoAppIPtr(GameTools);
         pGameTools->TeleportObject(PlayerObject(), &pos, &fac, OBJ_NULL);
         if (PlayerCamera())
         {
            mxs_angvec cam = fac;
            CameraSetLocation(PlayerCamera(), &pos, &cam);
         }
      }
   }
   if (!gRtTestPending || !PlayerObjectExists() || wr_num_cells <= 0)
      return;
   const sMissionData* mission = GetMissionData();
   if (!mission || mission->num != gRtTestPending->mission)
      return;
   // (a few frames in: the player set down by the mission's start)
   if (++gRtTestPendingFrames < 20)
      return;
   const sRtTestSite* site = gRtTestPending;
   gRtTestPending = NULL;
   rt_test_place(site, gRtTestPendingIndex);
}

static void console_list_scripts(void)
{
   FILE* log = fopen("thief-console.log", "a");
   int count = 0;
   tScrIter iterator;
   const sScrClassDesc* script;

   AutoAppIPtr(ScriptMan);
   script = pScriptMan->GetFirstClass(&iterator);
   if (log)
      fprintf(log, "\nLoaded script classes:\n");

   while (script)
   {
      mprintf("%s (%s)\n", script->pszClass,
              script->pszModule ? script->pszModule : "unknown module");
      if (log)
         fprintf(log, "%s (%s)\n", script->pszClass,
                 script->pszModule ? script->pszModule : "unknown module");
      ++count;
      script = pScriptMan->GetNextClass(&iterator);
   }
   pScriptMan->EndClassIter(&iterator);

   if (log)
      fclose(log);
   console_message("Listed %d scripts in thief-console.log.", count);
}

static void console_debug_scripts(char* value)
{
   int state = console_on_off(value, ScriptDebugIsEnabled());
   if (state < 0)
   {
      console_message("Usage: debug_scripts [on/off]");
      return;
   }
   ScriptDebugSetEnabled(state);
   console_message("Script logging %s%s", state ? "on: " : "off.",
                   state ? "script-debug.log" : "");
}

static Command thief_console_commands[] =
{
   { "open_mission", FUNC_STRING, console_open_mission,  "open_mission [number/shortname]" },
   { "list_missions", FUNC_VOID,  console_list_missions, "list installed missions" },
   { "immunity",     FUNC_STRING, console_immunity,      "immunity [on/off]" },
   { "flying",       FUNC_STRING, console_flying,        "flying [on/off]" },
   { "player_physics", FUNC_STRING, console_player_physics, "player_physics [on/off]" },
   { "invisible",    FUNC_STRING, console_invisible,     "invisible [on/off]" },
   { "reticle",      FUNC_STRING, console_reticle,       "reticle [on/off]" },
   { "reticle_info", FUNC_STRING, console_retinfo,       "reticle_info [on/off], or report once" },
   { "audit_textures", FUNC_STRING, console_texture_audit, "audit_textures [output file]" },
   { "list_scripts", FUNC_VOID,   console_list_scripts,  "list loaded script classes" },
   { "debug_scripts", FUNC_STRING, console_debug_scripts, "debug_scripts [on/off]" },
   { "god",          FUNC_STRING, console_god,           "god [on/off]: no damage" },
   { "noclip",       FUNC_STRING, console_noclip,        "noclip [on/off]: fly through walls" },
   { "teleport",     FUNC_STRING, console_teleport,      "teleport x y z [heading]" },
   { "whereami",     FUNC_VOID,   console_whereami,      "where the player is (for teleport)" },
   { "rt_test",      FUNC_STRING, console_rt_test,       "rt_test [name] [number]: go to a ray tracing test site" },
};

#endif // THIEF2_GAME


BOOL DarkConsoleIsImmune(void)
{
#ifdef THIEF2_GAME
   return gConsoleImmune;
#else
   return FALSE;
#endif
}

BOOL DarkConsoleReticleEnabled(void)
{
#ifdef THIEF2_GAME
   return gConsoleReticle;
#else
   return FALSE;
#endif
}

static Command drk_ui_keys[] =
{
   { "toggle_overlay",  FUNC_INT, drkgame_OverlayToggle, "takes which to toggle" },
   { "dark_version",  FUNC_VOID, do_version, "Display version in game mode." },
   { "win_mission", FUNC_VOID, win_mission, "Win the mission", HK_GAME_MODE },
   { "pick_report", FUNC_VOID, pick_report, "What near you can be picked up or used, and why the rest cannot (thief.log)", HK_GAME_MODE },
   { "die", FUNC_VOID, die, "Kill the player", HK_GAME_MODE },
};

#ifndef SHIP
// none defined presently, and can't have empty static structure - so if 0 it out
static Command drk_debug_keys[] =
{
   { "fixup_player",  FUNC_VOID, fixup_player, "Make a player starting point based on OldPlayer" },

};
#define DebugKeys() COMMANDS(drk_debug_keys,HK_ALL)
#else  // SHIP
#define DebugKeys() 
#endif // SHIP

////////////////////////////////////////////////////////////
// SIM MESSAGE HANDLER
// 

static void sim_msg(const sDispatchMsg* msg, const sDispatchListenerDesc* )
{
   switch (msg->kind)
   {
      case kSimInit: 
         DarkStatInitMission();
         break; 

      case kSimTerm:
         DarkStatFinishMission();
         break;
   }
}

static sDispatchListenerDesc sim_listen = 
{
   &LOOPID_DarkSim,     // my guid
   kSimInit|kSimTerm,   // interests
   sim_msg,
};

static void init_sim_msg()
{
   AutoAppIPtr_(SimManager,pSimMan); 
   pSimMan->Listen(&sim_listen); 
}

/////////////////////////////////////////////////
//game mode script message handlers
/////////////////////////////////////////////////

static void DarkScriptChangeMode(boolean resuming, boolean suspending)
{

   AutoAppIPtr_(ObjectSystem,ObjSys);    
   AutoAppIPtr(ScriptMan);
         
   // Send start to all concrete objects!  Yum!         
   cAutoIPtr<IObjectQuery> query ( ObjSys->Iter(kObjectConcrete));             
   for (; !query->Done(); query->Next())            
   {               
      sDarkGameModeScrMsg msg(query->Object(),resuming,suspending);                  
      pScriptMan->SendMessage(&msg);               
   }      
}


////////////////////////////////////////////////////////////
// CONTAINS LISTENER 
//

static BOOL contain_CB(eContainsEvent ev, ObjID outer, ObjID inner, eContainType , ContainCBData )
{
   switch(ev)
   {
      case kContainRemove:
         ObjSetHasRefs(inner,TRUE);
         if (ObjIsParticleGroup(inner))
            ObjParticleSetActive(inner, TRUE);
         break;
      case kContainAdd:
         ObjSetHasRefs(inner,FALSE); 
         PhysDeregisterModel(inner);
         ObjForceReref(inner);
         if (ObjIsParticleGroup(inner))
            ObjParticleSetActive(inner, FALSE);
         break; 

      case kContainCombine:
	 //if not autoequip, don't refresh view on pickup.
	 if (atof(g_pInputBinder->ProcessCmd("echo $auto_equip"))!=0.0)
	   InvUIRefreshObj(outer); 
         break; 
   }
   return TRUE; 
}

static void setup_contain_CB(void)
{
   AutoAppIPtr(ContainSys);
   pContainSys->Listen(OBJ_NULL,contain_CB,NULL); 
}

////////////////////////////////////////////////////////////
// PLAYER CREATION CALLBACK
//

static void player_create_CB(ePlayerEvent event, ObjID player)
{
   switch (event)
   {
      case kPlayerCreate:
      {
         char buf[80];
         // @TODO: get rid of this
         if (config_get_raw("player_model",buf,sizeof(buf)))
         {
            buf[sizeof(buf)-1] = '\0';
            ObjSetModelName(player,buf);
         }

         PlayerCbllmCreate(); // creates "lower brain" and body
         PhysCreateDefaultPlayer(player);
      }
      break;

      case kPlayerLoad:
         PlayerCbllmCreate(); // creates "lower brain" and body
         break; 

      case kPlayerDestroy:
         PlayerCbllmDestroy(); 
         break; 
   }
}


// Look through the playerfactory links on the level. Ideally, we find
// a link whose data is this player's playernum. If not, we use some other
// link as a default.
static ObjID player_factory_CB(void)
{
   AutoAppIPtr_(LinkManager,pLinkMan);
   cAutoIPtr<IRelation> pRel ( pLinkMan->GetRelationNamed("PlayerFactory") );
   
   ulong myPlayerNum = 0;
#ifdef NEW_NETWORK_ENABLED
   // If this is a multiplayer-capable game, then find our player number.
   // If not, then there's probably only a single PlayerFactory link anyway.
   AutoAppIPtr(NetManager);
   if (pNetManager->IsNetworkGame()) {
      myPlayerNum = pNetManager->MyPlayerNum();
   } else {
      myPlayerNum = 0;
   }
#endif
   
   // LinkID id = pRel->GetSingleLink(LINKOBJ_WILDCARD,LINKOBJ_WILDCARD); 
   LinkID defaultFactory = LINKID_NULL;
   LinkID id = LINKID_NULL;
   ILinkQuery *pQuery = pRel->Query(LINKOBJ_WILDCARD,LINKOBJ_WILDCARD);
   if (pQuery == NULL)
      return OBJ_NULL;

   // Run through the PlayerFactory links, and see if any of them work
   for ( ; (!pQuery->Done()) && (id == LINKID_NULL); pQuery->Next()) 
   {
      int *factoryPtr = (int *) pQuery->Data();
      if (factoryPtr == NULL) {
         // It's an old factory with no player num; use it as the
         // default
         defaultFactory = pQuery->ID();
      } else {
         int factoryNum = *factoryPtr;
         if (factoryNum == myPlayerNum) {
            // Got the right one
            id = pQuery->ID();
         } else if (defaultFactory == LINKID_NULL) {
            // We don't have any default yet, so try this one
            defaultFactory = pQuery->ID();
         }
      }
   }

   SafeRelease(pQuery);

   if (id == LINKID_NULL) {
      // We didn't find an appropriate one, so fall back on a default
      if (defaultFactory == LINKID_NULL) {
         // There aren't *any* factories on this level!
         return OBJ_NULL;
      } else {
         id = defaultFactory;
      }
   }

   sLink link; 
   pRel->Get(id,&link); 
   return link.source; 
}

static void setup_player_CB()
{
   PlayerCbllmInit();
   HookPlayerCreate(player_create_CB);
   HookPlayerFactory(player_factory_CB); 
}

////////////////////////////////////////////////////////////
// GAME SCREEN MODE CONSTRAINT CB
//

static void gamescreen_cb(sScrnMode* mode)
{
   if (!(mode->valid_fields & kScrnModeFlagsValid))
   {
      mode->flags = kScrnModeFullScreen|kScrnMode2dDriver|kScrnMode3dDriver; 
      mode->valid_fields |= kScrnModeFlagsValid;
   }

   mode->bitdepth = 16; // always 16 bit

   mode->valid_fields |= kScrnModeBitDepthValid; 

}

////////////////////////////////////////
// Init culpability
struct sCulpRelations
{
   const char* name; 
   ulong flags; 
}; 

static sCulpRelations culp_rels[] = 
{
   {"Contains", 0 }, 
   { "~Firer", kCulpTransitive},
   { "CurWeapon", 0 }, 
}; 

#define NUM_CULP_RELS (sizeof(culp_rels)/sizeof(culp_rels[0]))

// Set up culpability relations for dark
static void dark_init_culpability()
{
   // set up culpability listeners
   AutoAppIPtr_(LinkManager,pLinkMan); 
   for (int i = 0; i < NUM_CULP_RELS; i++)
   {
      sCulpRelations& rel = culp_rels[i]; 
      cAutoIPtr<IRelation> pRel = pLinkMan->GetRelationNamed(rel.name); 
      AddCulpabilityRelation(pRel,rel.flags); 
   }
}

// Init the Dark-specific game tools.
void DarkToolsInit(void)
{
   IGameTools* pGameTools = AppGetObj(IGameTools);
   pGameTools->SetIsToGameModeGUIDCallback(DarkIsToGameModeGUID);
   SafeRelease(pGameTools);
}

//////////////////////////////////////////////////////////////
// ONE-TIME APP INIT/TERM
//

void dark_init_game(void)
{
   COMMANDS(drk_ui_keys,HK_GAME_MODE);
#ifdef THIEF2_GAME
   COMMANDS(thief_console_commands,HK_GAME_MODE);
#endif
   DebugKeys();

   config_get_int("drkgame_overlay",&master_overlay);

   // @TODO: perhaps there should be a good runtime way of figuring 
   // out how to start in editor 

#ifdef EDITOR
   BOOL start_metagame = config_is_defined("start_metagame")
      || config_is_defined("play"); 
#else
   BOOL start_metagame = TRUE;
#endif 

   // set the memory allocation cap
   sAllocLimits allocLimits;
   AllocGetLimits(&allocLimits);
   int memoryCap = (int)((allocLimits.allocCap > DEFAULT_MEMORY_CAP) ? allocLimits.allocCap : DEFAULT_MEMORY_CAP);   // quick kids!  lets put on our memory caps!
   if (config_is_defined("memory_cap"))
      config_get_int( "memory_cap", &memoryCap );
   AllocSetAllocCap( (size_t)memoryCap );

   ConstrainGameScreenMode(gamescreen_cb); 

   // This needs to come very early
   // to get called before 16 bit images are loaded
   DarkColorInit();

   MetaGameInit();
   MissionLoopInit(); 

   if (start_metagame)
      gPrimordialMode = (sLoopInstantiator*)DescribeMissionLoopMode(); 
   
   init_sim_msg(); 
   setup_contain_CB(); 
   InitDarkReactions();
   DarkInitLinks();
   DarkInitProps();
   drkInvInit();
   DarkCreaturesInit();
   PickLockInit();
   BeltLinkInit();
   AltLinkInit();
   BowInit(); 
   BodyCarryInit();
   DrkPowerupInit();
   InvUIInit(); 
   setup_player_CB();
   DarkSoundInit(); 
   BreathSimInit(); 
   DarkCombatInit(); 
//new gun init code
   BaseGunDescPropertyInit();
   AIGunDescPropertyInit();
   GunStatePropertyInit();
   ProjectileLinksInit();
   ProjectilePropertyInit();
   GunFlashInit();
   GunProjectileInit();
//wow,thats a lot for just guns AMSD
   DarkLootInit();
   init_fixture_prop();
   DebriefInit(); 
   MissionDataInit(); 
   MapSourceInfoInit();
   DarkAutomapInit(); 
   LoadoutInit(); 
   DarkDifficultyInit(); 
   DarkMessageInit(); 
   DarkAIInit();
   DarkBookInit(); 
   DarkVoiceOverInit(); 
   DarkMenusInit(); 
   if (DarkContentShowPicker())
      gPrimordialMode = (sLoopInstantiator*)DescribeContentMenuMode();
   DarkSaveGameInit(); 
   DarkSaveInitUI();
   DarkReportInit();
   DarkStatInit();
   dark_init_culpability();
   SetGameIBVarsFunc (InitDarkIBVars);
   DarkToolsInit();
}

void dark_term_game(void)
{
   PickLockTerm();
   BeltLinkTerm();
   AltLinkTerm();
   BowTerm();
   BodyCarryTerm();
   DrkPowerupTerm();
   InvUITerm(); 
   DarkSoundTerm(); 
   BreathSimTerm(); 
   DarkCombatTerm();
//releasing the gun stuff, although they really should have their own
//functions... 
   SafeRelease(g_baseGunDescProperty);
   SafeRelease(g_aiGunDescProperty);
   SafeRelease(g_pGunStateProperty);
   ProjectileLinksTerm();
   SafeRelease(g_pProjectileProperty);
   GunFlashTerm();
   GunProjectileTerm();
// Guns released.
   DarkLootTerm(); 
   term_fixture_prop();
   DebriefTerm(); 
   MissionDataTerm(); 
   MapSourceInfoTerm();
   DarkAutomapTerm(); 
   LoadoutTerm(); 
   MetaGameTerm(); 
   DarkDifficultyTerm(); 
   DarkMessageTerm(); 
   DarkCreaturesTerm();
   MissionLoopTerm(); 
   DarkAITerm();
   DarkBookTerm(); 
   DarkVoiceOverTerm(); 
   DarkMenusTerm(); 
   DarkSaveGameTerm(); 
   DarkSaveTermUI();
   DarkReportTerm();
   DarkStatTerm();
}


