/*
mod_local.h - model loader
Copyright (C) 2007 Uncle Mike

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#ifndef MOD_LOCAL_H
#define MOD_LOCAL_H

//#include "common.h"
#include "edict.h"
#include "ref_api.h"
#include "studio.h"

#define LM_SAMPLE_SIZE		16
#define LM_SAMPLE_EXTRASIZE		8

#define CHECKVISBIT( vis, b )		((b) >= 0 ? (byte)((vis)[(b) >> 3] & (1 << ((b) & 7))) : (byte)false )
#define SETVISBIT( vis, b )( void )	((b) >= 0 ? (byte)((vis)[(b) >> 3] |= (1 << ((b) & 7))) : (byte)false )
#define CLEARVISBIT( vis, b )( void )	((b) >= 0 ? (byte)((vis)[(b) >> 3] &= ~(1 << ((b) & 7))) : (byte)false )

#define FATPVS_RADIUS		8.0f	// FatPVS use radius smaller than the FatPHS
#define FATPHS_RADIUS		8.0f	// see SV_AddToFatPAS in GoldSrc

#define WORLD_INDEX			(1)	// world index is always 1

typedef struct consistency_s
{
	const char	*filename;
	int		orig_index;
	int		check_type;
	qboolean		issound;
	int		value;
	vec3_t		mins;
	vec3_t		maxs;
} consistency_t;

#define FCRC_SHOULD_CHECKSUM	BIT( 0 )
#define FCRC_CHECKSUM_DONE	BIT( 1 )

typedef struct
{
	int		flags;
	uint32_t initialCRC;
} model_info_t;

// values for model_t's needload
#define NL_UNREFERENCED 0
#define NL_NEEDS_LOADED 1
#define NL_PRESENT      2
#define NL_FREE_UNUSED  3 // this model can be freed after sequence precaching is done

typedef struct hullnode_s
{
	struct hullnode_s	*next;
	struct hullnode_s	*prev;
} hullnode_t;

typedef struct winding_s
{
	const mplane_t	*plane;
	struct winding_s	*pair;
	hullnode_t	chain;
	int		numpoints;
	vec3_t		p[];		// variable sized
} winding_t;

typedef struct
{
	hullnode_t	polys;
	uint		num_polys;
} hull_model_t;

typedef struct wadentry_s
{
	int    usage;
	string name; // including .wad extension
} wadentry_t;

typedef struct world_static_s
{
	qboolean     loading;		// true if worldmodel is loading
	int          flags;		// misc flags

	// mapstats info
	char         *message;	// just for debug
	char         *compiler;	// map compiler
	char         *generator;	// map editor

	hull_model_t *hull_models;
	int          num_hull_models;

	// out pointers to light data
	color24      *deluxedata;	// deluxemap data pointer
	byte         *shadowdata;	// occlusion data pointer

	// visibility info
	size_t       visbytes;		// cluster size
	size_t       fatbytes;		// fatpvs size

	// world bounds
	vec3_t       mins;		// real accuracy world bounds
	vec3_t       maxs;
	vec3_t       size;

	// tree visualization stuff
	int          recursion_level;
	int          max_recursion;

	uint32_t     version; // BSP version

	// Potentially Hearable Set
	byte         *compressed_phs;
	size_t       *phsofs;

	wadentry_t   *wadlist;
	int          wadcount;

	// lightmapped water extra info
	float        litwater_scale;
	int          litwater_minlight;
} world_static_t;

#if XASH_PSP
/*
=================
Mod_PointInFace

is the point on the face's plane inside its edges, as with the edge planes
of mfacebevel_t
=================
*/
static inline const float *Mod_FaceVertex( const model_t *mod, int surfedge )
{
#if XASH_PSP
	if( mod->corners )
		return mod->vertexes[mod->corners[surfedge]].position;
#endif
	const int e = mod->surfedges[surfedge];

	if( FBitSet( mod->flags, MODEL_QBSP2 ))
		return mod->vertexes[e > 0 ? mod->edges32[e].v[0] : mod->edges32[-e].v[1]].position;
	return mod->vertexes[e > 0 ? mod->edges16[e].v[0] : mod->edges16[-e].v[1]].position;
}

static inline qboolean Mod_PointInFace( const model_t *mod, const msurface_t *surf, const vec3_t p, float epsilon )
{
	const mextrasurf_t *info = surf->info;
	vec3_t normal;

	if( !surf->plane || surf->numedges < 3 )
		return false; // bad surface

	// what is outside the box grown by epsilon times sqrt( 3 ) is outside an edge plane too
	// or so far behind a corner that it doesn't matter
	const float grow = epsilon * 2.0f + 0.1f;
	for( int i = 0; i < 3; i++ )
	{
		if( p[i] < info->mins[i] - grow || p[i] > info->maxs[i] + grow )
			return false;
	}

	if( FBitSet( surf->flags, SURF_PLANEBACK ))
		VectorNegate( surf->plane->normal, normal );
	else VectorCopy( surf->plane->normal, normal );

	const float *v0 = Mod_FaceVertex( mod, surf->firstedge );
	const float *first = v0;

	for( int i = 1; i <= surf->numedges; i++ )
	{
		const float *v1 = i == surf->numedges ? first : Mod_FaceVertex( mod, surf->firstedge + i );
		vec3_t edge, out, delta;

		VectorSubtract( v1, v0, edge );
		CrossProduct( normal, edge, out );
		VectorSubtract( p, v0, delta );

		// the length of out isn't 1
		const float d = DotProduct( out, delta );
		if( d > 0.0f && d * d > epsilon * epsilon * DotProduct( out, out ))
			return false;

		v0 = v1;
	}

	return true;
}
#endif

// read maps lump by lump instead of the whole file into memory
#ifndef MOD_STREAM_BSP
#if XASH_PSP
#define MOD_STREAM_BSP 1
#else
#define MOD_STREAM_BSP 0
#endif
#endif

#ifndef REF_DLL
extern world_static_t world;
extern poolhandle_t   com_studiocache;
extern convar_t       mod_studiocache;
extern convar_t       r_wadtextures;
extern convar_t       r_showhull;
extern convar_t       r_allow_wad3_luma;
extern const mclipnode16_t box_clipnodes16[6];
extern const mclipnode32_t box_clipnodes32[6];

//
// model.c
//
void Mod_Init( void );
void Mod_FreeModel( model_t *mod );
void Mod_FreeAll( void );
void Mod_Shutdown( void );
void Mod_ClearUserData( void );
model_t *Mod_LoadWorld( const char *name, qboolean preload );
void *Mod_Calloc( int number, size_t size );
void *Mod_CacheCheck( struct cache_user_s *c );
void Mod_LoadCacheFile( const char *path, struct cache_user_s *cu );
void *Mod_AliasExtradata( model_t *mod );
void *Mod_StudioExtradata( model_t *mod );
model_t *Mod_FindName( const char *name, qboolean trackCRC );
model_t *Mod_ForName( const char *name, qboolean crash, qboolean trackCRC );
qboolean Mod_ValidateCRC( const char *name, uint32_t crc );
void Mod_NeedCRC( const char *name, qboolean needCRC );
void Mod_FreeUnused( void );
void Mod_LoadDetailTextures( model_t *mod );
#if XASH_PSP
void Mod_BeginPrecache( void );
void Mod_EndPrecache( void );
void Mod_LoadCold( void );
qboolean Mod_Use( model_t *mod );
void Mod_FreeUnlisted( qboolean (*listed)( const char *name ));
#endif

//
// mod_alias.c
//
void Mod_LoadAliasModel( model_t *mod, const void *buffer, qboolean *loaded );

//
// mod_bmodel.c
//
void Mod_LoadBrushModel( model_t *mod, void *buffer, size_t buffersize, qboolean *loaded );
#if MOD_STREAM_BSP
void Mod_LoadBrushModelFile( model_t *mod, file_t *f, size_t filesize, qboolean *loaded );
#endif
qboolean Mod_TestBmodelLumps( file_t *f, const char *name, byte *mod_base, size_t buffersize, qboolean silent, dlump_t *entities );
int Mod_FatPVS( const vec3_t org, float radius, byte *visbuffer, int visbytes, qboolean merge, qboolean fullvis, qboolean phs );
qboolean Mod_BoxVisible( const vec3_t mins, const vec3_t maxs, const byte *visbits );
#if XASH_PSP
int Mod_BoxClusters( const vec3_t mins, const vec3_t maxs, int *list, int listsize );
#endif
int Mod_CheckLump( const char *filename, const int lump, int *lumpsize );
int Mod_ReadLump( const char *filename, const int lump, void **lumpdata, int *lumpsize );
int Mod_SaveLump( const char *filename, const int lump, void *lumpdata, int lumpsize );
mleaf_t *Mod_PointInLeaf( const vec3_t p, mnode_t *node, model_t *mod );
int Mod_SampleSizeForFace( const msurface_t *surf );
int Mod_GetFaceContents( const char *name );
byte *Mod_GetPVSForPoint( const vec3_t p );
void Mod_PrintWorldStats_f( void );

//
// mod_studio.c
//
void Mod_LoadStudioModel( model_t *mod, void *buffer, size_t buffersize, qboolean *loaded );
void Mod_InitStudioAPI( void );
void Mod_InitStudioHull( void );
void Mod_ResetStudioAPI( void );
const char *Mod_StudioTexName( const char *modname );
#if XASH_PSP
void Mod_StudioTexFile( void *buffer, fs_offset_t size );
void Mod_StudioPoolFlags( uint flags );
#endif
qboolean Mod_GetStudioBounds( const char *name, vec3_t mins, vec3_t maxs );
void Mod_StudioGetAttachment( const edict_t *e, int iAttachment, float *org, float *ang );
void Mod_GetBonePosition( const edict_t *e, int iBone, float *org, float *ang );
hull_t *Mod_HullForStudio( model_t *m, float frame, int seq, vec3_t ang, vec3_t org, vec3_t size, byte *pcnt, byte *pbl, int *hitboxes, edict_t *ed );
void *R_StudioGetAnim( studiohdr_t *m_pStudioHeader, model_t *m_pSubModel, mstudioseqdesc_t *pseqdesc );
void Mod_SwapStudioSeqGroupAnims( studiohdr_t *phdr, mstudioseqdesc_t *pseq, byte *buf );
int Mod_HitgroupForStudioHull( int index );
void Mod_ClearStudioCache( void );
#if XASH_PSP
void Mod_StudioHullBounds( void *buffer, vec3_t mins, vec3_t maxs );

//
// platform/psp/modanim_psp.c: animations on demand
//
#define MOD_STUDIO_PIECES	32	// at most, for a model's meshes

// how a model's file (without its pixels) is taken apart while it loads
typedef struct
{
	int32_t	a0, a1;	// its animations, they stay on the stick (a0 == a1: none)
	int32_t	m0, m1;	// its meshes, they go in pieces (m0 == m1: none)
	int	numpieces;
	int32_t	piece[MOD_STUDIO_PIECES + 1];	// where each one starts, then m1
	size_t	block;	// the rest, in one piece
} mod_studiosplit_t;

qboolean Mod_StudioSplitPlan( const char *name, const studiohdr_t *hdr, size_t length, mod_studiosplit_t *plan );
void *Mod_StudioSplit( model_t *mod, const byte *file, size_t length );
int Mod_PSPStudioTextureCap( void );
int Mod_PSPStudioSampledCap( void );
qboolean Mod_PSPFreeTextureSlots( void );
void Mod_StudioAnimsDetach( model_t *mod );
void Mod_UseSequence( model_t *mod, int seq );
void Mod_LoadAnims( void );
size_t Mod_FreeIdleAnims( float idle );
void Mod_AnimsForget( model_t *mod );
void Mod_AnimsInfo_f( void );
#endif

//
// mod_sprite.c
//
void Mod_LoadSpriteModel( model_t *mod, void *buffer, size_t buffersize, qboolean *loaded );
void Mod_SpriteLoadTextures( model_t *mod, const void *buffer );
#if XASH_PSP
int Mod_SpriteCropTexture( model_t *mod, int frame, int x, int y, int w, int h, int *texw, int *texh );
#endif
void Mod_SpriteUnloadTextures( void *data );
#if XASH_PSP
void Mod_SpriteReloadTextures( model_t *mod, const void *buffer );
qboolean Mod_SpriteReload( model_t *mod, void *buffer, size_t buffersize );
#endif

#endif
#endif//MOD_LOCAL_H
