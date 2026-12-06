/*
===========================================================================

Return to Castle Wolfenstein multiplayer GPL Source Code
Copyright (C) 1999-2010 id Software LLC, a ZeniMax Media company. 

This file is part of the Return to Castle Wolfenstein multiplayer GPL Source Code (RTCW MP Source Code).  

RTCW MP Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

RTCW MP Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with RTCW MP Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the RTCW MP Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the RTCW MP Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/



// cg_predict.c -- this file generates cg.predictedPlayerState by either
// interpolating between snapshots from the server or locally predicting
// ahead the client's movement.
// It also handles local physics interaction, like fragments bouncing off walls

#include "cg_local.h"

static pmove_t cg_pmove;

static int cg_numSolidEntities;
static centity_t   *cg_solidEntities[MAX_ENTITIES_IN_SNAPSHOT];
static int cg_numTriggerEntities;
static centity_t   *cg_triggerEntities[MAX_ENTITIES_IN_SNAPSHOT];

/*
====================
CG_BuildSolidList

When a new cg.snap has been set, this function builds a sublist
of the entities that are actually solid, to make for more
efficient collision detection
====================
*/
void CG_BuildSolidList( void ) {
	int i;
	centity_t   *cent;
	snapshot_t  *snap;
	entityState_t   *ent;

	cg_numSolidEntities = 0;
	cg_numTriggerEntities = 0;

	if ( cg.nextSnap && !cg.nextFrameTeleport && !cg.thisFrameTeleport ) {
		snap = cg.nextSnap;
	} else {
		snap = cg.snap;
	}

	for ( i = 0 ; i < snap->numEntities ; i++ ) {
		cent = &cg_entities[ snap->entities[ i ].number ];
		ent = &cent->currentState;

		// RF, dont clip again non-solid bmodels
		if ( cent->nextState.solid == SOLID_BMODEL && ( cent->nextState.eFlags & EF_NONSOLID_BMODEL ) ) {
			continue;
		}

		if ( ent->eType == ET_ITEM || ent->eType == ET_PUSH_TRIGGER || ent->eType == ET_TELEPORT_TRIGGER
			 || ent->eType == ET_CONCUSSIVE_TRIGGER || ent->eType == ET_OID_TRIGGER ) { // JPW NERVE
			cg_triggerEntities[cg_numTriggerEntities] = cent;
			cg_numTriggerEntities++;
			continue;
		}

		if ( cent->nextState.solid ) {
			cg_solidEntities[cg_numSolidEntities] = cent;
			cg_numSolidEntities++;
			continue;
		}
	}
}

/*
====================
CG_ClipMoveToEntities

====================
*/
static void CG_ClipMoveToEntities( const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end,
								   int skipNumber, int mask, int capsule, trace_t *tr ) {
	int i, x, zd, zu;
	trace_t trace;
	entityState_t   *ent;
	clipHandle_t cmodel;
	vec3_t bmins, bmaxs;
	vec3_t origin, angles;
	centity_t   *cent;

	for ( i = 0 ; i < cg_numSolidEntities ; i++ ) {
		cent = cg_solidEntities[ i ];
		ent = &cent->currentState;

		if ( ent->number == skipNumber ) {
			continue;
		}

		if ( ent->solid == SOLID_BMODEL ) {
			// special value for bmodel
			cmodel = trap_CM_InlineModel( ent->modelindex );
//			VectorCopy( cent->lerpAngles, angles );
			BG_EvaluateTrajectory( &cent->currentState.apos, cg.physicsTime, angles );
			BG_EvaluateTrajectory( &cent->currentState.pos, cg.physicsTime, origin );
		} else {
			// encoded bbox
			x = ( ent->solid & 255 );
			zd = ( ( ent->solid >> 8 ) & 255 );
			zu = ( ( ent->solid >> 16 ) & 255 ) - 32;

			bmins[0] = bmins[1] = -x;
			bmaxs[0] = bmaxs[1] = x;
			bmins[2] = -zd;
			bmaxs[2] = zu;

			// MrE: use bbox or capsule
			if ( ent->eFlags & EF_CAPSULE ) {
				cmodel = trap_CM_TempCapsuleModel( bmins, bmaxs );
			} else {
				cmodel = trap_CM_TempBoxModel( bmins, bmaxs );
			}
			VectorCopy( vec3_origin, angles );
			VectorCopy( cent->lerpOrigin, origin );
		}
		// MrE: use bbox of capsule
		if ( capsule ) {
			trap_CM_TransformedCapsuleTrace( &trace, start, end,
											 mins, maxs, cmodel,  mask, origin, angles );
		} else {
			trap_CM_TransformedBoxTrace( &trace, start, end,
										 mins, maxs, cmodel,  mask, origin, angles );
		}

		if ( trace.allsolid || trace.fraction < tr->fraction ) {
			trace.entityNum = ent->number;
			*tr = trace;
		} else if ( trace.startsolid ) {
			tr->startsolid = qtrue;
		}
		if ( tr->allsolid ) {
			return;
		}
	}
}

/*
================
CG_Trace
================
*/
void    CG_Trace( trace_t *result, const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end,
				  int skipNumber, int mask ) {
	trace_t t;

	trap_CM_BoxTrace( &t, start, end, mins, maxs, 0, mask );
	t.entityNum = t.fraction != 1.0 ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
	// check all other solid models
	CG_ClipMoveToEntities( start, mins, maxs, end, skipNumber, mask, qfalse, &t );

	*result = t;
}

/*
================
CG_TraceCapsule
================
*/
void    CG_TraceCapsule( trace_t *result, const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end,
						 int skipNumber, int mask ) {
	trace_t t;

	trap_CM_CapsuleTrace( &t, start, end, mins, maxs, 0, mask );
	t.entityNum = t.fraction != 1.0 ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
	// check all other solid models
	CG_ClipMoveToEntities( start, mins, maxs, end, skipNumber, mask, qtrue, &t );

	*result = t;
}

/*
================
CG_PointContents
================
*/
int     CG_PointContents( const vec3_t point, int passEntityNum ) {
	int i;
	entityState_t   *ent;
	centity_t   *cent;
	clipHandle_t cmodel;
	int contents;

	contents = trap_CM_PointContents( point, 0 );

	for ( i = 0 ; i < cg_numSolidEntities ; i++ ) {
		cent = cg_solidEntities[ i ];

		ent = &cent->currentState;

		if ( ent->number == passEntityNum ) {
			continue;
		}

		if ( ent->solid != SOLID_BMODEL ) { // special value for bmodel
			continue;
		}

		cmodel = trap_CM_InlineModel( ent->modelindex );
		if ( !cmodel ) {
			continue;
		}

		contents |= trap_CM_TransformedPointContents( point, cmodel, cent->lerpOrigin, cent->lerpAngles );
	}

	return contents;
}

/*
========================
CG_SetMG42Arcs

The turn limits PM_UpdateViewAngles applies on a mounted MG42, from the
gun in the state the view update runs on
========================
*/
static void CG_SetMG42Arcs( const playerState_t *ps, pmoveExt_t *pmext ) {
	const entityState_t *gun;

	if ( !( ps->eFlags & EF_MG42_ACTIVE ) ) {
		return;
	}
	gun = &cg_entities[ps->viewlocked_entNum].currentState;
	pmext->harc = gun->origin2[0];
	pmext->varc = gun->origin2[1];
	VectorCopy( gun->angles2, pmext->centerangles );
	pmext->centerangles[PITCH] = AngleNormalize180( pmext->centerangles[PITCH] );
	pmext->centerangles[YAW] = AngleNormalize180( pmext->centerangles[YAW] );
	pmext->centerangles[ROLL] = AngleNormalize180( pmext->centerangles[ROLL] );
}


/*
========================
CG_InterpolatePlayerState

Generates cg.predictedPlayerState by interpolating between
cg.snap->player_state and cg.nextFrame->player_state
========================
*/
static void CG_InterpolatePlayerState( qboolean grabAngles ) {
	float f;
	int i;
	playerState_t   *out;
	snapshot_t      *prev, *next;

	out = &cg.predictedPlayerState;
	prev = cg.snap;
	next = cg.nextSnap;

	*out = cg.snap->ps;

	// if we are still allowing local input, short circuit the view angles
	if ( grabAngles ) {
		usercmd_t cmd;
		int cmdNum;

		cmdNum = trap_GetCurrentCmdNumber();
		trap_GetUserCmd( cmdNum, &cmd );

		// PM_UpdateViewAngles applies the MG42 limits from cg.pmext once a
		// Pmove has run (pm set): set them from this state, as prediction does
		CG_SetMG42Arcs( out, &cg.pmext );
		PM_UpdateViewAngles( out, &cmd, CG_Trace );
	}

	// if the next frame is a teleport, we can't lerp to it
	if ( cg.nextFrameTeleport ) {
		return;
	}

	if ( !next || next->serverTime <= prev->serverTime ) {
		return;
	}

	f = (float)( cg.time - prev->serverTime ) / ( next->serverTime - prev->serverTime );

	i = next->ps.bobCycle;
	if ( i < prev->ps.bobCycle ) {
		i += 256;       // handle wraparound
	}
	out->bobCycle = prev->ps.bobCycle + f * ( i - prev->ps.bobCycle );

	for ( i = 0 ; i < 3 ; i++ ) {
		out->origin[i] = prev->ps.origin[i] + f * ( next->ps.origin[i] - prev->ps.origin[i] );
		if ( !grabAngles ) {
			out->viewangles[i] = LerpAngle(
				prev->ps.viewangles[i], next->ps.viewangles[i], f );
		}
		out->velocity[i] = prev->ps.velocity[i] +
						   f * ( next->ps.velocity[i] - prev->ps.velocity[i] );
	}

}

/*
===================
CG_TouchItem
===================
*/
static void CG_TouchItem( centity_t *cent ) {
	gitem_t     *item;

	if ( !cg_predictItems.integer ) {
		return;
	}

//----(SA) wolf -- not allowing this for single player games
//	if( cgs.gametype == GT_SINGLE_PLAYER) {
//		return;
//	}

//----(SA) autoactivate
	if ( !cg_autoactivate.integer ) {
		return;
	}
//----(SA) end


	if ( !BG_PlayerTouchesItem( &cg.predictedPlayerState, &cent->currentState, cg.time ) ) {
		return;
	}

	// never pick an item up twice in a prediction
	if ( cent->miscTime == cg.time ) {
		return;
	}

	if ( !BG_CanItemBeGrabbed( &cent->currentState, &cg.predictedPlayerState ) ) {
		return;     // can't hold it
	}

	item = &bg_itemlist[ cent->currentState.modelindex ];

	// (SA) no prediction of books/clipboards
	if ( item->giType == IT_HOLDABLE ) {
		if ( item->giTag >= HI_BOOK1 && item->giTag <= HI_BOOK3 ) {
			return;
		}
	}
	if ( item->giType == IT_CLIPBOARD ) {
		return;
	}

	// (SA) treasure needs to be activeated, no touch
	if ( item->giType == IT_TREASURE ) {
		return;
	}

	// Special case for flags.
	// We don't predict touching our own flag
	if ( cg.predictedPlayerState.persistant[PERS_TEAM] == TEAM_RED &&
		 item->giTag == PW_REDFLAG ) {
		return;
	}
	if ( cg.predictedPlayerState.persistant[PERS_TEAM] == TEAM_BLUE &&
		 item->giTag == PW_BLUEFLAG ) {
		return;
	}


	// grab it
	BG_AddPredictableEventToPlayerstate( EV_ITEM_PICKUP, cent->currentState.modelindex, &cg.predictedPlayerState );

	// remove it from the frame so it won't be drawn
	cent->currentState.eFlags |= EF_NODRAW;

	// don't touch it again this prediction
	cent->miscTime = cg.time;

	// if it's a weapon, give them some predicted ammo so the autoswitch will work
	if ( item->giType == IT_WEAPON ) {
		COM_BitSet( cg.predictedPlayerState.weapons, item->giTag );

//----(SA)	added
		if ( item->giTag == WP_SNOOPERSCOPE ) {
			COM_BitSet( cg.predictedPlayerState.weapons, WP_GARAND );
		} else if ( item->giTag == WP_GARAND ) {
			COM_BitSet( cg.predictedPlayerState.weapons, WP_SNOOPERSCOPE );
		}
//----(SA)	end

		if ( !cg.predictedPlayerState.ammo[ BG_FindAmmoForWeapon( item->giTag )] ) {
			cg.predictedPlayerState.ammo[ BG_FindAmmoForWeapon( item->giTag )] = 1;
		}
	}

//----(SA)
	if ( item->giType == IT_HOLDABLE ) {
		cg.predictedPlayerState.stats[ STAT_HOLDABLE_ITEM ] |= 1 << item->giTag;
	}
//----(SA)	end
}

void CG_AddDirtBulletParticles( vec3_t origin, vec3_t dir, int speed, int duration, int count, float randScale,
								float width, float height, float alpha, char *shadername );


/*
=========================
CG_TouchTriggerPrediction

Predict push triggers and items
=========================
*/
static void CG_TouchTriggerPrediction( void ) {
	int i;
	trace_t	trace;
	entityState_t	*ent;
	clipHandle_t	cmodel;
	centity_t	*cent;
	qboolean	spectator;
	const char      *cs;

	// dead clients don't activate triggers
	if ( cg.predictedPlayerState.stats[STAT_HEALTH] <= 0 ) {
		return;
	}

	spectator = ( ( cg.predictedPlayerState.pm_type == PM_SPECTATOR ) || ( cg.predictedPlayerState.pm_flags & PMF_LIMBO ) ); // JPW NERVE

	if ( cg.predictedPlayerState.pm_type != PM_NORMAL && !spectator ) {
		return;
	}

	for ( i = 0 ; i < cg_numTriggerEntities ; i++ ) {
		cent = cg_triggerEntities[ i ];
		ent = &cent->currentState;

		if ( ent->eType == ET_ITEM && !spectator ) {
			CG_TouchItem( cent );
			continue;
		}

		if ( ent->solid != SOLID_BMODEL ) {
			continue;
		}

		cmodel = trap_CM_InlineModel( ent->modelindex );
		if ( !cmodel ) {
			continue;
		}

		trap_CM_BoxTrace( &trace, cg.predictedPlayerState.origin, cg.predictedPlayerState.origin,
						  cg_pmove.mins, cg_pmove.maxs, cmodel, -1 );

		if ( !trace.startsolid ) {
			continue;
		}

		if ( ent->eType == ET_OID_TRIGGER ) {
			cs = CG_ConfigString( CS_OID_TRIGGERS + ent->teamNum );

			CG_ObjectivePrint( va( "You are near %s\n", cs ), SMALLCHAR_WIDTH );
		} else if ( ent->eType == ET_TELEPORT_TRIGGER )   {
			cg.hyperspace = qtrue;
		} else if ( ent->eType == ET_PUSH_TRIGGER )   {
			float s;
			vec3_t dir;

			// we hit this push trigger
			if ( spectator ) {
				continue;
			}

			// flying characters don't hit bounce pads
			if ( cg.predictedPlayerState.powerups[PW_FLIGHT] ) {
				continue;
			}

			// if we are already flying along the bounce direction, don't play sound again
			VectorNormalize2( ent->origin2, dir );
			s = DotProduct( cg.predictedPlayerState.velocity, dir );
			if ( s < 500 ) {
				// don't play the event sound again if we are in a fat trigger
				BG_AddPredictableEventToPlayerstate( EV_JUMP_PAD, 0, &cg.predictedPlayerState );
			}
			VectorCopy( ent->origin2, cg.predictedPlayerState.velocity );
		}
	}
}



/*
=================
Smooth view under fixed physics

Under g_decoupleFps (pmove_fixed), prediction rounds the latest command
up to the next pmove_msec step, so the predicted origin only changes
once per step and runs up to a step ahead of the command; at frame rates
above the step rate the view judders. The view is drawn instead at the
blend of the last two steps given by the latest command's own time. The
offset to that point is kept in cg.smoothViewOffset and only added to
the view origin, which the first-person weapon and the sound listener
follow. The predicted state itself, the player entity and everything
prediction feeds are left as they are.

The origin at the step before the last comes from the state the last
advancing command started from: as is when that was one step back, or
from running a copy of the command to that step when it ran more than
one. The copy runs before the real Pmove, so bg_pmove's globals end up
as without smoothing.
=================
*/
static pmove_t cg_smoothPmove;
static playerState_t cg_smoothPs;
static pmoveExt_t cg_smoothPmext;

typedef struct {
	qboolean valid;
	int stepTime;               // the newest step, where the prediction ends
	int prevTime;               // the step before it
	vec3_t prevOrigin;          // predicted origin at prevTime
	int prevEventSequence;      // and eventSequence
	vec3_t back;                // prevOrigin minus the predicted origin at stepTime
} smoothStep_t;

static smoothStep_t cg_lastSmoothStep;  // of the last frame that predicted

/*
=================
CG_SmoothFixedPhysics

Whether to blend the view this frame; the state is the prediction's start.
=================
*/
static qboolean CG_SmoothFixedPhysics( const playerState_t *ps ) {
	if ( !cgs.decoupleFps || !cg_pmove.pmove_fixed || !cg_smoothFixedPhysics.integer ) {
		return qfalse;
	}
	if ( ps->pm_type != PM_NORMAL || ( ps->pm_flags & ( PMF_FOLLOW | PMF_LIMBO ) )
		 || ( ps->eFlags & EF_MG42_ACTIVE ) ) {
		return qfalse;
	}
	return qtrue;
}

/*
=================
CG_SmoothStepFrom

Called just before the Pmove that runs to step->stepTime, with the
state it starts from: record the origin at step->prevTime.
=================
*/
static void CG_SmoothStepFrom( smoothStep_t *step ) {
	const playerState_t *ps = cg_pmove.ps;

	if ( ps->commandTime == step->prevTime ) {
		VectorCopy( ps->origin, step->prevOrigin );
		step->prevEventSequence = ps->eventSequence;
	} else if ( ps->commandTime < step->prevTime ) {
		cg_smoothPmove = cg_pmove;
		cg_smoothPs = *ps;
		cg_smoothPmext = *cg_pmove.pmext;
		cg_smoothPmove.ps = &cg_smoothPs;
		cg_smoothPmove.pmext = &cg_smoothPmext;
		cg_smoothPmove.cmd.serverTime = step->prevTime;
		Pmove( &cg_smoothPmove );
		if ( cg_smoothPs.commandTime != step->prevTime ) {
			return;
		}
		VectorCopy( cg_smoothPs.origin, step->prevOrigin );
		step->prevEventSequence = cg_smoothPs.eventSequence;
	} else {
		// not on the step grid; draw the predicted origin
		return;
	}
	step->valid = qtrue;
}

/*
=================
CG_SmoothViewOffset

After prediction: set cg.smoothViewOffset to the blend between the two
steps at the latest command's time.
=================
*/
static void CG_SmoothViewOffset( const smoothStep_t *step, int cmdTime ) {
	const playerState_t *ps = &cg.predictedPlayerState;
	vec3_t back;
	float f;
	int seq, event;

	// no blend across a jump: after a server teleport, prediction starts
	// from the snapshot that has it, and cg.hyperspace is set when the
	// prediction touches a trigger_teleport
	if ( !step->valid || ps->commandTime != step->stepTime || cg.hyperspace ) {
		return;
	}
	VectorCopy( step->back, back );
	// CG_StepOffset already lowers the view by a step up and raises it
	// back over STEP_TIME: blending the step's height as well would take
	// the view below where it started
	seq = step->prevEventSequence;
	if ( seq < ps->eventSequence - MAX_EVENTS ) {
		seq = ps->eventSequence - MAX_EVENTS;
	}
	for ( ; seq < ps->eventSequence; seq++ ) {
		event = ps->events[seq & ( MAX_EVENTS - 1 )];
		if ( event >= EV_STEP_4 && event <= EV_STEP_16 ) {
			back[2] = 0;
			break;
		}
	}
	f = (float)( cmdTime - step->prevTime ) / ( step->stepTime - step->prevTime );
	if ( f <= 0 || f >= 1 ) {
		return;
	}
	VectorScale( back, 1.0f - f, cg.smoothViewOffset );
}

/*
=================
Pmove state the server doesn't send

Pmove keeps some state that snapshots don't carry (weapHeat[] and
releasedFire in the player state, the exertion sound's in pmoveExt_t):
the server keeps it for each player from command to command, but cgame
started each prediction without it. Keep what each predicted command
ended with, and start the next prediction from the entry for the
snapshot's last command when the fields the snapshot does carry show
that prediction matched the server's. Commands run the same on both
sides, so the state is then exactly the server's.
=================
*/
typedef struct {
	qboolean valid;
	int cmdNum;
	int commandTime;            // after the command

	// the entry is used only when these match the snapshot's
	int weapon;
	int weaponTime;
	int weaponstate;
	int curWeapHeat;
	int teleportBit;

	int weapHeat[WP_NUM_WEAPONS];
	qboolean releasedFire;      // the pistols' quick re-fire
	int exertTime;
	int exertSound;
} predictCarry_t;

static predictCarry_t cg_predictCarry[CMD_BACKUP];

// the exertion state the last prediction started from, and the snapshot
// command time it started at: another prediction from the same snapshot
// that the ring has no entry for starts from it again (after a spawn the
// spawn snapshot's own command has none: it was predicted before the
// spawn cleared the ring)
static struct {
	int commandTime;
	int exertTime;
	int exertSound;
} cg_predictStart;

static void CG_StorePredictCarry( int cmdNum, const playerState_t *ps, const pmoveExt_t *pmext ) {
	predictCarry_t *c = &cg_predictCarry[cmdNum & CMD_MASK];

	c->valid = qtrue;
	c->cmdNum = cmdNum;
	c->commandTime = ps->commandTime;
	c->weapon = ps->weapon;
	c->weaponTime = ps->weaponTime;
	c->weaponstate = ps->weaponstate;
	c->curWeapHeat = ps->curWeapHeat;
	c->teleportBit = ps->eFlags & EF_TELEPORT_BIT;
	memcpy( c->weapHeat, ps->weapHeat, sizeof( c->weapHeat ) );
	c->releasedFire = ps->releasedFire;
	c->exertTime = pmext->exertTime;
	c->exertSound = pmext->exertSound;
}

/*
=================
CG_RestorePredictCarry

ps is the snapshot's player state the prediction starts from, pmext
the prediction's, current the newest command, spawned set when the
player spawned since the last prediction or the map restarted:
ClientSpawn cleared the server's copy
=================
*/
static void CG_RestorePredictCarry( playerState_t *ps, pmoveExt_t *pmext, int current, qboolean spawned ) {
	const predictCarry_t *c, *found = NULL;
	int cmdNum, maxHeat, heat;

	if ( spawned ) {
		memset( cg_predictCarry, 0, sizeof( cg_predictCarry ) );
		pmext->exertTime = 0;
		pmext->exertSound = 0;
		cg_predictStart.commandTime = ps->commandTime;
		cg_predictStart.exertTime = 0;
		cg_predictStart.exertSound = 0;
	}

	// the newest command that ended at the snapshot's command time;
	// commands that ran nothing (pmove_fixed) share it with the same state
	for ( cmdNum = current; cmdNum > current - CMD_BACKUP; cmdNum-- ) {
		c = &cg_predictCarry[cmdNum & CMD_MASK];
		if ( !c->valid || c->cmdNum != cmdNum || c->commandTime > ps->commandTime ) {
			continue;
		}
		if ( c->commandTime == ps->commandTime ) {
			found = c;
		}
		break;
	}

	// the exertion sound's state as that command left it, even when the
	// prediction went wrong: the last prediction's own state is from
	// commands after the snapshot's
	if ( found ) {
		pmext->exertTime = found->exertTime;
		pmext->exertSound = found->exertSound;
	} else if ( ps->commandTime == cg_predictStart.commandTime ) {
		pmext->exertTime = cg_predictStart.exertTime;
		pmext->exertSound = cg_predictStart.exertSound;
	}
	cg_predictStart.commandTime = ps->commandTime;
	cg_predictStart.exertTime = pmext->exertTime;
	cg_predictStart.exertSound = pmext->exertSound;

	if ( found && found->teleportBit == ( ps->eFlags & EF_TELEPORT_BIT )
		 && found->weapon == ps->weapon && found->weaponTime == ps->weaponTime
		 && found->weaponstate == ps->weaponstate && found->curWeapHeat == ps->curWeapHeat ) {
		memcpy( ps->weapHeat, found->weapHeat, sizeof( found->weapHeat ) );
		ps->releasedFire = found->releasedFire;
		return;
	}

	// no prediction to go on (the first one, after a spawn, or one the
	// server didn't agree with): releasedFire stays unset, and the
	// current weapon's heat is rebuilt
	if ( ps->weapon <= WP_NONE || ps->weapon >= WP_NUM_WEAPONS ) {
		return;
	}
	maxHeat = ammoTable[ps->weapon].maxHeat;
	if ( maxHeat <= 0 ) {
		return;
	}

	// curWeapHeat puts it within maxHeat / 255 above its value: take the
	// middle
	heat = 0;
	if ( ps->curWeapHeat > 0 ) {
		heat = ( ( 2 * ps->curWeapHeat + 1 ) * maxHeat ) / 510;
	}

	// a shot in the command's last step adds its heat after curWeapHeat
	// is taken; it leaves weaponTime at the next shot's delay, or at
	// 2000 when the weapon overheated, which caps the heat at maxHeat
	if ( ps->weaponstate == WEAPON_FIRING && ps->weaponTime == 2000 ) {
		heat = maxHeat;
	} else {
		if ( ps->weaponstate == WEAPON_FIRING && ps->weaponTime == ammoTable[ps->weapon].nextShotTime ) {
			heat += ammoTable[ps->weapon].nextShotTime;
		}
		// it would have overheated
		if ( heat >= maxHeat ) {
			heat = maxHeat - 1;
		}
	}
	ps->weapHeat[ps->weapon] = heat;
}

/*
=================
CG_CheckPredictionError

The prediction has reached the time the last frame's ended at: if it put
the player elsewhere than that frame showed (oldPlayerState), the server
moved them in a way the client didn't predict, so start blending the view
across the difference (cg_errorDecay) instead of jumping
=================
*/
static void CG_CheckPredictionError( const playerState_t *oldPlayerState ) {
	vec3_t delta;
	float len;

	if ( cg.predictedPlayerState.eFlags & EF_MG42_ACTIVE ) {
		// no prediction errors here, we're locked in place
		VectorClear( cg.predictedError );
	} else if ( cg.thisFrameTeleport ) {
		// a teleport will not cause an error decay
		VectorClear( cg.predictedError );
		if ( cg_showmiss.integer ) {
			CG_Printf( "PredictionTeleport\n" );
		}
		cg.thisFrameTeleport = qfalse;
	} else {
		vec3_t adjusted, new_angles;

		CG_AdjustPositionForMover( cg.predictedPlayerState.origin,
			cg.predictedPlayerState.groundEntityNum, cg.physicsTime, cg.oldTime, adjusted,
			cg.predictedPlayerState.viewangles, new_angles );

		if ( cg_showmiss.integer ) {
			if ( !VectorCompare( oldPlayerState->origin, adjusted ) ) {
				CG_Printf( "prediction error\n" );
			}
		}
		VectorSubtract( oldPlayerState->origin, adjusted, delta );
		len = VectorLength( delta );
		if ( len > 0.1 ) {
			if ( cg_showmiss.integer ) {
				CG_Printf( "Prediction miss: %f\n", len );
			}
			if ( cg_errorDecay.integer ) {
				int t;
				float f;

				t = cg.time - cg.predictedErrorTime;
				f = ( cg_errorDecay.value - t ) / cg_errorDecay.value;
				if ( f < 0 ) {
					f = 0;
				}
				if ( f > 0 && cg_showmiss.integer ) {
					CG_Printf( "Double prediction decay: %f\n", f );
				}
				VectorScale( cg.predictedError, f, cg.predictedError );
			} else {
				VectorClear( cg.predictedError );
			}
			VectorAdd( delta, cg.predictedError, cg.predictedError );
			cg.predictedErrorTime = cg.oldTime;
		}
	}
}

/*
=================
CG_PredictPlayerState

Generates cg.predictedPlayerState for the current cg.time
cg.predictedPlayerState is guaranteed to be valid after exiting.

For demo playback, this will be an interpolation between two valid
playerState_t.

For normal gameplay, it will be the result of predicted usercmd_t on
top of the most recent playerState_t received from the server.

Each new snapshot will usually have one or more new usercmd over the last,
but we simulate all unacknowledged commands each time, not just the new ones.
This means that on an internet connection, quite a few pmoves may be issued
each frame.

OPTIMIZE: don't re-simulate unless the newly arrived snapshot playerState_t
differs from the predicted one.  Would require saving all intermediate
playerState_t during prediction. (this is "dead reckoning" and would definately
be nice to have in there (SA))

We detect prediction errors and allow them to be decayed off over several frames
to ease the jerk.
=================
*/
void CG_PredictPlayerState( void ) {
	int cmdNum, current, first, startTime;
	playerState_t oldPlayerState;
	qboolean moved, latestRan;
	usercmd_t oldestCmd;
	usercmd_t latestCmd;
	qboolean smooth;
	smoothStep_t step;

	cg.hyperspace = qfalse; // will be set if touching a trigger_teleport
	VectorClear( cg.smoothViewOffset );

	// if this is the first frame we must guarantee
	// predictedPlayerState is valid even if there is some
	// other error condition
	if ( !cg.validPPS ) {
		cg.validPPS = qtrue;
		cg.predictedPlayerState = cg.snap->ps;
	}

	// demo playback just copies the moves
	if ( cg.demoPlayback || ( cg.snap->ps.pm_flags & PMF_FOLLOW ) ) {
		CG_InterpolatePlayerState( qfalse );
		return;
	}

	// non-predicting local movement will grab the latest angles
	if ( cg_nopredict.integer || cg_synchronousClients.integer ) {
		CG_InterpolatePlayerState( qtrue );
		return;
	}

	// prepare for pmove
	cg_pmove.ps = &cg.predictedPlayerState;
	cg_pmove.pmext = &cg.pmext;

	//DHM - Nerve :: We've gone back to using normal bbox traces
	//cg_pmove.trace = CG_TraceCapsule;
	cg_pmove.trace = CG_Trace;
	cg_pmove.pointcontents = CG_PointContents;
	if ( cg_pmove.ps->pm_type == PM_DEAD ) {
		cg_pmove.tracemask = MASK_PLAYERSOLID & ~CONTENTS_BODY;
		// DHM-Nerve added:: EF_DEAD is checked for in Pmove functions, but wasn't being set
		//              until after Pmove
		cg_pmove.ps->eFlags |= EF_DEAD;
		// dhm-Nerve end
	} else {
		cg_pmove.tracemask = MASK_PLAYERSOLID;
	}
	if ( ( cg.snap->ps.persistant[PERS_TEAM] == TEAM_SPECTATOR ) || ( cg.snap->ps.pm_flags & PMF_LIMBO ) ) { // JPW NERVE limbo
		cg_pmove.tracemask &= ~CONTENTS_BODY;   // spectators can fly through bodies
	}
	cg_pmove.noFootsteps = ( cgs.dmflags & DF_NO_FOOTSTEPS ) > 0;

	//----(SA)	added
	cg_pmove.noWeapClips = ( cgs.dmflags & DF_NO_WEAPRELOAD ) > 0;
	if ( cg.predictedPlayerState.aiChar ) {
		cg_pmove.noWeapClips = qtrue;   // ensure AI characters don't use clips
	}
//----(SA)	end


	// save the state before the pmove so we can detect transitions
	oldPlayerState = cg.predictedPlayerState;

	current = trap_GetCurrentCmdNumber();

	// if we don't have the commands right after the snapshot, we
	// can't accurately predict a current position, so just freeze at
	// the last good position we had
	cmdNum = current - CMD_BACKUP + 1;
	if ( trap_GetUserCmd( cmdNum, &oldestCmd )
		 && oldestCmd.serverTime > cg.snap->ps.commandTime
		 && oldestCmd.serverTime < cg.time ) {  // special check for map_restart
		if ( cg_showmiss.integer ) {
			CG_Printf( "exceeded PACKET_BACKUP on commands\n" );
		}
//		return;
	}

	// get the latest command so we can know which commands are from previous map_restarts
	trap_GetUserCmd( current, &latestCmd );

	// get the most recent information we have, even if
	// the server time is beyond our current cg.time,
	// because predicted player positions are going to
	// be ahead of everything else anyway
	if ( cg.nextSnap && !cg.nextFrameTeleport && !cg.thisFrameTeleport ) {
		cg.predictedPlayerState = cg.nextSnap->ps;
		cg.physicsTime = cg.nextSnap->serverTime;
	} else {
		cg.predictedPlayerState = cg.snap->ps;
		cg.physicsTime = cg.snap->serverTime;
	}

	// Arnout: are we using an mg42? Read from the state prediction starts
	// from: the frame that mounts the gun would otherwise run with the
	// last gun's arcs, or none after a respawn, and turn the view to them
	CG_SetMG42Arcs( cg_pmove.ps, cg_pmove.pmext );

	if ( pmove_msec.integer < 8 ) {
		trap_Cvar_Set( "pmove_msec", "8" );
		trap_Cvar_Update( &pmove_msec );
	} else if ( pmove_msec.integer > 33 ) {
		trap_Cvar_Set( "pmove_msec", "33" );
		trap_Cvar_Update( &pmove_msec );
	}

	cg_pmove.pmove_fixed = pmove_fixed.integer;
	cg_pmove.pmove_msec = pmove_msec.integer;
	cg_pmove.decoupleFps = cgs.decoupleFps;

	// the step the latest command rounds up to, and the one before
	smooth = CG_SmoothFixedPhysics( &cg.predictedPlayerState );
	memset( &step, 0, sizeof( step ) );
	step.stepTime = ( ( latestCmd.serverTime + pmove_msec.integer - 1 ) / pmove_msec.integer ) * pmove_msec.integer;
	step.prevTime = step.stepTime - pmove_msec.integer;

//----(SA)	added
	// restore persistant client-side playerstate variables before doing the pmove
	// this could be done as suggested in q_shared.h ~line 1404, but right now I copy each variable individually
	// DHM - Nerve :: weapAnim is transmitted now
//	cg.predictedPlayerState.weapAnim				= oldPlayerState.weapAnim;
	cg.predictedPlayerState.weapAnimTimer           = oldPlayerState.weapAnimTimer;
	cg.predictedPlayerState.venomTime               = oldPlayerState.venomTime;
//----(SA)	end

	// a spawn as CG_TransitionPlayerState sees it, which calls CG_Respawn
	// only after this prediction
	CG_RestorePredictCarry( &cg.predictedPlayerState, &cg.pmext, current, cg.mapRestart
		|| cg.predictedPlayerState.clientNum != oldPlayerState.clientNum
		|| cg.predictedPlayerState.persistant[PERS_SPAWN_COUNT] != oldPlayerState.persistant[PERS_SPAWN_COUNT] );

	// RF, anim system
	if ( cg_animState.integer ) {
		cg.predictedPlayerState.aiState = cg_animState.integer - 1;
	}

	// find the first command the server hasn't run yet, walking back from
	// the newest; older ones would only be skipped below, and there can be
	// CMD_BACKUP of them
	for ( first = current; first > current - CMD_BACKUP + 1; first-- ) {
		usercmd_t cmd;

		if ( !trap_GetUserCmd( first - 1, &cmd )
			 || cmd.serverTime <= cg.predictedPlayerState.commandTime ) {
			break;
		}
	}

	// run cmds
	moved = qfalse;
	latestRan = qfalse;
	for ( cmdNum = first ; cmdNum <= current ; cmdNum++ ) {
		// get the command
		trap_GetUserCmd( cmdNum, &cg_pmove.cmd );
		// get the previous command
		trap_GetUserCmd( cmdNum - 1, &cg_pmove.oldcmd );

		latestRan = qfalse;

		// don't do anything if the time is before the snapshot player time
		if ( cg_pmove.cmd.serverTime <= cg.predictedPlayerState.commandTime ) {
			continue;
		}

		// don't do anything if the command was from a previous map_restart
		if ( cg_pmove.cmd.serverTime > latestCmd.serverTime ) {
			continue;
		}

		// check for a prediction error from last frame
		// on a lan, this will often be the exact value
		// from the snapshot, but on a wan we will have
		// to predict several commands to get to the point
		// we want to compare
		if ( cg.predictedPlayerState.commandTime == oldPlayerState.commandTime ) {
			CG_CheckPredictionError( &oldPlayerState );
		}

		// don't predict gauntlet firing, which is only supposed to happen
		// when it actually inflicts damage
		cg_pmove.gauntletHit = qfalse;

		cg_pmove.unroundedTime = cg_pmove.cmd.serverTime;
		if ( cg_pmove.pmove_fixed ) {
			cg_pmove.cmd.serverTime = ( ( cg_pmove.cmd.serverTime + pmove_msec.integer - 1 ) / pmove_msec.integer ) * pmove_msec.integer;
		}

		// RF, if waiting for mission stats to go, ignore all input
		if ( strlen( cg_missionStats.string ) > 1 || cg_norender.integer ) {
			cg_pmove.cmd.buttons = 0;
			cg_pmove.cmd.forwardmove = 0;
			cg_pmove.cmd.rightmove = 0;
			cg_pmove.cmd.upmove = 0;
			cg_pmove.cmd.wbuttons = 0;
			cg_pmove.cmd.wolfkick = 0;
			cg_pmove.cmd.angles[0] = cg_pmove.oldcmd.angles[0];
			cg_pmove.cmd.angles[1] = cg_pmove.oldcmd.angles[1];
			cg_pmove.cmd.angles[2] = cg_pmove.oldcmd.angles[2];
		}

		// NERVE - SMF
		cg_pmove.gametype = cgs.gametype;
		cg_pmove.ltChargeTime = cg_LTChargeTime.integer;
		cg_pmove.soldierChargeTime = cg_soldierChargeTime.integer;
		cg_pmove.engineerChargeTime = cg_engineerChargeTime.integer;
		cg_pmove.medicChargeTime = cg_medicChargeTime.integer;
		// -NERVE - SMF

		if ( smooth && !step.valid && cg_pmove.cmd.serverTime == step.stepTime
			 && cg_pmove.ps->commandTime < step.stepTime ) {
			CG_SmoothStepFrom( &step );
		}

		startTime = cg_pmove.ps->commandTime;
		Pmove( &cg_pmove );
		CG_StorePredictCarry( cmdNum, cg_pmove.ps, cg_pmove.pmext );

		moved = qtrue;
		latestRan = ( cg_pmove.ps->commandTime != startTime );

		// add push trigger movement effects
		CG_TouchTriggerPrediction();
	}

	if ( cg_showmiss.integer > 1 ) {
		CG_Printf( "[%i : %i] ", cg_pmove.cmd.serverTime, cg.time );
	}

	// With pmove_fixed, a command that ends inside a step already run
	// runs nothing, on the server too, so the view would only follow the
	// mouse once per step. Show the newest command's angles, worked out
	// on a copy, so the view update's other effects (lean, delta_angles
	// from the pitch and MG42 limits) stay in the steps, as on the server.
	if ( cg_pmove.pmove_fixed && !latestRan
		 && !( cg_pmove.decoupleFps && PM_SniperKickHoldsView( cg_pmove.ps, cg_pmove.pmext ) ) ) {
		playerState_t viewPs = cg.predictedPlayerState;
		usercmd_t viewCmd = latestCmd;

		PM_UpdateViewAngles( &viewPs, &viewCmd, CG_Trace );
		VectorCopy( viewPs.viewangles, cg.predictedPlayerState.viewangles );
	}

	if ( !moved ) {
		if ( cg_showmiss.integer ) {
			CG_Printf( "not moved\n" );
		}
		// the snapshot has already run the newest command's step: blend
		// from the step before it as the frame that predicted it did, but
		// not across a teleport. The comparison below ends
		// thisFrameTeleport, so forget that step for this step's later
		// frames too.
		if ( cg.thisFrameTeleport || cg.nextFrameTeleport ) {
			cg_lastSmoothStep.valid = qfalse;
		} else if ( cg_lastSmoothStep.stepTime == step.stepTime ) {
			step = cg_lastSmoothStep;
		}
	} else {
		// keep the blend as an offset: the snapshot that runs this step
		// can have the player elsewhere by what only the server moved (a
		// mover, a push), which the mover adjustment below doesn't cover
		if ( step.valid && cg.predictedPlayerState.commandTime == step.stepTime ) {
			VectorSubtract( step.prevOrigin, cg.predictedPlayerState.origin, step.back );
		} else {
			step.valid = qfalse;
		}
		cg_lastSmoothStep = step;
	}

	if ( smooth ) {
		CG_SmoothViewOffset( &step, latestCmd.serverTime );
	}

	// the loop compares only before running a command past the time the
	// last frame's prediction ended at, so a prediction that ends right at
	// that time was never compared: compare it here. That is every frame
	// that predicts no command or whose newest command has the last
	// frame's time (after the client clock held still: a command has the
	// time of the frame before) and, with pmove_fixed, every frame whose
	// newest command ends in the same step as the last frame's (half the
	// frames at 250 fps, most above). Without this, a move only the server
	// made (a push, knockback) would show at once, unreported, and the
	// next frame would compare against it and find nothing.
	if ( cg.predictedPlayerState.commandTime == oldPlayerState.commandTime ) {
		CG_CheckPredictionError( &oldPlayerState );
	}

	// adjust for the movement of the groundentity
	CG_AdjustPositionForMover( cg.predictedPlayerState.origin,
		cg.predictedPlayerState.groundEntityNum,
		cg.physicsTime, cg.time, cg.predictedPlayerState.origin, cg.predictedPlayerState.viewangles, cg.predictedPlayerState.viewangles);

	// fire events and other transition triggered things, also on frames
	// that predict no command: the next frame compares against this
	// state, so a respawn, damage or server event the snapshot brought
	// would never be seen
	CG_TransitionPlayerState( &cg.predictedPlayerState, &oldPlayerState );
}

