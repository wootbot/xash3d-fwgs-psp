/*
cl_pmove.c - client-side player physic
Copyright (C) 2010 Uncle Mike

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#include "common.h"
#include "client.h"
#include "const.h"
#include "cl_tent.h"
#include "pm_local.h"
#include "studio.h"

#define MAX_FORWARD			6	// forward probes for set idealpitch
#define MIN_CORRECTION_DISTANCE	0.25f	// use smoothing if error is > this
#define MIN_PREDICTION_EPSILON	0.5f	// complain if error is > this and we have cl_showerror set
#define MAX_PREDICTION_ERROR		64.0f	// above this is assumed to be a teleport, don't smooth, etc.

/*
=============
CL_PushPMStates

=============
*/
void GAME_EXPORT CL_PushPMStates( void )
{
	if( clgame.pushed ) return;
	clgame.oldphyscount = clgame.pmove->numphysent;
	clgame.oldviscount  = clgame.pmove->numvisent;
	clgame.pushed = true;
}

/*
=============
CL_PopPMStates

=============
*/
void GAME_EXPORT CL_PopPMStates( void )
{
	if( !clgame.pushed ) return;
	clgame.pmove->numphysent = clgame.oldphyscount;
	clgame.pmove->numvisent  = clgame.oldviscount;
	clgame.pushed = false;
}

/*
===============
CL_IsPredicted
===============
*/
static qboolean CL_IsPredicted( void )
{
	if( cl_nopred.value || cl.intermission )
		return false;

	// never predict the quake demos
	if( cls.demoplayback == DEMO_QUAKE1 )
		return false;
	return true;
}

/*
===============
CL_SetLastUpdate
===============
*/
void CL_SetLastUpdate( void )
{
	cls.lastupdate_sequence = cls.netchan.incoming_sequence;
}

/*
===============
CL_RedoPrediction
===============
*/
#if XASH_PSP
static qboolean CL_ReusePrediction( void );
#endif

void CL_RedoPrediction( void )
{
	if ( cls.netchan.incoming_sequence != cls.lastupdate_sequence )
	{
#if XASH_PSP
		if( CL_ReusePrediction( ))
		{
			CL_CheckPredictionError();
			return;
		}

		// predict against this packet's entities, like CL_CreateCmd does, so the results can be reused
		CL_SetSolidEntities();
#endif
		CL_PredictMovement( true );
		CL_CheckPredictionError();
	}
}

/*
===============
CL_SetIdealPitch
===============
*/
void CL_SetIdealPitch( void )
{
	float	angleval, sinval, cosval;
	int	i, dir, steps;
	float	z[MAX_FORWARD];
	vec3_t	top, bottom;

	if( cl.local.onground == -1 )
		return;

#if XASH_PSP
	// 6 traces for something that changes slowly
	static uint frame;
	if( ++frame & 7 )
		return;
#endif

	angleval = cl.viewangles[YAW] * M_PI2 / 360.0f;
	SinCos( angleval, &sinval, &cosval );

	// Now move forward by 36, 48, 60, etc. units from the eye position and drop lines straight down
	// 160 or so units to see what's below
	for( i = 0; i < MAX_FORWARD; i++ )
	{
		pmtrace_t	tr;

		top[0] = cl.simorg[0] + cosval * (i + 3.0f) * 12.0f;
		top[1] = cl.simorg[1] + sinval * (i + 3.0f) * 12.0f;
		top[2] = cl.simorg[2] + cl.viewheight[2];

		bottom[0] = top[0];
		bottom[1] = top[1];
		bottom[2] = top[2] - 160.0f;

		// skip any monsters (only world and brush models)
		tr = CL_TraceLine( top, bottom, PM_STUDIO_BOX );
		if( tr.allsolid ) return; // looking at a wall, leave ideal the way is was

		if( tr.fraction == 1.0f )
			return;	// near a dropoff

		z[i] = top[2] + tr.fraction * (bottom[2] - top[2]);
	}

	dir = 0;
	steps = 0;

	for( int j = 1; j < i; j++ )
	{
		int step = z[j] - z[j-1];

		if( step > -ON_EPSILON && step < ON_EPSILON )
			continue;

		if( dir && ( step-dir > ON_EPSILON || step-dir < -ON_EPSILON ))
			return; // mixed changes

		steps++;
		dir = step;
	}

	if( !dir )
	{
		cl.local.idealpitch = 0.0f;
		return;
	}

	if( steps < 2 ) return;
	cl.local.idealpitch = -dir * cl_idealpitchscale.value;
}

/*
==================
CL_PlayerTeleported

check for instant movement in case
we don't want interpolate this
==================
*/
static qboolean CL_PlayerTeleported( local_state_t *from, local_state_t *to )
{
	int	len, maxlen;
	vec3_t	delta;

	VectorSubtract( to->playerstate.origin, from->playerstate.origin, delta );

	// compute potential max movement in units per frame and compare with entity movement
	maxlen = ( clgame.movevars.maxvelocity * ( 1.0f / GAME_FPS ));
	len = VectorLength( delta );

	return (len > maxlen);
}

/*
===================
CL_CheckPredictionError
===================
*/
void CL_CheckPredictionError( void )
{
	int		frame, cmd;
	static int	pos = 0;
	vec3_t		delta;
	float		dist;

	if( !CL_IsPredicted( ))
		return;

	// calculate the last usercmd_t we sent that the server has processed
	frame = ( cls.netchan.incoming_acknowledged ) & CL_UPDATE_MASK;
	cmd = cl.parsecountmod;

	// compare what the server returned with what we had predicted it to be
	VectorSubtract( cl.frames[cmd].playerstate[cl.playernum].origin, cl.local.predicted_origins[frame], delta );
	dist = VectorLength( delta );

	// save the prediction error for interpolation
	if( dist > MAX_PREDICTION_ERROR )
	{
		if( cl_showerror.value && host_developer.value )
			Con_NPrintf( 10 + ( ++pos & 3 ), "^3player teleported:^7 %.3f units\n", dist );

		// a teleport or something or gamepaused
		VectorClear( cl.local.prediction_error );
	}
	else
	{
		if( cl_showerror.value && dist > MIN_PREDICTION_EPSILON && host_developer.value )
			Con_NPrintf( 10 + ( ++pos & 3 ), "^1prediction error:^7 %.3f units\n", dist );

		VectorCopy( cl.frames[cmd].playerstate[cl.playernum].origin, cl.local.predicted_origins[frame] );

		// save for error interpolation
		VectorCopy( delta, cl.local.prediction_error );

		// GoldSrc checks for singleplayer
		// we would check for local server
		if( dist > MIN_CORRECTION_DISTANCE && !SV_Active() )
			cls.correction_time = cl_smoothtime.value;
	}
}

/*
=============
CL_SetUpPlayerPrediction

Calculate the new position of players, without other player clipping
We do this to set up real player prediction.
Players are predicted twice, first without clipping other players,
then with clipping against them.
This sets up the first phase.
=============
*/
#if XASH_PSP
// what CL_SetUpPlayerPrediction and CL_SetSolidPlayers made this frame: every shot of every
// player calls them, 2 ms with 32 players
static struct
{
	qboolean	valid, include_local, solid_valid;
	int	parsecount, framecount, validsequence;
	double	time;
	int	numsolid;
	int	base, skip;	// where they are in pmove->physents (0: nowhere), without which one
	byte	solid_player[MAX_CLIENTS];
	physent_t	solid[MAX_CLIENTS];
} cl_playerphys;
#endif

void GAME_EXPORT CL_SetUpPlayerPrediction( int dopred, int bIncludeLocalClient )
{
#if XASH_PSP
	const qboolean include_local = bIncludeLocalClient || !FBitSet( cl.frames[cl.parsecountmod].playerstate[cl.playernum].effects, EF_NODRAW );

	if( cl_playerphys.valid && cl_playerphys.include_local == include_local && cl_playerphys.parsecount == cl.parsecount
		&& cl_playerphys.framecount == host.framecount && cl_playerphys.time == cl.time && cl_playerphys.validsequence == cl.validsequence )
		return;

	cl_playerphys.valid = true;
	cl_playerphys.solid_valid = false;
	cl_playerphys.include_local = include_local;
	cl_playerphys.parsecount = cl.parsecount;
	cl_playerphys.framecount = host.framecount;
	cl_playerphys.time = cl.time;
	cl_playerphys.validsequence = cl.validsequence;
#endif
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		entity_state_t *state = &cl.frames[cl.parsecountmod].playerstate[i];
		predicted_player_t *player = &cls.predicted_players[i];

		player->active = false;

		if( state->messagenum != cl.parsecount )
			continue; // not present this frame

		if( !state->modelindex )
			continue;

		player->active = true;
		player->movetype = state->movetype;
		player->solid = state->solid;
		player->usehull = state->usehull;

		if( FBitSet( state->effects, EF_NODRAW ) && !bIncludeLocalClient && ( cl.playernum == i ))
			continue;

		// note that the local player is special, since he moves locally
		// we use his last predicted postition
		if( cl.playernum == i )
		{
			VectorCopy( state->origin, player->origin );
			VectorCopy( state->angles, player->angles );
		}
		else
		{
			cl_entity_t *ent = CL_GetEntityByIndex( i + 1 );

			CL_ComputePlayerOrigin( ent );

			VectorCopy( ent->origin, player->origin );
			VectorCopy( ent->angles, player->angles );
		}
	}
}

void CL_ClipPMoveToEntity( physent_t *pe, const vec3_t start, vec3_t mins, vec3_t maxs, const vec3_t end, pmtrace_t *tr )
{
	Assert( tr != NULL );

	if( clgame.dllFuncs.pfnClipMoveToEntity != NULL )
	{
		// do custom sweep test
		clgame.dllFuncs.pfnClipMoveToEntity( pe, start, mins, maxs, end, tr );
	}
	else
	{
		// function is missed, so we didn't hit anything
		tr->allsolid = false;
	}
}

static void CL_CopyEntityToPhysEnt( physent_t *pe, entity_state_t *state, qboolean visent )
{
	model_t	*mod = CL_ModelHandle( state->modelindex );

	pe->player = 0;

	if( state->number >= 1 && state->number <= cl.maxclients )
		pe->player = state->number;

	if( pe->player )
	{
		// client or bot
		Q_snprintf( pe->name, sizeof( pe->name ), "player %i", pe->player - 1 );
	}
	else if( mod != NULL )
	{
		// otherwise copy the modelname
#if XASH_PSP
		memcpy( pe->name, mod->name, sizeof( pe->name ) - 1 );
		pe->name[sizeof( pe->name ) - 1] = 0;
#else
		Q_strncpy( pe->name, mod->name, sizeof( pe->name ));
#endif
	}
	else
	{
		Q_strncpy( pe->name, "entity %i", state->number );
	}

	pe->model = pe->studiomodel = NULL;

	VectorCopy( state->mins, pe->mins );
	VectorCopy( state->maxs, pe->maxs );

	if( state->solid == SOLID_BBOX )
	{
		if( mod != NULL && FBitSet( mod->flags, STUDIO_TRACE_HITBOX ))
			pe->studiomodel = mod;
	}
	else
	{
		if( state->solid != SOLID_BSP && ( mod != NULL ) && ( mod->type == mod_studio ))
			pe->studiomodel = mod;
		else pe->model = mod;
	}

	// rare case: not solid entities in vistrace
	if( visent && VectorIsNull( pe->mins ) && mod != NULL )
	{
		VectorCopy( mod->mins, pe->mins );
		VectorCopy( mod->maxs, pe->maxs );
	}

	pe->info = state->number;
	VectorCopy( state->origin, pe->origin );
	VectorCopy( state->angles, pe->angles );

	pe->solid = state->solid;
	pe->rendermode = state->rendermode;
	pe->skin = state->skin;
	pe->frame = state->frame;
	pe->sequence = state->sequence;

	memcpy( &pe->controller[0], &state->controller[0], sizeof( pe->controller ));
	memcpy( &pe->blending[0], &state->blending[0], sizeof( pe->blending ));

	pe->movetype = state->movetype;
	pe->takedamage = (pe->player) ? DAMAGE_YES : DAMAGE_NO;
	pe->team = state->team;
	pe->classnumber = state->playerclass;
	pe->blooddecal = 0;	// unused in GoldSrc

	// for mods
	pe->iuser1 = state->iuser1;
	pe->iuser2 = state->iuser2;
	pe->iuser3 = state->iuser3;
	pe->iuser4 = state->iuser4;
	pe->fuser1 = state->fuser1;
	pe->fuser2 = state->fuser2;
	pe->fuser3 = state->fuser3;
	pe->fuser4 = state->fuser4;

	VectorCopy( state->vuser1, pe->vuser1 );
	VectorCopy( state->vuser2, pe->vuser2 );
	VectorCopy( state->vuser3, pe->vuser3 );
	VectorCopy( state->vuser4, pe->vuser4 );
}

#if XASH_PSP
// the visents are only filled in when something looks at them: hardly ever,
// and they are as big as the whole data cache. Below filled they all are; a vis trace
// fills only the ones its segment can touch (a glow sprite's: ~5 us each, all ~160 of
// coldburn_hl's for the first after each packet), by their boxes, from the states when
// the first one after a packet needs them
static struct
{
	int filled;
	int boxed;	// box[] and cull[] are good below
	entity_state_t *states[MAX_PHYSENTS];
	float box[MAX_PHYSENTS][6];
	byte cull[MAX_PHYSENTS];	// the box can cull
	byte done[MAX_PHYSENTS];	// filled above filled
} visents;

// the absolute link box of the physent CL_CopyEntityToPhysEnt makes of a visent's state
static qboolean CL_VisentBox( const entity_state_t *state, model_t *mod, float *box )
{
	physent_t pe;

	pe.solid = state->solid;
	pe.model = NULL;
	if( state->solid != SOLID_BBOX && !( state->solid != SOLID_BSP && mod->type == mod_studio ))
		pe.model = mod;

	if( VectorIsNull( state->mins ))
	{
		VectorCopy( mod->mins, pe.mins );
		VectorCopy( mod->maxs, pe.maxs );
	}
	else
	{
		VectorCopy( state->mins, pe.mins );
		VectorCopy( state->maxs, pe.maxs );
	}
	VectorCopy( state->origin, pe.origin );
	VectorCopy( state->angles, pe.angles );

	return PM_PhysEntAbsBox( &pe, box );
}

static int CL_VisentNotFilled( physent_t *pe )
{
	const int i = pe - clgame.pmove->visents;

	return i >= visents.filled && !visents.done[i];
}
#endif

/*
====================
CL_FillVisents

pmove->visents must be valid
====================
*/
void CL_FillVisents( void )
{
#if XASH_PSP
	for( ; visents.filled < clgame.pmove->numvisent; visents.filled++ )
	{
		if( !visents.done[visents.filled] )
			CL_CopyEntityToPhysEnt( &clgame.pmove->visents[visents.filled], visents.states[visents.filled], true );
	}
#endif
}

#if XASH_PSP
// the ones a trace from start to end in the pmove's hull can touch
static void CL_FillVisentsAlong( const vec3_t start, const vec3_t end )
{
	pm_sweep_t sweep;

	if( visents.filled >= clgame.pmove->numvisent )
		return;

	for( visents.boxed = Q_max( visents.boxed, visents.filled ); visents.boxed < clgame.pmove->numvisent; visents.boxed++ )
	{
		const entity_state_t *state = visents.states[visents.boxed];

		visents.cull[visents.boxed] = CL_VisentBox( state, CL_ModelHandle( state->modelindex ), visents.box[visents.boxed] );
	}

	PM_SweepInit( &sweep, clgame.pmove, clgame.pmove->visents, start, end );
	for( int i = visents.filled; i < clgame.pmove->numvisent; i++ )
	{
		if( visents.done[i] || ( visents.cull[i] && PM_SweepMissesBox( &sweep, visents.box[i], 1.0f )))
			continue;

		CL_CopyEntityToPhysEnt( &clgame.pmove->visents[i], visents.states[i], true );
		visents.done[i] = true;
	}
}
#endif

/*
====================
CL_AddLinksToPmove

collect solid entities
====================
*/
static void CL_AddLinksToPmove( frame_t *frame )
{
	if( !frame->valid ) return;

	for( int i = 0; i < frame->num_entities; i++ )
	{
		entity_state_t *state = &cls.packet_entities[(frame->first_entity + i) % cls.num_client_entities];
		model_t *model;
		physent_t *pe;

		if( state->number >= 1 && state->number <= cl.maxclients )
			continue;

		if( !state->modelindex )
			continue;

		model = CL_ModelHandle( state->modelindex );
		if( !model ) continue;

		if(( state->owner != 0 ) && ( state->owner == cl.playernum + 1 ))
			continue;

		if(( model->hulls[1].lastclipnode || model->type == mod_studio ) && clgame.pmove->numvisent < MAX_PHYSENTS )
		{
#if XASH_PSP
			const int n = clgame.pmove->numvisent;

			visents.states[n] = state;
			visents.done[n] = false;
#else
			pe = &clgame.pmove->visents[clgame.pmove->numvisent];
			CL_CopyEntityToPhysEnt( pe, state, true );
#endif
			clgame.pmove->numvisent++;
		}

		if( state->solid == SOLID_TRIGGER || ( state->solid == SOLID_NOT && state->skin >= CONTENTS_EMPTY ))
			continue;

		// dead body
		if( state->mins[2] == 0.0f && state->maxs[2] == 1.0f )
			continue;

		// can't collide with zeroed hull
		if( VectorIsNull( state->mins ) && VectorIsNull( state->maxs ))
			continue;

		if( state->solid == SOLID_NOT && state->skin == CONTENTS_LADDER )
		{
			if( clgame.pmove->nummoveent >= MAX_MOVEENTS )
				continue;

			pe = &clgame.pmove->moveents[clgame.pmove->nummoveent];
			CL_CopyEntityToPhysEnt( pe, state, false );
			clgame.pmove->nummoveent++;
		}
		else
		{
			if( !model->hulls[1].lastclipnode && model->type != mod_studio )
				continue;

			// reserve slots for all the clients
			if( clgame.pmove->numphysent >= ( MAX_PHYSENTS - cl.maxclients ))
				continue;

			pe = &clgame.pmove->physents[clgame.pmove->numphysent];
			CL_CopyEntityToPhysEnt( pe, state, false );
			clgame.pmove->numphysent++;
		}
	}
}

#if XASH_PSP
// CL_SetSolidEntities runs up to four times a frame (packet parse, after the packets, prediction,
// CL_CreateCmd) and the list only depends on the entities of the current packet: if none was stored
// since the last build, the physents are still the same (later additions, the players, all go past
// these counts)
static struct
{
	const frame_t *frame;
	const model_t *world;
	int next, first, num, maxclients, playernum;
	qboolean valid;
	int numphysent, numvisent, nummoveent;
	uint build;	// counts the builds
} solid;

void CL_ResetSolidEntities( void )
{
	memset( &solid, 0, sizeof( solid ));
}
#endif

/*
===============
CL_SetSolidEntities

Builds all the pmove physents for the current frame
===============
*/
void CL_SetSolidEntities( void )
{
	physent_t	*pe = clgame.pmove->physents;

#if XASH_PSP
	const frame_t *frame = &cl.frames[cl.parsecountmod];

	if( solid.frame == frame && solid.world == cl.worldmodel && solid.next == cls.next_client_entities
		&& solid.first == frame->first_entity && solid.num == frame->num_entities && solid.valid == frame->valid
		&& solid.maxclients == cl.maxclients && solid.playernum == cl.playernum )
	{
		clgame.pmove->numphysent = solid.numphysent;
		clgame.pmove->numvisent = solid.numvisent;
		clgame.pmove->nummoveent = solid.nummoveent;
		return;
	}
#endif

	// setup physents
	clgame.pmove->numvisent = 1;
	clgame.pmove->numphysent = 1;
	clgame.pmove->nummoveent = 0;
#if XASH_PSP
	solid.build++;
#endif

	memset( clgame.pmove->physents, 0, sizeof( physent_t ));
	memset( clgame.pmove->visents, 0, sizeof( physent_t ));

	pe->model = cl.worldmodel;
	if( pe->model ) Q_strncpy( pe->name, pe->model->name, sizeof( pe->name ));
	pe->takedamage = DAMAGE_YES;
	pe->solid = SOLID_BSP;

	// share to visents
	clgame.pmove->visents[0] = clgame.pmove->physents[0];
#if XASH_PSP
	visents.filled = visents.boxed = 1;
#endif

	// add all other entities exlucde players
	CL_AddLinksToPmove( &cl.frames[cl.parsecountmod] );

#if XASH_PSP
	solid.frame = frame;
	solid.world = cl.worldmodel;
	solid.next = cls.next_client_entities;
	solid.first = frame->first_entity;
	solid.num = frame->num_entities;
	solid.valid = frame->valid;
	solid.maxclients = cl.maxclients;
	solid.playernum = cl.playernum;
	solid.numphysent = clgame.pmove->numphysent;
	solid.numvisent = clgame.pmove->numvisent;
	solid.nummoveent = clgame.pmove->nummoveent;
#endif
}

/*
===============
CL_SetSolidPlayers

Builds all the pmove physents for the current frame
Note that CL_SetUpPlayerPrediction() must be called first!
pmove must be setup with world and solid entity hulls before calling
(via CL_PredictMove)
===============
*/
void GAME_EXPORT CL_SetSolidPlayers( int playernum )
{
	if( !cl_solid_players.value )
		return;

#if XASH_PSP
	if( playernum != -1 && cl_playerphys.valid && cl_playerphys.parsecount == cl.parsecount && cl_playerphys.framecount == host.framecount )
	{
		if( !cl_playerphys.solid_valid )
		{
			cl_playerphys.numsolid = 0;
			for( int i = 0; i < MAX_CLIENTS; i++ )
			{
				const predicted_player_t *player = &cls.predicted_players[i];
				physent_t *pe = &cl_playerphys.solid[cl_playerphys.numsolid];

				if( !player->active || player->solid == SOLID_NOT )
					continue;

				CL_CopyEntityToPhysEnt( pe, &cl.frames[cl.parsecountmod].playerstate[i], false );
				VectorCopy( player->origin, pe->origin );
				VectorCopy( player->angles, pe->angles );
				VectorCopy( host.player_mins[player->usehull], pe->mins );
				VectorCopy( host.player_maxs[player->usehull], pe->maxs );
				pe->movetype = player->movetype;
				pe->solid = player->solid;
				cl_playerphys.solid_player[cl_playerphys.numsolid++] = i;
			}
			cl_playerphys.solid_valid = true;
			cl_playerphys.base = 0;
		}

		const int base = clgame.pmove->numphysent;
		const int last = cl_playerphys.numsolid - 1;
		physent_t *const pe = &clgame.pmove->physents[base];
		int skip = -1;

		if( base + cl_playerphys.numsolid > MAX_PHYSENTS )
		{
			cl_playerphys.base = 0;
			for( int i = 0; i <= last && clgame.pmove->numphysent < MAX_PHYSENTS; i++ )
			{
				if( cl_playerphys.solid_player[i] != playernum )
					clgame.pmove->physents[clgame.pmove->numphysent++] = cl_playerphys.solid[i];
			}
			return;
		}

		for( int i = 0; i <= last && skip < 0; i++ )
		{
			if( cl_playerphys.solid_player[i] == playernum )
				skip = i;
		}

		// all of them are there, the last one also in the place of the one that's left out
		if( cl_playerphys.base != base )
		{
			memcpy( pe, cl_playerphys.solid, sizeof( *pe ) * cl_playerphys.numsolid );
			cl_playerphys.base = base;
			cl_playerphys.skip = -1;
		}

		if( cl_playerphys.skip != skip )
		{
			if( cl_playerphys.skip >= 0 )
				pe[cl_playerphys.skip] = cl_playerphys.solid[cl_playerphys.skip];
			if( skip >= 0 )
				pe[skip] = cl_playerphys.solid[last];
			cl_playerphys.skip = skip;
		}
		clgame.pmove->numphysent = base + cl_playerphys.numsolid - ( skip >= 0 );
		return;
	}
#endif
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		entity_state_t *state = &cl.frames[cl.parsecountmod].playerstate[i];
		predicted_player_t *player = &cls.predicted_players[i];
		physent_t *pe;

		if( playernum == -1 )
		{
			if( i != cl.playernum && !player->active )
				continue;
		}
		else
		{
			if( !player->active )
				continue;	// not present this frame

			// the player object never gets added
			if( playernum == i )
				continue;
		}

		if( player->solid == SOLID_NOT )
			continue;	// dead body

		if( clgame.pmove->numphysent >= MAX_PHYSENTS )
			break;

#if XASH_PSP
		cl_playerphys.base = 0;
#endif
		pe = &clgame.pmove->physents[clgame.pmove->numphysent];
		CL_CopyEntityToPhysEnt( pe, state, false );
		clgame.pmove->numphysent++;

		// some fields needs to be override from cls.predicted_players
		VectorCopy( player->origin, pe->origin );
		VectorCopy( player->angles, pe->angles );
		VectorCopy( host.player_mins[player->usehull], pe->mins );
		VectorCopy( host.player_maxs[player->usehull], pe->maxs );
		pe->movetype = player->movetype;
		pe->solid = player->solid;
	}
}

/*
=============
CL_WaterEntity

=============
*/
int GAME_EXPORT CL_WaterEntity( const float *rgflPos )
{
	int oldhull;

	if( !rgflPos ) return -1;

	oldhull = clgame.pmove->usehull;

	for( int i = 0; i < clgame.pmove->numphysent; i++ )
	{
		physent_t *pe = &clgame.pmove->physents[i];
		hull_t *hull;
		vec3_t test, offset;

		if( pe->solid != SOLID_NOT ) // disabled ?
			continue;

		// only brushes can have special contents
		if( !pe->model || pe->model->type != mod_brush )
			continue;

		// check water brushes accuracy
		clgame.pmove->usehull = 2;
		hull = PM_HullForBsp( pe, clgame.pmove, offset );
		clgame.pmove->usehull = oldhull;

		// offset the test point appropriately for this hull.
		VectorSubtract( rgflPos, offset, test );

		if( FBitSet( pe->model->flags, MODEL_HAS_ORIGIN ) && !VectorIsNull( pe->angles ))
		{
			matrix4x4	matrix;

			Matrix4x4_CreateFromEntity( matrix, pe->angles, offset, 1.0f );
			Matrix4x4_VectorITransform( matrix, rgflPos, test );
		}

		// test hull for intersection with this model
		if( PM_HullPointContents( hull, hull->firstclipnode, test ) == CONTENTS_EMPTY )
			continue;

		// found water entity
		return pe->info;
	}
	return -1;
}

/*
=============
CL_TraceLine

a simple engine traceline
=============
*/
pmtrace_t CL_TraceLine( vec3_t start, vec3_t end, int flags )
{
	int	old_usehull;
	pmtrace_t	tr;

	old_usehull = clgame.pmove->usehull;
	clgame.pmove->usehull = 2;
	tr = PM_PlayerTraceExt( clgame.pmove, start, end, flags, clgame.pmove->numphysent, clgame.pmove->physents, -1, NULL );
	clgame.pmove->usehull = old_usehull;

	return tr;
}

/*
=============
CL_VisTraceLine

trace by visible objects (thats can be non-solid)
=============
*/
pmtrace_t *CL_VisTraceLine( vec3_t start, vec3_t end, int flags )
{
	int		old_usehull;
	static pmtrace_t	tr;

	old_usehull = clgame.pmove->usehull;
	clgame.pmove->usehull = 2;
#if XASH_PSP
	CL_FillVisentsAlong( start, end );
	tr = PM_PlayerTraceExt( clgame.pmove, start, end, flags, clgame.pmove->numvisent, clgame.pmove->visents, -1, visents.filled < clgame.pmove->numvisent ? CL_VisentNotFilled : NULL );
#else
	CL_FillVisents();
	tr = PM_PlayerTraceExt( clgame.pmove, start, end, flags, clgame.pmove->numvisent, clgame.pmove->visents, -1, NULL );
#endif
	clgame.pmove->usehull = old_usehull;

	return &tr;
}

/*
=============
CL_GetWaterEntity

returns water brush where inside pos
=============
*/
cl_entity_t *CL_GetWaterEntity( const float *rgflPos )
{
	int entnum = CL_WaterEntity( rgflPos );

	if( entnum <= 0 ) return NULL; // world or not water

	return CL_GetEntityByIndex( entnum );
}

static int GAME_EXPORT pfnTestPlayerPosition( float *pos, pmtrace_t *ptrace )
{
	return PM_TestPlayerPosition( clgame.pmove, pos, ptrace, NULL );
}

static void GAME_EXPORT pfnStuckTouch( int hitent, pmtrace_t *tr )
{
	PM_StuckTouch( clgame.pmove, hitent, tr );
}

static int GAME_EXPORT pfnTruePointContents( float *p )
{
	return PM_TruePointContents( clgame.pmove, p );
}

static pmtrace_t GAME_EXPORT pfnPlayerTrace( float *start, float *end, int traceFlags, int ignore_pe )
{
	return PM_PlayerTraceExt( clgame.pmove, start, end, traceFlags, clgame.pmove->numphysent, clgame.pmove->physents, ignore_pe, NULL );
}

static void *pfnHullForBsp( physent_t *pe, float *offset )
{
	return PM_HullForBsp( pe, clgame.pmove, offset );
}

static float GAME_EXPORT pfnTraceModel( physent_t *pe, float *start, float *end, trace_t *trace )
{
	return PM_TraceModel( clgame.pmove, pe, start, end, trace );
}

static void GAME_EXPORT pfnPlaySound( int channel, const char *sample, float volume, float attenuation, int fFlags, int pitch )
{
	if( !clgame.pmove->runfuncs )
		return;

	S_StartSound( NULL, clgame.pmove->player_index + 1, channel, S_RegisterSound( sample ), volume, attenuation, pitch, fFlags );
}

static void GAME_EXPORT pfnPlaybackEventFull( int flags, int clientindex, word eventindex, float delay, float *origin,
	float *angles, float fparam1, float fparam2, int iparam1, int iparam2, int bparam1, int bparam2 )
{
	CL_PlaybackEvent( flags, NULL, eventindex, delay, origin, angles, fparam1, fparam2, iparam1, iparam2, bparam1, bparam2 );
}

static pmtrace_t GAME_EXPORT pfnPlayerTraceEx( float *start, float *end, int traceFlags, pfnIgnore pmFilter )
{
	return PM_PlayerTraceExt( clgame.pmove, start, end, traceFlags, clgame.pmove->numphysent, clgame.pmove->physents, -1, pmFilter );
}

static int GAME_EXPORT pfnTestPlayerPositionEx( float *pos, pmtrace_t *ptrace, pfnIgnore pmFilter )
{
	return PM_TestPlayerPosition( clgame.pmove, pos, ptrace, pmFilter );
}

static pmtrace_t *pfnTraceLineEx( float *start, float *end, int flags, int usehull, pfnIgnore pmFilter )
{
	if( flags == PM_TRACELINE_ANYVISIBLE )
		CL_FillVisents();
	return PM_TraceLineEx( clgame.pmove, start, end, flags, usehull, pmFilter );
}

/*
===============
CL_InitClientMove

===============
*/
void CL_InitClientMove( void )
{
	Pmove_Init ();

	clgame.pmove->server = false;	// running at client
	clgame.pmove->movevars = &clgame.movevars;
	clgame.pmove->runfuncs = false;

	// enumerate client hulls
	for( int i = 0; i < MAX_MAP_HULLS; i++ )
	{
		if( clgame.dllFuncs.pfnGetHullBounds( i, host.player_mins[i], host.player_maxs[i] ))
			Con_Reportf( "CL: hull%i, player_mins: %g %g %g, player_maxs: %g %g %g\n", i,
			host.player_mins[i][0], host.player_mins[i][1], host.player_mins[i][2],
			host.player_maxs[i][0], host.player_maxs[i][1], host.player_maxs[i][2] );
	}

	memcpy( clgame.pmove->player_mins, host.player_mins, sizeof( host.player_mins ));
	memcpy( clgame.pmove->player_maxs, host.player_maxs, sizeof( host.player_maxs ));

	// common utilities
	clgame.pmove->PM_Info_ValueForKey = Info_ValueForKey;
	clgame.pmove->PM_Particle = CL_Particle; // ref should be initialized here already
	clgame.pmove->PM_TestPlayerPosition = pfnTestPlayerPosition;
	clgame.pmove->Con_NPrintf = Con_NPrintf;
	clgame.pmove->Con_DPrintf = Con_DPrintf;
	clgame.pmove->Con_Printf = Con_Printf;
	clgame.pmove->Sys_FloatTime = Sys_DoubleTime;
	clgame.pmove->PM_StuckTouch = pfnStuckTouch;
	clgame.pmove->PM_PointContents = (void*)PM_CL_PointContents;
	clgame.pmove->PM_TruePointContents = pfnTruePointContents;
	clgame.pmove->PM_HullPointContents = (void*)PM_HullPointContents;
	clgame.pmove->PM_PlayerTrace = pfnPlayerTrace;
	clgame.pmove->PM_TraceLine = PM_CL_TraceLine;
	clgame.pmove->RandomLong = COM_RandomLong;
	clgame.pmove->RandomFloat = COM_RandomFloat;
	clgame.pmove->PM_GetModelType = pfnGetModelType;
	clgame.pmove->PM_GetModelBounds = pfnGetModelBounds;
	clgame.pmove->PM_HullForBsp = pfnHullForBsp;
	clgame.pmove->PM_TraceModel = pfnTraceModel;
	clgame.pmove->COM_FileSize = COM_FileSize;
	clgame.pmove->COM_LoadFile = COM_LoadFile;
	clgame.pmove->COM_FreeFile = COM_FreeFile;
	clgame.pmove->memfgets = Q_memfgets;
	clgame.pmove->PM_PlaySound = pfnPlaySound;
	clgame.pmove->PM_TraceTexture = PM_CL_TraceTexture;
	clgame.pmove->PM_PlaybackEventFull = pfnPlaybackEventFull;
	clgame.pmove->PM_PlayerTraceEx = pfnPlayerTraceEx;
	clgame.pmove->PM_TestPlayerPositionEx = pfnTestPlayerPositionEx;
	clgame.pmove->PM_TraceLineEx = pfnTraceLineEx;
	clgame.pmove->PM_TraceSurface = pfnTraceSurface;

	// initalize pmove
	clgame.dllFuncs.pfnPlayerMoveInit( clgame.pmove );
}

static void CL_SetupPMove( playermove_t *pmove, const local_state_t *from, const usercmd_t *ucmd, qboolean runfuncs, double time )
{
	const entity_state_t	*ps;
	const clientdata_t	*cd;

	ps = &from->playerstate;
	cd = &from->client;

	pmove->player_index = ps->number - 1;

	// a1ba: workaround bug where the server refuse to send our local player in delta
	// cl.playernum, in theory, must be equal to our local player index anyway
	//
	// this might not be a real solution, since everything else will be bogus
	// but we need to properly run prediction and avoid potential memory
	// corruption
	if( pmove->player_index < 0 )
		pmove->player_index = bound( 0, cl.playernum, cl.maxclients - 1 );

	pmove->multiplayer = (cl.maxclients > 1);
	pmove->runfuncs = runfuncs;
	pmove->time = time * 1000.0f;
	pmove->frametime = ucmd->msec / 1000.0f;
	VectorCopy( ps->origin, pmove->origin );
	VectorCopy( ps->angles, pmove->angles );
	VectorCopy( pmove->angles, pmove->oldangles );
	VectorCopy( cd->velocity, pmove->velocity );
	VectorCopy( ps->basevelocity, pmove->basevelocity );
	VectorCopy( cd->view_ofs, pmove->view_ofs );
	VectorClear( pmove->movedir );
	pmove->flDuckTime = (float)cd->flDuckTime;
	pmove->bInDuck = cd->bInDuck;
	pmove->usehull = ps->usehull;
	pmove->flTimeStepSound = cd->flTimeStepSound;
	pmove->iStepLeft = ps->iStepLeft;
	pmove->flFallVelocity = ps->flFallVelocity;
	pmove->flSwimTime = (float)cd->flSwimTime;
	VectorCopy( cd->punchangle, pmove->punchangle );
	pmove->effects = ps->effects;
	pmove->flags = cd->flags;
	pmove->gravity = ps->gravity;
	pmove->friction = ps->friction;
	pmove->oldbuttons = ps->oldbuttons;
	pmove->waterjumptime = (float)cd->waterjumptime;
	pmove->dead = (cl.local.health <= 0);
	pmove->deadflag = cd->deadflag;
	pmove->spectator = (cls.spectator != 0);
	pmove->movetype = ps->movetype;
	pmove->onground = ps->onground;
	pmove->waterlevel = cd->waterlevel;
	pmove->watertype = cd->watertype;
	pmove->maxspeed = clgame.movevars.maxspeed;
	pmove->clientmaxspeed = cd->maxspeed;
	pmove->iuser1 = cd->iuser1;
	pmove->iuser2 = cd->iuser2;
	pmove->iuser3 = cd->iuser3;
	pmove->iuser4 = cd->iuser4;
	pmove->fuser1 = cd->fuser1;
	pmove->fuser2 = cd->fuser2;
	pmove->fuser3 = cd->fuser3;
	pmove->fuser4 = cd->fuser4;
	VectorCopy( cd->vuser1, pmove->vuser1 );
	VectorCopy( cd->vuser2, pmove->vuser2 );
	VectorCopy( cd->vuser3, pmove->vuser3 );
	VectorCopy( cd->vuser4, pmove->vuser4 );
	pmove->cmd = *ucmd;	// copy current cmds

	Q_strncpy( pmove->physinfo, cls.physinfo, sizeof( pmove->physinfo ));
}

static const void CL_FinishPMove( const playermove_t *pmove, local_state_t *to )
{
	entity_state_t	*ps;
	clientdata_t	*cd;

	ps = &to->playerstate;
	cd = &to->client;

	cd->flags = pmove->flags;
	cd->bInDuck = pmove->bInDuck;
	cd->flTimeStepSound = pmove->flTimeStepSound;
	cd->flDuckTime = (int)pmove->flDuckTime;
	cd->flSwimTime = (int)pmove->flSwimTime;
	cd->waterjumptime = (int)pmove->waterjumptime;
	cd->watertype = pmove->watertype;
	cd->waterlevel = pmove->waterlevel;
	cd->maxspeed = pmove->clientmaxspeed;
	cd->deadflag = pmove->deadflag;
	VectorCopy( pmove->velocity, cd->velocity );
	VectorCopy( pmove->view_ofs, cd->view_ofs );
	VectorCopy( pmove->origin, ps->origin );
	VectorCopy( pmove->angles, ps->angles );
	VectorCopy( pmove->basevelocity, ps->basevelocity );
	VectorCopy( pmove->punchangle, cd->punchangle );
	ps->oldbuttons = (uint)pmove->cmd.buttons;
	ps->friction = pmove->friction;
	ps->movetype = pmove->movetype;
	ps->onground = pmove->onground;
	ps->effects = pmove->effects;
	ps->usehull = pmove->usehull;
	ps->iStepLeft = pmove->iStepLeft;
	ps->flFallVelocity = pmove->flFallVelocity;
	cd->iuser1 = pmove->iuser1;
	cd->iuser2 = pmove->iuser2;
	cd->iuser3 = pmove->iuser3;
	cd->iuser4 = pmove->iuser4;
	cd->fuser1 = pmove->fuser1;
	cd->fuser2 = pmove->fuser2;
	cd->fuser3 = pmove->fuser3;
	cd->fuser4 = pmove->fuser4;
	VectorCopy( pmove->vuser1, cd->vuser1 );
	VectorCopy( pmove->vuser2, cd->vuser2 );
	VectorCopy( pmove->vuser3, cd->vuser3 );
	VectorCopy( pmove->vuser4, cd->vuser4 );
}

#if XASH_PSP
/*
a local_state_t is ~6.4 KB, ~5.6 KB of it the 64 weapon slots, and one is copied for
every predicted move. The slots past the highest weapon the server sent are zero in the
state each prediction starts from, so only the slots up to the highest one ever used
are copied: nothing is written above it, so it stays zero in every state.
*/
static int pred_weaponslots;

static void CL_CopyLocalState( local_state_t *to, const local_state_t *from )
{
	if( to == from )
		return;
	to->playerstate = from->playerstate;
	to->client = from->client;
	memcpy( to->weapondata, from->weapondata, pred_weaponslots * sizeof( to->weapondata[0] ));
}

static void CL_CountWeaponSlots( const weapon_data_t *weapondata )
{
	int i;

	for( i = MAX_LOCAL_WEAPONS; i > pred_weaponslots && !weapondata[i - 1].m_iId; i-- );
	pred_weaponslots = i;
}
#endif

/*
=================
CL_RunUsercmd

Runs prediction code for user cmd
=================
*/
static void CL_RunUsercmd( local_state_t *from, local_state_t *to, usercmd_t *u, qboolean runfuncs, double *time, unsigned int random_seed )
{
	usercmd_t		cmd;

	if( u->msec > 50 )
	{
		local_state_t	temp;
		usercmd_t		split;

#if !XASH_PSP
		memset( &temp, 0, sizeof( temp ));
#endif
		// PSP: no memset, the call below assigns all of temp before reading it (6.4 KB)

		split = *u;
		split.msec /= 2;
		CL_RunUsercmd( from, &temp, &split, runfuncs, time, random_seed );
		split.impulse = split.weaponselect = 0;
		CL_RunUsercmd( &temp, to, &split, runfuncs, time, random_seed );
		return;
	}

	cmd = *u;	// deal with local copy
#if XASH_PSP
	CL_CopyLocalState( to, from );
#else
	*to = *from;
#endif

	if( CL_IsPredicted( ))
	{
		// setup playermove state
		CL_SetupPMove( clgame.pmove, from, &cmd, runfuncs, *time );

		// motor!
		clgame.dllFuncs.pfnPlayerMove( clgame.pmove, false );

		// copy results back to client
		CL_FinishPMove( clgame.pmove, to );

		if( clgame.pmove->onground > 0 && clgame.pmove->onground < clgame.pmove->numphysent )
			cl.local.lastground = clgame.pmove->physents[clgame.pmove->onground].info;
		else cl.local.lastground = clgame.pmove->onground; // world(0) or in air(-1)
	}

	clgame.dllFuncs.pfnPostRunCmd( from, to, &cmd, runfuncs, *time, random_seed );

	*time += (double)cmd.msec / 1000.0;
}


/*
=================
CL_MoveSpectatorCamera

spectator movement code
=================
*/
void CL_MoveSpectatorCamera( void )
{
	double	time = cl.time;

	if( !cls.spectator )
		return;

	CL_SetUpPlayerPrediction( false, true );
	CL_SetSolidPlayers( cl.playernum );
	CL_RunUsercmd( &cls.spectator_state, &cls.spectator_state, &cl.cmd, true, &time, (uint)( time * 100.0 ));

	VectorCopy( cls.spectator_state.client.velocity, cl.simvel );
	VectorCopy( cls.spectator_state.client.origin, cl.simorg );
	VectorCopy( cls.spectator_state.client.punchangle, cl.punchangle );
	VectorCopy( cls.spectator_state.client.view_ofs, cl.viewheight );
}

#if XASH_PSP
// commands up to pred_done were already simulated from this server frame and acknowledgement.
// Sent commands never change, so their results in cl.predicted_frames stay valid until the next packet
// and only the new commands need to run: saves most of the prediction cost at low framerates
static int pred_parsecount = -1;
static uint pred_ack, pred_done;

static void CL_SkipUsercmdTime( int msec, double *time )
{
	// same steps as CL_RunUsercmd, so the time adds up exactly the same
	if( msec > 50 )
	{
		CL_SkipUsercmdTime( msec / 2, time );
		CL_SkipUsercmdTime( msec / 2, time );
		return;
	}
	*time += (double)msec / 1000.0;
}

/*
=================
CL_ReusePrediction

A packet acknowledges some of the commands predicted so far. When the server's state after the
newest of them is what the prediction had, the predicted states of the commands after it are
still good: move them to where this packet's prediction keeps them instead of simulating them
all again (~0.3 ms a player move, the whole unacknowledged window after every packet).
Moving entities that changed since are only seen on the next mismatch, and a full prediction
runs at least every PRED_REUSE_MAXTIME seconds for the state not compared here.
=================
*/
#define PRED_REUSE_MAXTIME 1.0
static double pred_redotime;

static qboolean CL_PredFloatsMatch( const float *a, const float *b, int n, float eps )
{
	for( int i = 0; i < n; i++ )
	{
		if( fabsf( a[i] - b[i] ) > eps )
			return false;
	}
	return true;
}

static qboolean CL_PredictionMatches( const local_state_t *p, const frame_t *frame )
{
	const clientdata_t *a = &p->client, *b = &frame->clientdata;
	const entity_state_t *pa = &p->playerstate, *pb = &frame->playerstate[cl.playernum];

	// the tolerances are above the precision the server sends these with
	if( !CL_PredFloatsMatch( a->origin, b->origin, 3, 0.1f ) || !CL_PredFloatsMatch( pa->origin, pb->origin, 3, 0.2f )
		|| !CL_PredFloatsMatch( a->velocity, b->velocity, 3, 0.5f ) || !CL_PredFloatsMatch( a->punchangle, b->punchangle, 3, 0.3f )
		|| !CL_PredFloatsMatch( a->view_ofs, b->view_ofs, 3, 0.5f ))
		return false;

	if( a->flags != b->flags || a->waterlevel != b->waterlevel || a->watertype != b->watertype || a->bInDuck != b->bInDuck
		|| a->viewmodel != b->viewmodel || a->weaponanim != b->weaponanim || a->m_iId != b->m_iId || a->deadflag != b->deadflag
		|| a->weapons != b->weapons || pa->usehull != pb->usehull || pa->movetype != pb->movetype )
		return false;

	if( a->ammo_shells != b->ammo_shells || a->ammo_nails != b->ammo_nails || a->ammo_cells != b->ammo_cells || a->ammo_rockets != b->ammo_rockets
		|| a->iuser1 != b->iuser1 || a->iuser2 != b->iuser2 || a->iuser3 != b->iuser3 || a->iuser4 != b->iuser4 )
		return false;

	if( abs( a->flTimeStepSound - b->flTimeStepSound ) > 2 || abs( a->flDuckTime - b->flDuckTime ) > 2
		|| abs( a->flSwimTime - b->flSwimTime ) > 2 || abs( a->waterjumptime - b->waterjumptime ) > 2 )
		return false;

	if( fabsf( a->health - b->health ) > 0.5f || fabsf( a->maxspeed - b->maxspeed ) > 0.5f || fabsf( a->fov - b->fov ) > 0.5f
		|| fabsf( a->m_flNextAttack - b->m_flNextAttack ) > 0.01f || !CL_PredFloatsMatch( &a->fuser1, &b->fuser1, 4, 0.01f ))
		return false;

	for( int i = 0; i < pred_weaponslots; i++ )
	{
		const weapon_data_t *wa = &p->weapondata[i], *wb = &frame->weapondata[i];

		if( wa->m_iId != wb->m_iId || wa->m_iClip != wb->m_iClip || wa->m_fInReload != wb->m_fInReload
			|| wa->m_fInSpecialReload != wb->m_fInSpecialReload || wa->m_fInZoom != wb->m_fInZoom
			|| wa->m_iWeaponState != wb->m_iWeaponState || wa->iuser1 != wb->iuser1 || wa->iuser2 != wb->iuser2
			|| wa->iuser3 != wb->iuser3 || wa->iuser4 != wb->iuser4 )
			return false;

		if( fabsf( wa->m_flNextPrimaryAttack - wb->m_flNextPrimaryAttack ) > 0.01f
			|| fabsf( wa->m_flNextSecondaryAttack - wb->m_flNextSecondaryAttack ) > 0.01f
			|| fabsf( wa->m_flTimeWeaponIdle - wb->m_flTimeWeaponIdle ) > 0.01f
			|| fabsf( wa->m_flNextReload - wb->m_flNextReload ) > 0.01f
			|| fabsf( wa->m_flPumpTime - wb->m_flPumpTime ) > 0.01f
			|| fabsf( wa->m_fReloadTime - wb->m_fReloadTime ) > 0.01f
			|| !CL_PredFloatsMatch( &wa->fuser1, &wb->fuser1, 4, 0.01f ))
			return false;
	}
	return true;
}

static qboolean CL_ReusePrediction( void )
{
	const uint ack = cls.netchan.incoming_acknowledged;
	const int dparse = cl.parsecount - pred_parsecount;
	const int dack = (int)( ack - pred_ack );
	const int shift = dparse - dack; // slot of a command, this packet minus the last prediction
	const frame_t *frame = &cl.frames[cl.parsecountmod];

	if( pred_parsecount < 0 || cls.state != ca_active || cls.spectator || !CL_IsPredicted( ) || !cl.validsequence || !frame->valid )
		return false;
	if( host.realtime - pred_redotime > PRED_REUSE_MAXTIME || host.realtime < pred_redotime )
		return false;

	// the acknowledged command must be one the last prediction ran, its slot not reused since
	if( dparse <= 0 || dack < 0 || (int)( ack - pred_done ) > 0 || dparse + (int)( pred_done - pred_ack ) >= CL_UPDATE_MASK )
		return false;

	CL_CountWeaponSlots( frame->weapondata );
	if( !CL_PredictionMatches( &cl.predicted_frames[( pred_parsecount + dack ) & CL_UPDATE_MASK], frame ))
		return false;

	// the commands after the acknowledged one, to their slots for this packet
	if( shift < 0 )
	{
		for( uint c = ack + 1; (int)( c - pred_done ) <= 0; c++ )
			CL_CopyLocalState( &cl.predicted_frames[( cl.parsecount + (int)( c - ack )) & CL_UPDATE_MASK], &cl.predicted_frames[( pred_parsecount + (int)( c - pred_ack )) & CL_UPDATE_MASK] );
	}
	else if( shift > 0 )
	{
		for( uint c = pred_done; (int)( c - ack ) > 0; c-- )
			CL_CopyLocalState( &cl.predicted_frames[( cl.parsecount + (int)( c - ack )) & CL_UPDATE_MASK], &cl.predicted_frames[( pred_parsecount + (int)( c - pred_ack )) & CL_UPDATE_MASK] );
	}

	pred_parsecount = cl.parsecount;
	pred_ack = ack;
	return true;
}
#endif

/*
=================
CL_PredictMovement

Sets cl.predicted.origin and cl.predicted.angles
=================
*/
void CL_PredictMovement( qboolean repredicting )
{
	runcmd_t		*to_cmd = NULL, *from_cmd;
	local_state_t	*from = NULL, *to = NULL;
	frame_t *frame = NULL;
	uint		i, stoppoint;
	double		f = 1.0;
	double		time;

	if( cls.state != ca_active || cls.spectator )
		return;

	if( cls.demoplayback && !repredicting )
		CL_DemoInterpolateAngles();

	CL_SetUpPlayerPrediction( false, false );

	if( !cl.validsequence )
		return;

	if(( cls.netchan.outgoing_sequence - cls.netchan.incoming_acknowledged ) >= CL_UPDATE_MASK )
		return;

	// goldsrc checks for intermission here, so it technically allows sending commands
	// during intermission but completely disables any client updates, predicted or not
	if( cl.intermission )
		return;

	// this is the last frame received from the server
	frame = &cl.frames[cl.parsecountmod];

	if( !CL_IsPredicted( ))
	{
		VectorCopy( frame->clientdata.velocity, cl.simvel );
		VectorCopy( frame->clientdata.origin, cl.simorg );
		VectorCopy( frame->clientdata.punchangle, cl.punchangle );
		VectorCopy( frame->clientdata.view_ofs, cl.viewheight );
		cl.local.usehull = frame->playerstate[cl.playernum].usehull;
		cl.local.waterlevel = frame->clientdata.waterlevel;

		if( FBitSet( frame->clientdata.flags, FL_ONGROUND ))
			cl.local.onground = frame->playerstate[cl.playernum].onground;
		else cl.local.onground = -1;
	}

	from = &cl.predicted_frames[cl.parsecountmod];
	from_cmd = &cl.commands[cls.netchan.incoming_acknowledged & CL_UPDATE_MASK];
#if XASH_PSP
	CL_CountWeaponSlots( frame->weapondata );
	memcpy( from->weapondata, frame->weapondata, pred_weaponslots * sizeof( from->weapondata[0] ));
#else
	memcpy( from->weapondata, frame->weapondata, sizeof( from->weapondata ));
#endif
	from->playerstate = frame->playerstate[cl.playernum];
	from->client = frame->clientdata;
	if( !frame->valid ) return;

	time = frame->time;
	stoppoint = ( repredicting ) ? 0 : 1;
#if XASH_PSP
	// a demo's newest command is recorded: when its events already ran, simulate it here so
	// CL_CreateCmd doesn't run it once more
	if( repredicting && cls.demoplayback && cl.commands[cls.netchan.outgoing_sequence & CL_UPDATE_MASK].processedfuncs )
		stoppoint = 1;
#endif
	cl.local.repredicting = repredicting;
	cl.local.onground = -1;

	// predict forward until cl.time <= to->senttime
	CL_PushPMStates();
	CL_SetSolidPlayers( cl.playernum );
#if XASH_PSP
	// the packet's physents are the last run's until they're built again, the players come after them
	static uint reach_build;
	PM_BeginReachCache( clgame.pmove, solid.build == reach_build && clgame.oldphyscount == solid.numphysent ? solid.numphysent : 0 );
	reach_build = solid.build;
#endif

#if XASH_PSP
	uint last_done = cls.netchan.incoming_acknowledged;
#endif
	for( i = 1; i < CL_UPDATE_MASK && cls.netchan.incoming_acknowledged + i < cls.netchan.outgoing_sequence + stoppoint; i++ )
	{
		uint		current_command;
		uint		current_command_mod;
		qboolean		runfuncs;

		current_command = cls.netchan.incoming_acknowledged + i;
		current_command_mod = current_command & CL_UPDATE_MASK;

		to = &cl.predicted_frames[(cl.parsecountmod + i) & CL_UPDATE_MASK];
		to_cmd = &cl.commands[current_command_mod];
		runfuncs = ( !repredicting && !to_cmd->processedfuncs );

#if XASH_PSP
		if( !runfuncs && cl.parsecount == pred_parsecount && cls.netchan.incoming_acknowledged == pred_ack && (int)( current_command - pred_done ) <= 0 )
			CL_SkipUsercmdTime( to_cmd->cmd.msec, &time ); // the result is still in *to
		else
#endif
		CL_RunUsercmd( from, to, &to_cmd->cmd, runfuncs, &time, current_command );
		VectorCopy( to->playerstate.origin, cl.local.predicted_origins[current_command_mod] );
		to_cmd->processedfuncs = true;
#if XASH_PSP
		last_done = current_command;
#endif

		if( to_cmd->senttime >= host.realtime )
			break;

		from = to;
		from_cmd = to_cmd;
	}

#if XASH_PSP
	// the newest command isn't sent yet and can still change, but a demo's are all recorded
	// (and as long as the frames were when recording, ~4 player moves each in fight1)
	pred_parsecount = cl.parsecount;
	pred_ack = cls.netchan.incoming_acknowledged;
	if( repredicting )
		pred_redotime = host.realtime;
	if( cls.demoplayback || (int)( last_done - cls.netchan.outgoing_sequence ) < 0 )
		pred_done = last_done;
	else pred_done = cls.netchan.outgoing_sequence - 1;
#endif

#if XASH_PSP
	PM_EndReachCache();
#endif
	CL_PopPMStates();

	if(( i == CL_UPDATE_MASK ) || ( !to && !repredicting ))
	{
		cl.local.repredicting = false;
		return; // net hasn't deliver packets in a long time...
	}

	if( !to )
	{
		to = from;
		to_cmd = from_cmd;
	}

	if( !CL_IsPredicted( ))
	{
		// keep onground actual
		if( FBitSet( frame->clientdata.flags, FL_ONGROUND ))
			cl.local.onground = frame->playerstate[cl.playernum].onground;
		else cl.local.onground = -1;

		if( !repredicting || !cl_lw.value )
			cl.local.viewmodel = to->client.viewmodel;
		cl.local.repredicting = false;
		cl.local.moving = false;
		return;
	}

	// now interpolate some fraction of the final frame
	if( to_cmd->senttime != from_cmd->senttime )
		f = bound( 0.0, ( host.realtime - from_cmd->senttime ) / ( to_cmd->senttime - from_cmd->senttime ), 1.0 );
	else f = 0.0;

	if( CL_PlayerTeleported( from, to ))
	{
		VectorCopy( to->client.velocity, cl.simvel );
		VectorCopy( to->playerstate.origin, cl.simorg );
		VectorCopy( to->client.punchangle, cl.punchangle );
		VectorCopy( to->client.view_ofs, cl.viewheight );
	}
	else
	{
		VectorLerp( from->playerstate.origin, f, to->playerstate.origin, cl.simorg );
		VectorLerp( from->client.velocity, f, to->client.velocity, cl.simvel );
		VectorLerp( from->client.punchangle, f, to->client.punchangle, cl.punchangle );

		if( from->playerstate.usehull == to->playerstate.usehull )
			VectorLerp( from->client.view_ofs, f, to->client.view_ofs, cl.viewheight );
		else VectorCopy( to->client.view_ofs, cl.viewheight );
	}

	cl.local.waterlevel = to->client.waterlevel;
	cl.local.usehull = to->playerstate.usehull;
	if( !repredicting || !cl_lw.value )
		cl.local.viewmodel = to->client.viewmodel;

	if( FBitSet( to->client.flags, FL_ONGROUND ))
	{
		cl_entity_t	*ent = CL_GetEntityByIndex( cl.local.lastground );
		cl.local.onground = cl.local.lastground;
		cl.local.moving = false;

		if( ent )
		{
			vec3_t delta;

			delta[0] = ent->curstate.origin[0] - ent->prevstate.origin[0];
			delta[1] = ent->curstate.origin[1] - ent->prevstate.origin[1];
			delta[2] = 0.0f;

			if( VectorLength( delta ) > 0.0f )
			{
				cls.correction_time = 0;
				cl.local.moving = true;
			}
		}
	}
	else
	{
		cl.local.onground = -1;
		cl.local.moving = false;
	}

	if( cls.correction_time > 0 && !cl_nosmooth.value && cl_smoothtime.value )
	{
		vec3_t delta;
		float frac;

		// only decay timer once per frame
		if( !repredicting )
			cls.correction_time -= host.frametime;

		// Make sure smoothtime is postive
		if( cl_smoothtime.value <= 0.0f )
			Cvar_DirectSet( &cl_smoothtime, "0.1" );

		// Clamp from 0 to cl_smoothtime.value
		cls.correction_time = bound( 0.0, cls.correction_time, cl_smoothtime.value );

		// Compute backward interpolation fraction along full correction
		frac = 1.0f - cls.correction_time / cl_smoothtime.value;

		// Determine how much error we still have to make up for
		VectorSubtract( cl.simorg, cl.local.lastorigin, delta );

		// Scale the error by the backlerp fraction
		VectorScale( delta, frac, delta );

		// Go some fraction of the way
		// FIXME, Probably can't do this any more
		VectorAdd( cl.local.lastorigin, delta, cl.simorg );
	}

	VectorCopy( cl.simorg, cl.local.lastorigin );
	cl.local.repredicting = false;
}
