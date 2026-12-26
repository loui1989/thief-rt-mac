/*
@Copyright Looking Glass Studios, Inc.
1996,1997,1998,1999,2000 Unpublished Work.
*/

///////////////////////////////////////////////////////////////////////////////
// $Header: r:/t2repos/thief2/src/physics/phclimb.h,v 1.5 2000/01/29 13:32:37 adurant Exp $
//
// Physics Climbing API
//
#pragma once

#ifndef __PHCLIMB_H
#define __PHCLIMB_H

#include <matrixs.h>
#include <objtype.h>

#ifdef __cplusplus
class cPhysModel;
#else
typedef void cPhysModel;
#endif

EXTERN BOOL PhysObjIsClimbing(ObjID objID);
EXTERN BOOL PhysObjIsMantling(ObjID objID);

EXTERN void BreakClimb(ObjID objID, BOOL jumping, BOOL jump_thru);
EXTERN BOOL CheckClimb(ObjID objID);

EXTERN void BreakMantle(ObjID objID);
// before BreakMantle: where the climbing player met what breaks the climb
EXTERN BOOL MantleAsBefore();
EXTERN void MantleMetSomething(ObjID objID, const mxs_vector *at);
EXTERN BOOL CheckMantle(ObjID objID);
// a ladder: an object with climbable sides (phmodobb)
EXTERN BOOL PhysObjIsLadder(ObjID objID);
// the player mantling passes this object (the one it climbs onto, a ladder)
EXTERN BOOL PhysMantleIgnores(ObjID mantler, ObjID other);
// its physics model's parts, where they are and how big (the inspector's)
EXTERN int PhysDescribeHitboxes(ObjID objID, char *buf, int size);

EXTERN void UpdateMantling(cPhysModel *pModel, mxs_real dt);

EXTERN void GetClimbingDir(ObjID objID, mxs_vector *dir);


#endif
