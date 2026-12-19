/*
model.c - modelloader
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
#include "common.h"
#include "mod_local.h"
#include "sprite.h"
#include "xash3d_mathlib.h"
#include "alias.h"
#include "studio.h"
#include "wadfile.h"
#include "world.h"
#include "enginefeatures.h"
#include "client.h"
#include "library.h"
#if XASH_PSP
#include "sound.h"
#endif
#if XASH_PSP
#include "platform/platform.h"
#endif
#include "server.h"

static model_info_t	mod_crcinfo[MAX_MODELS];
// in chunks, they stay where they are. Most games have a few hundred
#define MOD_CHUNK_BITS	6
#define MOD_CHUNK_SIZE	( 1 << MOD_CHUNK_BITS )
static model_t	mod_first[MOD_CHUNK_SIZE];
static model_t	*mod_chunks[MAX_MODELS >> MOD_CHUNK_BITS] = { mod_first };
static int	mod_numknown = 0;
poolhandle_t      com_studiocache;		// cache for submodels
CVAR_DEFINE( mod_studiocache, "r_studiocache", "1", FCVAR_ARCHIVE, "enables studio cache for speedup tracing hitboxes" );
CVAR_DEFINE_AUTO( r_wadtextures, "0", FCVAR_LATCH, "completely ignore textures in the bsp-file if enabled" );
CVAR_DEFINE_AUTO( r_showhull, "0", 0, "draw collision hulls 1-3" );
CVAR_DEFINE_AUTO( r_allow_wad3_luma, "0", FCVAR_LATCH|FCVAR_ARCHIVE, "allow usage of luma textures in wad3 (tilde textures)" );
#if XASH_PSP
static CVAR_DEFINE_AUTO( psp_mod_tinytest, "0", 0, "test: cold studio models load with 16x16 textures, 1: their own 10 s later, 2: not" );
static CVAR_DEFINE_AUTO( psp_mod_worldfail, "0", 0, "debugging: the next map load runs out of memory once at its lightmaps (Mod_LoadMap tries again)" );
static CVAR_DEFINE_AUTO( psp_mod_coldfail, "0", 0, "debugging: the next studio model loaded in the background runs out of memory once, after its textures and meshes (cold again)" );
#endif

/*
===============================================================================

			MOD COMMON UTILS

===============================================================================
*/
static inline model_t *Mod_Known( int i )
{
	return &mod_chunks[i >> MOD_CHUNK_BITS][i & ( MOD_CHUNK_SIZE - 1 )];
}

#if XASH_PSP
// the memory graph (psp_memgraph) goes through the models
model_t *Mod_PSPKnown( int i )
{
	return i >= 0 && i < mod_numknown ? Mod_Known( i ) : NULL;
}
#endif

static model_info_t *Mod_CRCInfo( const model_t *mod )
{
	for( int i = 0; i < ARRAYSIZE( mod_chunks ) && mod_chunks[i]; i++ )
	{
		if( mod >= mod_chunks[i] && mod < mod_chunks[i] + MOD_CHUNK_SIZE )
			return &mod_crcinfo[( i << MOD_CHUNK_BITS ) + ( mod - mod_chunks[i] )];
	}

	Host_Error( "%s: unknown model %s\n", __func__, mod->name );
	return mod_crcinfo;
}

/*
================
Mod_Modellist_f
================
*/
static void Mod_Modellist_f( void )
{
	int	i, nummodels;

	Con_Printf( "\n" );
	Con_Printf( "-----------------------------------\n" );

	for( i = nummodels = 0; i < mod_numknown; i++ )
	{
		const model_t *mod = Mod_Known( i );
		const char *color_str;

		if( mod->needload == NL_UNREFERENCED )
			continue; // free slot

		switch( mod->type )
		{
		case mod_alias:
			color_str = S_YELLOW;
			break;
		case mod_studio:
			color_str = S_GREEN;
			break;
		case mod_sprite:
			color_str = S_MAGENTA;
			break;
		case mod_brush:
			color_str = mod->name[0] == '*' ? S_CYAN : S_BLUE;
			break;
		default:
			color_str = S_RED;
			break;
		}

		Con_Printf( "%3d:\t%s%s\n" S_DEFAULT, i, color_str, mod->name );
		nummodels++;
	}

	Con_Printf( "-----------------------------------\n" );
	Con_Printf( "%i total models, %i total allocated slots\n", nummodels, mod_numknown );
	Con_Printf( "\n" );
}

static void Mod_UnloadRenderData( model_t *mod )
{
#if !XASH_DEDICATED
	// loader failed before renderer got a chance to process this model
	if( mod->type == mod_bad )
		return;

	switch( mod->type )
	{
	case mod_sprite:
		Mod_SpriteUnloadTextures( mod->cache.data );
		break;
	default:
		break;
	}

	ref.dllFuncs.Mod_ProcessRenderData( mod, false, NULL, 0 );
#endif
}

/*
================
Mod_FreeUserData
================
*/
static void Mod_FreeUserData( model_t *mod )
{
	// ignore submodels and freed models
	if( mod->needload == NL_UNREFERENCED || mod->name[0] == '*' )
		return;

	if( Host_IsDedicated() )
	{
		if( svgame.physFuncs.Mod_ProcessUserData != NULL )
		{
			// let the server.dll free custom data
			svgame.physFuncs.Mod_ProcessUserData( mod, false, NULL );
		}
	}
	else
	{
		Mod_UnloadRenderData( mod );
	}
}

#if XASH_PSP
static void Mod_ColdForget( model_t *mod );
#endif

/*
================
Mod_FreeModel
================
*/
void Mod_FreeModel( model_t *mod )
{
	// already freed?
	if( !mod || mod->needload == NL_UNREFERENCED )
		return;

	if( mod->type != mod_brush || mod->name[0] != '*' )
	{
#if XASH_PSP
		PSP_MeWait();
		Mod_ColdForget( mod );
#endif
		Mod_FreeUserData( mod );
		Mem_FreePool( &mod->mempool );
	}

	if( mod->type == mod_brush && FBitSet( mod->flags, MODEL_WORLD ) )
	{
		world.version = 0;
		world.shadowdata = NULL;
		world.deluxedata = NULL;

		// data already freed by Mem_FreePool above
		world.hull_models = NULL;
		world.compressed_phs = NULL;
		world.phsofs = NULL;
	}

	memset( mod, 0, sizeof( *mod ));
}

/*
===============================================================================

			MODEL INITIALIZE\SHUTDOWN

===============================================================================
*/
/*
================
Mod_Init
================
*/
void Mod_Init( void )
{
	com_studiocache = Mem_AllocPool( "Studio Cache" );
	Cvar_RegisterVariable( &mod_studiocache );
	Cvar_RegisterVariable( &r_wadtextures );
	Cvar_RegisterVariable( &r_showhull );
	Cvar_RegisterVariable( &r_allow_wad3_luma );

	Cmd_AddCommand( "mapstats", Mod_PrintWorldStats_f, "show stats for currently loaded map" );
	Cmd_AddCommand( "modellist", Mod_Modellist_f, "display loaded models list" );
#if XASH_PSP
	Cmd_AddCommand( "psp_anims", Mod_AnimsInfo_f, "studio model animations that are loaded" );
	Cvar_RegisterVariable( &psp_mod_tinytest );
	Cvar_RegisterVariable( &psp_mod_worldfail );
	Cvar_RegisterVariable( &psp_mod_coldfail );
#endif

	Mod_ResetStudioAPI ();
	Mod_InitStudioHull ();
}

/*
================
Mod_FreeAll
================
*/
void Mod_FreeAll( void )
{
#if !XASH_DEDICATED
	Mod_ReleaseHullPolygons();
#endif
	for( int i = 0; i < mod_numknown; i++ )
		Mod_FreeModel( Mod_Known( i ));
	mod_numknown = 0;
}

/*
================
Mod_ClearUserData
================
*/
void Mod_ClearUserData( void )
{
	for( int i = 0; i < mod_numknown; i++ )
		Mod_FreeUserData( Mod_Known( i ));
}

/*
================
Mod_Shutdown
================
*/
void Mod_Shutdown( void )
{
	Mod_FreeAll();
	Mem_FreePool( &com_studiocache );
}

/*
===============================================================================

			MODELS MANAGEMENT

===============================================================================
*/
/*
==================
Mod_FindName

never return NULL
==================
*/
model_t *Mod_FindName( const char *filename, qboolean trackCRC )
{
	char	modname[MAX_QPATH];
	model_t	*mod = NULL;
	int	i;

	Q_strncpy( modname, filename, sizeof( modname ));

	// search the currently loaded models
	for( i = 0; i < mod_numknown; i++ )
	{
		mod = Mod_Known( i );
		if( !Q_stricmp( mod->name, modname ))
		{
			if( mod->mempool || mod->name[0] == '*' )
				mod->needload = NL_PRESENT;
			else
				mod->needload = NL_NEEDS_LOADED;

			return mod;
		}
	}

	// find a free model slot spot
	for( i = 0; i < mod_numknown; i++ )
	{
		mod = Mod_Known( i );
		if( mod->needload == NL_UNREFERENCED )
			break; // this is a valid spot
	}

	if( i == mod_numknown )
	{
		if( mod_numknown == MAX_MODELS )
			Host_Error( "MAX_MODELS limit exceeded (%d)\n", MAX_MODELS );
		if( !mod_chunks[i >> MOD_CHUNK_BITS] )
			mod_chunks[i >> MOD_CHUNK_BITS] = Mem_Calloc( host.mempool, sizeof( model_t ) * MOD_CHUNK_SIZE );
		mod = Mod_Known( i );
		mod_numknown++;
	}

	// copy name, so model loader can find model file
	Q_strncpy( mod->name, modname, sizeof( mod->name ));
	if( trackCRC ) mod_crcinfo[i].flags = FCRC_SHOULD_CHECKSUM;
	else mod_crcinfo[i].flags = 0;
	mod->needload = NL_NEEDS_LOADED;
	mod_crcinfo[i].initialCRC = 0;

	return mod;
}

/*
==================
Mod_LoadModel

Loads a model into the cache
==================
*/
#if XASH_PSP
// a map or a model too big for the PSP's memory: drop it and go back to the
// menu (Host_Error), not out of the game. Called by Mem_OutOfMemory.
static model_t *mod_loading;
static jmp_buf *mod_world_retry; // the world's load, once (Mod_LoadMap)
static jmp_buf *mod_cold_retry; // a cold model's load (Mod_WarmFrom): cold again, not a Host_Error
static byte *mod_loading_buf;
static poolhandle_t mod_images_pool, mod_saved_imagepool; // Mod_WarmFrom
static qboolean mod_tinytex; // the model being loaded gets 16x16 textures
static int mod_sampledcap; // the pixels of the model being loaded were read point sampled to this (Mod_AioBig)

#define MOD_TINY_SIZE	16

/*
==================
Mod_PSPStudioSampledCap

for the renderer: the pixels of the model being loaded are at most this wide and high
(point sampled from the file's), the texture headers keep the file's sizes; 0: theirs
==================
*/
int Mod_PSPStudioSampledCap( void )
{
	return mod_sampledcap;
}

/*
==================
Mod_PSPStudioTextureCap

for the renderer: the size a studio model's textures are cut to while it loads, 0: theirs
==================
*/
int Mod_PSPStudioTextureCap( void )
{
	return mod_tinytex ? MOD_TINY_SIZE : 0;
}

static void Mod_RestoreImagePool( void )
{
	if( mod_saved_imagepool )
		host.imagepool = mod_saved_imagepool;
	mod_saved_imagepool = 0;
}

void Mod_LoadOutOfMemory( const char *func, size_t size, const char *filename, int fileline )
{
	model_t *mod = mod_loading;
	char name[MAX_QPATH];

	if( !mod )
		return;

	mod_loading = NULL;
	mod_tinytex = false;
	Mod_RestoreImagePool();
	Mod_StudioPoolFlags( 0 );
	Q_strncpy( name, mod->name, sizeof( name ));
	Con_Printf( S_ERROR "%s: out of memory (alloc size %s at %s:%i) loading %s\n", func, Q_memprint( size ), filename, fileline, name );

	// a model loaded in the background: Mod_WarmFrom makes it cold again
	if( mod_cold_retry && mod != mod_first )
	{
		jmp_buf *retry = mod_cold_retry;

		mod_cold_retry = NULL;
		longjmp( *retry, 1 );
	}

	Mod_AbortBmodelLoad();
	Mod_FreeModel( mod );
	if( mod_loading_buf )
		Mem_Free( mod_loading_buf );

	// the world: once more after everything else went (Mod_LoadMap)
	if( mod == mod_first && mod_world_retry )
		longjmp( *mod_world_retry, 1 );

	Host_Error( "Not enough memory to load %s\n", name );
}

static void Mod_AioCancel( void );

// psp_mod_worldfail: true once
qboolean Mod_PSPWorldFailTest( void )
{
	if( mod_loading != mod_first || !psp_mod_worldfail.value )
		return false;

	Cvar_DirectSet( &psp_mod_worldfail, "0" );
	return true;
}

/*
the world's big blocks when the heap has none of that size (Mem_Alloc, after
Mod_MakeRoomFor): P5 RAM, if 1 MB stays free there for files being read. After a
long session the heap is in pieces: fallback_ice_hla_2's 2.23 MB colored lightmap
failed with 28.5 MB free, the largest block 2 MB, P5 RAM empty. Freed as any big
block (Mem_RawFreeBig knows P5 RAM).
*/
qboolean Mod_PSPLoadingMapAsset( void )
{
	return mod_loading && !FBitSet( mod_loading->flags, MODEL_CLIENT );
}

void *Mod_PSPWorldBigAlloc( size_t size )
{
	if( mod_loading != mod_first || size < 256 * 1024 || !PSP_VolatileHasRoom( size, 1024 * 1024 ))
		return NULL;

	void *mem = PSP_VolatileAlloc( size );

	if( mem )
		Con_Printf( "%s: %s of the world in P5 RAM, no block of that size in the heap\n", mod_first->name, Q_memprint( size ));
	return mem;
}

/*
==================
Mod_FreeAllAssets

all the studio models and the server's sprites, the sounds and the menu's pictures:
before each map's precache online (Mod_FreeUnlisted), and before a map is tried
again after it didn't fit (Mod_LoadMap; io_hl after a long session failed at its
2.6 MB lightmap lump with 26.9 MB free, the largest block 5.2 MB). The precache
loads the models again. Not in a local game: the server has them
==================
*/
static void Mod_FreeAllAssets( void )
{
	const size_t before = PSP_HeapFree();
	int freed = 0;

	Mod_AioCancel();
	for( int i = 1; i < mod_numknown; i++ )
	{
		model_t *mod = Mod_Known( i );

		if(( mod->type == mod_studio || ( mod->type == mod_sprite && !FBitSet( mod->flags, MODEL_CLIENT ))) && mod->mempool )
		{
			Mod_FreeModel( mod );
			freed++;
		}
	}
	Mem_EmptyPool( com_studiocache );
	S_FreeAllSoundData();
	UI_PSPEvictImages();

	Con_Printf( "%s: %d models freed, %s free (%s before)\n", __func__, freed, Q_memprint( PSP_HeapFree( )), Q_memprint( before ));
}
#endif

#if MOD_STREAM_BSP
// NULL if the file isn't a map
static file_t *Mod_OpenMap( const char *name, fs_offset_t *length )
{
	file_t *f = FS_Open( name, "rb", false );
	uint ident;

	if( !f )
		return NULL;

	if( FS_Read( f, &ident, sizeof( ident )) == sizeof( ident ))
	{
		switch( ident )
		{
		case LittleLong( Q1BSP_VERSION ):
		case LittleLong( HLBSP_VERSION ):
		case LittleLong( QBSP2_VERSION ):
			*length = FS_FileLength( f );
			return f;
		}
	}

	FS_Close( f );
	return NULL;
}

static uint32_t Mod_FileCRC( const char *name )
{
	uint32_t crc;
	byte buf[1024];
	file_t *f = FS_Open( name, "rb", false );

	CRC32_Init( &crc );
	for( int len; f && ( len = FS_Read( f, buf, sizeof( buf ))) > 0; )
		CRC32_ProcessBuffer( &crc, buf, len );
	if( f ) FS_Close( f );

	return CRC32_Final( crc );
}

/*
==================
Mod_LoadMap

Mod_LoadModel for brush models, the file isn't loaded as a whole
==================
*/
static model_t *Mod_LoadMap( model_t *mod, file_t *f, fs_offset_t length, qboolean crash )
{
	qboolean loaded, loaded2 = false;
	char name[MAX_QPATH];
#if XASH_PSP
	char modname[MAX_QPATH];
	jmp_buf retry;

	Q_strncpy( modname, mod->name, sizeof( modname ));
#endif

	Q_strncpy( name, mod->name, sizeof( name ));
	COM_FixSlashes( name );
	Con_Reportf( "loading %s\n", mod->name );
	mod->needload = NL_PRESENT;
	mod->type = mod_bad;

#if XASH_PSP
	// the world out of memory: Mod_LoadOutOfMemory freed what it had and closed the file
	mod_world_retry = NULL;
	if( mod == mod_first && world.loading && !SV_Active( ) && !Host_IsDedicated( ))
	{
		if( setjmp( retry ))
		{
			mod_world_retry = NULL;
			Con_Printf( "%s: out of memory, everything else is freed for it\n", modname );
			Mod_FreeAllAssets();

			Q_strncpy( mod->name, modname, sizeof( mod->name ));
			f = Mod_OpenMap( modname, &length );
			if( !f )
				Host_Error( "Not enough memory to load %s\n", modname );
			Con_Reportf( "loading %s again\n", mod->name );
			mod->needload = NL_PRESENT;
			mod->type = mod_bad;
		}
		else mod_world_retry = &retry;
	}

	mod_loading = mod;
	mod_loading_buf = NULL;
#endif

	Mod_LoadBrushModelFile( mod, f, length, &loaded );

	if( loaded )
	{
		if( world.loading )
			SetBits( mod->flags, MODEL_WORLD ); // mark worldmodel

		if( Host_IsDedicated() )
			loaded2 = true;
#if !XASH_DEDICATED
		else loaded2 = ref.dllFuncs.Mod_ProcessRenderData( mod, true, NULL, 0 );
#endif
	}

#if XASH_PSP
	mod_loading = NULL;
	mod_world_retry = NULL;
#endif

	if( !loaded || !loaded2 )
	{
		Mod_FreeModel( mod );

		if( crash ) Host_Error( "Could not load model %s\n", name );
		else Con_Printf( S_ERROR "Could not load model %s\n", name );

		return NULL;
	}

	model_info_t *p = Mod_CRCInfo( mod );
	mod->needload = NL_PRESENT;

	if( FBitSet( p->flags, FCRC_SHOULD_CHECKSUM ))
	{
		const uint32_t currentCRC = Mod_FileCRC( name );

		if( FBitSet( p->flags, FCRC_CHECKSUM_DONE ))
		{
			if( currentCRC != p->initialCRC )
				Host_Error( "%s has a bad checksum\n", name );
		}
		else
		{
			SetBits( p->flags, FCRC_CHECKSUM_DONE );
			p->initialCRC = currentCRC;
		}
	}

	return mod;
}
#endif

#if XASH_PSP
/*
==============================================================================

STUDIO MODELS ON DEMAND

A map's models may be more than fit. While a map is loading, studio models are only
loaded as long as enough memory is left for the rest (Mod_KeepCold). The others are
cold: no more than their bounds is known, Mod_Use loads them when they are needed and
frees the ones that weren't used for the longest time.

Cold models have no extradata: Mod_Use keeps them away from the renderer and the
client library. Loading and freeing is only done between two frames (Mod_LoadCold).

==============================================================================
*/
#define MOD_REQUESTS	16
#define MOD_IDLE_TIME	2.0f	// not used for that long: may be freed
#define MOD_RETRY_TIME	1.0f
#define MOD_MARGIN		( 1536 * 1024 )	// left for everything else, as S_RESERVE
#define MOD_CONVERT_BLOCK	( 288 * 1024 )	// in one piece for a texture conversion (up to 256 KB) while loading
#define MOD_TINY_BLOCK	( 32 * 1024 )	// in one piece for 16x16 textures
#define MOD_TINY_RETRY	10.0f	// drawn with them: its real ones are tried again after that
#define MOD_VOLATILE_RESERVE	( 1024 * 1024 )	// of P5 RAM, for the short-lived buffers (files being read, level changes)
#define MOD_MAX_TEXTURES	1024	// MAXSTUDIOSKINS is 256, server prop packs have more (292)
#define MOD_BIG_FILE	( 3 * 1024 * 1024 )	// from that size on, when the pixels are most of it
#define MOD_BIG_PIXELS	( 512 * 1024 )
#define MOD_BIG_SCRATCH	( 64 * 1024 )	// textures up to 256x256 in one read, larger ones a row at a time
#define MOD_HUGE_FILE	( 8 * 1024 * 1024 )	// a buffer for all of it is never tried again
static size_t mod_maxfile;	// the biggest model file read: its buffer must fit into P5 RAM besides models kept there

// studio models don't use numleafs (here: when it was last used), numplanes
// (here: not loaded before this time, -1 never) and numvertexes (here: KB it took
// when it was loaded last, 0 not yet)

static model_t *mod_requests[MOD_REQUESTS];
static int mod_numrequests;
static size_t mod_reserve;	// != 0: a map is loading, this much is needed besides the models

// sprites use these fields the same way. A cold one keeps its frames (sizes, the client
// library reads them), only their textures are freed: the map's effects (explosions,
// splashes, portals) take 2 MB, most of them aren't on screen for minutes
static qboolean Mod_IsCold( const model_t *mod )
{
	if( mod->type == mod_sprite )
		return FBitSet( mod->flags, MODEL_SPRITE_COLD ) && mod->cache.data;
	return mod->type == mod_studio && !mod->cache.data && mod->mempool;
}

// loaded with 16x16 textures, its own when there's room (MODEL_STUDIO_TINY)
static qboolean Mod_IsTiny( const model_t *mod )
{
	return mod->type == mod_studio && mod->cache.data && FBitSet( mod->flags, MODEL_STUDIO_TINY );
}

// memory the model takes: what is left of the file, textures
static size_t Mod_StudioCost( const studiohdr_t *hdr, size_t filesize )
{
	const size_t data = hdr->numtextures > 0 && hdr->texturedataindex > 0 && (size_t)hdr->texturedataindex < filesize ? hdr->texturedataindex : filesize;
	const size_t pixels = filesize - data;

	// the renderer's copies of the meshes, and textures of at most ~128 KB (R_StudioLimitTextures)
	return data + data / 2 + ( hdr->numtextures > 0 ? Q_min( pixels, 192 * 1024 ) : 192 * 1024 );
}

// keep: the file stays open for the one who loads it next, opening one on the stick takes ~15 ms
static qboolean Mod_StudioHeader( const char *name, studiohdr_t *hdr, fs_offset_t *filesize, int *bodies, file_t **keep )
{
	file_t *f = FS_Open( name, "rb", false );
	qboolean ok;

	if( !f )
		return false;

	*filesize = FS_FileLength( f );
	ok = FS_Read( f, hdr, sizeof( *hdr )) == sizeof( *hdr ) && hdr->ident == IDSTUDIOHEADER && hdr->version == STUDIO_VERSION;

	if( ok )
	{
		// as Mod_StudioBodyVariations
		int count = 1;

		if( hdr->numbodyparts < 0 || hdr->numbodyparts > 64 || FS_Seek( f, hdr->bodypartindex, SEEK_SET ) < 0 )
			ok = false;

		for( int i = 0; ok && i < hdr->numbodyparts; i++ )
		{
			mstudiobodyparts_t part;

			if( FS_Read( f, &part, sizeof( part )) != sizeof( part ))
				ok = false;
			else count *= part.nummodels;
		}
		*bodies = count;
	}

	if( ok && keep )
		*keep = f;
	else FS_Close( f );
	return ok;
}

/*
==================
Mod_BeginPrecache

the map is loaded and its models are next
==================
*/
void Mod_BeginPrecache( void )
{
	const model_t *w = mod_first;

	mod_numrequests = 0;
	mod_reserve = 0;

	if( !w || w->type != mod_brush || SV_Active( ))
		return;

	// the renderer's copy of the world: surfaces, nodes, lightmaps, polygons
	size_t polys = w->numsurfedges * 20 + w->numsurfaces * 48; // one vertex set (the lightmap pass draws it too)

	mod_reserve = w->numsurfaces * 34 + ( w->numnodes + w->numleafs ) * 36 + w->nummarksurfaces * 2;
	mod_reserve += ( w->numsurfaces - w->nummodelsurfaces ) * 32;
	mod_reserve += polys > 2 * 1024 * 1024 ? 1536 * 1024 : polys;

	if( w->lightdata )
	{
		size_t luxels = 0;

		for( int i = 0; i < w->numsurfaces; i++ )
		{
			const mextrasurf_t *info = w->surfaces[i].info;

			if( w->surfaces[i].samples && info )
				luxels += ( info->lightextents[0] / 16 + 1 ) * ( info->lightextents[1] / 16 + 1 );
		}
		mod_reserve += luxels + luxels / 4;
	}

	// entities, sprites, sounds, sky, decals, temp entities, and some to spare
	mod_reserve += 9 * 1024 * 1024;
	Con_Reportf( "%s: %s free, %s needed besides the models\n", __func__, Q_memprint( PSP_HeapFree( )), Q_memprint( mod_reserve ));
}

void Mod_EndPrecache( void )
{
	mod_reserve = 0;
}

// FS_LoadFileToPool for a file that is open already
static byte *Mod_LoadOpenFile( poolhandle_t pool, file_t *f, fs_offset_t *length )
{
	const fs_offset_t size = FS_FileLength( f );
	byte *buf = FS_Seek( f, 0, SEEK_SET ) < 0 ? NULL : Mem_Malloc( pool, size + 1 );

	*length = 0;
	if( !buf || FS_Read( f, buf, size ) != size )
	{
		if( buf )
			Mem_Free( buf );
		return NULL;
	}

	buf[size] = 0;
	*length = size;
	return buf;
}

/*
Mod_StudioHullBounds reads the vertices and the first sequence's animation: the
texture pixels after them are most of a big model (studiomdl writes them last).
Only what comes before them, if all it reads is in there
*/
static byte *Mod_LoadStudioBoundsPart( file_t *f, const studiohdr_t *hdr, fs_offset_t filesize )
{
	const fs_offset_t limit = hdr->texturedataindex;
	byte *buf;

	if( hdr->numtextures <= 0 || limit <= (fs_offset_t)sizeof( *hdr ) || limit >= filesize )
		return NULL;

	if( FS_Seek( f, 0, SEEK_SET ) < 0 || !( buf = Mem_Malloc( host.volatilepool, limit )))
		return NULL;

	if( FS_Read( f, buf, limit ) != limit )
	{
		Mem_Free( buf );
		return NULL;
	}

#define IN_PART( ofs, size ) ( (fs_offset_t)( ofs ) >= 0 && (fs_offset_t)( size ) >= 0 && (fs_offset_t)( ofs ) + (fs_offset_t)( size ) <= limit )
	const studiohdr_t *h = (const studiohdr_t *)buf;
	qboolean ok = IN_PART( h->bodypartindex, h->numbodyparts * sizeof( mstudiobodyparts_t ))
		&& IN_PART( h->boneindex, h->numbones * sizeof( mstudiobone_t ))
		&& ( h->numseq <= 0 || IN_PART( h->seqindex, sizeof( mstudioseqdesc_t )));

	for( int i = 0; ok && i < h->numbodyparts; i++ )
	{
		const mstudiobodyparts_t *part = (const mstudiobodyparts_t *)( buf + h->bodypartindex ) + i;

		ok = IN_PART( part->modelindex, part->nummodels * sizeof( mstudiomodel_t ));
		for( int j = 0; ok && j < part->nummodels; j++ )
		{
			const mstudiomodel_t *m = (const mstudiomodel_t *)( buf + part->modelindex ) + j;

			ok = IN_PART( m->vertindex, m->numverts * sizeof( vec3_t ));
		}
	}

	if( ok && h->numseq > 0 )
	{
		const mstudioseqdesc_t *seq = (const mstudioseqdesc_t *)( buf + h->seqindex );

		if( seq->seqgroup == 0 )
		{
			ok = IN_PART( seq->animindex, h->numbones * sizeof( mstudioanim_t ));

			// the values the offsets point at start in it, and go on for a while: some to spare
			for( int j = 0; ok && j < h->numbones; j++ )
			{
				const mstudioanim_t *anim = (const mstudioanim_t *)( buf + seq->animindex ) + j;

				for( int k = 0; ok && k < 6; k++ )
					ok = !anim->offset[k] || IN_PART( seq->animindex + j * sizeof( *anim ) + anim->offset[k], 4096 );
			}
		}
	}
#undef IN_PART

	if( !ok )
	{
		Mem_Free( buf );
		return NULL;
	}

	return buf;
}

// leave it on the stick for now? If not, *f may be the file opened for its header
static qboolean Mod_KeepCold( model_t *mod, const char *name, file_t **f )
{
	studiohdr_t hdr;
	fs_offset_t filesize;
	int bodies;

	// players' own models are drawn with whatever there is; local games load all (mod_reserve is 0 then)
	if( SV_Active() || !Q_strnicmp( name, "models/player", 13 ) || Q_stricmp( COM_FileExtension( name ), "mdl" ))
		return false;

	if( !Mod_StudioHeader( name, &hdr, &filesize, &bodies, f ))
		return false;

	// a file that's mostly pixels is only read in parts (Mod_AioBig), all of it may not fit
	const qboolean big = filesize >= MOD_BIG_FILE && hdr.numtextures > 0 && hdr.texturedataindex > 0
		&& hdr.texturedataindex <= filesize / 2;

	if( !big && ( !mod_reserve || PSP_HeapFree() >= mod_reserve + 2 * 1024 * 1024 ))
		return false;

	if( !big && PSP_HeapFree() >= mod_reserve + Mod_StudioCost( &hdr, filesize ))
		return false;

	mod->type = mod_studio;
	mod->mempool = Mem_AllocPoolExt( va( "^2%s^7", mod->name ), MEM_MAP );
	mod->cache.data = NULL;
	if( !VectorCompare( vec3_origin, hdr.bbmin ))
	{
		VectorCopy( hdr.bbmin, mod->mins );
		VectorCopy( hdr.bbmax, mod->maxs );
	}
	else if( !VectorCompare( vec3_origin, hdr.min ))
	{
		VectorCopy( hdr.min, mod->mins );
		VectorCopy( hdr.max, mod->maxs );
	}
	else
	{
		// computed from the vertices
		fs_offset_t length;
		byte *buf = Mod_LoadStudioBoundsPart( *f, &hdr, filesize );

		if( !buf )
			buf = Mod_LoadOpenFile( host.volatilepool, *f, &length );

		if( buf )
		{
			Mod_StudioHullBounds( buf, mod->mins, mod->maxs );
			Mem_Free( buf );
		}
	}
	FS_Close( *f );
	*f = NULL;
	mod->numframes = bodies;
	mod->radius = RadiusFromBounds( mod->mins, mod->maxs );
	mod->flags = hdr.flags;
	mod->needload = NL_PRESENT;
	mod->numleafs = 0;
	Con_Reportf( "%s stays cold\n", mod->name );

	return true;
}

static void Mod_Chill( model_t *mod )
{
	PSP_MeWait();
	const size_t before = PSP_HeapFree();
	ref.dllFuncs.Mod_ProcessRenderData( mod, false, NULL, 0 );
	Mod_AnimsForget( mod );
	Mem_FreePool( &mod->mempool );
	const size_t after = PSP_HeapFree();
	const size_t freed = after > before ? after - before : 0;

	// the renderer's meshes too (built on the first draw): what it takes next time
	if( freed > 0 )
		mod->numvertexes = Q_max( mod->numvertexes, (int)(( freed + freed / 8 + 64 * 1024 ) >> 10 ));
	Con_Reportf( "%s is cold, %s freed\n", mod->name, Q_memprint( freed ));
	mod->mempool = Mem_AllocPoolExt( va( "^2%s^7", mod->name ), MEM_MAP );
	mod->cache.data = NULL;
	mod->textures = NULL;
	mod->numtextures = 0;
}

static void Mod_SpriteChill( model_t *mod )
{
	PSP_MeWait();
	const size_t before = PSP_HeapFree();
	Mod_SpriteUnloadTextures( mod->cache.data ); // waits for the GE
	SetBits( mod->flags, MODEL_SPRITE_COLD );
	const size_t after = PSP_HeapFree();
	const size_t freed = after > before ? after - before : 0;

	if( freed > 0 )
		mod->numvertexes = Q_max( mod->numvertexes, (int)(( freed + freed / 8 + 16 * 1024 ) >> 10 ));
	Con_Reportf( "%s is cold, %s freed\n", mod->name, Q_memprint( freed ));
}

// the HUD's (the client library's) stay
static qboolean Mod_SpriteCanChill( const model_t *mod )
{
	return mod->type == mod_sprite && mod->cache.data && !FBitSet( mod->flags, MODEL_CLIENT|MODEL_SPRITE_COLD );
}

// frees the model that wasn't used for the longest time, false if none is idle
static qboolean Mod_ChillOldest( void )
{
	const int idle = host.realtime * 10 - MOD_IDLE_TIME * 10;
	model_t *oldest = NULL;

	for( int i = 1; i < mod_numknown; i++ )
	{
		model_t *mod = Mod_Known( i );

		// the ones with remapped textures are players
		if( !Mod_SpriteCanChill( mod ) && ( mod->type != mod_studio || !mod->cache.data || mod->numtextures || !Q_strnicmp( mod->name, "models/player", 13 )))
			continue;
		if( mod->numleafs > idle )
			continue;
		if( !oldest || mod->numleafs < oldest->numleafs )
			oldest = mod;
	}

	if( !oldest )
		return false;

	if( oldest->type == mod_sprite )
		Mod_SpriteChill( oldest );
	else Mod_Chill( oldest );
	return true;
}

// blocks of those sizes all at once (trailing 0s: none)
#define MOD_MAX_BLOCKS	( MOD_STUDIO_PIECES + 2 )

static qboolean Mod_HasBlockList( const size_t *sizes, int num )
{
	void *volatile p[MOD_MAX_BLOCKS];
	qboolean ok;
	int n;

	while( num > 0 && !sizes[num - 1] )
		num--;
	if( !num )
		return true;

	for( n = 0; n < num - 1; n++ )
	{
		if( !( p[n] = PSP_MapAllocOnly( sizes[n], 0 )))
			break;
	}
	ok = n == num - 1 && PSP_HeapHasBlock( sizes[num - 1] );
	while( n-- > 0 )
		PSP_MemFree( p[n] ); // the map heap, where models go

	return ok;
}

// a block of that size, and another one besides it (0: none)
static qboolean Mod_HasBlocks( size_t block, size_t other )
{
	const size_t sizes[2] = { block, other };

	return Mod_HasBlockList( sizes, 2 );
}

// frees models until there is enough memory, and blocks of those sizes in one piece
// the renderer's world polygons out of the view (ref/gu R_PSPTrimPolygons): bytes freed
static size_t Mod_TrimPolygons( void )
{
	static size_t (*trim)( void );

	if( !trim && ref.hInstance )
		trim = (void *)COM_GetProcAddress( ref.hInstance, "R_PSPTrimPolygons" );
	return trim ? trim( ) : 0;
}

// polys: the world polygons out of the view may go too
static qboolean Mod_MakeRoomList( size_t size, const size_t *blocks, int numblocks, qboolean polys )
{
	qboolean anims = true;

	while( PSP_HeapFree() < size || !Mod_HasBlockList( blocks, numblocks ))
	{
		if( anims )
		{
			anims = false;
			if( Mod_FreeIdleAnims( 1.0f ))
				continue;
		}

		if( Mod_ChillOldest( ) || S_FreeIdleSound( false ))
			continue;

		// the last thing: the chunks given back went to models and sounds in pieces, the
		// next view's polygons found no 128 KB block (dis_hl's blue key, with it first)
		if( !polys || !Mod_TrimPolygons( ))
			return false;
		polys = false;
	}

	return true;
}

static qboolean Mod_MakeRoom( size_t size, size_t block, size_t other )
{
	const size_t blocks[2] = { block, other };

	return Mod_MakeRoomList( size, blocks, 2, true );
}

/*
==================
Mod_FreeIdleModel

a sound needs room: false if no model can go. Also while connecting: a rejoin of
the same map keeps its models, a heap in pieces had no 256 KB block for the sky
==================
*/
/*
==================
Mod_PSPFreeTextureSlots

for the renderer, all its texture slots are taken (epsteinisland_hla: 2016 with a prop
pack of 292 textures, the view model and props got the default texture): the idle studio
model that wasn't used for the longest time gives back its textures. Not the one being
loaded, not players. Only between frames (Mod_LoadCold) and while connecting, nothing
is being drawn then
==================
*/
static qboolean mod_coldstep;

qboolean Mod_PSPFreeTextureSlots( void )
{
	const int idle = host.realtime * 10 - MOD_IDLE_TIME * 10;
	model_t *oldest = NULL;

	if(( !mod_coldstep && ( cls.state < ca_connected || cls.state >= ca_active )) || SV_Active( ))
		return false;

	for( int i = 1; i < mod_numknown; i++ )
	{
		model_t *mod = Mod_Known( i );

		if( mod == mod_loading || mod->type != mod_studio || !mod->cache.data || mod->numtextures
			|| !Q_strnicmp( mod->name, "models/player", 13 ) || mod->numleafs > idle )
			continue;
		if( !oldest || mod->numleafs < oldest->numleafs )
			oldest = mod;
	}

	if( !oldest )
		return false;

	Con_Reportf( "%s: %s\n", __func__, oldest->name );
	Mod_Chill( oldest );
	return true;
}

qboolean Mod_FreeIdleModel( void )
{
	if( mod_loading || cls.state < ca_connected || cls.state > ca_active || SV_Active( ))
		return false;

	return Mod_ChillOldest( );
}

/*
==================
Mod_MakeRoomFor

an allocation failed in a game or while connecting to one: can it be tried again?
Not for a block of more than MOD_ROOM_MAX: freeing models doesn't make one in a heap
in pieces (dis_hl: a 2 MB model file chilled every model, then 10 MB were free, the
largest block 640 KB), the caller tries later
==================
*/
#define MOD_ROOM_MAX ( 1024 * 1024 )

qboolean Mod_MakeRoomFor( size_t size )
{
	static qboolean active;
	qboolean ok;

	if( active || mod_loading || size > MOD_ROOM_MAX || cls.state < ca_connected || cls.state > ca_active || SV_Active( ))
		return false;

	active = true;
	ok = Mod_MakeRoom( size, size, 0 );
	active = false;

	return ok;
}

static int Mod_Pow2Ceil( int x )
{
	int p = 1;

	while( p < x )
		p <<= 1;
	return p;
}

// the largest texture's pixels (in the file or its T.mdl), 0 if that's not known.
// *kept: the most the renderer keeps of one in the heap, bytes: gu_texture_maxsize, and
// R_StudioLimitTextures' budget on maps that have a smaller gu_texture_mapsize, a power of
// two, 8 bits with mips; the remapped ones (players' colors) keep their pixels too
static size_t Mod_StudioLargestTexture( const studiohdr_t *hdr, fs_offset_t length, const byte *texfile, fs_offset_t texsize, size_t *kept, qboolean *remap )
{
	size_t largest = 0;

	*kept = 0;
	*remap = false;

	if( hdr->numtextures <= 0 && texfile && texsize >= (fs_offset_t)sizeof( *hdr ))
	{
		hdr = (const studiohdr_t *)texfile;
		length = texsize;
	}

	if( hdr->numtextures <= 0 || hdr->numtextures > MOD_MAX_TEXTURES || hdr->textureindex < (int)sizeof( *hdr )
		|| (fs_offset_t)hdr->textureindex + hdr->numtextures * (fs_offset_t)sizeof( mstudiotexture_t ) > length )
		return 0;

	const mstudiotexture_t *ptexture = (const mstudiotexture_t *)((const byte *)hdr + hdr->textureindex );

	for( int i = 0; i < hdr->numtextures; i++ )
	{
		if( ptexture[i].width <= 0 || ptexture[i].height <= 0 || ptexture[i].width > 4096 || ptexture[i].height > 4096 )
			return 0;
		largest = Q_max( largest, (size_t)ptexture[i].width * ptexture[i].height );
	}

	// read point sampled (Mod_AioBig): no larger than that
	if( mod_sampledcap > 0 )
		largest = Q_min( largest, (size_t)mod_sampledcap * mod_sampledcap );

	int limit = bound( 8, (int)Cvar_VariableValue( "gu_texture_maxsize" ), 512 );

	if( Cvar_VariableValue( "gu_texture_mapsize" ) < 256.0f )
	{
		int size;

		// as R_StudioLimitTextures
		for( size = 256; size > 32; size >>= 1 )
		{
			int total = 0;

			for( int i = 0; i < hdr->numtextures; i++ )
				total += Q_min( ptexture[i].width, size ) * Q_min( ptexture[i].height, size ) * 4 / 3;
			if( total <= 128 * 1024 )
				break;
		}
		limit = Q_min( limit, size );
	}

	if( mod_sampledcap > 0 )
		limit = Q_min( limit, mod_sampledcap );

	for( int i = 0; i < hdr->numtextures; i++ )
	{
		const size_t w = Q_min( Mod_Pow2Ceil( ptexture[i].width ), limit );
		const size_t h = Q_min( Mod_Pow2Ceil( ptexture[i].height ), limit );
		size_t bytes = w * h * 4 / 3 + 1024;

		if( !Q_strnicmp( ptexture[i].name, "DM_Base", 7 ) || !Q_strnicmp( ptexture[i].name, "remap", 5 ))
		{
			bytes = Q_max( bytes, (size_t)ptexture[i].width * ptexture[i].height + 1024 );
			*remap = true;
		}
		*kept = Q_max( *kept, bytes );
	}

	return largest;
}

// a cold sprite's file: its frames' textures again
static void Mod_SpriteWarmFrom( model_t *mod, byte *buf, fs_offset_t length )
{
	// what it freed going cold (with some to spare), the textures with their mips otherwise
	const size_t cost = mod->numvertexes > 0 ? (size_t)mod->numvertexes * 1024 : (size_t)length + length / 2;
	const size_t block = Q_min( cost, cost / Q_max( 1, mod->numframes ) + 4096 );

	mod->numplanes = -1; // failed: not again
	if( !Mod_MakeRoom( cost + MOD_MARGIN, block, 0 ))
	{
		Con_Reportf( "%s: no room for now, %s free, %s needed\n", mod->name, Q_memprint( PSP_HeapFree( )), Q_memprint( cost + MOD_MARGIN ));
		mod->numplanes = host.realtime + MOD_RETRY_TIME + 1.0f;
		return;
	}

	const size_t before = PSP_HeapFree();

	// mod_loading isn't set here: without the scope the textures filled the session heap
	PSP_MapScopeBegin();
	const qboolean reloaded = Mod_SpriteReload( mod, buf, length );
	PSP_MapScopeEnd();

	if( !reloaded )
	{
		Con_Printf( S_WARN "%s: the file isn't the sprite that was loaded\n", mod->name );
		return;
	}

	const size_t after = PSP_HeapFree();
	ClearBits( mod->flags, MODEL_SPRITE_COLD );
	mod->numplanes = 0;
	Con_Reportf( "%s took %s\n", mod->name, Q_memprint( before > after ? before - after : 0 ));
}

// the file is in buf (P5 RAM, the caller frees it): makes room for it and loads it.
// texfile: its T.mdl when it has one and that's read already
static void Mod_WarmFrom( model_t *mod, byte *buf, fs_offset_t length, byte *allocated, byte *texfile, fs_offset_t texsize )
{
	const studiohdr_t *hdr = (const studiohdr_t *)buf;
	qboolean loaded = false;

	if( mod->type == mod_sprite )
	{
		Mod_SpriteWarmFrom( mod, buf, length );
		return;
	}

	// failed: not again
	mod->numplanes = -1;
	if( length < (fs_offset_t)sizeof( *hdr ) || hdr->ident != IDSTUDIOHEADER || hdr->version != STUDIO_VERSION )
		return;

	// what stays of the file, without the animations: one block and the meshes' pieces (Mod_StudioSplit)
	const size_t whole = hdr->texturedataindex > 0 && hdr->texturedataindex < length ? hdr->texturedataindex : length;
	mod_studiosplit_t split;

	if( hdr->numtextures <= 0 || !Mod_StudioSplitPlan( mod->name, hdr, whole, &split ))
	{
		memset( &split, 0, sizeof( split ));
		split.block = whole;
	}

	const size_t anims = split.a1 - split.a0;
	const size_t data = whole - anims;
	const size_t inp5 = data + 4096 + split.numpieces * 64; // all of it there

	// the estimate is often twice what it takes (rmk_doc: over 1.2 MB, took ~0.6): once it
	// was loaded, what it took then
	const size_t cost = mod->numvertexes > 0 ? (size_t)mod->numvertexes * 1024 : Mod_StudioCost( hdr, length ) - anims;
	size_t blocks[MOD_MAX_BLOCKS];
	int numblocks = 0;
	size_t kept;
	qboolean remap;
	const size_t pixels = Mod_StudioLargestTexture( hdr, length, texfile, texsize, &kept, &remap );

	blocks[numblocks++] = split.block + 4096;
	for( int k = 0; k < split.numpieces; k++ )
		blocks[numblocks++] = split.piece[k + 1] - split.piece[k] + 64;

	// a block for the texture conversions too: when one fails here it's a Host_Error
	// (Mod_LoadOutOfMemory), with 2.4 MB free in pieces of < 300 KB. Not in the same
	// one: rmk_doc (~510 KB) waited for a 572 KB one with 3 MB free, the largest 552 KB.
	// It stays in the heap even when the image buffers go to P5 RAM: the textures' own
	// copies take it (without it k_slave_undead's data didn't fit after its textures)
	//
	// the heap gets in pieces (dis_hl: 3-4 MB free, the largest 170-500 KB): when it has
	// no block for the file's part, that one goes to P5 RAM if the biggest model file read
	// so far still fits there besides it, and the heap needs room for the rest only
	//
	// the conversions take 4 bytes a pixel of the largest texture (a shell or a battery waited
	// a minute for 288 KB in one piece with 5 MB free). When they're in P5 RAM the heap needs
	// a block for a texture's own copy (with the mips) and its swizzled one being made only:
	// rmk_medic, riverlamp waited minutes for 288 KB with 3-6 MB free, the largest 190-230 KB.
	// That one is sized by what the renderer keeps of the largest texture, not by its file's
	// size (riverlamp's 512x512 are kept at 128x128 on dis_hl: ~22 KB, they waited for 288)
	const size_t convert = pixels ? Q_min( (size_t)MOD_CONVERT_BLOCK, pixels * 4 + 32 * 1024 ) : MOD_CONVERT_BLOCK;
	const qboolean images_p5 = PSP_VolatileHasRoom( convert, 256 * 1024 ); // freed before the next file is read
	const size_t heapblock = images_p5 && pixels ? Q_min( convert, kept + 32 * 1024 ) : convert;
	// without room for its textures, they're 16x16 (Mod_PSPStudioTextureCap) until there is:
	// not the remapped ones (players' colors keep their pixels)
	const qboolean tinyok = pixels && !remap;
	const size_t tinycost = Q_min( cost, data + data / 2 + MOD_TINY_BLOCK );
	uint poolflags = 0;
	qboolean tiny = false;

	blocks[numblocks++] = heapblock;

	// drawn with 16x16 textures: the real ones only with room for them besides the small
	// ones (still there), idle models may go but not the world's polygons
	const qboolean upgrade = Mod_IsTiny( mod );

	if( upgrade )
	{
		if( psp_mod_tinytest.value >= 2.0f || !Mod_MakeRoomList( cost + MOD_MARGIN, blocks, numblocks, false ))
		{
			mod->numplanes = host.realtime + MOD_TINY_RETRY;
			return;
		}
		Mod_Chill( mod );
	}

	if( !upgrade && tinyok && psp_mod_tinytest.value > 0.0f )
	{
		blocks[numblocks - 1] = MOD_TINY_BLOCK;
		if( !Mod_MakeRoomList( tinycost + MOD_MARGIN, blocks, numblocks, true ))
		{
			mod->numplanes = host.realtime + MOD_RETRY_TIME + 1.0f;
			return;
		}
		tiny = true;
	}
	else if( !Mod_MakeRoomList( cost + MOD_MARGIN, blocks, numblocks, true ))
	{
		const qboolean p5 = PSP_VolatileHasRoom( inp5, Q_max( MOD_VOLATILE_RESERVE, mod_maxfile ));

		if( p5 && Mod_MakeRoom( Q_max( cost, data ) - data + MOD_MARGIN, heapblock, 0 ))
			poolflags = MEM_VOLATILE;
		else
		{
			blocks[numblocks - 1] = MOD_TINY_BLOCK;
			if( tinyok && Mod_MakeRoomList( tinycost + MOD_MARGIN, blocks, numblocks, true ))
				tiny = true;
			else if( tinyok && p5 && Mod_MakeRoom( Q_max( tinycost, data ) - data + MOD_MARGIN, MOD_TINY_BLOCK, 0 ))
			{
				tiny = true;
				poolflags = MEM_VOLATILE;
			}
			else
			{
				// try again later
				Con_Reportf( "%s: no room for now, %s free, %s needed%s\n", mod->name, Q_memprint( PSP_HeapFree( )),
					Q_memprint( cost + MOD_MARGIN ), Mod_HasBlocks( blocks[0], heapblock ) ? "" : va( ", no blocks of %s and %s", Q_memprint( blocks[0] ), Q_memprint( heapblock )));
				mod->numplanes = host.realtime + MOD_RETRY_TIME + 1.0f;
				return;
			}
		}
	}

	const size_t before = PSP_HeapFree();

	Con_Reportf( "loading %s, %s free%s, %s\n", mod->name, Q_memprint( before ), poolflags ? ", its data in P5 RAM" : "",
		tiny ? "its textures 16x16 for now" : va( "a block of %s for its textures", Q_memprint( heapblock )));
	Mod_AnimsForget( mod );
	Mem_FreePool( &mod->mempool );
	mod->textures = NULL;
	mod->numtextures = 0;
	mod_loading = mod;
	mod_loading_buf = allocated;
	mod_tinytex = tiny;

	// the imagelib's buffers are freed before this returns (Mem_Free finds their pool by
	// themselves): during the load they come from a pool that prefers P5 RAM
	if( images_p5 )
	{
		if( !mod_images_pool )
			mod_images_pool = Mem_AllocPoolExt( "Model Images", MEM_VOLATILE );
		mod_saved_imagepool = host.imagepool;
		host.imagepool = mod_images_pool;
	}

	// out of memory in the middle (epsteinisland_hla after a restart: a mesh piece of
	// the prop pack found no block once its 292 textures took the room the blocks were
	// checked in): cold again, tried later as if it took half as much more. Not a
	// Host_Error, the room it needs may come
	jmp_buf retry;

	if( setjmp( retry ))
	{
		Mod_StudioPoolFlags( 0 );
		Mod_StudioTexFile( NULL, 0 );
		Mod_RestoreImagePool();
		mod_loading = NULL;
		mod_loading_buf = NULL; // the caller's
		mod_tinytex = false;
		Mod_Chill( mod );
		mod->numvertexes = Q_max( mod->numvertexes, (int)(( cost + cost / 2 ) >> 10 ));
		mod->numplanes = host.realtime + MOD_TINY_RETRY;
		Con_Printf( S_WARN "%s didn't fit after all, tried again later\n", mod->name );
		return;
	}
	mod_cold_retry = &retry;

	Mod_StudioTexFile( texfile, texsize );
	Mod_StudioPoolFlags( poolflags );
	Mod_LoadStudioModel( mod, buf, length, &loaded );
	if( psp_mod_coldfail.value && mod->type == mod_studio )
	{
		Cvar_DirectSet( &psp_mod_coldfail, "0" );
		Mod_LoadOutOfMemory( __func__, 0, __FILE__, __LINE__ );
	}
	Mod_StudioPoolFlags( 0 );
	Mod_StudioTexFile( NULL, 0 );
	if( loaded )
		loaded = ref.dllFuncs.Mod_ProcessRenderData( mod, true, buf, length );
	else mod->cache.data = NULL;
	Mod_StudioAnimsDetach( mod );
	mod_cold_retry = NULL;

	Mod_RestoreImagePool();

	mod_loading = NULL;
	mod_loading_buf = NULL;
	mod_tinytex = false;
	if( loaded )
	{
		const size_t after = PSP_HeapFree();
		const size_t took = before > after ? before - after : 0;

		if( tiny )
		{
			// its real textures in a while; what it took isn't what they take
			SetBits( mod->flags, MODEL_STUDIO_TINY );
			mod->numplanes = host.realtime + MOD_TINY_RETRY;
		}
		else
		{
			mod->numplanes = 0;
			// some to spare: the heap's free list is in pieces
			mod->numvertexes = Q_max( mod->numvertexes, (int)(( took + took / 8 + 64 * 1024 ) >> 10 ));
		}
		Con_Reportf( "%s took %s (estimated %s)\n", mod->name, Q_memprint( took ), Q_memprint( tiny ? tinycost : Mod_StudioCost( hdr, length )));
	}
}

// read here and now: a file in an archive
static void Mod_Warm( model_t *mod )
{
	fs_offset_t length = 0;
	char name[MAX_QPATH];

	Q_strncpy( name, mod->name, sizeof( name ));
	COM_FixSlashes( name );

	Mem_SetSoftFail( true );
	byte *buf = FS_LoadFileToPool( host.volatilepool, name, &length, false );
	if( Mem_SetSoftFail( false ) || !buf )
	{
		mod->numplanes = buf ? host.realtime + MOD_RETRY_TIME + 1.0f : -1;
		if( buf )
			Mem_Free( buf );
		return;
	}

	Mod_WarmFrom( mod, buf, length, buf, NULL, 0 );
	Mem_Free( buf );
}

// the model being read by the AIO thread
#define MOD_ALIGNED( p )	((byte *)(((uintptr_t)( p ) + 63 ) & ~63 ))

static struct
{
	model_t	*mod;
	byte	*buffer;	// the file
	int	size;
	byte	*texbuffer;	// its T.mdl
	qboolean	texfile;	// that's being read

	// a file with more pixels than fit (Mod_AioBig)
	int	big;		// MOD_BIG_
	byte	*part;		// its header, then its textures' headers
	psp_aio_image_t *images;
	byte	*scratch;
	byte	*pixels;	// the sampled ones, a block of their own
	int	numimages;
	int	dataofs;	// its texturedataindex
	int	sampled;	// the pixels are no larger than that
} mod_aio;

/*
A big model file is mostly its texture pixels (studiomdl writes them last): a prop pack
of 154 props, 2.2 MB without the 23 MB of its 292 textures' pixels, was asked for as one
buffer every second and never loaded. Such files are read in parts: the header, the
textures' headers, everything before the pixels, then the pixels point sampled to a size
that keeps them under MOD_BIG_PIXELS (the renderer cuts textures of a model with many of
them to 32x32 on big maps anyway, R_StudioLimitTextures). The texture headers keep the
file's sizes (the meshes' coordinates are scaled by them): Mod_PSPStudioSampledCap tells
the renderer the pixels are smaller.
*/

enum { MOD_BIG_NONE = 0, MOD_BIG_HEADER, MOD_BIG_TEXTURES, MOD_BIG_HEAD, MOD_BIG_IMAGES, MOD_BIG_WHOLE };

static void Mod_AioCancel( void )
{
	PSP_AioReset( PSP_AIO_MODELS );
	if( mod_aio.buffer )
	{
		if( mod_loading_buf == mod_aio.buffer )
			mod_loading_buf = NULL;
		Mem_Free( mod_aio.buffer );
	}
	if( mod_aio.texbuffer )
		Mem_Free( mod_aio.texbuffer );
	if( mod_aio.part )
		Mem_Free( mod_aio.part );
	if( mod_aio.images )
		Mem_Free( mod_aio.images );
	if( mod_aio.scratch )
		Mem_Free( mod_aio.scratch );
	if( mod_aio.pixels )
		Mem_Free( mod_aio.pixels );
	Mod_StudioTexFile( NULL, 0 );
	memset( &mod_aio, 0, sizeof( mod_aio ));
}

static byte *Mod_AioAlloc( size_t size )
{
	Mem_SetSoftFail( true );
	byte *p = Mem_Malloc( host.volatilepool, size + 128 );
	Mem_SetSoftFail( false );
	return p;
}

/*
==================
Mod_AioBig

PSP_AIO_OPEN of the models' file: the next part of a big one. 1: being read,
0: not a big one (all of it at once), -1: not now
==================
*/
static int Mod_AioBig( model_t *mod )
{
	const int size = PSP_AioSize( PSP_AIO_MODELS );

	switch( mod_aio.big )
	{
	case MOD_BIG_NONE:
		if( mod_aio.texfile || size < MOD_BIG_FILE )
			return 0;
		if( !( mod_aio.part = Mod_AioAlloc( sizeof( studiohdr_t ))))
			return -1;
		mod_aio.big = MOD_BIG_HEADER;
		PSP_AioReadPart( PSP_AIO_MODELS, MOD_ALIGNED( mod_aio.part ), 0, sizeof( studiohdr_t ));
		return 1;
	case MOD_BIG_HEADER:
		{
			const studiohdr_t *hdr = (const studiohdr_t *)MOD_ALIGNED( mod_aio.part );
			const int ofs = hdr->textureindex, num = hdr->numtextures, data = hdr->texturedataindex;

			mod_aio.big = MOD_BIG_WHOLE;
			if( hdr->ident != IDSTUDIOHEADER || hdr->version != STUDIO_VERSION || num <= 0 || num > MOD_MAX_TEXTURES
				|| ofs < (int)sizeof( *hdr ) || data < ofs + num * (int)sizeof( mstudiotexture_t ) || ( data & 3 )
				|| data > size / 2 )
				return 0; // not one with its pixels last

			Mem_Free( mod_aio.part );
			if( !( mod_aio.part = Mod_AioAlloc( num * sizeof( mstudiotexture_t ))))
				return -1;
			mod_aio.numimages = num;
			mod_aio.dataofs = data;
			mod_aio.big = MOD_BIG_TEXTURES;
			PSP_AioReadPart( PSP_AIO_MODELS, MOD_ALIGNED( mod_aio.part ), ofs, num * sizeof( mstudiotexture_t ));
		}
		return 1;
	case MOD_BIG_TEXTURES:
		{
			const mstudiotexture_t *ptexture = (const mstudiotexture_t *)MOD_ALIGNED( mod_aio.part );
			const int num = mod_aio.numimages, data = mod_aio.dataofs;
			int cap, total = data;

			mod_aio.big = MOD_BIG_WHOLE;
			for( int i = 0; i < num; i++ )
			{
				const mstudiotexture_t *t = &ptexture[i];

				// players' colors need all of their pixels
				if( t->width <= 0 || t->height <= 0 || t->width > MOD_BIG_SCRATCH || t->height > 4096 || t->index < data
					|| (int64_t)t->index + (int64_t)t->width * t->height + 768 > size
					|| !Q_strnicmp( t->name, "DM_Base", 7 ) || !Q_strnicmp( t->name, "remap", 5 ))
					return 0;
			}

			for( cap = 256; cap > 8; cap >>= 1 )
			{
				size_t pixels = 0;

				for( int i = 0; i < num; i++ )
					pixels += Q_min( ptexture[i].width, cap ) * Q_min( ptexture[i].height, cap );
				if( pixels <= MOD_BIG_PIXELS )
					break;
			}

			// the data and the pixels in blocks of their own: a rejoin found no 2.6 MB one
			// for both (6 MB free, the largest 1.6 MB, P5 RAM 2.64 MB free). Pixels of 16x16
			// or less when there's no block for them, not the default texture
			mod_aio.buffer = Mod_AioAlloc( data );
			mod_aio.images = (psp_aio_image_t *)Mod_AioAlloc( num * sizeof( *mod_aio.images ));
			mod_aio.scratch = Mod_AioAlloc( MOD_BIG_SCRATCH );
			if( !mod_aio.buffer || !mod_aio.images || !mod_aio.scratch )
				return -1;

			for( ; cap >= 8; cap >>= 1 )
			{
				size_t pixels = 0;

				for( int i = 0; i < num; i++ )
					pixels += ALIGN( Q_min( ptexture[i].width, cap ) * Q_min( ptexture[i].height, cap ) + 768, 4 );
				if(( mod_aio.pixels = Mod_AioAlloc( pixels )))
				{
					total = data + pixels;
					break;
				}
			}
			if( !mod_aio.pixels )
				return -1;

			mod_maxfile = Q_max( mod_maxfile, (size_t)data + 4096 );
			mod_aio.size = total;
			mod_aio.sampled = cap;
			mod_aio.big = MOD_BIG_HEAD;
			PSP_AioReadPart( PSP_AIO_MODELS, MOD_ALIGNED( mod_aio.buffer ), 0, data );
		}
		return 1;
	case MOD_BIG_HEAD:
		{
			byte *buf = MOD_ALIGNED( mod_aio.buffer );
			const mstudiotexture_t *ptexture = (const mstudiotexture_t *)MOD_ALIGNED( mod_aio.part );
			const int cap = mod_aio.sampled;
			byte *pixels = MOD_ALIGNED( mod_aio.pixels );
			int ofs = 0;

			for( int i = 0; i < mod_aio.numimages; i++ )
			{
				psp_aio_image_t *im = &mod_aio.images[i];

				im->ofs = ptexture[i].index;
				im->width = ptexture[i].width;
				im->height = ptexture[i].height;
				im->outwidth = Q_min( im->width, cap );
				im->outheight = Q_min( im->height, cap );
				im->extra = 768;
				im->dest = pixels + ofs;
				ofs += ALIGN( im->outwidth * im->outheight + 768, 4 );
			}

			mod_aio.big = MOD_BIG_IMAGES;
			PSP_AioReadImages( PSP_AIO_MODELS, mod_aio.images, mod_aio.numimages, MOD_ALIGNED( mod_aio.scratch ), MOD_BIG_SCRATCH );
		}
		return 1;
	}

	return 0;
}

// the big file's parts are read: its textures point to their sampled pixels, then it's loaded
static void Mod_AioBigDone( model_t *mod )
{
	byte *buf = MOD_ALIGNED( mod_aio.buffer );
	studiohdr_t *hdr = (studiohdr_t *)buf;
	const size_t texsize = mod_aio.numimages * sizeof( mstudiotexture_t );
	mstudiotexture_t *ptexture = (mstudiotexture_t *)( buf + hdr->textureindex );

	// the headers were read twice: the same?
	if( hdr->numtextures != mod_aio.numimages || hdr->texturedataindex != mod_aio.dataofs
		|| hdr->textureindex < (int)sizeof( *hdr ) || hdr->textureindex + texsize > (size_t)mod_aio.dataofs
		|| memcmp( ptexture, MOD_ALIGNED( mod_aio.part ), texsize ))
	{
		mod->numplanes = -1;
		return;
	}

	// the pixels are in a block of their own: their offsets from the header point there
	// (Mod_LoadStudioModel reads nothing else past the data, the renderer the pixels by
	// the offsets only)
	for( int i = 0; i < mod_aio.numimages; i++ )
		ptexture[i].index = (int)( mod_aio.images[i].dest - buf );
	hdr->length = mod_aio.size;

	Con_Reportf( "%s: %s of its %s read, textures up to %dx%d\n", mod->name, Q_memprint( mod_aio.size ),
		Q_memprint( PSP_AioSize( PSP_AIO_MODELS )), mod_aio.sampled, mod_aio.sampled );
	mod_sampledcap = mod_aio.sampled;
	Mod_WarmFrom( mod, buf, mod_aio.size, mod_aio.buffer, NULL, 0 );
	mod_sampledcap = 0;
}

// a model without textures has them in its T.mdl: that's next
static qboolean Mod_AioTexFile( model_t *mod )
{
	const studiohdr_t *hdr = (const studiohdr_t *)MOD_ALIGNED( mod_aio.buffer );
	string diskpath;

	if( mod_aio.size < (int)sizeof( *hdr ) || hdr->ident != IDSTUDIOHEADER || hdr->numtextures != 0 )
		return false;

	PSP_AioReset( PSP_AIO_MODELS );
	mod_aio.texfile = true;

	// or Mod_LoadStudioModel reads it
	return g_fsapi.GetFullDiskPath( diskpath, sizeof( diskpath ), Mod_StudioTexName( mod->name ), false )
		&& PSP_AioOpen( PSP_AIO_MODELS, diskpath );
}

// it's freed
static void Mod_ColdForget( model_t *mod )
{
	if( mod && mod == mod_aio.mod )
		Mod_AioCancel();
	if( mod && mod->type == mod_studio )
		Mod_AnimsForget( mod );
}

/*
==================
Mod_LoadCold

the models that were asked for, between two frames: the file is read in the
background, the main thread only loads it (Mod_WarmFrom)
==================
*/
static void Mod_LoadColdStep( void );

void Mod_LoadCold( void )
{
	mod_coldstep = true;
	Mod_LoadColdStep();
	mod_coldstep = false;
}

static void Mod_LoadColdStep( void )
{
	model_t *mod = mod_aio.mod;

	Mod_LoadAnims();

	if( !mod )
	{
		string diskpath;
		char name[MAX_QPATH];

		while( !mod && mod_numrequests > 0 )
		{
			mod = mod_requests[0];
			mod_numrequests--;
			memmove( mod_requests, mod_requests + 1, sizeof( mod_requests[0] ) * mod_numrequests );

			if( !Mod_IsCold( mod ) && !Mod_IsTiny( mod ))
				mod = NULL;
		}

		if( !mod )
			return;

		Q_strncpy( name, mod->name, sizeof( name ));
		COM_FixSlashes( name );

		if( !g_fsapi.GetFullDiskPath( diskpath, sizeof( diskpath ), name, false ) || !PSP_AioOpen( PSP_AIO_MODELS, diskpath ))
		{
			Mod_Warm( mod );
			return;
		}

		mod_aio.mod = mod;
		return;
	}

	switch( PSP_AioState( PSP_AIO_MODELS ))
	{
	case PSP_AIO_OPEN:
		{
			const int size = PSP_AioSize( PSP_AIO_MODELS );
			byte *buffer = NULL;
			const int big = Mod_AioBig( mod );

			if( big > 0 )
				return;
			if( big < 0 )
			{
				mod->numplanes = host.realtime + MOD_RETRY_TIME + 1.0f;
				break;
			}

			if( size > 0 )
			{
				buffer = Mod_AioAlloc( size );
				// what has to fit into P5 RAM besides the models there: not files that didn't
				if( buffer )
					mod_maxfile = Q_max( mod_maxfile, (size_t)size + 4096 );
			}

			if( !buffer )
			{
				if( size > MOD_HUGE_FILE )
					Con_Printf( S_WARN "%s is too big to load (%s)\n", mod->name, Q_memprint( size ));
				mod->numplanes = size > 0 && size <= MOD_HUGE_FILE ? host.realtime + MOD_RETRY_TIME + 1.0f : -1;
				break;
			}

			if( mod_aio.texfile )
				mod_aio.texbuffer = buffer;
			else mod_aio.buffer = buffer;
			PSP_AioRead( PSP_AIO_MODELS, MOD_ALIGNED( buffer ));
		}
		return;
	case PSP_AIO_DONE:
		if( mod_aio.big == MOD_BIG_IMAGES )
		{
			Mod_AioBigDone( mod );
			break;
		}
		if( !mod_aio.texfile )
		{
			mod_aio.size = PSP_AioSize( PSP_AIO_MODELS );
			if( Mod_AioTexFile( mod ))
				return;
		}
		Mod_WarmFrom( mod, MOD_ALIGNED( mod_aio.buffer ), mod_aio.size, mod_aio.buffer,
			mod_aio.texbuffer ? MOD_ALIGNED( mod_aio.texbuffer ) : NULL, mod_aio.texbuffer ? PSP_AioSize( PSP_AIO_MODELS ) : 0 );
		break;
	case PSP_AIO_FAILED:
		// without its T.mdl: Mod_LoadStudioModel tries
		if( mod_aio.texfile && mod_aio.buffer )
			Mod_WarmFrom( mod, MOD_ALIGNED( mod_aio.buffer ), mod_aio.size, mod_aio.buffer, NULL, 0 );
		else mod->numplanes = -1;
		break;
	default:
		return;
	}

	Mod_AioCancel();
}

/*
==================
Mod_Use

the model is about to be drawn: false if it's cold
==================
*/
qboolean Mod_Use( model_t *mod )
{
	if( !mod )
		return false;

	if( mod->type != mod_studio && ( mod->type != mod_sprite || FBitSet( mod->flags, MODEL_CLIENT )))
		return true;

	// 1/10 s
	mod->numleafs = host.realtime_tenths;

	const qboolean cold = Mod_IsCold( mod );

	// drawn with 16x16 textures: read again now and then for its own (Mod_WarmFrom
	// sees if there's room)
	if( !cold && !Mod_IsTiny( mod ))
		return true;

	if( mod == mod_aio.mod || mod->numplanes < 0 || mod->numplanes > host.realtime_f || mod_numrequests == MOD_REQUESTS )
		return !cold;

	for( int i = 0; i < mod_numrequests; i++ )
	{
		if( mod_requests[i] == mod )
			return !cold;
	}

	mod_requests[mod_numrequests++] = mod;
	return !cold;
}

/*
==================
Mod_FreeUnlisted

before a map's precache. Online all the assets go (Mod_FreeAllAssets) and are
loaded again: kept, they stay where the last games left them, between free blocks,
and the heap gets in pieces over a session (io_hl after ~10 hours: 26.9 MB free, the
largest block 5.2 MB; the third game on dis_hl: 5 MB free, the largest 128 KB). In a
local game the server has the models: only the studio models the map doesn't list
==================
*/
void Mod_FreeUnlisted( qboolean (*listed)( const char *name ))
{
	mod_numrequests = 0;

	if( !SV_Active( ))
	{
		Mod_FreeAllAssets();
		return;
	}

	Mod_AioCancel();
	for( int i = 1; i < mod_numknown; i++ )
	{
		model_t *mod = Mod_Known( i );

		if( mod->type == mod_studio && mod->mempool && !listed( mod->name ))
			Mod_FreeModel( mod );
	}
}
#endif

static model_t *Mod_LoadModel( model_t *mod, qboolean crash )
{
	char		tempname[MAX_QPATH];
	fs_offset_t		length = 0;
	qboolean		loaded, loaded2 = false;

	if( !mod )
	{
		Host_Error( "%s: mod == NULL\n", __func__ );
		return NULL;
	}

	// check if already loaded (or inline bmodel)
	if( mod->mempool || mod->name[0] == '*' )
	{
		mod->needload = NL_PRESENT;
		return mod;
	}

	if( mod->needload != NL_NEEDS_LOADED )
	{
		Host_Error( "%s: trying to load model not marked for loading (%d)\n", __func__, mod->needload );
		return NULL;
	}

	// store modelname to show error
	Q_strncpy( tempname, mod->name, sizeof( tempname ));
	COM_FixSlashes( tempname );

#if MOD_STREAM_BSP
	// others aren't opened to see what they are
	file_t *bsp = !Q_stricmp( COM_FileExtension( tempname ), "bsp" ) ? Mod_OpenMap( tempname, &length ) : NULL;
	if( bsp )
		return Mod_LoadMap( mod, bsp, length, crash );
#endif

#if XASH_PSP
	file_t *opened = NULL;
	byte *buf;

	if( Mod_KeepCold( mod, tempname, &opened ))
		return mod;

	// the file is only needed while loading, keep it out of the heap (P5 RAM)
	if( opened )
	{
		buf = Mod_LoadOpenFile( host.volatilepool, opened, &length );
		FS_Close( opened );
	}
	else buf = FS_LoadFileToPool( host.volatilepool, tempname, &length, false );
#else
	byte *buf = FS_LoadFile( tempname, &length, false );
#endif

	if( !buf || length < sizeof( uint ))
	{
		memset( mod, 0, sizeof( model_t ));

		if( crash ) Host_Error( "Could not load model %s from disk\n", tempname );
		else Con_Printf( S_ERROR "Could not load model %s from disk\n", tempname );

		return NULL;
	}

	Con_Reportf( "loading %s\n", mod->name );
	mod->needload = NL_PRESENT;
	mod->type = mod_bad;

#if XASH_PSP
	mod_loading = mod;
	mod_loading_buf = buf;
#endif

	// call the apropriate loader
	switch( *(uint *)buf )
	{
	case LittleLong( IDSTUDIOHEADER ):
		Mod_LoadStudioModel( mod, buf, length, &loaded );
		break;
	case LittleLong( IDSPRITEHEADER ):
		Mod_LoadSpriteModel( mod, buf, length, &loaded );
		break;
#if XASH_QUAKE_COMPAT
	case LittleLong( IDALIASHEADER ):
		Mod_LoadAliasModel( mod, buf, &loaded );
		break;
#endif
	case LittleLong( Q1BSP_VERSION ):
	case LittleLong( HLBSP_VERSION ):
	case LittleLong( QBSP2_VERSION ):
		Mod_LoadBrushModel( mod, buf, length, &loaded );
		break;
	default:
#if XASH_PSP
		mod_loading = NULL;
#endif
		Mem_Free( buf );
		if( crash ) Host_Error( "%s has unknown format\n", tempname );
		else Con_Printf( S_ERROR "%s has unknown format\n", tempname );
		return NULL;
	}

	if( loaded )
	{
		if( world.loading )
			SetBits( mod->flags, MODEL_WORLD ); // mark worldmodel

		if( Host_IsDedicated() )
		{
			if( svgame.physFuncs.Mod_ProcessUserData != NULL )
			{
				// let the server.dll load custom data
				svgame.physFuncs.Mod_ProcessUserData( mod, true, buf );
			}
			loaded2 = true;
		}
#if !XASH_DEDICATED
		else
		{
			loaded2 = ref.dllFuncs.Mod_ProcessRenderData( mod, true, buf, length );
		}
#endif
	}

#if XASH_PSP
	mod_loading = NULL;
	if( mod->type == mod_studio )
		Mod_StudioAnimsDetach( mod );
#endif

	if( mod->type == mod_alias )
	{
		aliashdr_t *hdr = mod->cache.data;
		if( hdr ) // clean up temporary pointer after passing the alias model to the renderer
			hdr->pposeverts = NULL;
	}

	if( !loaded || !loaded2 )
	{
		Mod_FreeModel( mod );
		Mem_Free( buf );

		if( crash ) Host_Error( "Could not load model %s\n", tempname );
		else Con_Printf( S_ERROR "Could not load model %s\n", tempname );

		return NULL;
	}

	model_info_t *p = Mod_CRCInfo( mod );
	mod->needload = NL_PRESENT;

	if( FBitSet( p->flags, FCRC_SHOULD_CHECKSUM ))
	{
		uint32_t currentCRC;

		CRC32_Init( &currentCRC );
		CRC32_ProcessBuffer( &currentCRC, buf, length );
		currentCRC = CRC32_Final( currentCRC );

		if( FBitSet( p->flags, FCRC_CHECKSUM_DONE ))
		{
			if( currentCRC != p->initialCRC )
				Host_Error( "%s has a bad checksum\n", tempname );
		}
		else
		{
			SetBits( p->flags, FCRC_CHECKSUM_DONE );
			p->initialCRC = currentCRC;
		}
	}
	Mem_Free( buf );

	return mod;
}

/*
==================
Mod_ForName

Loads in a model for the given name
==================
*/
model_t *Mod_ForName( const char *name, qboolean crash, qboolean trackCRC )
{
	if( COM_StringEmptyOrNULL( name ))
		return NULL;

	model_t *mod = Mod_FindName( name, trackCRC );
	return Mod_LoadModel( mod, crash );
}

/*
==================
Mod_PurgeStudioCache

free studio cache on change level
==================
*/
static void Mod_PurgeStudioCache( void )
{
	// refresh hull data
	SetBits( r_showhull.flags, FCVAR_CHANGED );
#if !XASH_DEDICATED
	Mod_ReleaseHullPolygons();
#endif
	// release previois map
	Mod_FreeModel( mod_first );	// world is stuck on slot #0 always

	// we should release all the world submodels
	// and clear studio sequences
	for( int i = 1; i < mod_numknown; i++ )
	{
		model_t *mod = Mod_Known( i );

		if( mod->needload == NL_UNREFERENCED )
			continue;

		if( mod->type == mod_studio )
			mod->submodels = NULL;

		if( mod->name[0] == '*' )
			Mod_FreeModel( mod );
		else
			mod->needload = NL_FREE_UNUSED;
	}

	Mem_EmptyPool( com_studiocache );
	Mod_ClearStudioCache();
}

#if XASH_PSP && !XASH_DEDICATED
static qboolean mod_psp_newserver;

/*
==================
Mod_PSPNewServer

online, before a server's entities are allocated (CL_InitEdicts): what the last map
left goes, the world too, and the map heap starts over before the entities go in it
==================
*/
void Mod_PSPNewServer( void )
{
	size_t sounds;

	if( SV_Active( ) || Host_IsDedicated( ))
		return;

	Mod_PurgeStudioCache();
	sounds = S_FreeAllSoundData();
	UI_PSPEvictImages();
	Mod_FreeAllAssets();
	Con_Reportf( "%s: sounds freed, %s; %s free\n", __func__, Q_memprint( sounds ), Q_memprint( PSP_HeapFree( )));
	PSP_MapHeapNewMap( true );
	mod_psp_newserver = true;
}
#endif

/*
==================
Mod_LoadWorld

Loads in the map and all submodels
==================
*/
model_t *Mod_LoadWorld( const char *name, qboolean preload )
{
	// already loaded?
	if( !Q_stricmp( mod_first->name, name ))
		return mod_first;

	// free sequence files on studiomodels
	Mod_PurgeStudioCache();

#if XASH_PSP && !XASH_DEDICATED
	// what the last maps left in the heap would split the room for this one
	if( !SV_Active( ) && mod_psp_newserver )
		mod_psp_newserver = false; // done at the server's data (Mod_PSPNewServer)
	else if( !Host_IsDedicated( ))
	{
		const size_t sounds = S_FreeAllSoundData();

		UI_PSPEvictImages();
		Con_Reportf( "%s: sounds freed, %s; %s free\n", __func__, Q_memprint( sounds ), Q_memprint( PSP_HeapFree( )));

		// online the last map's models go now, not at the precache: with them
		// the map heap is empty and starts over for this map
		if( !SV_Active( ))
			Mod_FreeAllAssets();
		PSP_MapHeapNewMap( !SV_Active( ));
	}
#endif

	// load the newmap
	world.loading = true;
	model_t *pworld = Mod_FindName( name, false );
	if( preload ) Mod_LoadModel( pworld, true );
	world.loading = false;

	ASSERT( pworld == mod_first );

	return pworld;
}

/*
==================
Mod_FreeUnused

Purge all unused models
==================
*/
void Mod_FreeUnused( void )
{
	// never tries to release worldmodel
	for( int i = 1; i < mod_numknown; i++ )
	{
		model_t *mod = Mod_Known( i );

		if( mod->needload == NL_FREE_UNUSED )
			Mod_FreeModel( mod );
	}
}

/*
===============================================================================

			MODEL ROUTINES

===============================================================================
*/
/*
===============
Mod_Calloc

===============
*/
void *GAME_EXPORT Mod_Calloc( int number, size_t size )
{
	if( number <= 0 || size <= 0 )
		return NULL;

	cache_user_t *cu = (cache_user_t *)Mem_Calloc( com_studiocache, sizeof( cache_user_t ) + number * size );
	cu->data = (void *)cu; // make sure that cu->data is not NULL

	return cu;
}

/*
===============
Mod_CacheCheck

===============
*/
void *GAME_EXPORT Mod_CacheCheck( cache_user_t *c )
{
	if( !c->data )
		return NULL;

	if( !Mem_IsAllocatedExt( com_studiocache, c->data ))
		return NULL;

	return c->data;
}

/*
===============
Mod_LoadCacheFile

===============
*/
void GAME_EXPORT Mod_LoadCacheFile( const char *filename, cache_user_t *cu )
{
	char	modname[MAX_QPATH];
	fs_offset_t	size;

	Assert( cu != NULL );

	if( COM_StringEmptyOrNULL( filename ))
		return;

	Q_strncpy( modname, filename, sizeof( modname ));
	COM_FixSlashes( modname );

	byte *buf = FS_LoadFile( modname, &size, false );
	if( !buf || !size ) Host_Error( "LoadCacheFile: ^1can't load %s^7\n", filename );
	cu->data = Mem_Malloc( com_studiocache, size );
	memcpy( cu->data, buf, size );
	Mem_Free( buf );

	// this handles when studio model renderer tries to load sequence files on it's own
	// which is what they always do in HLSDK
#if XASH_BIG_ENDIAN
	if( size >= sizeof( int ) && LittleLong( IDSEQGRPHEADER ) == *(uint *)cu->data )
	{
		studiohdr_t *phdr = (studiohdr_t *)REF_GET_PARM( PARM_GET_STUDIO_HDR, 0 );
		if( !phdr )
			return;

		mstudioseqdesc_t *pseq = (mstudioseqdesc_t *)((byte *)phdr + phdr->seqindex );

		for( int i = 0; i < phdr->numseq; i++ )
		{
			if( pseq[i].seqgroup == 0 )
				continue;

			mstudioseqgroup_t *pgrp = (mstudioseqgroup_t *)((byte *)phdr + phdr->seqgroupindex ) + pseq[i].seqgroup;

			// assuming filename passes seqgroup's name
			if( !Q_stricmp( pgrp->name, filename ))
				Mod_SwapStudioSeqGroupAnims( phdr, &pseq[i], (byte *)cu->data );
		}
	}
#endif
}

/*
==================
Mod_ValidateCRC

==================
*/
qboolean Mod_ValidateCRC( const char *name, uint32_t crc )
{
	model_t *mod = Mod_FindName( name, true );
	model_info_t *p = Mod_CRCInfo( mod );

	if( !FBitSet( p->flags, FCRC_CHECKSUM_DONE ))
		return true;
	if( p->initialCRC == crc )
		return true;
	return false;
}

/*
==================
Mod_NeedCRC

==================
*/
void Mod_NeedCRC( const char *name, qboolean needCRC )
{
	model_t *mod = Mod_FindName( name, true );
	model_info_t *p = Mod_CRCInfo( mod );

	if( needCRC ) SetBits( p->flags, FCRC_SHOULD_CHECKSUM );
	else ClearBits( p->flags, FCRC_SHOULD_CHECKSUM );
}

#if XASH_LLVM_LIBFUZZER

static const uint8_t *fuzz_data;
static size_t fuzz_size;

static byte *Fuzz_LoadFile( const char *path, fs_offset_t *filesizeptr, qboolean gamedironly )
{
	byte *buf = Mem_Malloc( host.mempool, fuzz_size );
	memcpy( buf, fuzz_data, fuzz_size );
	*filesizeptr = fuzz_size;
	return buf;
}

int EXPORT Fuzz_Mod_LoadModel( const uint8_t *Data, size_t Size );
int EXPORT Fuzz_Mod_LoadModel( const uint8_t *Data, size_t Size )
{
	model_t mod = { .name = "test", .needload = NL_NEEDS_LOADED };

	Memory_Init();

	host.type = HOST_DEDICATED;
	host.mempool = Mem_AllocPool( "fuzzing pool" );
	fuzz_data = Data;
	fuzz_size = Size;
	refState.draw_surfaces = NULL;

	g_fsapi.LoadFile = Fuzz_LoadFile;

	if( Mod_LoadModel( &mod, false ) && mod.mempool )
		Mem_FreePool( &mod.mempool );

	Mem_FreePool( &host.mempool );

	return 0;
}

#endif // XASH_LLVM_LIBFUZZER
