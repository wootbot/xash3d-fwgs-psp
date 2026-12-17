/*
cl_tent.c - temp entity effects management
Copyright (C) 2009 Uncle Mike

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
#include "r_efx.h"
#include "entity_types.h"
#include "triangleapi.h"
#include "cl_tent.h"
#include "pm_local.h"
#include "studio.h"
#include "wadfile.h"	// acess decal size
#include "sound.h"
#if XASH_PSP
#include "mod_local.h"
#include <psputils.h>
#endif

/*
==============================================================

TEMPENTS MANAGEMENT

==============================================================
*/
#define FLASHLIGHT_DISTANCE		2000	// in units
#define SHARD_VOLUME		12.0f	// on shard ever n^3 units
#define MAX_MUZZLEFLASH		3

static TEMPENTITY *cl_active_tents;
static TEMPENTITY *cl_free_tents;
#if XASH_PSP
static convar_t *cl_tents_cap;
static int cl_tents_active;

// a cap on live temp entities below max_tempents: the client DLL walks
// every one each frame, and a firefight spawns hundreds of blood drips
static qboolean CL_TempEntCapped( void )
{
	return cl_tents_cap && cl_tents_cap->value > 0 && cl_tents_active >= cl_tents_cap->value;
}
#endif
static TEMPENTITY *cl_tempents = NULL;		// entities pool
#if XASH_PSP
// the clusters each temp entity's box touches, kept while the box doesn't move:
// most temp entities are shells and gibs lying still, and walking the BSP for
// their visibility every frame was ~1.5 ms in a firefight
typedef struct
{
	vec3_t	mins, maxs;
	model_t	*world;
	int	count; // 0: not cached
	int	clusters[4];
} tentvis_t;

static tentvis_t *cl_tentvis;

// the temp entities on the Media Engine, the main CPU's part
static struct
{
	qboolean		posted;
	uint32_t		ticket;
	double		time, oldtime;
	uint		serial;
} cl_metent;

static uint cl_tents_serial;	// changes whenever one is allocated or freed
static convar_t *cl_tents_me;

static void CL_MeTentsWait( void )
{
	PSP_MeWaitFor( cl_metent.ticket );
	cl_metent.ticket = 0;
}
#endif

static model_t *cl_sprite_muzzleflash[MAX_MUZZLEFLASH];	// muzzle flashes
static model_t *cl_sprite_ricochet = NULL;
static model_t *cl_sprite_glow = NULL;
model_t        *cl_sprite_dot = NULL;
model_t        *cl_sprite_shell = NULL;

static const char *const cl_default_sprites[] =
{
	// built-in sprites
	"sprites/muzzleflash1.spr",
	"sprites/muzzleflash2.spr",
	"sprites/muzzleflash3.spr",
	"sprites/dot.spr",
	"sprites/animglow01.spr",
	"sprites/richo1.spr",
	"sprites/shellchrome.spr",
};

static void CL_PlayerDecal( int playerIndex, int textureIndex, int entityIndex, float *pos );

/*
================
CL_LoadClientSprites

INTERNAL RESOURCE
================
*/
void CL_LoadClientSprites( void )
{
	cl_sprite_muzzleflash[0] = CL_LoadClientSprite( cl_default_sprites[0] );
	cl_sprite_muzzleflash[1] = CL_LoadClientSprite( cl_default_sprites[1] );
	cl_sprite_muzzleflash[2] = CL_LoadClientSprite( cl_default_sprites[2] );

	cl_sprite_dot = CL_LoadClientSprite( cl_default_sprites[3] );
	cl_sprite_glow = CL_LoadClientSprite( cl_default_sprites[4] );
	cl_sprite_ricochet = CL_LoadClientSprite( cl_default_sprites[5] );
	cl_sprite_shell = CL_LoadClientSprite( cl_default_sprites[6] );
}

/*
================
CL_AddClientResource

add client-side resource to list
================
*/
void CL_AddClientResource( const char *filename, int type )
{
	resource_t	*p, *pResource;

	for( p = cl.resourcesneeded.pNext; p != &cl.resourcesneeded; p = p->pNext )
	{
		if( !Q_stricmp( p->szFileName, filename ))
			break;
	}

	if( p != &cl.resourcesneeded )
		return; // already in list?

	pResource = Mem_Calloc( cls.mempool, sizeof( resource_t ));

	Q_strncpy( pResource->szFileName, filename, sizeof( pResource->szFileName ));
	pResource->type = type;
	pResource->nIndex = -1; // client resource marker
	pResource->nDownloadSize = 1;
	pResource->ucFlags |= RES_WASMISSING;

	CL_AddToResourceList( pResource, &cl.resourcesneeded );
}

/*
================
CL_AddClientResources

client resources not precached by server
================
*/
void CL_AddClientResources( void )
{
	const char *snd;
	char	filepath[MAX_QPATH];

	// don't request resources from localhost or in quake-compatibility mode
	if( cl.maxclients <= 1 || Host_IsQuakeCompatible( ))
		return;

	// check sprites first
	for( int i = 0; i < ARRAYSIZE( cl_default_sprites ); i++ )
	{
		if( !FS_FileExists( cl_default_sprites[i], false ))
			CL_AddClientResource( cl_default_sprites[i], t_model );
	}

	// then check sounds
	for( int i = 0; ( snd = SoundList_Get( BouncePlayerShell, i )); i++ )
	{
		Q_snprintf( filepath, sizeof( filepath ), DEFAULT_SOUNDPATH "%s", snd );

		if( !FS_FileExists( filepath, false ))
			CL_AddClientResource( snd, t_sound );
	}

	for( int i = 0; ( snd = SoundList_Get( BounceWeaponShell, i )); i++ )
	{
		Q_snprintf( filepath, sizeof( filepath ), DEFAULT_SOUNDPATH "%s", snd );

		if( !FS_FileExists( filepath, false ))
			CL_AddClientResource( snd, t_sound );
	}

	for( int i = 0; ( snd = SoundList_Get( Explode, i )); i++ )
	{
		Q_snprintf( filepath, sizeof( filepath ), DEFAULT_SOUNDPATH "%s", snd );

		if( !FS_FileExists( filepath, false ))
			CL_AddClientResource( snd, t_sound );
	}

#if 0	// ric sounds was precached by server-side
	for( int i = 0; ( snd = SoundList_Get( Ricochet, i )); i++ )
	{
		Q_snprintf( filepath, sizeof( filepath ), DEFAULT_SOUNDPATH "%s", snd );

		if( !FS_FileExists( filepath, false ))
			CL_AddClientResource( snd, t_sound );
	}
#endif
}

/*
================
CL_ClearTempEnts

================
*/
static void CL_ClearTempEnts( void )
{
	if( !cl_tempents ) return;

#if XASH_PSP
	CL_MeTentsWait();
	cl_metent.posted = false;
#endif
	for( int i = 0; i < GI->max_tents - 1; i++ )
	{
		cl_tempents[i].next = &cl_tempents[i+1];
		cl_tempents[i].entity.trivial_accept = INVALID_HANDLE;
	}

	cl_tempents[GI->max_tents-1].next = NULL;
	cl_free_tents = cl_tempents;
	cl_active_tents = NULL;
#if XASH_PSP
	cl_tents_active = 0;
	if( cl_tentvis )
		memset( cl_tentvis, 0, sizeof( *cl_tentvis ) * GI->max_tents );
#endif
}

/*
================
CL_InitTempents

================
*/
void CL_InitTempEnts( void )
{
#if XASH_PSP
	// the arrays are the map heap's (CL_PSPAllocEffects)
	cl_tents_me = Cvar_Get( "cl_tents_me", "1", 0, "simulate temp entities on the Media Engine" );
	cl_tents_cap = Cvar_Get( "cl_tents_cap", "32", FCVAR_ARCHIVE, "most temp entities alive at once (0 = max_tempents)" );
#endif
	CL_ClearTempEnts();

	// load tempent sprites (glowshell, muzzleflashes etc)
	CL_LoadClientSprites ();
}

#if XASH_PSP
/*
================
CL_PSPAllocEffects

the temp entities (~500 KB), particles and beams in the map heap: freed only before
it starts over online (CL_PSPFreeEffects) and allocated again first in the new one,
so they get the same addresses. The client library keeps pointers to its egon beams
until the next map's InitHUD, they still point at the same slots then
================
*/
void CL_PSPAllocEffects( poolhandle_t pool )
{
	if( !cl_tempents )
	{
		cl_tempents = Mem_Calloc( pool, sizeof( TEMPENTITY ) * GI->max_tents );
		cl_tentvis = Mem_Calloc( pool, sizeof( *cl_tentvis ) * GI->max_tents );
		CL_ClearTempEnts();
		Con_Reportf( "%s: temp entities at %p\n", __func__, cl_tempents );
	}
	CL_PSPAllocParticles( pool );
}

void CL_PSPFreeEffects( void )
{
	CL_FreeTempEnts();
	cl_free_tents = cl_active_tents = NULL;
	cl_tents_active = 0;
	CL_PSPFreeParticles();
}
#endif

/*
================
CL_FreeTempEnts

================
*/
void CL_FreeTempEnts( void )
{
#if XASH_PSP
	CL_MeTentsWait();
	cl_metent.posted = false;
#endif
	if( cl_tempents )
		Mem_Free( cl_tempents );
	cl_tempents = NULL;
#if XASH_PSP
	if( cl_tentvis )
		Mem_Free( cl_tentvis );
	cl_tentvis = NULL;
#endif
}

/*
==============
CL_PrepareTEnt

set default values
==============
*/
static void CL_PrepareTEnt( TEMPENTITY *pTemp, model_t *pmodel )
{
	int	frameCount = 0;
	int	modelIndex = 0;
	int	modelHandle = pTemp->entity.trivial_accept;

	memset( pTemp, 0, sizeof( *pTemp ));

	// use these to set per-frame and termination conditions / actions
	pTemp->entity.trivial_accept = modelHandle; // keep unchanged
	pTemp->flags = FTENT_NONE;
	pTemp->die = cl.time + 0.75f;

	if( pmodel ) frameCount = pmodel->numframes;
	else pTemp->flags |= FTENT_NOMODEL;

	pTemp->entity.curstate.modelindex = modelIndex;
	pTemp->entity.curstate.rendermode = kRenderNormal;
	pTemp->entity.curstate.renderfx = kRenderFxNone;
	pTemp->entity.curstate.rendercolor.r = 255;
	pTemp->entity.curstate.rendercolor.g = 255;
	pTemp->entity.curstate.rendercolor.b = 255;
	pTemp->frameMax = Q_max( 0, frameCount - 1 );
	pTemp->entity.curstate.renderamt = 255;
	pTemp->entity.curstate.body = 0;
	pTemp->entity.curstate.skin = 0;
	pTemp->entity.model = pmodel;
	pTemp->fadeSpeed = 0.5f;
	pTemp->hitSound = 0;
	pTemp->clientIndex = 0;
	pTemp->bounceFactor = 1;
	pTemp->entity.curstate.scale = 1.0f;
}

/*
==============
CL_TempEntPlaySound

play collide sound
==============
*/
static void CL_TempEntPlaySound( TEMPENTITY *pTemp, float damp )
{
	const char	*soundname = NULL;
	qboolean	isshellcasing = false;

	Assert( pTemp != NULL );

	float fvol = 0.8f;

	switch( pTemp->hitSound )
	{
	case BOUNCE_GLASS:
		soundname = SoundList_GetRandom( BounceGlass );
		break;
	case BOUNCE_METAL:
		soundname = SoundList_GetRandom( BounceMetal );
		break;
	case BOUNCE_FLESH:
		soundname = SoundList_GetRandom( BounceFlesh );
		break;
	case BOUNCE_WOOD:
		soundname = SoundList_GetRandom( BounceWood );
		break;
	case BOUNCE_SHRAP:
		soundname = SoundList_GetRandom( Ricochet );
		break;
	case BOUNCE_SHOTSHELL:
		soundname = SoundList_GetRandom( BounceWeaponShell );
		isshellcasing = true; // shell casings have different playback parameters
		fvol = 0.5f;
		break;
	case BOUNCE_SHELL:
		soundname = SoundList_GetRandom( BouncePlayerShell );
		isshellcasing = true; // shell casings have different playback parameters
		break;
	case BOUNCE_CONCRETE:
		soundname = SoundList_GetRandom( BounceConcrete );
		break;
	default:	// null sound
		return;
	}

	if( !soundname )
		return;

	int zvel = abs( pTemp->entity.baseline.origin[2] );

	// only play one out of every n
	if( isshellcasing )
	{
		// play first bounce, then 1 out of 3
		if( zvel < 200 && COM_RandomLong( 0, 3 ))
			return;
	}
	else
	{
		if( COM_RandomLong( 0, 5 ))
			return;
	}

	if( damp > 0.0f )
	{
		int	pitch;

		if( isshellcasing )
			fvol *= Q_min( 1.0f, ((float)zvel) / 350.0f );
		else fvol *= Q_min( 1.0f, ((float)zvel) / 450.0f );

		if( !COM_RandomLong( 0, 3 ) && !isshellcasing )
			pitch = COM_RandomLong( 95, 105 );
		else pitch = PITCH_NORM;

		sound_t handle = S_RegisterSound( soundname );
		S_StartSound( pTemp->entity.origin, -(pTemp - cl_tempents), CHAN_BODY, handle, fvol, ATTN_NORM, pitch, SND_STOP_LOOPING );
	}
}

#if XASH_PSP
/*
==============
CL_TempEntInPVS

TriBoxInPVS with the clusters of the box kept from the last frame
==============
*/
static qboolean CL_TempEntInPVS( cl_entity_t *pEntity, const vec3_t mins, const vec3_t maxs )
{
	const byte *visbits = ref.dllFuncs.Mod_GetCurrentVis( );
	const TEMPENTITY *pTemp = (const TEMPENTITY *)((byte *)pEntity - offsetof( TEMPENTITY, entity ));
	const ptrdiff_t i = pTemp - cl_tempents;

	if( !visbits || !cl_tentvis || i < 0 || i >= GI->max_tents )
		return Mod_BoxVisible( mins, maxs, visbits );

	tentvis_t *v = &cl_tentvis[i];

	if( v->count <= 0 || v->world != cl.worldmodel || !VectorCompare( v->mins, mins ) || !VectorCompare( v->maxs, maxs ))
	{
		v->count = Mod_BoxClusters( mins, maxs, v->clusters, ARRAYSIZE( v->clusters ));
		if( v->count < 0 )
		{
			v->count = 0;
			return Mod_BoxVisible( mins, maxs, visbits );
		}
		VectorCopy( mins, v->mins );
		VectorCopy( maxs, v->maxs );
		v->world = cl.worldmodel;
	}

	for( int j = 0; j < v->count; j++ )
	{
		if( CHECKVISBIT( visbits, v->clusters[j] ))
			return true;
	}
	return false;
}
#endif

/*
==============
CL_TEntAddEntity

add entity to renderlist
==============
*/
static int CL_TempEntAddEntity( cl_entity_t *pEntity )
{
	vec3_t mins, maxs;

	Assert( pEntity != NULL );

	if( !pEntity->model )
		return 0;

	VectorAdd( pEntity->origin, pEntity->model->mins, mins );
	VectorAdd( pEntity->origin, pEntity->model->maxs, maxs );

	// g-cont. just use PVS from previous frame
#if XASH_PSP
	if( CL_TempEntInPVS( pEntity, mins, maxs ))
#else
	if( TriBoxInPVS( mins, maxs ))
#endif
	{
		VectorCopy( pEntity->angles, pEntity->curstate.angles );
		VectorCopy( pEntity->origin, pEntity->curstate.origin );
		VectorCopy( pEntity->angles, pEntity->latched.prevangles );
		VectorCopy( pEntity->origin, pEntity->latched.prevorigin );

		// add to list
		CL_AddVisibleEntity( pEntity, ET_TEMPENTITY );

		return 1;
	}

	return 0;
}

#if XASH_PSP
/*
==============================================================

TEMPENTS ON THE MEDIA ENGINE

after the packets are read, the ME simulates the temp entities the way the
client DLL does (HUD_TempEntUpdate of the HLSDK) while the main CPU predicts and
links the packet entities. It only reads them: CL_TempEntUpdate applies the
results. Those that need callbacks, players or the entities around them stay
with the client DLL

==============================================================
*/
#define METENT_MAX		128

// what the client DLL has to do
#define METENT_DLLFLAGS	( FTENT_SINEWAVE|FTENT_FLICKER|FTENT_SPIRAL|FTENT_COLLIDEALL|FTENT_PLYRATTACHMENT|FTENT_SPARKSHOWER|FTENT_CLIENTCUSTOM )

enum
{
	METENT_DLL	= BIT( 0 ),	// not done here
	METENT_DEAD	= BIT( 1 ),
	METENT_CHANGED	= BIT( 2 ),	// nothing to copy otherwise
	METENT_SOUND	= BIT( 3 ),
	METENT_VISIBLE	= BIT( 4 ),
	METENT_RESTS	= BIT( 5 ),	// curstate and latched have its origin and angles already
};

typedef struct
{
	TEMPENTITY	*tent;
	uint		status;
	int		flags;
	float		die;
	vec3_t		origin, angles, velocity;
	float		frame;
	int		rendermode, renderamt;
	float		damp;
	vec3_t		from;	// the origin and die time it started from: the client DLL may change them
	float		fromdie;	// meanwhile (HUD_CreateEntities moves laser dots and beam flares)
} metent_t;

// read by the ME, only written by the main CPU
static struct
{
	const TEMPENTITY	*first;
	const hull_t	*hull;
	const byte	*vis;
	float		ft, time, gravity;
} cl_metent_job;

// written by the ME, cache lines of its own
static struct
{
	int		count;
	TEMPENTITY	*rest;	// the ones that didn't fit
	uint		pad[14];
	metent_t		tents[METENT_MAX];
} __attribute__(( aligned( 64 ))) cl_metent_res;

typedef struct
{
	const hull_t	*hull;
	float		fraction;
	vec3_t		normal;
	qboolean		allsolid, startsolid;
} metent_trace_t;

static int CL_MeTentContents( const hull_t *hull, int num, const vec3_t p )
{
	while( num >= 0 )
	{
		const mplane_t *plane = &hull->planes[hull->clipnodes16[num].planenum];
		num = hull->clipnodes16[num].children[PlaneDiff( p, plane ) < 0];
	}
	return num;
}

// PM_RecursiveHullCheck
static qboolean CL_MeTentHullCheck( metent_trace_t *tr, int num, float p1f, float p2f, const vec3_t p1, const vec3_t p2 )
{
	const hull_t *hull = tr->hull;
	const mplane_t *plane;
	float t1, t2, frac, midf;
	vec3_t mid;

	while( 1 )
	{
		if( num < 0 )
		{
			if( num != CONTENTS_SOLID )
				tr->allsolid = false;
			else tr->startsolid = true;
			return true;
		}

		plane = &hull->planes[hull->clipnodes16[num].planenum];
		t1 = PlaneDiff( p1, plane );
		t2 = PlaneDiff( p2, plane );

		if( t1 >= 0.0f && t2 >= 0.0f )
			num = hull->clipnodes16[num].children[0];
		else if( t1 < 0.0f && t2 < 0.0f )
			num = hull->clipnodes16[num].children[1];
		else break;
	}

	const int side = t1 < 0.0f;
	const mclipnode16_t *node = &hull->clipnodes16[num];

	// put the crosspoint DIST_EPSILON pixels on the near side
	frac = ( side ? t1 + DIST_EPSILON : t1 - DIST_EPSILON ) / ( t1 - t2 );
	if( !( frac >= 0.0f )) frac = 0.0f; // NaN too
	if( frac > 1.0f ) frac = 1.0f;

	midf = p1f + ( p2f - p1f ) * frac;
	VectorLerp( p1, frac, p2, mid );

	if( !CL_MeTentHullCheck( tr, node->children[side], p1f, midf, p1, mid ))
		return false;

	if( CL_MeTentContents( hull, node->children[side^1], mid ) != CONTENTS_SOLID )
		return CL_MeTentHullCheck( tr, node->children[side^1], midf, p2f, mid, p2 );

	if( tr->allsolid )
		return false;

	if( !side )
		VectorCopy( plane->normal, tr->normal );
	else VectorNegate( plane->normal, tr->normal );

	while( CL_MeTentContents( hull, hull->firstclipnode, mid ) == CONTENTS_SOLID )
	{
		frac -= 0.1f;
		if( !( frac >= 0.0f ))
			break;
		midf = p1f + ( p2f - p1f ) * frac;
		VectorLerp( p1, frac, p2, mid );
	}

	tr->fraction = midf;
	return false;
}

// EV_PlayerTrace of a point through the world
static float CL_MeTentTrace( const vec3_t start, const vec3_t end, vec3_t normal )
{
	metent_trace_t tr = { .hull = cl_metent_job.hull, .fraction = 1.0f, .allsolid = true };

	if( tr.hull->firstclipnode >= tr.hull->lastclipnode )
		return 1.0f;

	CL_MeTentHullCheck( &tr, tr.hull->firstclipnode, 0.0f, 1.0f, start, end );
	VectorCopy( tr.normal, normal );
	return tr.allsolid || tr.startsolid ? 0.0f : tr.fraction;
}

static qboolean CL_MeTentInPVS( const model_t *mod, const vec3_t origin )
{
	vec3_t mins, maxs;
	int clusters[32];

	if( !cl_metent_job.vis )
		return true;

	VectorAdd( origin, mod->mins, mins );
	VectorAdd( origin, mod->maxs, maxs );
	const int count = Mod_BoxClusters( mins, maxs, clusters, ARRAYSIZE( clusters ));

	for( int i = 0; i < count; i++ )
	{
		if( CHECKVISBIT( cl_metent_job.vis, clusters[i] ))
			return true;
	}
	return count < 0; // too many
}

// HUD_TempEntUpdate for one of them
static uint CL_MeTent( const TEMPENTITY *t, metent_t *r )
{
	const cl_entity_t *e = &t->entity;
	const float ft = cl_metent_job.ft, time = cl_metent_job.time;
	const float gravity = -ft * cl_metent_job.gravity;
	const float life = t->die - time;
	uint status = 0;
	qboolean add = true;

	if( FBitSet( t->flags, METENT_DLLFLAGS ) || ( FBitSet( t->flags, FTENT_COLLIDEWORLD ) && t->hitcallback ))
		return METENT_DLL;

	r->flags = t->flags;
	r->die = r->fromdie = t->die;
	VectorCopy( e->origin, r->from );
	r->frame = e->curstate.frame;
	r->rendermode = e->curstate.rendermode;
	r->renderamt = e->curstate.renderamt;

	if( life < 0.0f )
	{
		if( !FBitSet( t->flags, FTENT_FADEOUT ))
			return METENT_DEAD;

		if( r->rendermode == kRenderNormal )
			r->rendermode = kRenderTransTexture;
		r->renderamt = e->baseline.renderamt * ( 1.0f + life * t->fadeSpeed );
		if( r->renderamt <= 0 )
			return METENT_DEAD;
	}

	VectorCopy( e->angles, r->angles );
	VectorCopy( e->baseline.origin, r->velocity );
	VectorMA( e->origin, ft, r->velocity, r->origin );

	if( FBitSet( r->flags, FTENT_SPRANIMATE ))
	{
		r->frame += ft * e->curstate.framerate;
		if( r->frame >= t->frameMax )
		{
			r->frame -= (int)r->frame;

			if( !FBitSet( r->flags, FTENT_SPRANIMATELOOP ))
			{
				// this animating sprite isn't set to loop
				r->die = time;
				add = false;
			}
		}
	}
	else if( FBitSet( r->flags, FTENT_SPRCYCLE ))
	{
		r->frame += ft * 10.0f;
		if( r->frame >= t->frameMax )
			r->frame -= (int)r->frame;
	}

	if( add )
	{
		if( FBitSet( r->flags, FTENT_ROTATE ))
			VectorMA( r->angles, ft, e->baseline.angles, r->angles );

		if( FBitSet( r->flags, FTENT_COLLIDEWORLD ))
		{
			vec3_t normal;
			const float fraction = CL_MeTentTrace( e->origin, r->origin, normal );

			if( fraction != 1.0f )
			{
				float damp = t->bounceFactor;

				// place at contact point
				VectorMA( e->origin, fraction * ft, r->velocity, r->origin );

				if( FBitSet( r->flags, FTENT_GRAVITY|FTENT_SLOWGRAVITY ))
				{
					damp *= 0.5f;
					if( normal[2] > 0.9f && r->velocity[2] <= 0.0f && r->velocity[2] >= gravity * 3.0f )
					{
						damp = 0.0f; // stop
						ClearBits( r->flags, FTENT_ROTATE|FTENT_GRAVITY|FTENT_SLOWGRAVITY|FTENT_COLLIDEWORLD|FTENT_SMOKETRAIL );
						r->angles[0] = r->angles[2] = 0.0f;
					}
				}

				if( t->hitSound )
				{
					SetBits( status, METENT_SOUND );
					r->damp = damp;
				}

				if( FBitSet( r->flags, FTENT_COLLIDEKILL ))
				{
					// die on impact
					ClearBits( r->flags, FTENT_FADEOUT );
					r->die = time;
				}
				else
				{
					// reflect velocity, and rotation (fake)
					if( damp != 0.0f )
					{
						const float proj = DotProduct( r->velocity, normal );
						VectorMA( r->velocity, -proj * 2.0f, normal, r->velocity );
						r->angles[1] = -r->angles[1];
					}

					if( damp != 1.0f )
					{
						VectorScale( r->velocity, damp, r->velocity );
						VectorScale( r->angles, 0.9f, r->angles );
					}
				}
			}
		}

		if( FBitSet( r->flags, FTENT_GRAVITY ))
			r->velocity[2] += gravity;
		else if( FBitSet( r->flags, FTENT_SLOWGRAVITY ))
			r->velocity[2] += gravity * 0.5f;

		// cull to PVS of the last frame
		if( !FBitSet( r->flags, FTENT_NOMODEL ))
		{
			if( e->model && CL_MeTentInPVS( e->model, r->origin ))
			{
				SetBits( status, METENT_VISIBLE );
			}
			else if( !FBitSet( r->flags, FTENT_PERSIST ))
			{
				// if we can't draw it this frame, just dump it
				r->die = time;
				ClearBits( r->flags, FTENT_FADEOUT );
			}
		}
	}

	if( r->flags != t->flags || r->die != t->die || r->frame != e->curstate.frame || r->rendermode != e->curstate.rendermode
		|| r->renderamt != e->curstate.renderamt || !VectorCompare( r->origin, e->origin ) || !VectorCompare( r->angles, e->angles )
		|| !VectorCompare( r->velocity, e->baseline.origin ) || !VectorCompare( e->prevstate.origin, e->origin ))
		SetBits( status, METENT_CHANGED );

	if( VectorCompare( r->origin, e->curstate.origin ) && VectorCompare( r->angles, e->curstate.angles )
		&& VectorCompare( r->origin, e->latched.prevorigin ) && VectorCompare( r->angles, e->latched.prevangles ))
		SetBits( status, METENT_RESTS );

	return status;
}

static void CL_MeTentsJob( void *arg )
{
	const TEMPENTITY *t = cl_metent_job.first;
	int count;

	for( count = 0; t && count < METENT_MAX; t = t->next, count++ )
	{
		metent_t *r = &cl_metent_res.tents[count];

		r->tent = (TEMPENTITY *)t;
		r->status = CL_MeTent( t, r );
	}

	cl_metent_res.count = count;
	cl_metent_res.rest = (TEMPENTITY *)t;
}

/*
==============
CL_TempEntBegin

after the packets are read: starts the Media Engine on them
==============
*/
void CL_TempEntBegin( void )
{
	double time = cl.time, oldtime = cl.oldtime;

	// as CL_LerpPoint, in CL_EmitEntities
	if( cl_serverframetime() == 0.0 || cls.timedemo )
	{
		time = cl.mtime[0];
		if( cls.demoplayback )
			oldtime = cl.mtime[0] - cl_clientframetime();
	}

	const double ft = time - oldtime;

	CL_MeTentsWait();
	cl_metent.posted = false;

	if( cls.state != ca_active || !cl.video_prepped || cl.paused || ft <= 0.0 || !cl_active_tents || !cl.worldmodel )
		return;

	if( !cl_tents_me->value || !PSP_MeActive() || world.version == QBSP2_VERSION )
		return;

	cl_metent_job.first = cl_active_tents;
	cl_metent_job.hull = &cl.worldmodel->hulls[0];
	cl_metent_job.vis = ref.dllFuncs.Mod_GetCurrentVis();
	cl_metent_job.ft = ft;
	cl_metent_job.time = time;
	cl_metent_job.gravity = clgame.movevars.gravity;

	cl_metent.posted = true;
	cl_metent.time = time;
	cl_metent.oldtime = oldtime;
	cl_metent.serial = cl_tents_serial;
	cl_metent.ticket = PSP_MeRunKeep( CL_MeTentsJob, NULL );
}

/*
==============
CL_TempEntsFromMe

applies what the Media Engine computed, leaves the client DLL's ones in
cl_active_tents and puts the others into *first. False: they are all the DLL's
==============
*/
static qboolean CL_TempEntsFromMe( TEMPENTITY **first )
{
	TEMPENTITY **last = first;
	TEMPENTITY *dll = NULL, **dlllast = &dll;

	if( !cl_metent.posted )
		return false;

	cl_metent.posted = false;
	CL_MeTentsWait();

	if( !PSP_MeActive() || cl_metent.time != cl.time || cl_metent.oldtime != cl.oldtime || cl_metent.serial != cl_tents_serial )
		return false;

	sceKernelDcacheInvalidateRange( &cl_metent_res, 64 );
	const int count = cl_metent_res.count;
	if( count <= 0 || count > METENT_MAX )
		return false;
	sceKernelDcacheInvalidateRange( cl_metent_res.tents, ( count * sizeof( metent_t ) + 63 ) & ~63 );

	for( int i = 0; i < count; i++ )
	{
		const metent_t *r = &cl_metent_res.tents[i];
		TEMPENTITY *t = r->tent;
		cl_entity_t *e = &t->entity;

		// the client DLL moved it or changed its life since the ME read it: it runs this frame
		// the way it would without the ME, the results are out of date
		if( FBitSet( r->status, METENT_DLL ) || t->die != r->fromdie || !VectorCompare( e->origin, r->from ))
		{
			*dlllast = t;
			dlllast = &t->next;
			continue;
		}

		if( FBitSet( r->status, METENT_DEAD ))
		{
			t->next = cl_free_tents;
			cl_free_tents = t;
			continue;
		}

		*last = t;
		last = &t->next;

		if( FBitSet( r->status, METENT_CHANGED ))
		{
			VectorCopy( e->origin, e->prevstate.origin );
			VectorCopy( r->origin, e->origin );
			VectorCopy( r->angles, e->angles );
			if( FBitSet( t->flags, FTENT_ROTATE ))
				VectorCopy( r->angles, e->latched.prevangles );
			e->curstate.frame = r->frame;
			e->curstate.rendermode = r->rendermode;
			e->curstate.renderamt = r->renderamt;

			if( FBitSet( r->status, METENT_SOUND ))
				CL_TempEntPlaySound( t, r->damp );

			VectorCopy( r->velocity, e->baseline.origin );
			t->flags = r->flags;
			t->die = r->die;
		}

		if( FBitSet( r->flags, FTENT_SMOKETRAIL ))
			R_RocketTrail( e->prevstate.origin, e->origin, 1 );

		if( FBitSet( r->status, METENT_VISIBLE ))
		{
			if( !FBitSet( r->status, METENT_RESTS ))
			{
				VectorCopy( r->angles, e->curstate.angles );
				VectorCopy( r->origin, e->curstate.origin );
				VectorCopy( r->angles, e->latched.prevangles );
				VectorCopy( r->origin, e->latched.prevorigin );
			}

			CL_AddVisibleEntity( e, ET_TEMPENTITY );
		}
	}

	*last = NULL;
	*dlllast = cl_metent_res.rest;
	cl_active_tents = dll;
	return true;
}
#endif

/*
==============
CL_AddTempEnts

temp-entities will be added on a user-side
setup client callback
==============
*/
void CL_TempEntUpdate( void )
{
	double	ft = cl.time - cl.oldtime;
	float	gravity = clgame.movevars.gravity;

#if XASH_PSP
	TEMPENTITY *first = NULL;
	const qboolean me = CL_TempEntsFromMe( &first );

	if( !me || cl_active_tents )
#endif
	clgame.dllFuncs.pfnTempEntUpdate( ft, cl.time, gravity, &cl_free_tents, &cl_active_tents, CL_TempEntAddEntity, CL_TempEntPlaySound );
#if XASH_PSP
	if( me )
	{
		TEMPENTITY **last = &cl_active_tents;

		while( *last )
			last = &(*last)->next;
		*last = first;
	}

	// the client DLL frees them in its own list walk, so count afterwards
	cl_tents_active = 0;
	for( TEMPENTITY *t = cl_active_tents; t; t = t->next )
		cl_tents_active++;
#endif
}

/*
==============
CL_TEntAddEntity

free the first low priority tempent it finds.
==============
*/
static qboolean CL_FreeLowPriorityTempEnt( void )
{
	TEMPENTITY	*pActive = cl_active_tents;
	TEMPENTITY	*pPrev = NULL;

	while( pActive )
	{
		if( pActive->priority == TENTPRIORITY_LOW )
		{
			// remove from the active list.
			if( pPrev ) pPrev->next = pActive->next;
			else cl_active_tents = pActive->next;

			// add to the free list.
			pActive->next = cl_free_tents;
			cl_free_tents = pActive;
#if XASH_PSP
			cl_tents_serial++;
#endif

			return true;
		}

		pPrev = pActive;
		pActive = pActive->next;
	}

	return false;
}

/*
==============
CL_TempEntAlloc

alloc normal\low priority tempentity
==============
*/
TEMPENTITY *CL_TempEntAlloc( const vec3_t org, model_t *pmodel )
{
	static float cl_lasttimewarn;
	TEMPENTITY	*pTemp;

#if XASH_PSP
	if( CL_TempEntCapped( ))
		return NULL;
#endif
	if( !cl_free_tents )
	{
		if( cl_lasttimewarn < host.realtime )
		{
			Con_DPrintf( "Overflow %d temporary ents!\n", GI->max_tents );
			cl_lasttimewarn = host.realtime + 1.0f;
		}
		return NULL;
	}

	pTemp = cl_free_tents;
	cl_free_tents = pTemp->next;

	CL_PrepareTEnt( pTemp, pmodel );

	pTemp->priority = TENTPRIORITY_LOW;
	if( org ) VectorCopy( org, pTemp->entity.origin );

	pTemp->next = cl_active_tents;
	cl_active_tents = pTemp;
#if XASH_PSP
	cl_tents_active++;
	cl_tents_serial++;
#endif

	return pTemp;
}

/*
==============
CL_TempEntAllocHigh

alloc high priority tempentity
==============
*/
TEMPENTITY *CL_TempEntAllocHigh( const vec3_t org, model_t *pmodel )
{
	TEMPENTITY	*pTemp;

#if XASH_PSP
	if( CL_TempEntCapped( ))
	{
		// replace a low priority one to stay under the cap
		if( !CL_FreeLowPriorityTempEnt( ))
			return NULL;
		cl_tents_active--;
	}
#endif
	if( !cl_free_tents )
	{
		// no temporary ents free, so find the first active low-priority temp ent
		// and overwrite it.
		CL_FreeLowPriorityTempEnt();
	}

	if( !cl_free_tents )
	{
		// didn't find anything? The tent list is either full of high-priority tents
		// or all tents in the list are still due to live for > 10 seconds.
		Con_DPrintf( "Couldn't alloc a high priority TENT!\n" );
		return NULL;
	}

	// Move out of the free list and into the active list.
	pTemp = cl_free_tents;
	cl_free_tents = pTemp->next;

	CL_PrepareTEnt( pTemp, pmodel );

	pTemp->priority = TENTPRIORITY_HIGH;
	if( org ) VectorCopy( org, pTemp->entity.origin );

	pTemp->next = cl_active_tents;
	cl_active_tents = pTemp;
#if XASH_PSP
	cl_tents_active++;
	cl_tents_serial++;
#endif

	return pTemp;
}

/*
==============
CL_TempEntAlloc

alloc normal priority tempentity with no model
==============
*/
TEMPENTITY *CL_TempEntAllocNoModel( const vec3_t org )
{
	return CL_TempEntAlloc( org, NULL );
}

/*
==============
CL_TempEntAlloc

custom tempentity allocation
==============
*/
TEMPENTITY * GAME_EXPORT CL_TempEntAllocCustom( const vec3_t org, model_t *model, int high, void (*pfn)( TEMPENTITY*, float, float ))
{
	TEMPENTITY	*pTemp;

	if( high )
	{
		pTemp = CL_TempEntAllocHigh( org, model );
	}
	else
	{
		pTemp = CL_TempEntAlloc( org, model );
	}

	if( pTemp && pfn )
	{
		pTemp->flags |= FTENT_CLIENTCUSTOM;
		pTemp->callback = pfn;
		pTemp->die = cl.time;
	}

	return pTemp;
}

/*
==============================================================

	EFFECTS BASED ON TEMPENTS (presets)

==============================================================
*/
/*
==============
R_FizzEffect

Create a fizz effect
==============
*/
void GAME_EXPORT R_FizzEffect( cl_entity_t *ent, int modelIndex, int density )
{
	const float base_time = cl.time - 0.1f;
	model_t	*mod = CL_ModelHandle( modelIndex );
	vec3_t  volume;
	vec2_t  speed;

	if( !ent || !ent->model || !modelIndex || !mod )
		return;

	vec3_t mins = Vec3( ent->model->mins );
	vec3_t maxs = Vec3( ent->model->maxs );

	if( ent->angles[1] != 0.0f )
	{
		const float base_speed = ( ent->curstate.rendercolor.b ? -1.0f : 1.0f ) * ( ent->curstate.rendercolor.r * 256.0f + ent->curstate.rendercolor.g );
		SinCos( DEG2RAD( ent->angles[1] ), &speed[1], &speed[0] );
		speed[0] *= base_speed;
		speed[1] *= base_speed;
	}
	else speed[0] = speed[1] = 0.0f;

	VectorSubtract( maxs, mins, volume );

	for( int i = 0; i <= density; i++ )
	{
		TEMPENTITY *tent;
		vec3_t origin = Vec3( mins );

		origin[0] += COM_RandomLong( 0, (int)volume[0] - 1 );
		origin[1] += COM_RandomLong( 0, (int)volume[1] - 1 );

		if( !( tent = CL_TempEntAlloc( origin, mod )))
			return;

		tent->x = origin[0];
		tent->y = origin[1];
		tent->die = base_time;
		tent->flags |= FTENT_SINEWAVE;
		tent->entity.curstate.rendermode = kRenderTransAlpha;
		Vector2Copy( speed, tent->entity.baseline.origin );

		tent->entity.baseline.origin[2] = COM_RandomLong( 80, 140 );
		tent->die += volume[2] / tent->entity.baseline.origin[2];
		tent->entity.curstate.frame = COM_RandomLong( 0, tent->frameMax );
		tent->entity.curstate.scale = 1.0f / COM_RandomFloat( 2.0f, 5.0f );
	}
}

/*
==============
R_Bubbles

Create bubbles
==============
*/
void GAME_EXPORT R_Bubbles( const vec3_t mins, const vec3_t maxs, float height, int modelIndex, int count, float speed )
{
	TEMPENTITY	*pTemp;
	vec3_t		origin;
	model_t		*mod;

	if(( mod = CL_ModelHandle( modelIndex )) == NULL )
		return;

	for( int i = 0; i < count; i++ )
	{
		origin[0] = COM_RandomLong( mins[0], maxs[0] );
		origin[1] = COM_RandomLong( mins[1], maxs[1] );
		origin[2] = COM_RandomLong( mins[2], maxs[2] );
		pTemp = CL_TempEntAlloc( origin, mod );
		if( !pTemp ) return;

		pTemp->flags |= FTENT_SINEWAVE;

		pTemp->x = origin[0];
		pTemp->y = origin[1];
		float sine, cosine;
		float angle = COM_RandomFloat( -M_PI, M_PI );
		SinCos( angle, &sine, &cosine );

		float zspeed = COM_RandomLong( 80, 140 );
		VectorSet( pTemp->entity.baseline.origin, speed * cosine, speed * sine, zspeed );
		pTemp->die = cl.time + ((height - (origin[2] - mins[2])) / zspeed) - 0.1f;
		pTemp->entity.curstate.frame = COM_RandomLong( 0, pTemp->frameMax );

		// Set sprite scale
		pTemp->entity.curstate.scale = 1.0f / COM_RandomFloat( 2.0f, 5.0f );
		pTemp->entity.curstate.rendermode = kRenderTransAlpha;
		pTemp->entity.curstate.renderamt = 255;
	}
}

/*
==============
R_BubbleTrail

Create bubble trail
==============
*/
void GAME_EXPORT R_BubbleTrail( const vec3_t start, const vec3_t end, float height, int modelIndex, int count, float speed )
{
	TEMPENTITY	*pTemp;
	vec3_t		origin;
	model_t		*mod;

	if(( mod = CL_ModelHandle( modelIndex )) == NULL )
		return;

	for( int i = 0; i < count; i++ )
	{
		float dist = COM_RandomFloat( 0, 1.0 );
		VectorLerp( start, dist, end, origin );
		pTemp = CL_TempEntAlloc( origin, mod );
		if( !pTemp ) return;

		pTemp->flags |= FTENT_SINEWAVE;

		pTemp->x = origin[0];
		pTemp->y = origin[1];
		float sine, cosine;
		float angle = COM_RandomFloat( -M_PI, M_PI );
		SinCos( angle, &sine, &cosine );

		float zspeed = COM_RandomLong( 80, 140 );
		VectorSet( pTemp->entity.baseline.origin, speed * cosine, speed * sine, zspeed );
		pTemp->die = cl.time + ((height - (origin[2] - start[2])) / zspeed) - 0.1f;
		pTemp->entity.curstate.frame = COM_RandomLong( 0, pTemp->frameMax );

		// Set sprite scale
		pTemp->entity.curstate.scale = 1.0f / COM_RandomFloat( 2.0f, 5.0f );
		pTemp->entity.curstate.rendermode = kRenderTransAlpha;
		pTemp->entity.curstate.renderamt = 255;
	}
}

/*
==============
R_AttachTentToPlayer

Attaches entity to player
==============
*/
void GAME_EXPORT R_AttachTentToPlayer( int client, int modelIndex, float zoffset, float life )
{
	TEMPENTITY	*pTemp;
	cl_entity_t	*pClient;
	model_t		*pModel;

	if( client <= 0 || client > cl.maxclients )
		return;

	pClient = CL_GetEntityByIndex( client );

	if( !pClient || pClient->curstate.messagenum != cl.parsecount )
		return;

	if(( pModel = CL_ModelHandle( modelIndex )) == NULL )
		return;

	vec3_t position = Vec3( pClient->origin );
	position[2] += zoffset;

	pTemp = CL_TempEntAllocHigh( position, pModel );
	if( !pTemp ) return;

	pTemp->entity.curstate.renderfx = kRenderFxNoDissipation;
	pTemp->entity.curstate.framerate = 1;

	pTemp->clientIndex = client;
	pTemp->tentOffset[0] = 0;
	pTemp->tentOffset[1] = 0;
	pTemp->tentOffset[2] = zoffset;
	pTemp->die = cl.time + life;
	pTemp->flags |= FTENT_PLYRATTACHMENT|FTENT_PERSIST;

	// is the model a sprite?
	if( pModel->type == mod_sprite )
	{
		pTemp->flags |= FTENT_SPRANIMATE|FTENT_SPRANIMATELOOP;
		pTemp->entity.curstate.framerate = 10;
	}
	else
	{
		// no animation support for attached clientside studio models.
		pTemp->frameMax = 0;
	}

	pTemp->entity.curstate.frame = 0;
}

/*
==============
R_KillAttachedTents

Detach entity from player
==============
*/
void GAME_EXPORT R_KillAttachedTents( int client )
{
	TEMPENTITY *tent;

	if( client <= 0 || client > cl.maxclients )
		return;

	for( tent = cl_active_tents; tent; tent = tent->next )
	{
		if( FBitSet( tent->flags, FTENT_PLYRATTACHMENT ) && tent->clientIndex == client )
			tent->die = cl.time;
	}
}

/*
==============
R_RicochetSprite

Create ricochet sprite
==============
*/
void GAME_EXPORT R_RicochetSprite( const vec3_t pos, model_t *pmodel, float duration, float scale )
{
	TEMPENTITY	*pTemp;

	pTemp = CL_TempEntAlloc( pos, pmodel );
	if( !pTemp ) return;

	pTemp->entity.curstate.rendermode = kRenderGlow;
	pTemp->entity.curstate.renderamt = pTemp->entity.baseline.renderamt = 200;
	pTemp->entity.curstate.renderfx = kRenderFxNoDissipation;
	pTemp->entity.curstate.scale = scale;
	pTemp->die = cl.time + duration;
	pTemp->flags = FTENT_FADEOUT;
	pTemp->fadeSpeed = 8;

	pTemp->entity.curstate.frame = 0;
	pTemp->entity.angles[ROLL] = 45.0f * COM_RandomLong( 0, 7 );
}

/*
==============
R_RocketFlare

Create rocket flare
==============
*/
void GAME_EXPORT R_RocketFlare( const vec3_t pos )
{
	TEMPENTITY	*pTemp;

	if( !cl_sprite_glow ) return;

	pTemp = CL_TempEntAlloc( pos, cl_sprite_glow );
	if ( !pTemp ) return;

	pTemp->entity.curstate.rendermode = kRenderGlow;
	pTemp->entity.curstate.renderfx = kRenderFxNoDissipation;
	pTemp->entity.curstate.renderamt = 200;
	pTemp->entity.curstate.framerate = 1.0;
	pTemp->entity.curstate.frame = COM_RandomLong( 0, pTemp->frameMax );
	pTemp->entity.curstate.scale = 1.0;
	pTemp->die = cl.time + 0.01f;	// when 100 fps die at next frame
	pTemp->entity.curstate.effects = EF_NOINTERP;
}

/*
==============
R_MuzzleFlash

Do muzzleflash
==============
*/
#if XASH_PSP
/*
A muzzle flash lives for the frame it's added in. The animation events of models the
Media Engine draws come when that's drawn already: theirs are the next frame's
*/
qboolean psp_late_events;

#define MAX_LATE_FLASHES 64

static struct
{
	vec3_t	pos;
	int	type;
} cl_late_flashes[MAX_LATE_FLASHES];

static int	cl_num_late_flashes;

void CL_AddLateMuzzleFlashes( void )
{
	const int count = cl_num_late_flashes;

	cl_num_late_flashes = 0;
	for( int i = 0; i < count; i++ )
		R_MuzzleFlash( cl_late_flashes[i].pos, cl_late_flashes[i].type );
}
#endif

void GAME_EXPORT R_MuzzleFlash( const vec3_t pos, int type )
{
	TEMPENTITY	*pTemp;

#if XASH_PSP
	if( psp_late_events )
	{
		if( cl_num_late_flashes < MAX_LATE_FLASHES )
		{
			VectorCopy( pos, cl_late_flashes[cl_num_late_flashes].pos );
			cl_late_flashes[cl_num_late_flashes++].type = type;
		}
		return;
	}
#endif

	int index = ( type % 10 ) % MAX_MUZZLEFLASH;
	float scale = ( type / 10 ) * 0.1f;
	if( scale == 0.0f ) scale = 0.5f;

	if( !cl_sprite_muzzleflash[index] )
		return;

	// must set position for right culling on render
	pTemp = CL_TempEntAllocHigh( pos, cl_sprite_muzzleflash[index] );
	if( !pTemp ) return;
	pTemp->entity.curstate.rendermode = kRenderTransAdd;
	pTemp->entity.curstate.renderamt = 255;
	pTemp->entity.curstate.framerate = 10;
	pTemp->entity.curstate.renderfx = 0;
	pTemp->die = cl.time + 0.01; // die at next frame
	pTemp->entity.curstate.frame = COM_RandomLong( 0, pTemp->frameMax );
	pTemp->flags |= FTENT_SPRANIMATE|FTENT_SPRANIMATELOOP;
	pTemp->entity.curstate.scale = scale;

	if( index == 0 ) pTemp->entity.angles[2] = COM_RandomLong( 0, 20 ); // rifle flash
	else pTemp->entity.angles[2] = COM_RandomLong( 0, 359 );

	CL_TempEntAddEntity( &pTemp->entity );
}

/*
==============
R_BloodSprite

Create a high priority blood sprite
and some blood drops. This is high-priority tent
==============
*/
void GAME_EXPORT R_BloodSprite( const vec3_t org, int colorIndex, int modelIndex, int modelIndex2, float size )
{
	model_t		*pModel, *pModel2;
	TEMPENTITY	*pTemp;

	colorIndex += COM_RandomLong( 1, 3 );
	int impactindex = colorIndex;
	int spatterindex = colorIndex - 1;

	// validate the model first
	if(( pModel = CL_ModelHandle( modelIndex )) != NULL )
	{
		vec3_t pos = Vec3( org );
		pos[2] += COM_RandomFloat( 2.0f, 4.0f ); // make offset from ground (snarks issues)

		// large, single blood sprite is a high-priority tent
		if(( pTemp = CL_TempEntAllocHigh( pos, pModel )) != NULL )
		{
			pTemp->entity.curstate.rendermode = kRenderTransTexture;
			pTemp->entity.curstate.renderfx = kRenderFxClampMinScale;
			pTemp->entity.curstate.scale = COM_RandomFloat( size / 25.0f, size / 35.0f );
			pTemp->flags = FTENT_SPRANIMATE;

			pTemp->entity.curstate.rendercolor = clgame.palette[impactindex];
			pTemp->entity.baseline.renderamt = pTemp->entity.curstate.renderamt = 250;

			pTemp->entity.curstate.framerate = pTemp->frameMax * 4.0f; // Finish in 0.250 seconds
			pTemp->die = cl.time + (pTemp->frameMax / pTemp->entity.curstate.framerate ); // play the whole thing once

			pTemp->entity.curstate.frame = 0;
			pTemp->bounceFactor = 0;
			pTemp->entity.angles[2] = COM_RandomLong( 0, 360 );
		}
	}

	// validate the model first
	if(( pModel2 = CL_ModelHandle( modelIndex2 )) != NULL )
	{
		int splatter = size + ( COM_RandomLong( 1, 8 ) + COM_RandomLong( 1, 8 ));

		for( int i = 0; i < splatter; i++ )
		{
			// create blood drips
			if(( pTemp = CL_TempEntAlloc( org, pModel2 )) != NULL )
			{
				pTemp->entity.curstate.rendermode = kRenderTransTexture;
				pTemp->entity.curstate.renderfx = kRenderFxClampMinScale;
				pTemp->entity.curstate.scale = COM_RandomFloat( size / 15.0f, size / 25.0f );
				pTemp->flags = FTENT_ROTATE | FTENT_SLOWGRAVITY | FTENT_COLLIDEWORLD;

				pTemp->entity.curstate.rendercolor = clgame.palette[spatterindex];
				pTemp->entity.baseline.renderamt = pTemp->entity.curstate.renderamt = 250;

				pTemp->entity.baseline.origin[0] = COM_RandomFloat( -96.0f, 95.0f );
				pTemp->entity.baseline.origin[1] = COM_RandomFloat( -96.0f, 95.0f );
				pTemp->entity.baseline.origin[2] = COM_RandomFloat( -32.0f, 95.0f );
				pTemp->entity.baseline.angles[0] = COM_RandomFloat( -256.0f, -255.0f );
				pTemp->entity.baseline.angles[1] = COM_RandomFloat( -256.0f, -255.0f );
				pTemp->entity.baseline.angles[2] = COM_RandomFloat( -256.0f, -255.0f );

				pTemp->die = cl.time + COM_RandomFloat( 1.0f, 3.0f );

				pTemp->entity.curstate.frame = COM_RandomLong( 1, pTemp->frameMax );

				if( pTemp->entity.curstate.frame > 8.0f )
					pTemp->entity.curstate.frame = pTemp->frameMax;

				pTemp->entity.angles[2] = COM_RandomFloat( 0.0f, 360.0f );
				pTemp->bounceFactor	= 0.0f;
			}
		}
	}
}

/*
==============
R_BreakModel

Create a shards
==============
*/
void GAME_EXPORT R_BreakModel( const vec3_t pos, const vec3_t size, const vec3_t dir, float random, float life, int count, int modelIndex, char flags )
{
	TEMPENTITY	*pTemp;
	model_t		*pmodel;

	if(( pmodel = CL_ModelHandle( modelIndex )) == NULL )
		return;

	char type = flags & BREAK_TYPEMASK;

	if( count == 0 )
	{
		// assume surface (not volume)
		count = (size[0] * size[1] + size[1] * size[2] + size[2] * size[0]) / (3 * SHARD_VOLUME * SHARD_VOLUME);
	}

	// limit to 100 pieces
	if( count > 100 ) count = 100;

	for( int i = 0; i < count; i++ )
	{
		vec3_t	vecSpot;
		int j;

		for( j = 0; j < 32; j++ )
		{
			// fill up the box with stuff
			vecSpot[0] = pos[0] + COM_RandomFloat( -0.5f, 0.5f ) * size[0];
			vecSpot[1] = pos[1] + COM_RandomFloat( -0.5f, 0.5f ) * size[1];
			vecSpot[2] = pos[2] + COM_RandomFloat( -0.5f, 0.5f ) * size[2];

			if( PM_CL_PointContents( vecSpot, NULL ) != CONTENTS_SOLID )
				break; // valid spot
		}

		if( j == 32 ) continue; // a piece completely stuck in the wall, ignore it

		pTemp = CL_TempEntAlloc( vecSpot, pmodel );
		if( !pTemp ) return;

		// keep track of break_type, so we know how to play sound on collision
		pTemp->hitSound = type;

		if( pmodel->type == mod_sprite )
			pTemp->entity.curstate.frame = COM_RandomLong( 0, pTemp->frameMax );
		else if( pmodel->type == mod_studio )
			pTemp->entity.curstate.body = COM_RandomLong( 0, pTemp->frameMax );

		pTemp->flags |= FTENT_COLLIDEWORLD | FTENT_FADEOUT | FTENT_SLOWGRAVITY;

		if( COM_RandomLong( 0, 255 ) < 200 )
		{
			pTemp->flags |= FTENT_ROTATE;
			pTemp->entity.baseline.angles[0] = COM_RandomFloat( -256, 255 );
			pTemp->entity.baseline.angles[1] = COM_RandomFloat( -256, 255 );
			pTemp->entity.baseline.angles[2] = COM_RandomFloat( -256, 255 );
		}

		if (( COM_RandomLong( 0, 255 ) < 100 ) && FBitSet( flags, BREAK_SMOKE ))
			pTemp->flags |= FTENT_SMOKETRAIL;

		if(( type == BREAK_GLASS ) || FBitSet( flags, BREAK_TRANS ))
		{
			pTemp->entity.curstate.rendermode = kRenderTransTexture;
			pTemp->entity.curstate.renderamt = pTemp->entity.baseline.renderamt = 128;
		}
		else
		{
			pTemp->entity.curstate.rendermode = kRenderNormal;
			pTemp->entity.curstate.renderamt = pTemp->entity.baseline.renderamt = 255; // set this for fadeout
		}

		pTemp->entity.baseline.origin[0] = dir[0] + COM_RandomFloat( -random, random );
		pTemp->entity.baseline.origin[1] = dir[1] + COM_RandomFloat( -random, random );
		pTemp->entity.baseline.origin[2] = dir[2] + COM_RandomFloat( 0, random );

		pTemp->die = cl.time + life + COM_RandomFloat( 0.0f, 1.0f ); // Add an extra 0-1 secs of life
	}
}

/*
==============
R_TempModel

Create a temp model with gravity, sounds and fadeout
==============
*/
TEMPENTITY *R_TempModel( const vec3_t pos, const vec3_t dir, const vec3_t angles, float life, int modelIndex, int soundtype )
{
	// alloc a new tempent
	TEMPENTITY	*pTemp;
	model_t		*pmodel;

	if(( pmodel = CL_ModelHandle( modelIndex )) == NULL )
		return NULL;

	pTemp = CL_TempEntAlloc( pos, pmodel );
	if( !pTemp ) return NULL;

	pTemp->flags = (FTENT_COLLIDEWORLD|FTENT_GRAVITY);
	VectorCopy( dir, pTemp->entity.baseline.origin );
	VectorCopy( angles, pTemp->entity.angles );

	// keep track of shell type
	switch( soundtype )
	{
	case TE_BOUNCE_SHELL:
		pTemp->hitSound = BOUNCE_SHELL;
		pTemp->entity.baseline.angles[0] = COM_RandomFloat( -512, 511 );
		pTemp->entity.baseline.angles[1] = COM_RandomFloat( -255, 255 );
		pTemp->entity.baseline.angles[2] = COM_RandomFloat( -255, 255 );
		pTemp->flags |= FTENT_ROTATE;
		break;
	case TE_BOUNCE_SHOTSHELL:
		pTemp->hitSound = BOUNCE_SHOTSHELL;
		pTemp->entity.baseline.angles[0] = COM_RandomFloat( -512, 511 );
		pTemp->entity.baseline.angles[1] = COM_RandomFloat( -255, 255 );
		pTemp->entity.baseline.angles[2] = COM_RandomFloat( -255, 255 );
		pTemp->flags |= FTENT_ROTATE|FTENT_SLOWGRAVITY;
		break;
	}

	if( pmodel->type == mod_sprite )
		pTemp->entity.curstate.frame = COM_RandomLong( 0, pTemp->frameMax );
	else pTemp->entity.curstate.body = COM_RandomLong( 0, pTemp->frameMax );

	pTemp->die = cl.time + life;

	return pTemp;
}

/*
==============
R_DefaultSprite

Create an animated sprite
==============
*/
TEMPENTITY *R_DefaultSprite( const vec3_t pos, int spriteIndex, float framerate )
{
	TEMPENTITY	*pTemp;
	model_t		*psprite;

	// don't spawn while paused
	if( cl.time == cl.oldtime )
		return NULL;

	if(( psprite = CL_ModelHandle( spriteIndex )) == NULL || psprite->type != mod_sprite )
	{
		Con_Reportf( "No Sprite %d!\n", spriteIndex );
		return NULL;
	}

	pTemp = CL_TempEntAlloc( pos, psprite );
	if( !pTemp ) return NULL;

	pTemp->entity.curstate.scale = 1.0f;
	pTemp->flags |= FTENT_SPRANIMATE;
	if( framerate == 0 ) framerate = 10;

	pTemp->entity.curstate.framerate = framerate;
	pTemp->die = cl.time + (float)pTemp->frameMax / framerate;
	pTemp->entity.curstate.frame = 0;

	return pTemp;
}

/*
===============
R_SparkShower

Create an animated moving sprite
===============
*/
void GAME_EXPORT R_SparkShower( const vec3_t pos )
{
	TEMPENTITY	*pTemp;

	pTemp = CL_TempEntAllocNoModel( pos );
	if( !pTemp ) return;

	pTemp->entity.baseline.origin[0] = COM_RandomFloat( -300.0f, 300.0f );
	pTemp->entity.baseline.origin[1] = COM_RandomFloat( -300.0f, 300.0f );
	pTemp->entity.baseline.origin[2] = COM_RandomFloat( -200.0f, 200.0f );

	pTemp->flags |= FTENT_SLOWGRAVITY | FTENT_COLLIDEWORLD | FTENT_SPARKSHOWER;

	pTemp->entity.curstate.framerate = COM_RandomFloat( 0.5f, 1.5f );
	pTemp->entity.curstate.scale = cl.time;
	pTemp->die = cl.time + 0.5;
}

/*
===============
R_TempSprite

Create an animated moving sprite
===============
*/
TEMPENTITY *R_TempSprite( vec3_t pos, const vec3_t dir, float scale, int modelIndex, int rendermode, int renderfx, float a, float life, int flags )
{
	TEMPENTITY	*pTemp;
	model_t		*pmodel;

	if(( pmodel = CL_ModelHandle( modelIndex )) == NULL )
	{
		Con_Reportf( S_ERROR "No model %d!\n", modelIndex );
		return NULL;
	}

	pTemp = CL_TempEntAlloc( pos, pmodel );
	if( !pTemp ) return NULL;

	pTemp->entity.curstate.framerate = 10;
	pTemp->entity.curstate.rendermode = rendermode;
	pTemp->entity.curstate.renderfx = renderfx;
	pTemp->entity.curstate.scale = scale;
	pTemp->entity.baseline.renderamt = a * 255;
	pTemp->entity.curstate.renderamt = a * 255;
	pTemp->flags |= flags;

	VectorCopy( dir, pTemp->entity.baseline.origin );

	if( life ) pTemp->die = cl.time + life;
	else pTemp->die = cl.time + ( pTemp->frameMax * 0.1f ) + 1.0f;
	pTemp->entity.curstate.frame = 0;

	return pTemp;
}

/*
===============
R_Sprite_Explode

apply params for exploding sprite
===============
*/
void GAME_EXPORT R_Sprite_Explode( TEMPENTITY *pTemp, float scale, int flags )
{
	if( !pTemp )
		return;

	qboolean noadditive = FBitSet( flags, TE_EXPLFLAG_NOADDITIVE );
	qboolean drawalpha  = FBitSet( flags, TE_EXPLFLAG_DRAWALPHA );
	qboolean rotate     = FBitSet( flags, TE_EXPLFLAG_ROTATE );

	pTemp->entity.curstate.scale = scale;
	pTemp->entity.baseline.origin[2] = 8.0f;
	pTemp->entity.origin[2] = pTemp->entity.origin[2] + 10.0f;
	if( rotate )
		pTemp->entity.angles[2] = COM_RandomFloat( 0.0, 360.0f );

	pTemp->entity.curstate.rendermode = noadditive ? kRenderNormal :
		drawalpha ? kRenderTransAlpha : kRenderTransAdd;
	pTemp->entity.curstate.renderamt  = noadditive ? 0xff : 0xb4;
	pTemp->entity.curstate.renderfx = 0;
	pTemp->entity.curstate.rendercolor.r = 0;
	pTemp->entity.curstate.rendercolor.g = 0;
	pTemp->entity.curstate.rendercolor.b = 0;
}

/*
===============
R_Sprite_Smoke

apply params for smoke sprite
===============
*/
void GAME_EXPORT R_Sprite_Smoke( TEMPENTITY *pTemp, float scale )
{
	if( !pTemp ) return;

	int iColor = COM_RandomLong( 20, 35 );
	pTemp->entity.curstate.rendermode = kRenderTransAlpha;
	pTemp->entity.curstate.renderfx = kRenderFxNone;
	pTemp->entity.baseline.origin[2] = 30;
	pTemp->entity.curstate.rendercolor.r = iColor;
	pTemp->entity.curstate.rendercolor.g = iColor;
	pTemp->entity.curstate.rendercolor.b = iColor;
	pTemp->entity.origin[2] += 20;
	pTemp->entity.curstate.scale = scale;
}

static void R_Spray_Generic( const char *func, const vec3_t pos, const vec3_t dir, int modelIndex, int count, int speed, int spread, int rendermode, qboolean sprite_spray )
{
	model_t *mod = CL_ModelHandle( modelIndex );
	float noise = spread / 100.0f;
	float znoise = noise * 1.5f;

	znoise = Q_min( 1.0f, znoise );

	if( !mod )
	{
		Con_Reportf( "%s: No model %d!\n", func, modelIndex );
		return;
	}

	for( int i = 0; i < count; i++ )
	{
		TEMPENTITY *tent = CL_TempEntAlloc( pos, mod );
		vec3_t noise_vec, vout;

		if( !tent )
			break;

		tent->flags |= FTENT_SLOWGRAVITY;
		tent->entity.curstate.rendermode = rendermode;
		tent->entity.curstate.renderamt = 255;
		tent->entity.baseline.renderamt = 255;
		tent->entity.curstate.renderfx = kRenderFxNoDissipation;

		noise_vec[0] = COM_RandomFloat( -noise, noise );
		noise_vec[1] = COM_RandomFloat( -noise, noise );
		noise_vec[2] = COM_RandomFloat( 0.0f, znoise );
		float rand_speed = COM_RandomFloat( speed * 0.8f, speed * 1.2f );

		VectorAdd( dir, noise_vec, vout );
		VectorScale( vout, rand_speed, tent->entity.baseline.origin );

		if( sprite_spray ) // if TE_SPRITE_SPRAY
		{
			tent->flags |= FTENT_FADEOUT;
			tent->fadeSpeed = 2.0f;

			tent->entity.curstate.framerate = 0.5f;
			tent->die = cl.time + 0.35;
			tent->entity.curstate.frame = COM_RandomLong( 0, tent->frameMax ); // frameMax inclusive
		}
		else
		{
			tent->flags |= FTENT_COLLIDEWORLD;

			if( tent->frameMax > 1 )
			{
				tent->flags |= FTENT_SPRANIMATE;
				tent->entity.curstate.framerate = 10.0f;
				tent->die = cl.time + tent->frameMax * 0.1;
			}
			else
			{
				tent->entity.curstate.framerate = 1.0f;
				tent->die = cl.time + 0.35;
			}
			tent->entity.curstate.frame = 0.0f;
		}
	}
}

/*
===============
R_Spray

Throws a shower of sprites or models
===============
*/
void GAME_EXPORT R_Spray( const vec3_t pos, const vec3_t dir, int modelIndex, int count, int speed, int spread, int rendermode )
{
	R_Spray_Generic( __func__, pos, dir, modelIndex, count, speed, spread, rendermode, false );
}

/*
===============
R_Sprite_Spray

Spray of alpha sprites
===============
*/
void GAME_EXPORT R_Sprite_Spray( const vec3_t pos, const vec3_t dir, int modelIndex, int count, int speed, int spread )
{
	R_Spray_Generic( __func__, pos, dir, modelIndex, count, speed, spread, kRenderTransAlpha, true );
}

/*
===============
R_Sprite_Trail

Line of moving glow sprites with gravity,
fadeout, and collisions
===============
*/
void GAME_EXPORT R_Sprite_Trail( int type, vec3_t start, vec3_t end, int modelIndex, int count, float life, float size, float amp, int renderamt, float speed )
{
	TEMPENTITY	*pTemp;
	vec3_t		delta, dir;
	model_t		*pmodel;

	if(( pmodel = CL_ModelHandle( modelIndex )) == NULL )
		return;

	VectorSubtract( end, start, delta );
	VectorNormalize2( delta, dir );

	amp /= 256.0f;

	for( int i = 0; i < count; i++ )
	{
		vec3_t	pos, vel;

		// Be careful of divide by 0 when using 'count' here...
		if( i == 0 ) VectorCopy( start, pos );
		else VectorMA( start, ( i / ( count - 1.0f )), delta, pos );

		pTemp = CL_TempEntAlloc( pos, pmodel );
		if( !pTemp ) return;

		pTemp->flags = (FTENT_COLLIDEWORLD|FTENT_SPRCYCLE|FTENT_FADEOUT|FTENT_SLOWGRAVITY);

		VectorScale( dir, speed, vel );
		vel[0] += COM_RandomFloat( -127.0f, 128.0f ) * amp;
		vel[1] += COM_RandomFloat( -127.0f, 128.0f ) * amp;
		vel[2] += COM_RandomFloat( -127.0f, 128.0f ) * amp;
		VectorCopy( vel, pTemp->entity.baseline.origin );
		VectorCopy( pos, pTemp->entity.origin );

		pTemp->entity.curstate.scale = size;
		pTemp->entity.curstate.rendermode = kRenderGlow;
		pTemp->entity.curstate.renderfx = kRenderFxNoDissipation;
		pTemp->entity.curstate.renderamt = pTemp->entity.baseline.renderamt = renderamt;

		pTemp->entity.curstate.frame = COM_RandomLong( 0, pTemp->frameMax );
		pTemp->die = cl.time + life + COM_RandomFloat( 0.0f, 4.0f );
	}
}

/*
===============
R_FunnelSprite

Create a funnel effect with custom sprite
===============
*/
void GAME_EXPORT R_FunnelSprite( const vec3_t org, int modelIndex, int reverse )
{
	TEMPENTITY	*pTemp;
	vec3_t		dir, dest;
	model_t		*pmodel;

	if(( pmodel = CL_ModelHandle( modelIndex )) == NULL )
	{
		Con_Reportf( S_ERROR "no model %d!\n", modelIndex );
		return;
	}

	for( int i = -8; i < 8; i++ )
	{
		for( int j = -8; j < 8; j++ )
		{
			pTemp = CL_TempEntAlloc( org, pmodel );
			if( !pTemp ) return;

			dest[0] = (i * 32.0f) + org[0];
			dest[1] = (j * 32.0f) + org[1];
			dest[2] = org[2] + COM_RandomFloat( 100.0f, 800.0f );

			if( reverse )
			{
				VectorCopy( org, pTemp->entity.origin );
				VectorSubtract( dest, pTemp->entity.origin, dir );
			}
			else
			{
				VectorCopy( dest, pTemp->entity.origin );
				VectorSubtract( org, pTemp->entity.origin, dir );
			}

			pTemp->entity.curstate.rendermode = kRenderGlow;
			pTemp->entity.curstate.renderfx = kRenderFxNoDissipation;
			pTemp->entity.baseline.renderamt = pTemp->entity.curstate.renderamt = 200;
			pTemp->entity.baseline.angles[2] = COM_RandomFloat( -100.0f, 100.0f );
			pTemp->entity.curstate.framerate = COM_RandomFloat( 0.1f, 0.4f );
			pTemp->flags = FTENT_ROTATE|FTENT_FADEOUT;

			float vel = dest[2] / 8.0f;
			if( vel < 64.0f ) vel = 64.0f;
			float dist = VectorNormalizeLength( dir );
			vel += COM_RandomFloat( 64.0f, 128.0f );
			VectorScale( dir, vel, pTemp->entity.baseline.origin );
			pTemp->die = cl.time + (dist / vel) - 0.5f;
			pTemp->fadeSpeed = 2.0f;
		}
	}
}

/*
===============
R_SparkEffect

Create a streaks + ricochet sprite
===============
*/
void GAME_EXPORT R_SparkEffect( const vec3_t pos, int count, int velocityMin, int velocityMax )
{
	R_RicochetSprite( pos, cl_sprite_ricochet, 0.1f, COM_RandomFloat( 0.5f, 1.0f ));
	R_SparkStreaks( pos, count, velocityMin, velocityMax );
}

/*
==============
R_RicochetSound

Make a random ricochet sound
==============
*/
static void R_RicochetSoundByName( const vec3_t pos, const char *name )
{
	sound_t handle = S_RegisterSound( name );
	S_StartSound( pos, 0, CHAN_AUTO, handle, VOL_NORM, 1.0, 100, 0 );
}

static void R_RicochetSoundByIndex( const vec3_t pos, int idx )
{
	const char *name = SoundList_Get( Ricochet, idx );
	if( name )
		R_RicochetSoundByName( pos, name );
}

void GAME_EXPORT R_RicochetSound( const vec3_t pos )
{
	const char *name = SoundList_GetRandom( Ricochet );
	if( name )
		R_RicochetSoundByName( pos, name );
}

/*
==============
R_Projectile

Create an projectile entity
==============
*/
void GAME_EXPORT R_Projectile( const vec3_t origin, const vec3_t velocity, int modelIndex, int life, int owner, void (*hitcallback)( TEMPENTITY*, pmtrace_t* ))
{
	TEMPENTITY	*pTemp;
	model_t		*pmodel;
	vec3_t		dir;

	if(( pmodel = CL_ModelHandle( modelIndex )) == NULL )
		return;

	pTemp = CL_TempEntAllocHigh( origin, pmodel );
	if( !pTemp ) return;

	VectorCopy( velocity, pTemp->entity.baseline.origin );

	if( pmodel->type == mod_sprite )
	{
		SetBits( pTemp->flags, FTENT_SPRANIMATE );

		if( pTemp->frameMax < 10 )
		{
			SetBits( pTemp->flags, FTENT_SPRANIMATE|FTENT_SPRANIMATELOOP );
			pTemp->entity.curstate.framerate = 10;
		}
		else
		{
			pTemp->entity.curstate.framerate = pTemp->frameMax / life;
		}
	}
	else
	{
		pTemp->frameMax = 0;
		VectorNormalize2( velocity, dir );
		VectorAngles( dir, pTemp->entity.angles );
	}

	pTemp->flags |= FTENT_COLLIDEALL|FTENT_PERSIST|FTENT_COLLIDEKILL;
	pTemp->clientIndex = bound( 1, owner, cl.maxclients );
	pTemp->entity.baseline.renderamt = 255;
	pTemp->hitcallback = hitcallback;
	pTemp->die = cl.time + life;
}

/*
==============
R_TempSphereModel

Spherical shower of models, picks from set
==============
*/
void GAME_EXPORT R_TempSphereModel( const vec3_t pos, float speed, float life, int count, int modelIndex )
{
	TEMPENTITY	*pTemp;

	// create temp models
	for( int i = 0; i < count; i++ )
	{
		pTemp = CL_TempEntAlloc( pos, CL_ModelHandle( modelIndex ));
		if( !pTemp ) return;

		pTemp->entity.curstate.body = COM_RandomLong( 0, pTemp->frameMax );

		if( COM_RandomLong( 0, 255 ) < 10 )
			pTemp->flags |= FTENT_SLOWGRAVITY;
		else pTemp->flags |= FTENT_GRAVITY;

		if( COM_RandomLong( 0, 255 ) < 200 )
		{
			pTemp->flags |= FTENT_ROTATE;
			pTemp->entity.baseline.angles[0] = COM_RandomFloat( -256.0f, -255.0f );
			pTemp->entity.baseline.angles[1] = COM_RandomFloat( -256.0f, -255.0f );
			pTemp->entity.baseline.angles[2] = COM_RandomFloat( -256.0f, -255.0f );
		}

		if( COM_RandomLong( 0, 255 ) < 100 )
			pTemp->flags |= FTENT_SMOKETRAIL;

		pTemp->flags |= FTENT_FLICKER | FTENT_COLLIDEWORLD;
		pTemp->entity.curstate.rendermode = kRenderNormal;
		pTemp->entity.curstate.effects = i & 31;
		pTemp->entity.baseline.origin[0] = COM_RandomFloat( -1.0f, 1.0f );
		pTemp->entity.baseline.origin[1] = COM_RandomFloat( -1.0f, 1.0f );
		pTemp->entity.baseline.origin[2] = COM_RandomFloat( -1.0f, 1.0f );

		VectorNormalize( pTemp->entity.baseline.origin );
		VectorScale( pTemp->entity.baseline.origin, speed, pTemp->entity.baseline.origin );
		pTemp->die = cl.time + life;
	}
}

/*
==============
R_Explosion

Create an explosion (scale is magnitude)
==============
*/
void GAME_EXPORT R_Explosion( vec3_t pos, int model, float scale, float framerate, int flags )
{
	if( scale != 0.0f )
	{
		// create explosion sprite
		R_Sprite_Explode( R_DefaultSprite( pos, model, framerate ), scale, flags );

		if( !FBitSet( flags, TE_EXPLFLAG_NOPARTICLES ))
			R_FlickerParticles( pos );

		if( !FBitSet( flags, TE_EXPLFLAG_NODLIGHTS ))
		{
			// big flash
			dlight_t *dl = CL_AllocDlight( 0 );
			VectorCopy( pos, dl->origin );
			dl->radius = 200;
			dl->color.r = 250;
			dl->color.g = 250;
			dl->color.b = 150;
			dl->die = cl.time + 0.01f;
			dl->decay = 800;

			// red glow
			dl = CL_AllocDlight( 0 );
			VectorCopy( pos, dl->origin );
			dl->radius = 150;
			dl->color.r = 255;
			dl->color.g = 190;
			dl->color.b = 40;
			dl->die = cl.time + 1.0f;
			dl->decay = 200;
		}
	}

	if( !FBitSet( flags, TE_EXPLFLAG_NOSOUND ))
	{
		const char *name = SoundList_GetRandom( Explode );
		if( name )
		{
			sound_t hSound = S_RegisterSound( name );
			S_StartSound( pos, 0, CHAN_STATIC, hSound, VOL_NORM, 0.3f, PITCH_NORM, 0 );
		}
	}
}

/*
==============
R_PlayerSprites

Create a particle smoke around player
==============
*/
void GAME_EXPORT R_PlayerSprites( int client, int modelIndex, int count, int size )
{
	TEMPENTITY	*pTemp;
	cl_entity_t	*pEnt;
	vec3_t		dir;

	pEnt = CL_GetEntityByIndex( client );

	if( !pEnt || !pEnt->player )
		return;

	for( int i = 0; i < count; i++ )
	{
		vec3_t position = Vec3( pEnt->origin );
		position[0] += COM_RandomFloat( -10.0f, 10.0f );
		position[1] += COM_RandomFloat( -10.0f, 10.0f );
		position[2] += COM_RandomFloat( -20.0f, 36.0f );

		pTemp = CL_TempEntAlloc( position, CL_ModelHandle( modelIndex ));
		if( !pTemp ) return;

		VectorSubtract( pTemp->entity.origin, pEnt->origin, pTemp->tentOffset );

		if ( i != 0 )
		{
			pTemp->flags |= FTENT_PLYRATTACHMENT;
			pTemp->clientIndex = client;
		}
		else
		{
			VectorSubtract( position, pEnt->origin, dir );
			VectorNormalize( dir );
			VectorScale( dir, 60, dir );
			VectorCopy( dir, pTemp->entity.baseline.origin );
			pTemp->entity.baseline.origin[1] = COM_RandomFloat( 20.0f, 60.0f );
		}

		pTemp->entity.curstate.renderfx = kRenderFxNoDissipation;
		pTemp->entity.curstate.framerate = COM_RandomFloat( 1.0f - (size / 100.0f ), 1.0f );

		if( pTemp->frameMax > 1 )
		{
			pTemp->flags |= FTENT_SPRANIMATE;
			pTemp->entity.curstate.framerate = 20.0f;
			pTemp->die = cl.time + (pTemp->frameMax * 0.05f);
		}
		else
		{
			pTemp->die = cl.time + 0.35f;
		}
	}
}

/*
==============
R_FireField

Makes a field of fire
==============
*/
void GAME_EXPORT R_FireField( float *org, int radius, int modelIndex, int count, int flags, float life )
{
	TEMPENTITY	*pTemp;
	model_t		*pmodel;

	if(( pmodel = CL_ModelHandle( modelIndex )) == NULL )
		return;

	for( int i = 0; i < count; i++ )
	{
		vec3_t pos = Vec3( org );
		pos[0] += COM_RandomFloat( -radius, radius );
		pos[1] += COM_RandomFloat( -radius, radius );

		if( !FBitSet( flags, TEFIRE_FLAG_PLANAR ))
			pos[2] += COM_RandomFloat( -radius, radius );

		pTemp = CL_TempEntAlloc( pos, pmodel );
		if( !pTemp ) return;

		if( FBitSet( flags, TEFIRE_FLAG_ALPHA ))
		{
			pTemp->entity.curstate.rendermode = kRenderTransAlpha;
			pTemp->entity.curstate.renderfx = kRenderFxNoDissipation;
			pTemp->entity.baseline.renderamt = pTemp->entity.curstate.renderamt = 128;
		}
		else if( FBitSet( flags, TEFIRE_FLAG_ADDITIVE ))
		{
			pTemp->entity.curstate.rendermode = kRenderTransAdd;
			pTemp->entity.curstate.renderamt = 180;
		}
		else
		{
			pTemp->entity.curstate.rendermode = kRenderNormal;
			pTemp->entity.curstate.renderfx = kRenderFxNoDissipation;
			pTemp->entity.baseline.renderamt = pTemp->entity.curstate.renderamt = 255;
		}

		pTemp->entity.curstate.framerate = COM_RandomFloat( 0.75f, 1.25f );
		float time = life + COM_RandomFloat( -0.25f, 0.5f );
		pTemp->die = cl.time + time;

		if( pTemp->frameMax > 1 )
		{
			pTemp->flags |= FTENT_SPRANIMATE;

			if( FBitSet( flags, TEFIRE_FLAG_LOOP ))
			{
				pTemp->entity.curstate.framerate = 15.0f;
				pTemp->flags |= FTENT_SPRANIMATELOOP;
			}
			else
			{
				pTemp->entity.curstate.framerate = pTemp->frameMax / time;
			}
		}

		if( FBitSet( flags, TEFIRE_FLAG_ALLFLOAT ) || ( FBitSet( flags, TEFIRE_FLAG_SOMEFLOAT ) && !COM_RandomLong( 0, 1 )))
		{
			// drift sprite upward
			pTemp->entity.baseline.origin[2] = COM_RandomFloat( 10.0f, 30.0f );
		}
	}
}

/*
==============
R_MultiGunshot

Client version of shotgun shot
==============
*/
void GAME_EXPORT R_MultiGunshot( const vec3_t org, const vec3_t dir, const vec3_t noise, int count, int decalCount, int *decalIndices )
{
	pmtrace_t	trace;
	vec3_t	right, up;
	vec3_t	vecDir, vecEnd;

	VectorVectors( dir, right, up );
	vec3_t vecSrc = Vec3( org );

	for( int i = 0; i < count; i++ )
	{
		// get circular gaussian spread
		float x, y, z;
		do {
			x = COM_RandomFloat( -0.5f, 0.5f ) + COM_RandomFloat( -0.5f, 0.5f );
			y = COM_RandomFloat( -0.5f, 0.5f ) + COM_RandomFloat( -0.5f, 0.5f );
			z = x * x + y * y;
		} while( z > 1.0f );

		for( int j = 0; j < 3; j++ )
		{
			vecDir[j] = dir[j] + x * noise[0] * right[j] + y * noise[1] * up[j];
			vecEnd[j] = vecSrc[j] + 4096.0f * vecDir[j];
		}

		trace = CL_TraceLine( vecSrc, vecEnd, PM_STUDIO_IGNORE );

		// paint decals
		if( trace.fraction != 1.0f )
		{
			physent_t	*pe = NULL;

			if( i & 2 ) R_RicochetSound( trace.endpos );
			R_BulletImpactParticles( trace.endpos );

			if( trace.ent >= 0 && trace.ent < clgame.pmove->numphysent )
				pe = &clgame.pmove->physents[trace.ent];

			if( pe && ( pe->solid == SOLID_BSP || pe->movetype == MOVETYPE_PUSHSTEP ))
			{
				cl_entity_t *e = CL_GetEntityByIndex( pe->info );
				int decalIndex = CL_DecalIndex( decalIndices[COM_RandomLong( 0, decalCount-1 )] );
				CL_DecalShoot( decalIndex, e->index, 0, trace.endpos, 0 );
			}
		}
	}
}

/*
==============
R_Sprite_WallPuff

Create a wallpuff
==============
*/
void GAME_EXPORT R_Sprite_WallPuff( TEMPENTITY *pTemp, float scale )
{
	if( !pTemp ) return;

	pTemp->entity.curstate.renderamt = 255;
	pTemp->entity.curstate.rendermode = kRenderTransAlpha;
	pTemp->entity.angles[ROLL] = COM_RandomLong( 0, 359 );
	pTemp->entity.baseline.origin[2] = 30;
	pTemp->entity.curstate.scale = scale;
	pTemp->die = cl.time + 0.01f;
}



/*
==============
CL_ParseTempEntity

handle temp-entity messages
==============
*/
void CL_ParseTempEntity( sizebuf_t *msg, connprotocol_t proto )
{
	sizebuf_t		buf, *pbuf;
	byte		msg_data[2048];
	int		type, color, count, flags;
	int		decalIndex = 0, modelIndex = 0, entityIndex = 0;
	float		scale, life, frameRate, vel, random;
	float		brightness, r, g, b;
	vec3_t		pos, pos2, ang;
	int		decalIndices[1];	// just stub
	TEMPENTITY	*pTemp;
	cl_entity_t	*pEnt;
	dlight_t		*dl;
	sound_t	hSound;
	const char *name;

	if( proto != PROTO_GOLDSRC )
	{
		int iSize = MSG_ReadWord( msg );

		// this will probably be fatal anyway
		if( iSize > sizeof( msg_data ))
		{
			Con_Printf( S_ERROR "%s: Temp buffer overflow!\n", __func__ );
			MSG_SeekToBit( msg, iSize << 3, SEEK_CUR );
			return;
		}

		// parse user message into buffer
		MSG_ReadBytes( msg, msg_data, sizeof( msg_data ), iSize );

		// init a safe tempbuffer
		MSG_Init( &buf, "TempEntity", msg_data, iSize );

		pbuf = &buf;
	}
	else
	{
		pbuf = msg;
	}

	type = MSG_ReadByte( pbuf );

	switch( type )
	{
	case TE_BEAMPOINTS:
	case TE_BEAMENTPOINT:
	case TE_LIGHTNING:
	case TE_BEAMENTS:
	case TE_BEAM:
	case TE_BEAMSPRITE:
	case TE_BEAMTORUS:
	case TE_BEAMDISK:
	case TE_BEAMCYLINDER:
	case TE_BEAMFOLLOW:
	case TE_BEAMRING:
	case TE_BEAMHOSE:
	case TE_KILLBEAM:
		CL_ParseViewBeam( pbuf, type );
		break;
	case TE_GUNSHOT:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		R_RicochetSound( pos );
		R_RunParticleEffect( pos, vec3_origin, 0, 20 );
		break;
	case TE_EXPLOSION:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		modelIndex = MSG_ReadShort( pbuf );
		scale = (float)(MSG_ReadByte( pbuf ) * 0.1f);
		frameRate = MSG_ReadByte( pbuf );
		flags = MSG_ReadByte( pbuf );
		R_Explosion( pos, modelIndex, scale, frameRate, flags );
		break;
	case TE_TAREXPLOSION:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		R_BlobExplosion( pos );

		if(( name = SoundList_Get( Explode, 0 )))
		{
			hSound = S_RegisterSound( name );
			S_StartSound( pos, -1, CHAN_AUTO, hSound, VOL_NORM, 1.0f, PITCH_NORM, 0 );
		}
		break;
	case TE_SMOKE:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		modelIndex = MSG_ReadShort( pbuf );
		scale = (float)(MSG_ReadByte( pbuf ) * 0.1f);
		frameRate = MSG_ReadByte( pbuf );
		pTemp = R_DefaultSprite( pos, modelIndex, frameRate );
		R_Sprite_Smoke( pTemp, scale );
		break;
	case TE_TRACER:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		R_TracerEffect( pos, pos2 );
		break;
	case TE_SPARKS:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		R_SparkShower( pos );
		break;
	case TE_LAVASPLASH:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		R_LavaSplash( pos );
		break;
	case TE_TELEPORT:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		R_TeleportSplash( pos );
		break;
	case TE_EXPLOSION2:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		color = MSG_ReadByte( pbuf );
		count = MSG_ReadByte( pbuf );
		R_ParticleExplosion2( pos, color, count );

		dl = CL_AllocDlight( 0 );
		VectorCopy( pos, dl->origin );
		dl->radius = 350;
		dl->die = cl.time + 0.5;
		dl->decay = 300;

		if(( name = SoundList_Get( Explode, 0 )))
		{
			hSound = S_RegisterSound( name );
			S_StartSound( pos, -1, CHAN_AUTO, hSound, VOL_NORM, 1.0f, PITCH_NORM, 0 );
		}
		break;
	case TE_BSPDECAL:
	case TE_DECAL:
	case TE_WORLDDECAL:
	case TE_WORLDDECALHIGH:
	case TE_DECALHIGH:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		if( type == TE_BSPDECAL )
		{
			decalIndex = MSG_ReadShort( pbuf );
			entityIndex = MSG_ReadShort( pbuf );
			if( entityIndex )
				modelIndex = MSG_ReadShort( pbuf );
			else modelIndex = 0;
		}
		else
		{
			decalIndex = MSG_ReadByte( pbuf );
			if( type == TE_DECALHIGH || type == TE_WORLDDECALHIGH )
				decalIndex += 256;

			if( type == TE_DECALHIGH || type == TE_DECAL )
				entityIndex = MSG_ReadShort( pbuf );
			else entityIndex = 0;

			pEnt = CL_GetEntityByIndex( entityIndex );

			// this might be obvious, but do not exit _before_ all data has been read or we will get parsing error later
			if( !pEnt )
			{
				Con_Reportf( "%s: ignored temp entity message %d, invalid entity num %d\n", __func__, type, entityIndex );
				break;
			}

			modelIndex = pEnt->curstate.modelindex;
		}
		CL_DecalShoot( CL_DecalIndex( decalIndex ), entityIndex, modelIndex, pos, type == TE_BSPDECAL ? FDECAL_PERMANENT : 0 );
		break;
	case TE_IMPLOSION:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		scale = MSG_ReadByte( pbuf );
		count = MSG_ReadByte( pbuf );
		life = (float)(MSG_ReadByte( pbuf ) * 0.1f);
		R_Implosion( pos, scale, count, life );
		break;
	case TE_SPRITETRAIL:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		modelIndex = MSG_ReadShort( pbuf );
		count = MSG_ReadByte( pbuf );
		life = (float)MSG_ReadByte( pbuf ) * 0.1f;
		scale = (float)MSG_ReadByte( pbuf );
		if( !scale ) scale = 1.0f;
		else scale *= 0.1f;
		vel = (float)MSG_ReadByte( pbuf ) * 10;
		random = (float)MSG_ReadByte( pbuf ) * 10;
		R_Sprite_Trail( type, pos, pos2, modelIndex, count, life, scale, random, 255, vel );
		break;
	case TE_SPRITE:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		modelIndex = MSG_ReadShort( pbuf );
		scale = (float)MSG_ReadByte( pbuf ) * 0.1f;
		brightness = (float)MSG_ReadByte( pbuf ) / 255.0f;

		R_TempSprite( pos, vec3_origin, scale, modelIndex,
			kRenderTransAdd, kRenderFxNone, brightness, 0.0, FTENT_SPRANIMATE );
		break;
	case TE_GLOWSPRITE:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		modelIndex = MSG_ReadShort( pbuf );
		life = (float)MSG_ReadByte( pbuf ) * 0.1f;
		scale = (float)MSG_ReadByte( pbuf ) * 0.1f;
		brightness = (float)MSG_ReadByte( pbuf ) / 255.0f;

		R_TempSprite( pos, vec3_origin, scale, modelIndex,
			kRenderGlow, kRenderFxNoDissipation, brightness, life, FTENT_FADEOUT );
		break;
	case TE_STREAK_SPLASH:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		color = MSG_ReadByte( pbuf );
		count = MSG_ReadShort( pbuf );
		vel = (float)MSG_ReadShort( pbuf );
		random = (float)MSG_ReadShort( pbuf );
		R_StreakSplash( pos, pos2, color, count, vel, -random, random );
		break;
	case TE_DLIGHT:
		dl = CL_AllocDlight( 0 );
		dl->origin[0] = MSG_ReadCoord( pbuf );
		dl->origin[1] = MSG_ReadCoord( pbuf );
		dl->origin[2] = MSG_ReadCoord( pbuf );
		dl->radius = (float)(MSG_ReadByte( pbuf ) * 10.0f);
		dl->color.r = MSG_ReadByte( pbuf );
		dl->color.g = MSG_ReadByte( pbuf );
		dl->color.b = MSG_ReadByte( pbuf );
		dl->die = cl.time + (float)(MSG_ReadByte( pbuf ) * 0.1f);
		dl->decay = (float)(MSG_ReadByte( pbuf ) * 10.0f);
		break;
	case TE_ELIGHT:
		dl = CL_AllocElight( MSG_ReadShort( pbuf ));
		dl->origin[0] = MSG_ReadCoord( pbuf );
		dl->origin[1] = MSG_ReadCoord( pbuf );
		dl->origin[2] = MSG_ReadCoord( pbuf );
		dl->radius = MSG_ReadCoord( pbuf );
		dl->color.r = MSG_ReadByte( pbuf );
		dl->color.g = MSG_ReadByte( pbuf );
		dl->color.b = MSG_ReadByte( pbuf );
		life = (float)MSG_ReadByte( pbuf ) * 0.1f;
		dl->die = cl.time + life;
		dl->decay = MSG_ReadCoord( pbuf );
		if( life != 0 ) dl->decay /= life;
		break;
	case TE_TEXTMESSAGE:
		CL_ParseTextMessage( pbuf );
		break;
	case TE_LINE:
	case TE_BOX:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		life = (float)(MSG_ReadShort( pbuf ) * 0.1f);
		r = MSG_ReadByte( pbuf );
		g = MSG_ReadByte( pbuf );
		b = MSG_ReadByte( pbuf );
		if( type == TE_LINE ) R_ParticleLine( pos, pos2, r, g, b, life );
		else R_ParticleBox( pos, pos2, r, g, b, life );
		break;
	case TE_LARGEFUNNEL:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		modelIndex = MSG_ReadShort( pbuf );
		flags = MSG_ReadShort( pbuf );
		R_LargeFunnel( pos, flags );
		R_FunnelSprite( pos, modelIndex, flags );
		break;
	case TE_BLOODSTREAM:
	case TE_BLOOD:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		color = MSG_ReadByte( pbuf );
		count = MSG_ReadByte( pbuf );
		if( type == TE_BLOOD ) R_Blood( pos, pos2, color, count );
		else R_BloodStream( pos, pos2, color, count );
		break;
	case TE_SHOWLINE:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		R_ShowLine( pos, pos2 );
		break;
	case TE_FIZZ:
		entityIndex = MSG_ReadShort( pbuf );
		modelIndex = MSG_ReadShort( pbuf );
		scale = MSG_ReadByte( pbuf );	// same as density
		pEnt = CL_GetEntityByIndex( entityIndex );
		R_FizzEffect( pEnt, modelIndex, scale );
		break;
	case TE_MODEL:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		ang[0] = 0.0f;
		ang[1] = MSG_ReadAngle( pbuf ); // yaw angle
		ang[2] = 0.0f;
		modelIndex = MSG_ReadShort( pbuf );
		flags = MSG_ReadByte( pbuf );	// sound flags
		life = (float)(MSG_ReadByte( pbuf ) * 0.1f);
		R_TempModel( pos, pos2, ang, life, modelIndex, flags );
		break;
	case TE_EXPLODEMODEL:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		vel = MSG_ReadCoord( pbuf );
		modelIndex = MSG_ReadShort( pbuf );
		count = MSG_ReadShort( pbuf );
		life = (float)(MSG_ReadByte( pbuf ) * 0.1f);
		R_TempSphereModel( pos, vel, life, count, modelIndex );
		break;
	case TE_BREAKMODEL:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		ang[0] = MSG_ReadCoord( pbuf );
		ang[1] = MSG_ReadCoord( pbuf );
		ang[2] = MSG_ReadCoord( pbuf );
		random = (float)MSG_ReadByte( pbuf ) * 10.0f;
		modelIndex = MSG_ReadShort( pbuf );
		count = MSG_ReadByte( pbuf );
		life = (float)(MSG_ReadByte( pbuf ) * 0.1f);
		flags = MSG_ReadByte( pbuf );
		R_BreakModel( pos, pos2, ang, random, life, count, modelIndex, (char)flags );
		break;
	case TE_GUNSHOTDECAL:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		entityIndex = MSG_ReadShort( pbuf );
		decalIndex = MSG_ReadByte( pbuf );
		CL_DecalShoot( CL_DecalIndex( decalIndex ), entityIndex, 0, pos, 0 );
		R_BulletImpactParticles( pos );
		flags = COM_RandomLong( 0, 0x7fff );
		if( flags < 0x3fff && ( count = SoundList_Count( Ricochet )))
			R_RicochetSoundByIndex( pos, flags % count );
		break;
	case TE_SPRAY:
	case TE_SPRITE_SPRAY:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		modelIndex = MSG_ReadShort( pbuf );
		count = MSG_ReadByte( pbuf );
		vel = (float)MSG_ReadByte( pbuf );
		random = (float)MSG_ReadByte( pbuf );
		if( type == TE_SPRAY )
		{
			flags = MSG_ReadByte( pbuf );	// rendermode
			R_Spray( pos, pos2, modelIndex, count, vel, random, flags );
		}
		else R_Sprite_Spray( pos, pos2, modelIndex, count, vel * 2.0f, random );
		break;
	case TE_ARMOR_RICOCHET:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		scale = (float)(MSG_ReadByte( pbuf ) * 0.1f);
		R_RicochetSprite( pos, cl_sprite_ricochet, 0.1f, scale );
		R_RicochetSound( pos );
		break;
	case TE_PLAYERDECAL:
		color = MSG_ReadByte( pbuf ) - 1; // playernum
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		entityIndex = MSG_ReadShort( pbuf );
		decalIndex = MSG_ReadByte( pbuf );
		CL_PlayerDecal( color, decalIndex, entityIndex, pos );
		break;
	case TE_BUBBLES:
	case TE_BUBBLETRAIL:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		scale = MSG_ReadCoord( pbuf );	// water height
		modelIndex = MSG_ReadShort( pbuf );
		count = MSG_ReadByte( pbuf );
		vel = MSG_ReadCoord( pbuf );
		if( type == TE_BUBBLES ) R_Bubbles( pos, pos2, scale, modelIndex, count, vel );
		else R_BubbleTrail( pos, pos2, scale, modelIndex, count, vel );
		break;
	case TE_BLOODSPRITE:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		modelIndex = MSG_ReadShort( pbuf );	// sprite #1
		decalIndex = MSG_ReadShort( pbuf );	// sprite #2
		color = MSG_ReadByte( pbuf );
		scale = (float)MSG_ReadByte( pbuf );
		R_BloodSprite( pos, color, modelIndex, decalIndex, scale );
		break;
	case TE_PROJECTILE:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		modelIndex = MSG_ReadShort( pbuf );
		life = MSG_ReadByte( pbuf );
		color = MSG_ReadByte( pbuf );	// playernum
		R_Projectile( pos, pos2, modelIndex, life, color, NULL );
		break;
	case TE_PLAYERSPRITES:
		color = MSG_ReadShort( pbuf );	// entitynum
		modelIndex = MSG_ReadShort( pbuf );
		count = MSG_ReadByte( pbuf );
		random = (float)MSG_ReadByte( pbuf );
		R_PlayerSprites( color, modelIndex, count, random );
		break;
	case TE_PARTICLEBURST:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		scale = (float)MSG_ReadShort( pbuf );
		color = MSG_ReadByte( pbuf );
		life = (float)(MSG_ReadByte( pbuf ) * 0.1f);
		R_ParticleBurst( pos, scale, color, life );
		break;
	case TE_FIREFIELD:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		scale = (float)MSG_ReadShort( pbuf );
		modelIndex = MSG_ReadShort( pbuf );
		count = MSG_ReadByte( pbuf );
		flags = MSG_ReadByte( pbuf );
		life = (float)(MSG_ReadByte( pbuf ) * 0.1f);
		R_FireField( pos, scale, modelIndex, count, flags, life );
		break;
	case TE_PLAYERATTACHMENT:
		color = MSG_ReadByte( pbuf );	// playernum
		scale = MSG_ReadCoord( pbuf );	// height
		modelIndex = MSG_ReadShort( pbuf );
		life = (float)(MSG_ReadShort( pbuf ) * 0.1f);
		R_AttachTentToPlayer( color, modelIndex, scale, life );
		break;
	case TE_KILLPLAYERATTACHMENTS:
		color = MSG_ReadByte( pbuf );	// playernum
		R_KillAttachedTents( color );
		break;
	case TE_MULTIGUNSHOT:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf ) * 0.1f;
		pos2[1] = MSG_ReadCoord( pbuf ) * 0.1f;
		pos2[2] = MSG_ReadCoord( pbuf ) * 0.1f;
		ang[0] = MSG_ReadCoord( pbuf ) * 0.01f;
		ang[1] = MSG_ReadCoord( pbuf ) * 0.01f;
		ang[2] = 0.0f;
		count = MSG_ReadByte( pbuf );
		decalIndices[0] = MSG_ReadByte( pbuf );
		R_MultiGunshot( pos, pos2, ang, count, 1, decalIndices );
		break;
	case TE_USERTRACER:
		pos[0] = MSG_ReadCoord( pbuf );
		pos[1] = MSG_ReadCoord( pbuf );
		pos[2] = MSG_ReadCoord( pbuf );
		pos2[0] = MSG_ReadCoord( pbuf );
		pos2[1] = MSG_ReadCoord( pbuf );
		pos2[2] = MSG_ReadCoord( pbuf );
		life = (float)(MSG_ReadByte( pbuf ) * 0.1f);
		color = MSG_ReadByte( pbuf );
		scale = (float)(MSG_ReadByte( pbuf ) * 0.1f);
		R_UserTracerParticle( pos, pos2, life, color, scale, 0, NULL );
		break;
	default:
		Con_DPrintf( S_ERROR "%s: illegible TE message %i\n", __func__, type );
		break;
	}

	// throw warning
	if( MSG_CheckOverflow( pbuf ))
		Con_DPrintf( S_WARN "%s: overflow TE message %i\n", __func__, type );
}


/*
==============================================================

LIGHT STYLE MANAGEMENT

==============================================================
*/
#define STYLE_LERPING_THRESHOLD	3.0f // because we wan't interpolate fast sequences (like on\off)

#if XASH_PSP
uint psp_lightstyle_changes; // for CL_RunLightStyles
#endif

/*
================
CL_ClearLightStyles
================
*/
static void CL_ClearLightStyles( void )
{
	memset( cl.lightstyles, 0, sizeof( cl.lightstyles ));
#if XASH_PSP
	psp_lightstyle_changes++;
#endif
}

void CL_SetLightstyle( int style, const char *s, float f )
{
	if( unlikely( style < 0 || style >= MAX_LIGHTSTYLES ))
	{
		Con_Printf( S_WARN "%s: ignored invalid lightstyle id %d\n", __func__, style );
		return;
	}

	lightstyle_t *ls = &cl.lightstyles[style];

	ls->length = Q_strncpy( ls->pattern, s, sizeof( ls->pattern ));
	ls->time = f; // set local time
#if XASH_PSP
	psp_lightstyle_changes++;
#endif

	for( int i = 0; i < ls->length; i++ )
		ls->map[i] = (float)(s[i] - 'a');

	ls->interp = (ls->length <= 1) ? false : true;

	// check for allow interpolate
	// NOTE: fast flickering styles looks ugly when interpolation is running
	for( int i = 0; i < ( ls->length - 1 ); i++ )
	{
		float val1 = ls->map[( i + 0 ) % ls->length];
		float val2 = ls->map[( i + 1 ) % ls->length];

		if( fabs( val1 - val2 ) > STYLE_LERPING_THRESHOLD )
		{
			ls->interp = false;
			break;
		}
	}

	if( ls->length >= 1 )
		Con_Reportf( "Lightstyle %i (%s), interp %s\n", style, ls->pattern, ls->interp ? "Yes" : "No" );
}

/*
==============================================================

DLIGHT MANAGEMENT

==============================================================
*/
static dlight_t cl_dlights[MAX_DLIGHTS];
static dlight_t cl_elights[MAX_ELIGHTS];

/*
================
CL_ClearDlights
================
*/
static void CL_ClearDlights( void )
{
	memset( cl_dlights, 0, sizeof( cl_dlights ));
	memset( cl_elights, 0, sizeof( cl_elights ));
}

/*
===============
CL_AllocDlight

===============
*/
#if XASH_PSP
static dlight_t *CL_AllocDlightSlot( int key );

/*
r_dynamic 0 (the PSP default, see R_Init) is for the cost of muzzle flashes and
explosions: their lights go to a slot the renderer never sees. The flashlight
takes CL_AllocDlightSlot and stays on
*/
dlight_t *CL_AllocDlight( int key )
{
	static dlight_t unused;
	static convar_t *r_dynamic;

	if( !r_dynamic )
		r_dynamic = Cvar_FindVar( "r_dynamic" );

	if( r_dynamic && !r_dynamic->value )
	{
		memset( &unused, 0, sizeof( unused ));
		unused.key = key;
		return &unused;
	}

	return CL_AllocDlightSlot( key );
}

/*
the client library's lights: those with a key stay with r_dynamic 0 too, they
last (SevenKewp's flashlight of a map's own size, key 1337). Its one-shot ones
(key 0: muzzle flashes, explosions) go where CL_AllocDlight puts them
*/
dlight_t *CL_AllocDlightClient( int key )
{
	return key ? CL_AllocDlightSlot( key ) : CL_AllocDlight( key );
}

static dlight_t *CL_AllocDlightSlot( int key )
#else
dlight_t *CL_AllocDlight( int key )
#endif
{
	dlight_t	*dl;
	int	i;

	// first look for an exact key match
	if( key )
	{
		for( i = 0, dl = cl_dlights; i < MAX_DLIGHTS; i++, dl++ )
		{
			if( dl->key == key )
			{
				// reuse this light
				memset( dl, 0, sizeof( *dl ));
				dl->key = key;
				return dl;
			}
		}
	}

	// then look for anything else
	for( i = 0, dl = cl_dlights; i < MAX_DLIGHTS; i++, dl++ )
	{
		if( dl->die < cl.time && dl->key == 0 )
		{
			memset( dl, 0, sizeof( *dl ));
			dl->key = key;
			return dl;
		}
	}

	// otherwise grab first dlight
	dl = &cl_dlights[0];
	memset( dl, 0, sizeof( *dl ));
	dl->key = key;

	return dl;
}

/*
===============
CL_AllocElight

===============
*/
dlight_t *CL_AllocElight( int key )
{
	dlight_t	*dl;
	int	i;

	// first look for an exact key match
	if( key )
	{
		for( i = 0, dl = cl_elights; i < MAX_ELIGHTS; i++, dl++ )
		{
			if( dl->key == key )
			{
				// reuse this light
				memset( dl, 0, sizeof( *dl ));
				dl->key = key;
				return dl;
			}
		}
	}

	// then look for anything else
	for( i = 0, dl = cl_elights; i < MAX_ELIGHTS; i++, dl++ )
	{
		if( dl->die < cl.time && dl->key == 0 )
		{
			memset( dl, 0, sizeof( *dl ));
			dl->key = key;
			return dl;
		}
	}

	// otherwise grab first dlight
	dl = &cl_elights[0];
	memset( dl, 0, sizeof( *dl ));
	dl->key = key;

	return dl;
}

/*
===============
CL_DecayLights

===============
*/
void CL_DecayLights( void )
{
	const float time = cl.time;
	const float dt = cl.time - cl.oldtime;

	for( int i = 0; i < MAX_DLIGHTS; i++ )
	{
		dlight_t *dl = &cl_dlights[i];

		if( !dl->radius )
			continue;

		if( dl->die < time )
		{
			memset( dl, 0, sizeof( *dl ));
			continue;
		}

		dl->radius -= dt * dl->decay;
		if( dl->radius <= 0 )
			memset( dl, 0, sizeof( *dl ));
	}

	for( int i = 0; i < MAX_ELIGHTS; i++ )
	{
		dlight_t *dl = &cl_elights[i];

		if( !dl->radius )
			continue;

		if( dl->die < time )
		{
			memset( dl, 0, sizeof( *dl ));
			continue;
		}

		dl->radius -= dt * dl->decay;
		if( dl->radius <= 0 )
			memset( dl, 0, sizeof( *dl ));
	}
}

dlight_t *CL_GetDynamicLight( int number )
{
	Assert( number >= 0 && number < MAX_DLIGHTS );
	return &cl_dlights[number];
}

dlight_t *CL_GetEntityLight( int number )
{
	Assert( number >= 0 && number < MAX_ELIGHTS );
	return &cl_elights[number];
}

/*
================
CL_UpdateFlashlight

update client flashlight
================
*/
static void CL_UpdateFlashlight( cl_entity_t *ent )
{
	vec3_t		forward, view_ofs;
	vec3_t		vecSrc, vecEnd;
	pmtrace_t		trace;
	cl_entity_t	*hit;
	dlight_t		*dl;

	if( ent->index == ( cl.playernum + 1 ))
	{
		// local player case
		AngleVectors( cl.viewangles, forward, NULL, NULL );
		VectorCopy( cl.viewheight, view_ofs );
	}
	else	// non-local player case
	{
		vec3_t	v_angle;

		// NOTE: pitch divided by 3.0 twice. So we need apply 3^2 = 9
		v_angle[PITCH] = ent->curstate.angles[PITCH] * 9.0f;
		v_angle[YAW] = ent->angles[YAW];
		v_angle[ROLL] = 0.0f; // roll not used

		AngleVectors( v_angle, forward, NULL, NULL );
		view_ofs[0] = view_ofs[1] = 0.0f;

		// FIXME: these values are hardcoded ...
		if( ent->curstate.usehull == 1 )
			view_ofs[2] = 12.0f;	// VEC_DUCK_VIEW;
		else view_ofs[2] = 28.0f;		// DEFAULT_VIEWHEIGHT
	}

	VectorAdd( ent->origin, view_ofs, vecSrc );
	VectorMA( vecSrc, FLASHLIGHT_DISTANCE, forward, vecEnd );

	trace = CL_TraceLine( vecSrc, vecEnd, PM_STUDIO_BOX );

	// update flashlight endpos
#if XASH_PSP
	dl = CL_AllocDlightSlot( ent->index );
#else
	dl = CL_AllocDlight( ent->index );
#endif
#if 1
	hit = CL_GetEntityByIndex( clgame.pmove->physents[trace.ent].info );
	if( hit && hit->model && ( hit->model->type == mod_alias || hit->model->type == mod_studio ))
		VectorCopy( hit->origin, dl->origin );
	else VectorCopy( trace.endpos, dl->origin );
#else
	VectorCopy( trace->endpos, dl->origin );
#endif
	// compute falloff
	float falloff = trace.fraction * FLASHLIGHT_DISTANCE;
	if( falloff < 500.0f ) falloff = 1.0f;
	else falloff = 500.0f / falloff;
	falloff *= falloff;

	// apply brigthness to dlight
	dl->color.r = dl->color.g = dl->color.b = bound( 0, falloff * 255, 255 );
	dl->die = cl.time + 0.01f; // die on next frame
	dl->radius = 80;
}

static void R_EntityDimlight( cl_entity_t *ent, int key )
{
#if XASH_PSP
	// other players' flashlights glow around them with r_dynamic 0 too
	dlight_t *dl = ent->player ? CL_AllocDlightSlot( key ) : CL_AllocDlight( key );
#else
	dlight_t *dl = CL_AllocDlight( key );
#endif

	VectorCopy( ent->origin, dl->origin );
	dl->color.r = dl->color.g = dl->color.b = 100;
	dl->radius = COM_RandomFloat( 200.0f, 231.0f );
	dl->die = cl.time + 0.001;
}

static void R_EntityLight( cl_entity_t *ent, int key )
{
	dlight_t *dl = CL_AllocDlight( key );

	VectorCopy( ent->origin, dl->origin );
	dl->color.r = dl->color.g = dl->color.b = 100;
	dl->radius = 200;
	dl->die = cl.time + 0.001;

	R_RocketFlare( ent->origin );
}

static void R_EntityBrightlight( cl_entity_t *ent, int key, int radius )
{
	dlight_t *dl = CL_AllocDlight( key );

	VectorCopy( ent->origin, dl->origin );
	dl->origin[2] += 16.0f;
	dl->color.r = dl->color.g = dl->color.b = 250;
	if( !radius )
		dl->radius = COM_RandomFloat( 400.0f, 431.0f );
	else dl->radius = 400;
	dl->die = cl.time + 0.001;
}

/*
================
CL_AddEntityEffects

apply various effects to entity origin or attachment
================
*/
void CL_AddEntityEffects( cl_entity_t *ent )
{
	// players have special set of effects, from CL_LinkPlayers
	if( ent->player && ent->index != cl.viewentity )
	{
		if( FBitSet( ent->curstate.effects, EF_BRIGHTLIGHT ))
			R_EntityBrightlight( ent, ent->index /* 4 in GoldSrc */, 0 );

		if( FBitSet( ent->curstate.effects, EF_DIMLIGHT ))
			R_EntityDimlight( ent, ent->index /* 4 in GoldSrc */ );
	}
	else if( RP_LOCALCLIENT( ent ))
	{
		// from CL_PlayerFlashlight
		if( FBitSet( ent->curstate.effects, EF_BRIGHTLIGHT ))
			R_EntityBrightlight( ent, ent->index /* 1 in GoldSrc */, 400 );
		else if( FBitSet( ent->curstate.effects, EF_DIMLIGHT ))
		{
			if( Host_IsQuakeCompatible( ))
				R_EntityDimlight( ent, ent->index );
			else
				CL_UpdateFlashlight( ent );
		}
	}
	else
	{
		// from CL_LinkPacketEntities
		if( FBitSet( ent->curstate.effects, EF_BRIGHTFIELD ))
			R_EntityParticles( ent );

		if( FBitSet( ent->curstate.effects, EF_BRIGHTLIGHT ))
			R_EntityBrightlight( ent, ent->index, 0 );

		if( FBitSet( ent->curstate.effects, EF_DIMLIGHT ))
			R_EntityDimlight( ent, ent->index );

		if( FBitSet( ent->curstate.effects, EF_LIGHT ))
			R_EntityLight( ent, ent->curstate.number );
	}

	// studio models are handle muzzleflashes difference
	if( FBitSet( ent->curstate.effects, EF_MUZZLEFLASH ) && ent->model && ent->model->type == mod_alias )
	{
		dlight_t	*dl = CL_AllocDlight( ent->index );
		vec3_t	fv;

		ClearBits( ent->curstate.effects, EF_MUZZLEFLASH );
		dl->color.r = dl->color.g = dl->color.b = 100;
		VectorCopy( ent->origin, dl->origin );
		AngleVectors( ent->angles, fv, NULL, NULL );
		dl->origin[2] += 16.0f;
		VectorMA( dl->origin, 18, fv, dl->origin );
		dl->radius = COM_RandomFloat( 200, 231 );
		dl->die = cl.time + 0.1;
		dl->minlight = 32;
	}
}

/*
================
CL_AddModelEffects

these effects will be enable by flag in model header
================
*/
void CL_AddModelEffects( cl_entity_t *ent )
{
	vec3_t	neworigin;
	vec3_t	oldorigin;

	if( !ent->model || ent->player )
		return;

	if( ent->model->type != mod_alias && ent->model->type != mod_studio )
		return;

	if( cls.demoplayback == DEMO_QUAKE1 )
	{
		VectorCopy( ent->baseline.vuser1, oldorigin );
		VectorCopy( ent->origin, ent->baseline.vuser1 );
		VectorCopy( ent->origin, neworigin );
	}
	else
	{
		VectorCopy( ent->prevstate.origin, oldorigin );
		VectorCopy( ent->curstate.origin, neworigin );
	}

	// NOTE: this completely over control about angles and don't broke interpolation
	if( FBitSet( ent->model->flags, STUDIO_ROTATE ))
		ent->angles[1] = anglemod( 100.0f * cl.time );

	if( FBitSet( ent->model->flags, STUDIO_GIB ))
		R_RocketTrail( oldorigin, neworigin, 2 );
	else if( FBitSet( ent->model->flags, STUDIO_ZOMGIB ))
		R_RocketTrail( oldorigin, neworigin, 4 );
	else if( FBitSet( ent->model->flags, STUDIO_TRACER ))
		R_RocketTrail( oldorigin, neworigin, 3 );
	else if( FBitSet( ent->model->flags, STUDIO_TRACER2 ))
		R_RocketTrail( oldorigin, neworigin, 5 );
	else if( FBitSet( ent->model->flags, STUDIO_ROCKET ))
	{
		dlight_t	*dl = CL_AllocDlight( ent->curstate.number );

		dl->color.r = dl->color.g = dl->color.b = 200;
		VectorCopy( ent->origin, dl->origin );

		// XASH SPECIFIC: get radius from head entity
		if( ent->curstate.rendermode != kRenderNormal )
			dl->radius = Q_max( 0, ent->curstate.renderamt - 55 );
		else dl->radius = 200;

		dl->die = cl.time + 0.01f;

		R_RocketTrail( oldorigin, neworigin, 0 );
	}
	else if( FBitSet( ent->model->flags, STUDIO_GRENADE ))
		R_RocketTrail( oldorigin, neworigin, 1 );
	else if( FBitSet( ent->model->flags, STUDIO_TRACER3 ))
		R_RocketTrail( oldorigin, neworigin, 6 );
}

/*
================
CL_TestLights

if cl_testlights is set, create 32 lights models
================
*/
void CL_TestLights( void )
{
	vec3_t	forward, right;

	if( !cl_testlights.value )
		return;

	int numLights = bound( 1, cl_testlights.value, MAX_DLIGHTS );
	AngleVectors( cl.viewangles, forward, right, NULL );

	for( int i = 0; i < numLights; i++ )
	{
		dlight_t *dl = &cl_dlights[i];

		float r = 64 * ((i % 4) - 1.5f );
		float f = 64 * ( i / 4) + 128;

		for( int j = 0; j < 3; j++ )
			dl->origin[j] = cl.simorg[j] + forward[j] * f + right[j] * r;

		dl->color.r = ((((i % 6) + 1) & 1)>>0) * 255;
		dl->color.g = ((((i % 6) + 1) & 2)>>1) * 255;
		dl->color.b = ((((i % 6) + 1) & 4)>>2) * 255;
		dl->radius = Q_max( 64, 200 - 5 * numLights );
		dl->die = cl.time + host.frametime;
	}
}

/*
==============================================================

DECAL MANAGEMENT

==============================================================
*/
/*
===============
CL_FireCustomDecal

custom temporary decal
===============
*/
void GAME_EXPORT CL_FireCustomDecal( int textureIndex, int entityIndex, int modelIndex, float *pos, int flags, float scale )
{
	ref.dllFuncs.R_DecalShoot( textureIndex, entityIndex, modelIndex, pos, flags, scale );
}

/*
===============
CL_DecalShoot

normal temporary decal
===============
*/
void GAME_EXPORT CL_DecalShoot( int textureIndex, int entityIndex, int modelIndex, float *pos, int flags )
{
	CL_FireCustomDecal( textureIndex, entityIndex, modelIndex, pos, flags, 1.0f );
}

/*
===============
CL_PlayerDecal

spray custom colored decal (clan logo etc)
===============
*/
static void CL_PlayerDecal( int playernum, int customIndex, int entityIndex, float *pos )
{
	int		textureIndex = 0;
	customization_t	*pCust = NULL;

	if( playernum < MAX_CLIENTS )
		pCust = cl.players[playernum].customdata.pNext;

	if( pCust != NULL && pCust->pBuffer != NULL && pCust->pInfo != NULL )
	{
		if( FBitSet( pCust->resource.ucFlags, RES_CUSTOM ) && pCust->resource.type == t_decal && pCust->bTranslated )
		{
			if( !pCust->nUserData1 )
			{
				char decalname[MAX_VA_STRING];
				int width, height;

				Q_snprintf( decalname, sizeof( decalname ), "player%dlogo%d", playernum, customIndex );
				textureIndex = ref.dllFuncs.GL_FindTexture( decalname );
				if( textureIndex != 0 )
					ref.dllFuncs.GL_FreeTexture( textureIndex );

				pCust->nUserData1 = GL_LoadTextureInternal( decalname, pCust->pInfo, TF_DECAL );

				width = REF_GET_PARM( PARM_TEX_WIDTH, pCust->nUserData1 );
				height = REF_GET_PARM( PARM_TEX_HEIGHT, pCust->nUserData1 );

				if( width > cl_logomaxdim.value || height > cl_logomaxdim.value )
				{
					double scale = cl_logomaxdim.value / Q_max( width, height );
					width = round( width * scale );
					height = round( height * scale );
					ref.dllFuncs.R_OverrideTextureSourceSize( pCust->nUserData1, width, height ); // default custom decal from HL1
				}
			}
			textureIndex = pCust->nUserData1;
		}
	}

	CL_DecalShoot( textureIndex, entityIndex, 0, pos, FDECAL_CUSTOM );
}

/*
===============
CL_DecalIndexFromName

get decal global index from decalname
===============
*/
int GAME_EXPORT CL_DecalIndexFromName( const char *name )
{
	if( COM_StringEmptyOrNULL( name ))
		return 0;

	// look through the loaded sprite name list for SpriteName
	for( int i = 1; i < MAX_DECALS && host.draw_decals[i][0]; i++ )
	{
		if( !Q_stricmp( name, host.draw_decals[i] ))
			return i;
	}
	return 0; // invalid decal
}

#if XASH_PSP
/*
===============
CL_PrecacheDecals

the ones every fight needs: loading one when it's first drawn takes ~70 ms
(opening decals.wad most of it)
===============
*/
void CL_PrecacheDecals( void )
{
	static const char *const names[] = { "{shot", "{bigshot", "{scorch", "{smscorch", "{blood", "{yblood", "{bproof", "{break", "{spit", "{mommablob", "{gargstomp" };

	for( int i = 1; i < MAX_DECALS && host.draw_decals[i][0]; i++ )
	{
		for( int k = 0; k < ARRAYSIZE( names ); k++ )
		{
			if( !Q_strnicmp( host.draw_decals[i], names[k], Q_strlen( names[k] )))
			{
				CL_DecalIndex( i );
				break;
			}
		}
	}
}
#endif

/*
===============
CL_DecalIndex

get texture index from decal global index
===============
*/
int GAME_EXPORT CL_DecalIndex( int id )
{
	id = bound( 0, id, MAX_DECALS - 1 );

	if( cl.decal_index[id] == 0 )
	{
		int gl_texturenum = 0;

		Image_SetForceFlags( IL_LOAD_DECAL );

		if( Mod_AllowMaterials( ))
		{
			string decalname;

			if( Q_snprintf( decalname, sizeof( decalname ), "materials/decals/%s.tga", host.draw_decals[id] ) > 0 )
			{
				if( g_fsapi.FileExists( decalname, false ))
				{
					gl_texturenum = ref.dllFuncs.GL_LoadTexture( decalname, NULL, 0, TF_DECAL );
					if( host_allow_materials.value == 2.0f )
						Con_Printf( "Looking for %s decal replacement...%s (%s)\n", host.draw_decals[id], gl_texturenum != 0 ? S_GREEN "OK" : S_RED "FAIL", decalname );
				}
				else if( host_allow_materials.value == 2.0f )
					Con_Printf( "Looking for %s decal replacement..." S_YELLOW "MISS (%s)\n", host.draw_decals[id], decalname );
			}
			else if( host_allow_materials.value == 2.0f )
				Con_Printf( "Looking for %s decal replacement..." S_YELLOW "MISS (overflow)\n", host.draw_decals[id] );

			if( gl_texturenum )
			{
				byte *fin;

				Q_snprintf( decalname, sizeof( decalname ), "decals.wad/%s", host.draw_decals[id] );

				if(( fin = g_fsapi.LoadFile( decalname, NULL, false )) != NULL )
				{
					mip_t *mip = (mip_t *)fin;
					ref.dllFuncs.R_OverrideTextureSourceSize( gl_texturenum, mip->width, mip->height );
					Mem_Free( fin );
				}
			}
		}

		if( !gl_texturenum )
			gl_texturenum = ref.dllFuncs.GL_LoadTexture( host.draw_decals[id], NULL, 0, TF_DECAL );

		cl.decal_index[id] = gl_texturenum;
		Image_ClearForceFlags();
	}

	return cl.decal_index[id];
}

/*
===============
CL_DecalRemoveAll

remove all decals with specified texture
===============
*/
void GAME_EXPORT CL_DecalRemoveAll( int textureIndex )
{
	int id = bound( 0, textureIndex, MAX_DECALS - 1 );
	ref.dllFuncs.R_DecalRemoveAll( cl.decal_index[id] );
}

/*
==============================================================

EFRAGS MANAGEMENT

==============================================================
*/
/*
=======================
CL_ClearStaticEntities

e.g. by demo request
=======================
*/
void CL_ClearStaticEntities( void )
{
	if( host.type == HOST_DEDICATED )
		return;

	// clear out efrags in case the level hasn't been reloaded
	for( int i = 0; i < cl.worldmodel->numleafs; i++ )
		cl.worldmodel->leafs[i+1].efrags = NULL;

	clgame.numStatics = 0;

	CL_ClearEfrags ();
}

/*
==============
CL_ClearEffects
==============
*/
void CL_ClearEffects( void )
{
	CL_ClearEfrags ();
	CL_ClearDlights ();
	CL_ClearTempEnts ();
	CL_ClearViewBeams ();
	CL_ClearParticles ();
	CL_ClearLightStyles ();
}
