/*
memgraph_psp.c - on-screen memory graph: what the RAM, VRAM and P5 RAM hold
Copyright (C) 2026 Xash3D FWGS contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

// psp_memgraph 1 draws a bar per memory: the user RAM (modules, the session heap and
// the map heap of heap_psp.c, each with what is free in it, the kernel's free memory),
// a bar for each of the two heaps by what holds it, the VRAM (by owner, free) and the
// P5 RAM. What a heap holds is told by the names of the engine's memory pools (in the
// map heap the pools made with MEM_MAP), the renderer's textures (by the heap they were
// allocated for) and the animations in the studio models; "other" is what the heap
// holds outside them (the renderer's own buffers, game library mallocs). A block that
// fell back to the other heap (psp_meminfo counts them) is shown in its pool's heap.
// Thread stacks and the game libraries' own allocations from the kernel aren't in any
// bar. Without the split there is one heap, shown as the session heap.

#include "common.h"
#include "client.h"
#include "studio.h"
#include "library.h"
#include "ref_common.h"
#include "platform/platform.h"
#include "platform/psp/memstats_psp.h"

#include <pspkernel.h>
#include <pspmodulemgr.h>
#include <malloc.h>

static CVAR_DEFINE_AUTO( psp_memgraph, "0", 0, "show the memory graph: RAM, VRAM and P5 RAM by use" );

#define MG_INTERVAL	0.5	// seconds between updates, the VRAM walk and mallinfo take a moment
#define MG_MAXMODULES	64

typedef struct
{
	const char	*name;
	byte		color[3];
} mg_kind_t;

// the RAM summary
enum
{
	RAM_ENGINECODE = 0,
	RAM_GAMECODE,
	RAM_SYSMODULES,
	RAM_SESSION,
	RAM_SESSIONFREE,
	RAM_MAPHEAP,
	RAM_MAPFREE,
	RAM_KERNELFREE,
	RAM_KINDS
};

static const mg_kind_t mg_ram[RAM_KINDS] =
{
	{ "code", { 0x60, 0x60, 0xff }},
	{ "game", { 0x40, 0xa0, 0xff }},
	{ "sys", { 0x90, 0x90, 0xc0 }},
	{ "session", { 0x20, 0xb0, 0xb0 }},
	{ "free", { 0x28, 0x50, 0x50 }},
	{ "map", { 0xff, 0x80, 0x20 }},
	{ "free", { 0x60, 0x48, 0x30 }},
	{ "kfree", { 0x30, 0x30, 0x30 }},
};

// what a heap holds, for the Session and the Map bars
enum
{
	HEAP_WORLD = 0,
	HEAP_MODELS,
	HEAP_ANIMS,
	HEAP_TEXTURES,
	HEAP_SOUNDS,
	HEAP_ENTITIES,
	HEAP_CLIENT,
	HEAP_RENDER,
	HEAP_FILESYSTEM,
	HEAP_IMAGELIB,
	HEAP_COMMANDS,
	HEAP_ENGINE,
	HEAP_OTHER,
	HEAP_FREE,
	HEAP_KINDS
};

static const mg_kind_t mg_heap[HEAP_KINDS] =
{
	{ "world", { 0xff, 0x80, 0x20 }},
	{ "models", { 0x20, 0xc0, 0x40 }},
	{ "anims", { 0xb0, 0xff, 0x40 }},
	{ "tex", { 0xff, 0x40, 0x40 }},
	{ "sound", { 0xff, 0xe0, 0x20 }},
	{ "edicts", { 0xc0, 0x60, 0xff }},
	{ "client", { 0x40, 0xe0, 0xe0 }},
	{ "render", { 0xff, 0x60, 0xc0 }},
	{ "fs", { 0xe0, 0xc0, 0x90 }},
	{ "imglib", { 0x90, 0x50, 0x30 }},
	{ "cmds", { 0x30, 0x80, 0x80 }},
	{ "engine", { 0x20, 0x80, 0xc0 }},
	{ "other", { 0xa0, 0xa0, 0xa0 }},
	{ "free", { 0x48, 0x48, 0x48 }},
};

#define VRAM_FREE	GUMEM_KINDS
#define VRAM_KINDS	( GUMEM_KINDS + 1 )

static const mg_kind_t mg_vram[VRAM_KINDS] =
{
	{ "screen", { 0x60, 0x60, 0xff }},
	{ "verts", { 0x40, 0xe0, 0xe0 }},
	{ "lmaps", { 0xff, 0xe0, 0x20 }},
	{ "world", { 0xff, 0x80, 0x20 }},
	{ "models", { 0x20, 0xc0, 0x40 }},
	{ "spr", { 0xff, 0x60, 0xc0 }},
	{ "images", { 0xc0, 0x60, 0xff }},
	{ "pal", { 0xff, 0x40, 0x40 }},
	{ "other", { 0xa0, 0xa0, 0xa0 }},
	{ "free", { 0x48, 0x48, 0x48 }},
};

enum { P5_USED = 0, P5_FREE, P5_KINDS };

static const mg_kind_t mg_p5[P5_KINDS] =
{
	{ "used", { 0x40, 0xe0, 0xe0 }},
	{ "free", { 0x48, 0x48, 0x48 }},
};

static struct
{
	double	nexttime;
	size_t	ram[RAM_KINDS];
	size_t	vram[VRAM_KINDS];
	size_t	p5[P5_KINDS];
	size_t	session[HEAP_KINDS];
	size_t	map[HEAP_KINDS];
	qboolean	split;
	void	(*memstats)( gu_memstats_t *out );
} mg;

/*
=============================================================================

the animations in the studio models: the frame data of the sequences in the
model file (seqgroup 0), from the first anim block to the end of the last value
run. Walked once per model, the result is kept by header address

=============================================================================
*/
#define MG_ANIMCACHE	256

static struct
{
	const void	*hdr;
	int		length;
	int		numseq;
	size_t	bytes;
} mg_anims[MG_ANIMCACHE];

static size_t MG_StudioAnimBytes( const studiohdr_t *phdr )
{
	const byte *base = (const byte *)phdr;
	const size_t length = phdr->length;
	const size_t animsize = (size_t)phdr->numbones * sizeof( mstudioanim_t );
	size_t lo = length, hi = 0;

	if( phdr->length <= 0 || phdr->numbones <= 0 || phdr->numseq <= 0 || phdr->seqindex <= 0 || ( phdr->seqindex & 3 ))
		return 0;
	if( (size_t)phdr->seqindex + (size_t)phdr->numseq * sizeof( mstudioseqdesc_t ) > length )
		return 0;

	const mstudioseqdesc_t *seq = (const mstudioseqdesc_t *)( base + phdr->seqindex );

	for( int i = 0; i < phdr->numseq; i++, seq++ )
	{
		const size_t start = seq->animindex;
		const int blends = Q_max( 1, seq->numblends );

		if( seq->seqgroup != 0 || seq->animindex <= 0 || ( start & 1 ) || blends > 16 )
			continue;
		if( start + blends * animsize > length )
			continue;

		lo = Q_min( lo, start );
		hi = Q_max( hi, start + blends * animsize );

		const mstudioanim_t *panim = (const mstudioanim_t *)( base + start );

		for( int b = 0; b < blends * phdr->numbones; b++, panim++ )
		{
			for( int j = 0; j < 6; j++ )
			{
				size_t ofs = (size_t)((const byte *)panim - base ) + panim->offset[j];
				int frames = seq->numframes;

				if( !panim->offset[j] || ( ofs & 1 ))
					continue;

				// value runs: a header (valid, total) and its valid values
				while( frames > 0 && ofs + sizeof( mstudioanimvalue_t ) <= length )
				{
					const mstudioanimvalue_t *v = (const mstudioanimvalue_t *)( base + ofs );

					if( !v->num.total )
						break;

					ofs += ( v->num.valid + 1 ) * sizeof( mstudioanimvalue_t );
					frames -= v->num.total;
				}

				hi = Q_max( hi, Q_min( ofs, length ));
			}
		}
	}

	return hi > lo ? hi - lo : 0;
}

static size_t MG_AnimBytes( void )
{
	size_t total = 0;
	const model_t *mod;

	for( int i = 0; ( mod = Mod_PSPKnown( i )); i++ )
	{
		const studiohdr_t *phdr = (const studiohdr_t *)mod->cache.data;

		if( mod->type != mod_studio || !phdr || !mod->name[0] )
			continue;

		const uint slot = ((uint)phdr >> 4 ) % MG_ANIMCACHE;

		if( mg_anims[slot].hdr != phdr || mg_anims[slot].length != phdr->length || mg_anims[slot].numseq != phdr->numseq )
		{
			mg_anims[slot].hdr = phdr;
			mg_anims[slot].length = phdr->length;
			mg_anims[slot].numseq = phdr->numseq;
			mg_anims[slot].bytes = MG_StudioAnimBytes( phdr );
		}

		total += mg_anims[slot].bytes;
	}

	return total;
}

/*
=============================================================================

collecting

=============================================================================
*/
typedef struct
{
	size_t	pools[2];		// the pools together, in the session heap and in the map heap
	size_t	cat[2][HEAP_KINDS];
} mg_pools_t;

static void MG_Pool( const char *name, size_t realsize, int flags, void *ctx )
{
	mg_pools_t *p = ctx;
	const int heap = FBitSet( flags, MEM_MAP ) ? 1 : 0;
	int kind = HEAP_ENGINE;

	if( FBitSet( flags, MEM_VOLATILE ))
		return; // these may be in the P5 RAM

	// the model pools are named "^2maps/x.bsp^7"
	while( name[0] == '^' && name[1] )
		name += 2;

	if( !Q_strncmp( name, "maps/", 5 ))
		kind = HEAP_WORLD;
	else if( Q_stristr( name, ".mdl" ) || Q_stristr( name, ".spr" ))
		kind = HEAP_MODELS;
	else if( Q_stristr( name, "Sound" ))
		kind = HEAP_SOUNDS;
	else if( !Q_strcmp( name, "Client Edicts Zone" ) || !Q_strcmp( name, "Local Server" ) || !Q_strcmp( name, "Server Edicts Zone" ))
		kind = HEAP_ENTITIES;
	else if( !Q_strcmp( name, "Client Static Pool" ))
		kind = HEAP_CLIENT;
	else if( !Q_strcmp( name, "Render Zone" ))
		kind = HEAP_RENDER;
	else if( !Q_strcmp( name, "FileSystem Pool" ) || Q_stristr( name, ".wad" ))
		kind = HEAP_FILESYSTEM; // the WAD pools hold their directories
	else if( !Q_strncmp( name, "ImageLib ", 9 ))
		kind = HEAP_IMAGELIB;
	else if( !Q_strcmp( name, "BaseCmd" ) || !Q_strncmp( name, "Console ", 8 ))
		kind = HEAP_COMMANDS;

	p->cat[heap][kind] += realsize;
	p->pools[heap] += realsize;
}

// what the pools and the textures don't hold of what is in use, and what is free
static void MG_HeapRest( size_t *bar, size_t used, size_t size, size_t accounted )
{
	bar[HEAP_OTHER] = used > accounted ? used - accounted : 0;
	bar[HEAP_FREE] = size > used ? size - used : 0;
}

static void MG_Modules( size_t *engine, size_t *game, size_t *sys )
{
	SceUID ids[MG_MAXMODULES];
	int count = 0;
	const SceUID self = sceKernelGetModuleIdByAddress( (const void *)MG_Modules );

	*engine = *game = *sys = 0;

	if( sceKernelGetModuleIdList( ids, sizeof( ids ), &count ) < 0 )
		return;

	count = Q_min( count, MG_MAXMODULES );

	for( int i = 0; i < count; i++ )
	{
		SceKernelModuleInfo info;
		size_t size;

		memset( &info, 0, sizeof( info ));
		info.size = sizeof( info );
		if( sceKernelQueryModuleInfo( ids[i], &info ) < 0 )
			continue; // kernel modules: not in the user RAM

		size = info.text_size + info.data_size + info.bss_size;

		if( ids[i] == self )
			*engine += size;
		else if( PSP_IsGameModule( ids[i] ))
			*game += size;
		else *sys += size;
	}
}

static void MG_Collect( void )
{
	const struct mallinfo mi = mallinfo();
	mg_pools_t pools;
	gu_memstats_t gu;
	psp_heapinfo_t hi;
	size_t tex[2] = { 0 }, anims, p5used, p5total;
	int p5blocks;

	memset( &pools, 0, sizeof( pools ));
	Mem_PSPForEachPool( MG_Pool, &pools );

	// the renderer keeps only its export table global, see ref/gu/exports.txt
	if( !mg.memstats && ref.hInstance )
		mg.memstats = (void (*)( gu_memstats_t * ))COM_GetProcAddress( ref.hInstance, "GU_MemStats" );
	if( mg.memstats )
		mg.memstats( &gu );
	else memset( &gu, 0, sizeof( gu ));
	anims = MG_AnimBytes();

	memset( mg.ram, 0, sizeof( mg.ram ));
	MG_Modules( &mg.ram[RAM_ENGINECODE], &mg.ram[RAM_GAMECODE], &mg.ram[RAM_SYSMODULES] );

	PSP_HeapInfo( &hi );
	mg.split = hi.split;

	for( int i = 0; i < GUMEM_KINDS; i++ )
	{
		tex[1] += mg.split ? gu.ram_map[i] : 0;
		tex[0] += gu.ram[i] - ( mg.split ? gu.ram_map[i] : 0 );
	}

	for( int h = 0; h < 2; h++ )
	{
		size_t *bar = h ? mg.map : mg.session;

		memcpy( bar, pools.cat[h], sizeof( mg.session ));
		bar[HEAP_TEXTURES] = tex[h];
	}

	if( !mg.split )
	{
		// one heap: the MEM_MAP pools are in it too
		for( int i = 0; i < HEAP_KINDS; i++ )
			mg.session[i] += mg.map[i];
		memset( mg.map, 0, sizeof( mg.map ));
	}

	// the studio models are in the map heap (mod_studio.c), without the split in the only one
	{
		size_t *bar = mg.split ? mg.map : mg.session;

		bar[HEAP_ANIMS] = Q_min( anims, bar[HEAP_MODELS] );
		bar[HEAP_MODELS] -= bar[HEAP_ANIMS];
	}

	if( mg.split )
	{
		MG_HeapRest( mg.session, hi.session_used, hi.session_size, pools.pools[0] + tex[0] );
		MG_HeapRest( mg.map, hi.map_used, hi.map_size, pools.pools[1] + tex[1] );
		mg.ram[RAM_SESSION] = hi.session_used;
		mg.ram[RAM_SESSIONFREE] = mg.session[HEAP_FREE];
		mg.ram[RAM_MAPHEAP] = hi.map_used;
		mg.ram[RAM_MAPFREE] = mg.map[HEAP_FREE];
	}
	else
	{
		const size_t heapfree = PSP_HeapFree();

		MG_HeapRest( mg.session, mi.uordblks, mi.uordblks + heapfree, pools.pools[0] + pools.pools[1] + tex[0] );
		mg.ram[RAM_SESSION] = mi.uordblks;
		mg.ram[RAM_SESSIONFREE] = heapfree;
	}
	mg.ram[RAM_KERNELFREE] = sceKernelTotalFreeMemSize();

	for( int i = 0; i < GUMEM_KINDS; i++ )
		mg.vram[i] = gu.vram[i];
	mg.vram[VRAM_FREE] = gu.vram_free;

	PSP_VolatileInfo( &p5used, &p5blocks, &p5total );
	mg.p5[P5_USED] = p5used;
	mg.p5[P5_FREE] = p5total > p5used ? p5total - p5used : 0;
}

/*
=============================================================================

drawing

=============================================================================
*/
#define MG_MARGIN	4
#define MG_BAR	8
#define MG_SWATCH	6

static void MG_FormatSize( char *buf, size_t size, size_t bytes )
{
	if( bytes >= 1024 * 1024 )
	{
		const uint tenths = (uint)(( bytes * 10 + 512 * 1024 ) >> 20 );

		Q_snprintf( buf, size, "%u.%uM", tenths / 10, tenths % 10 );
	}
	else Q_snprintf( buf, size, "%uK", (uint)(( bytes + 512 ) >> 10 ));
}

static void MG_Fill( int x, int y, int w, int h, const byte *rgb, byte alpha )
{
	if( w > 0 && h > 0 )
		ref.dllFuncs.FillRGBA( kRenderTransTexture, x, y, w, h, rgb[0], rgb[1], rgb[2], alpha );
}

// a title, the bar and the legend below it; returns the next free line. Nothing
// is drawn when draw is false, for the background's height
static int MG_DrawBar( qboolean draw, int y, int width, int lineh, const char *title,
	const mg_kind_t *kinds, const size_t *sizes, int count )
{
	const rgba_t white = { 255, 255, 255, 255 };
	char text[64], num[16];
	size_t total = 0;
	int x;

	for( int i = 0; i < count; i++ )
		total += sizes[i];

	MG_FormatSize( num, sizeof( num ), total );
	Q_snprintf( text, sizeof( text ), "%s %s", title, num );
	if( draw )
		Con_DrawString( MG_MARGIN, y, text, white );
	y += lineh;

	if( draw && total )
	{
		size_t sum = 0;
		int prev = 0;

		for( int i = 0; i < count; i++ )
		{
			sum += sizes[i];

			// edges from the running total, so the segments add up to the width
			const int edge = (int)((uint64_t)sum * width / total );

			MG_Fill( MG_MARGIN + prev, y, edge - prev, MG_BAR, kinds[i].color, 255 );
			prev = edge;
		}
	}
	y += MG_BAR + 2;

	x = MG_MARGIN;
	for( int i = 0; i < count; i++ )
	{
		int w, h;

		if( !sizes[i] )
			continue;

		MG_FormatSize( num, sizeof( num ), sizes[i] );
		Q_snprintf( text, sizeof( text ), "%s %s", kinds[i].name, num );
		Con_DrawStringLen( text, &w, &h );
		w += MG_SWATCH + 2;

		if( x > MG_MARGIN && x + w > MG_MARGIN + width )
		{
			x = MG_MARGIN;
			y += lineh;
		}

		if( draw )
		{
			MG_Fill( x, y + ( lineh - MG_SWATCH ) / 2, MG_SWATCH, MG_SWATCH, kinds[i].color, 255 );
			Con_DrawString( x + MG_SWATCH + 2, y, text, white );
		}
		x += w + 8;
	}

	return y + lineh + 2;
}

static int MG_Draw( qboolean draw, int y, int width, int lineh )
{
	y = MG_DrawBar( draw, y, width, lineh, "RAM", mg_ram, mg.ram, RAM_KINDS );
	y = MG_DrawBar( draw, y, width, lineh, mg.split ? "Session" : "Heap", mg_heap, mg.session, HEAP_KINDS );
	if( mg.split )
		y = MG_DrawBar( draw, y, width, lineh, "Map", mg_heap, mg.map, HEAP_KINDS );
	y = MG_DrawBar( draw, y, width, lineh, "VRAM", mg_vram, mg.vram, VRAM_KINDS );
	y = MG_DrawBar( draw, y, width, lineh, "P5 RAM", mg_p5, mg.p5, P5_KINDS );
	return y;
}

void PSP_DrawMemGraph( void )
{
	const byte black[3] = { 0, 0, 0 };
	int w, lineh, top, bottom, width;

	if( !psp_memgraph.value || !cls.initialized )
		return;

	if( host.realtime >= mg.nexttime || mg.nexttime > host.realtime + MG_INTERVAL * 2 )
	{
		MG_Collect();
		mg.nexttime = host.realtime + MG_INTERVAL;
	}

	Con_DrawStringLen( "M", &w, &lineh );
	if( lineh <= 0 )
		return;

	// below the FPS counter
	top = lineh + 6;
	width = refState.width - MG_MARGIN * 2;
	bottom = MG_Draw( false, top + 2, width, lineh );

	MG_Fill( 0, top, refState.width, bottom - top, black, 160 );
	MG_Draw( true, top + 2, width, lineh );
}

static void MG_DumpBar( const char *title, const mg_kind_t *kinds, const size_t *sizes, int count )
{
	size_t total = 0;

	for( int i = 0; i < count; i++ )
		total += sizes[i];

	Con_Printf( "%s %u KB:", title, (uint)( total >> 10 ));
	for( int i = 0; i < count; i++ )
	{
		if( sizes[i] )
			Con_Printf( " %s %u", kinds[i].name, (uint)( sizes[i] >> 10 ));
	}
	Con_Printf( "\n" );
}

// psp_memgraph_dump: the bars as text (in KB), and the renderer's RAM textures by kind
static void MG_Dump_f( void )
{
	static const char *texkinds[GUMEM_KINDS] = { "screen", "verts", "lmaps", "world", "models", "spr", "images", "pal", "other" };
	gu_memstats_t gu;

	MG_Collect();
	mg.nexttime = host.realtime + MG_INTERVAL;

	MG_DumpBar( "RAM", mg_ram, mg.ram, RAM_KINDS );
	MG_DumpBar( mg.split ? "Session" : "Heap", mg_heap, mg.session, HEAP_KINDS );
	if( mg.split )
		MG_DumpBar( "Map", mg_heap, mg.map, HEAP_KINDS );

	if( !mg.memstats )
		return;

	mg.memstats( &gu );
	Con_Printf( "textures in RAM (session/map):" );
	for( int i = 0; i < GUMEM_KINDS; i++ )
	{
		if( gu.ram[i] )
			Con_Printf( " %s %u/%u", texkinds[i], (uint)(( gu.ram[i] - gu.ram_map[i] ) >> 10 ), (uint)( gu.ram_map[i] >> 10 ));
	}
	Con_Printf( "\n" );
}

void PSP_MemGraphInit( void )
{
	Cvar_RegisterVariable( &psp_memgraph );
	Cmd_AddCommand( "psp_memgraph_dump", MG_Dump_f, "print the memory graph's numbers (KB)" );
}
