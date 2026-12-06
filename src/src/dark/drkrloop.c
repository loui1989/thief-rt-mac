/*
@Copyright Looking Glass Studios, Inc.
1996,1997,1998,1999,2000 Unpublished Work.
*/

// $Header: r:/t2repos/thief2/src/dark/drkrloop.c,v 1.11 2000/02/19 12:27:25 toml Exp $

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <lg.h>
#include <loopapi.h>

#include <objsys.h>
#include <osysbase.h>
#include <objquery.h>
#include <appsfx.h>

#include <dispbase.h>  
#include <loopmsg.h>
#include <bugterm.h>
#include <cmdterm.h>

#include <simloop.h>
#include <simflags.h>
#include <simstate.h>
#include <rendobj.h>
#include <rendloop.h> 
#include <scrnloop.h>
#include <objloop.h>

#include <drkloop.h>
#include <drkgame.h>
#include <drkrend.h>
#include <mnumprop.h>
#include <drkinvui.h>
#include <command.h>
#ifdef DARK_RT
#include <render_rt.h>
#endif
#include <doorphys.h>
#include <mprintf.h>
#include <plyrmode.h>
#include <playrobj.h>
#include <objpos.h>
#include <wrtype.h>
#include <physapi.h>
#include <osysbase.h>
#include <objedit.h>
#include <math.h>
#include <unistd.h>
#include <drksave.h>
#include <memall.h>
#include <dbmem.h>   // must be last header! 


/////////////////////////////////////////////////////////////
// DARK RENDERER LOOP CLIENT
////////////////////////////////////////////////////////////

//////////////////
// CONSTANTS
//
// These are just here to separate out boiler-plate code and leave it untouched
//


#define MY_FACTORY DarkRenderLoopFactory
#define MY_GUID   LOOPID_DarkRender

// My context data
typedef void Context;

// My state
typedef struct _StateRecord
{
   Context* context; // a pointer to the context data I got.
   // State fields go here
} StateRecord;

////////////////////////////////////////
//
// LOOP/DISPATCH callback
// Here's where we do the dirty work.
//

static eLoopMessageResult LGAPI _LoopFunc(void* data, eLoopMessage msg, tLoopMessageData hdata)
{
   // useful stuff for most clients
   eLoopMessageResult result = kLoopDispatchContinue; 
   StateRecord* state = (StateRecord*)data;
   LoopMsg info;

   info.raw = hdata; 

   switch(msg)
   {
      case kMsgEnterMode:
         break;
      case kMsgExitMode:
         break;

      case kMsgNormalFrame:
      {
         // (testing: DARK_TEST_TELEPORT="x y z heading" -- feet, as whereami
         // gives them -- puts the player there a second into the game; or
         // "frame:x y z heading;frame:x y z heading..." at those frames)
         static int s_testFrames = 0;
         const char *where = getenv("DARK_TEST_TELEPORT");
         ++s_testFrames;
         if (where)
         {
            const char *p = where;
            while (*p)
            {
               char command[160];
               int at = 30, n = 0;
               const char *end = strchr(p, ';');
               size_t len = end ? (size_t)(end - p) : strlen(p);
               char part[128];
               if (len >= sizeof(part)) len = sizeof(part) - 1;
               memcpy(part, p, len);
               part[len] = 0;
               if (strchr(part, ':') && sscanf(part, "%d:%n", &at, &n) == 1)
                  memmove(part, part + n, strlen(part + n) + 1);
               if (at == s_testFrames)
               {
                  snprintf(command, sizeof(command), "teleport %s", part);
                  CommandExecute(command);
               }
               p += len;
               if (*p == ';') ++p;
            }
         }
         // (and DARK_TEST_DOOR="frame:door;frame:door...": that door made to
         // open, or to close if it is open, as a frob does)
         where = getenv("DARK_TEST_DOOR");
         if (where)
         {
            const char *p = where;
            while (*p)
            {
               int at = 0, door = 0;
               if (sscanf(p, "%d:%d", &at, &door) == 2 && at == s_testFrames && IsDoor(door))
                  DoorPhysActivate(door, GetDoorStatus(door) == kDoorClosed ? DOORPHYS_OPEN : DOORPHYS_CLOSE);
               p = strchr(p, ';');
               if (!p) break;
               ++p;
            }
         }
         // (and DARK_TEST_LOAD="frame:file": that saved game loaded then)
         where = getenv("DARK_TEST_LOAD");
         if (where)
         {
            int at = 0, n = 0;
            if (sscanf(where, "%d:%n", &at, &n) == 1 && at == s_testFrames)
               mprintf("Test load: %s: %ld\n", where + n, DarkQuickLoadGameFile(where + n));
         }
         // (and DARK_TEST_HITCH="from:to:ms": frames that long, from that
         // frame to that one -- a slow frame's long physics step)
         where = getenv("DARK_TEST_HITCH");
         if (where)
         {
            int from = 0, to = 0, ms = 0;
            if (sscanf(where, "%d:%d:%d", &from, &to, &ms) == 3 && s_testFrames >= from && s_testFrames <= to)
               usleep(ms * 1000);
         }
         // (and DARK_TEST_WALK="from:to:speed;..." -- the player walking
         // forward (speed 1, 2 running, -1 back) from that frame to that one,
         // where he is every 5 frames in the log: a step he sticks at shows)
         where = getenv("DARK_TEST_WALK");
         if (where)
         {
            const char *p = where;
            while (*p)
            {
               int from = 0, to = 0;
               float speed = 1.0f;
               char crouch = 0;   // ("from:to:speedc": crouched)
               if (sscanf(p, "%d:%d:%f%c", &from, &to, &speed, &crouch) >= 2)
               {
                  if (s_testFrames == from)
                  {
                     if (crouch == 'c')
                        SetPlayerMode(kPM_Crouch);
                     SetForwardState(speed);
                     UpdatePlayerSpeed();
                  }
                  if (s_testFrames == to)
                  {
                     SetForwardState(0.0f);
                     UpdatePlayerSpeed();
                     if (crouch == 'c')
                        SetPlayerMode(kPM_Stand);
                  }
                  if (s_testFrames >= from && s_testFrames <= to + 30 && (s_testFrames - from) % 5 == 0 &&
                      PlayerObjectExists())
                  {
                     mxs_vector *pos = &ObjPosGet(PlayerObject())->loc.vec;
                     mprintf("Test walk: frame %d, the player at (%.2f %.2f %.2f)\n", s_testFrames,
                             pos->x, pos->y, pos->z);
                     if (s_testFrames == from)
                     {
                        // (what has physics within 6 ft of him, at the start)
                        ObjID o;
                        for (o = 1; o < gMaxObjID; ++o)
                        {
                           ObjPos *op;
                           if (o == PlayerObject() || !PhysObjHasPhysics(o) || (op = ObjPosGet(o)) == NULL)
                              continue;
                           if (fabs(op->loc.vec.x - pos->x) < 6 && fabs(op->loc.vec.y - pos->y) < 9 &&
                               fabs(op->loc.vec.z - pos->z) < 6)
                              mprintf("Test walk: object %d \"%s\" with physics at (%.2f %.2f %.2f)\n", o,
                                      ObjEditName(o), op->loc.vec.x, op->loc.vec.y, op->loc.vec.z);
                        }
                     }
                  }
               }
               p = strchr(p, ';');
               if (!p) break;
               ++p;
            }
         }
      }
#ifdef DARK_RT
         // the path tracer's panel: "Skip to next mission (test)"
         if (RenderRTTakeSkipMission())
            CommandExecute("win_mission");
#endif
         if (SimStateCheckFlags(kSimRender))
         {
            dark_rend_update_frame();
            InvUIRender(info.frame->nTicks); 
         }
         // The command terminal pauses normal scene rendering, so redraw it
         // after the render clients on every loop frame. A one-shot gadget
         // draw is otherwise overwritten by the following presentation.
         cmdterm_redraw();
         break;

      case kMsgSuspendMode:
         break;
      case kMsgResumeMode:
         break;

      case kMsgAppInit:
         dark_init_object_rend();
         break;

      case kMsgAppTerm:
         dark_term_object_rend();
         rendobj_exit();
         break;   

      case kMsgEnd:
         Free(state);
         break;   
   }
   return result;
}

////////////////////////////////////////////////////////////
// Frome here on in is boiler plate code.
// Nothing need be changed.
//


// 
// Loop client factory function. 
//

static ILoopClient* LGAPI _CreateClient(sLoopClientDesc * desc, tLoopClientData data)
{
   StateRecord* state;
   // allocate space for our state, and fill out the fields
   state = (StateRecord*)Malloc(sizeof(StateRecord));
   state->context = (Context*)data;
   
   return CreateSimpleLoopClient(_LoopFunc,state,desc);
}

///////////////
// DESCRIPTOR
// 

sLoopClientDesc DarkRenderClientDesc =
{
   &MY_GUID,                           // GUID
   "Dark Rendering",                    // NAME        
   kPriorityNormal,                    // PRIORITY          
   (ulong)kMsgEnd | kMsgsMode | kMsgsFrameMid | kMsgsAppOuter,   // INTERESTS
   
   kLCF_Callback,
   _CreateClient,
   
   NO_LC_DATA,
   
   {
      {kConstrainAfter, &LOOPID_SimFinish, kMsgsFrame}, 
      {kConstrainAfter, &LOOPID_Render, kMsgsFrameMid|kMsgsAppOuter}, 
      {kConstrainAfter, &LOOPID_ObjSys, kMsgsAppOuter}, 
      {kNullConstraint} // terminator
   }
};







