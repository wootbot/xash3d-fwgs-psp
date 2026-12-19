/*
heap_psp.c - the heap in two parts: one for the session, one for the map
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

/*
One heap for everything got in pieces over a session: what lives across maps
(pools, cvars, client entities, the menu) stayed where it was allocated, between
the blocks of the maps, and later maps found no room in one piece for their big
blocks (fallback_ice_hla_2: 28.5 MB free, the largest block 2 MB). So the heap is
split once at startup:

- the session heap: newlib's malloc, a fixed size (-sessionheap <KB>, default
  PSP_SESSION_HEAP_KB), for everything that isn't a map's;
- the map heap: the rest, one block run by dlmalloc's mspace (dlmalloc_psp.c),
  for what a map brings and takes with it: the world, studio models, server
  sprites, sounds, and the renderer's buffers and textures for them (MEM_MAP
  pools, PSP_MapMalloc and friends).

Frees find the heap by address (PSP_MemFree). An allocation that doesn't fit
goes to the other heap, and is counted. When a map is loaded online everything
of the last one has been freed: the map heap is empty then and is made again,
or what is left in it is listed (PSP_MapHeapNewMap).

The sizes PSP_HeapFree/PSP_HeapHasBlock report, which the model and sound code
make room by, are the map heap's.
*/

#include "common.h"
#include "platform/platform.h"
#include "platform/psp/heap_psp.h"
#include <malloc.h>
#include <pspkernel.h>

#define PSP_SESSION_HEAP_KB	( 5120 ) // 3.0-3.5 MB in use, loads up to 4.45 MB (online, 2026-12-19)
#define PSP_MAP_HEAP_MIN	( 4 * 1024 * 1024 )	// below that, no split

// dlmalloc_psp.c
typedef void *mspace;
mspace create_mspace_with_base( void *base, size_t capacity, int locked );
size_t destroy_mspace( mspace msp );
void *mspace_malloc( mspace msp, size_t bytes );
void mspace_free( mspace msp, void *mem );
void *mspace_realloc( mspace msp, void *mem, size_t newsize );
void *mspace_memalign( mspace msp, size_t alignment, size_t bytes );
size_t mspace_usable_size( const void *mem );
void mspace_inspect_all( mspace msp, void (*handler)( void *start, void *end, size_t used, void *arg ), void *arg );

void __malloc_lock( struct _reent * );
void __malloc_unlock( struct _reent * );

// newlib's lock (recursive) for both heaps: the AIO and sound threads allocate too
#define HEAP_LOCK()	__malloc_lock( _REENT )
#define HEAP_UNLOCK()	__malloc_unlock( _REENT )

// a block in use takes its usable size and the size word in front of it
#define MAP_CHUNK( p )	( mspace_usable_size( p ) + sizeof( size_t ))

#if PSP_MAPHEAP_TRACE
static void PSP_TraceForget( const void *p );
static const char *PSP_TraceName( const void *p, char *buf, size_t size );
static void PSP_TraceClear( void );
#endif

static int psp_mapscope;
static size_t ht_now, ht_peak; // the session heap's high-water mark, see PSP_HeapCount

static struct
{
	mspace	space;
	byte	*base;	// the block given to the mspace
	size_t	size;
	size_t	used;	// blocks in use, their size words included
	uint	blocks;
	uint	resets;	// times it was made again
	size_t	total;	// newlib's arena at startup: both heaps
	size_t	session;	// the session heap's size
	size_t	outside;	// what newlib counts in use for the map heap's block
	uint	to_session;	// map allocations that went to the session heap
	uint	to_map;	// and the other way
} hp;

/*
===========
PSP_HeapSplit

once at startup, before the engine allocates: total is newlib's arena (all of
the heap, the part it hasn't grown to included)
===========
*/
void PSP_HeapSplit( size_t total )
{
	int kb = PSP_SESSION_HEAP_KB;
	size_t session;

	if( !Sys_GetIntFromCmdLine( "-sessionheap", &kb ) || kb <= 0 )
		kb = PSP_SESSION_HEAP_KB;
	session = (size_t)kb << 10;
	size_t size;

	hp.total = total;
	hp.session = total;

	if( session >= total || total - session < PSP_MAP_HEAP_MIN )
		return;

	const size_t before = mallinfo().uordblks;

	size = ( total - session ) & ~0xffffu;
	hp.base = memalign( 64, size );
	if( !hp.base )
		return;

	hp.space = create_mspace_with_base( hp.base, size, 0 );
	if( !hp.space )
	{
		free( hp.base );
		hp.base = NULL;
		return;
	}

	hp.size = size;
	hp.outside = mallinfo().uordblks - before;
	hp.session = total - hp.outside;

	__malloc_lock( _REENT );
	ht_now -= Q_min( ht_now, malloc_usable_size( hp.base ));
	ht_peak = ht_now;
	__malloc_unlock( _REENT );
}

// newlib's in-use count includes the map heap's block
static size_t PSP_SessionUsed( void )
{
	const size_t used = mallinfo().uordblks;

	return used > hp.outside ? used - hp.outside : 0;
}

/*
=============================================================================

the session heap's high-water mark: the engine's malloc, calloc, memalign, realloc
and free are linked through here (-Wl,--wrap in engine/wscript) and counted by the
blocks' usable size. A map's load runs in one frame, sampling mallinfo per frame
would miss its peak. newlib's own blocks (stdio and the like) and the block headers
aren't counted: the report adds what mallinfo has above the count now

=============================================================================
*/
void *__real_malloc( size_t size );
void *__real_calloc( size_t n, size_t size );
void *__real_memalign( size_t align, size_t size );
void *__real_realloc( void *p, size_t size );
void __real_free( void *p );
void *__wrap_malloc( size_t size );
void *__wrap_calloc( size_t n, size_t size );
void *__wrap_memalign( size_t align, size_t size );
void *__wrap_realloc( void *p, size_t size );
void __wrap_free( void *p );

static void PSP_HeapCount( void *p, size_t old )
{
	__malloc_lock( _REENT );
	ht_now += ( p ? malloc_usable_size( p ) : 0 ) - old;
	if( ht_now > ht_peak )
		ht_peak = ht_now;
	__malloc_unlock( _REENT );
}

void *__wrap_malloc( size_t size )
{
	void *p = __real_malloc( size );

	if( p ) PSP_HeapCount( p, 0 );
	return p;
}

void *__wrap_calloc( size_t n, size_t size )
{
	void *p = __real_calloc( n, size );

	if( p ) PSP_HeapCount( p, 0 );
	return p;
}

void *__wrap_memalign( size_t align, size_t size )
{
	void *p = __real_memalign( align, size );

	if( p ) PSP_HeapCount( p, 0 );
	return p;
}

void *__wrap_realloc( void *old, size_t size )
{
	const size_t oldsize = old ? malloc_usable_size( old ) : 0;
	void *p = __real_realloc( old, size );

	if( p || !size ) // realloc( p, 0 ) frees it
		PSP_HeapCount( p, oldsize );
	return p;
}

void __wrap_free( void *p )
{
	if( !p )
		return;

	const size_t size = malloc_usable_size( p );

	__real_free( p );
	PSP_HeapCount( NULL, size );
}

// room for a block of this size in the session heap: tried, not counted for the
// high-water mark
int PSP_SessionHasBlock( size_t size )
{
	// volatile, or gcc drops the malloc/free pair and assumes success
	void *volatile p = __real_malloc( size );

	__real_free( p );
	return p != NULL;
}

// the most the session heap held since the last PSP_HeapResetPeak
size_t PSP_SessionPeak( void )
{
	const size_t used = PSP_SessionUsed();
	const size_t uncounted = used > ht_now ? used - ht_now : 0;

	return Q_max( ht_peak + uncounted, used );
}

void PSP_HeapResetPeak( void )
{
	__malloc_lock( _REENT );
	ht_peak = ht_now;
	__malloc_unlock( _REENT );
}

static inline qboolean PSP_InMapHeap( const void *p )
{
	return hp.base && (const byte *)p >= hp.base && (const byte *)p < hp.base + hp.size;
}

int PSP_IsMapHeap( const void *p )
{
	return PSP_InMapHeap( p );
}

static void *PSP_MapTake( void *p )
{
	if( p )
	{
		hp.used += MAP_CHUNK( p );
		hp.blocks++;
	}
	return p;
}

/*
===========
PSP_MapAllocOnly

from the map heap or NULL, align 0 for the default (8). Without the split
the one heap is the map heap
===========
*/
void *PSP_MapAllocOnly( size_t size, size_t align )
{
	void *p;

	if( !hp.space )
		return align > 8 ? memalign( align, size ) : malloc( size );

	HEAP_LOCK();
	p = PSP_MapTake( align > 8 ? mspace_memalign( hp.space, align, size ) : mspace_malloc( hp.space, size ));
	HEAP_UNLOCK();

	return p;
}

/*
===========
PSP_HeapAlloc / PSP_HeapAllocOther

the zone's raw blocks: from the heap of the pool (map or not), then from the other one
===========
*/
void *PSP_HeapAlloc( int map, size_t size )
{
	if( map && hp.space )
		return PSP_MapAllocOnly( size, 0 );
	return malloc( size );
}

void *PSP_HeapAllocOther( int map, size_t size )
{
	void *p;

	if( !hp.space )
		return NULL;

	if( map )
	{
		if(( p = malloc( size )))
			hp.to_session++;
	}
	else if(( p = PSP_MapAllocOnly( size, 0 )))
		hp.to_map++;

	return p;
}

void *PSP_MapMemalign( size_t align, size_t size )
{
	void *p = PSP_MapAllocOnly( size, align );

	if( p || !size || !hp.space )
		return p;

	if(( p = memalign( Q_max( align, 8 ), size )) && hp.space )
		hp.to_session++;
	return p;
}

void *PSP_MapMalloc( size_t size )
{
	return PSP_MapMemalign( 0, size );
}

void *PSP_MapCalloc( size_t count, size_t size )
{
	void *p;

	if( size && count > (size_t)-1 / size )
		return NULL;

	if(( p = PSP_MapMalloc( count * size )))
		memset( p, 0, count * size );
	return p;
}

/*
===========
PSP_MemFree

any block of the two heaps or of the P5 RAM
===========
*/
void PSP_MemFree( void *p )
{
	if( !p )
		return;

	if( PSP_InMapHeap( p ))
	{
		HEAP_LOCK();
#if PSP_MAPHEAP_TRACE
		PSP_TraceForget( p );
#endif
		hp.used -= MAP_CHUNK( p );
		hp.blocks--;
		mspace_free( hp.space, p );
		HEAP_UNLOCK();
	}
	else if( PSP_IsVolatile( p ))
		PSP_VolatileFree( p );
	else free( p );
}

/*
===========
PSP_MemRealloc

in the heap the block is in, the other one when it doesn't fit there; a new
block (NULL) comes from the session heap. P5 RAM blocks can't be resized
===========
*/
void *PSP_MemRealloc( void *p, size_t size )
{
	void *n;

	if( !p )
		return malloc( size );

	if( !size )
	{
		PSP_MemFree( p );
		return NULL;
	}

	if( PSP_InMapHeap( p ))
	{
		const size_t old = mspace_usable_size( p );

		HEAP_LOCK();
		hp.used -= MAP_CHUNK( p );
		n = mspace_realloc( hp.space, p, size );
		hp.used += MAP_CHUNK( n ? n : p );
#if PSP_MAPHEAP_TRACE
		if( n && n != p )
			PSP_TraceForget( p ); // the caller's PSP_MapTag names the new one
#endif
		HEAP_UNLOCK();

		if( n )
			return n;

		// p is still there
		if(( n = malloc( size )))
		{
			hp.to_session++;
			memcpy( n, p, Q_min( old, size ));
			PSP_MemFree( p );
		}
		return n;
	}

	if(( n = realloc( p, size )) || !hp.space )
		return n;

	if(( n = PSP_MapAllocOnly( size, 0 )))
	{
		hp.to_map++;
		memcpy( n, p, Q_min( malloc_usable_size( p ), size ));
		free( p );
	}
	return n;
}

void *PSP_MapRealloc( void *p, size_t size )
{
	return p ? PSP_MemRealloc( p, size ) : PSP_MapMalloc( size );
}

/*
===========
PSP_HeapFree / PSP_HeapHasBlock / PSP_HeapSize

the heap the assets load into: the map heap, or all of it without the split
===========
*/
size_t PSP_HeapSize( void )
{
	return hp.space ? hp.size : hp.total;
}

size_t PSP_HeapFree( void )
{
	if( hp.space )
		return hp.size > hp.used ? hp.size - hp.used : 0;

	const size_t used = mallinfo().uordblks;

	return hp.total > used ? hp.total - used : 0;
}

int PSP_HeapHasBlock( size_t size )
{
	void *volatile p;

	if( !hp.space )
		return PSP_SessionHasBlock( size );

	HEAP_LOCK();
	if(( p = mspace_malloc( hp.space, size )))
		mspace_free( hp.space, p );
	HEAP_UNLOCK();

	return p != NULL;
}

// binary search for the biggest block that still comes
static size_t PSP_LargestBlock( qboolean map )
{
	size_t lo = 0, hi = 64 << 20;

	while( hi - lo > 4096 )
	{
		const size_t mid = lo + ( hi - lo ) / 2;
		qboolean ok;

		if( map )
			ok = PSP_HeapHasBlock( mid );
		else ok = PSP_SessionHasBlock( mid );

		if( ok )
			lo = mid;
		else hi = mid;
	}

	return lo;
}

size_t PSP_SessionLargestBlock( void )
{
	return PSP_LargestBlock( false );
}

size_t PSP_MapLargestBlock( void )
{
	return hp.space ? PSP_LargestBlock( true ) : 0;
}

// psp_memgraph, psp_meminfo
void PSP_HeapInfo( psp_heapinfo_t *out )
{
	out->split = hp.space != NULL;
	out->session_size = hp.session;
	out->session_used = Q_min( PSP_SessionUsed(), hp.session );
	out->session_peak = Q_min( PSP_SessionPeak(), hp.session );
	out->map_size = hp.size;
	out->map_used = Q_min( hp.used, hp.size );
	out->map_blocks = hp.blocks;
	out->to_session = hp.to_session;
	out->to_map = hp.to_map;
	out->resets = hp.resets;
}

/*
=============================================================================

what is in the map heap, by owner

=============================================================================
*/
#define OWNER_MAX	24

typedef struct
{
	char	name[80];
	uint	count;
	size_t	bytes;
} heapowner_t;

typedef struct
{
	heapowner_t	own[OWNER_MAX];
	int		num;
	uint	others;	// blocks that didn't get a line
} heapowners_t;

const char *Mem_PSPOwner( const void *data, char *buf, size_t size ); // engine/common/zone.c

static const char *PSP_SizeBucket( size_t size )
{
	return size < 256 ? "<256" : size < 4096 ? "<4K" : size < 65536 ? "<64K" : size < 262144 ? "<256K" : ">=256K";
}

static void PSP_OwnerHandler( void *start, void *end, size_t used, void *arg )
{
	heapowners_t *o = arg;
	char buf[80];
	const char *name;
	int i;

	if( !used || start == hp.space ) // free, or the mspace's own state
		return;

	name = Mem_PSPOwner( start, buf, sizeof( buf ));
#if PSP_MAPHEAP_TRACE
	if( !name )
		name = PSP_TraceName( start, buf, sizeof( buf ));
#endif
	if( !name )
	{
		Q_snprintf( buf, sizeof( buf ), "malloc %s", PSP_SizeBucket( used ));
		name = buf;
	}

	for( i = 0; i < o->num && Q_strcmp( o->own[i].name, name ); i++ );
	if( i == o->num )
	{
		if( o->num == OWNER_MAX )
		{
			o->others++;
			return;
		}
		Q_strncpy( o->own[i].name, name, sizeof( o->own[i].name ));
		o->own[i].count = 0;
		o->own[i].bytes = 0;
		o->num++;
	}
	o->own[i].count++;
	o->own[i].bytes += used;
}

static int PSP_OwnerCmp( const void *a, const void *b )
{
	const heapowner_t *x = a, *y = b;

	return x->bytes < y->bytes ? 1 : x->bytes > y->bytes ? -1 : 0;
}

static void PSP_MapHeapOwners( int lines )
{
	static heapowners_t o;

	o.num = 0;
	o.others = 0;

	// the walk only reads; printing waits until the lock is given back
	HEAP_LOCK();
	mspace_inspect_all( hp.space, PSP_OwnerHandler, &o );
	HEAP_UNLOCK();

	qsort( o.own, o.num, sizeof( o.own[0] ), PSP_OwnerCmp );
	for( int i = 0; i < o.num && i < lines; i++ )
		Con_Printf( "  %8s %5u  %s\n", Q_memprint( o.own[i].bytes ), o.own[i].count, o.own[i].name );
	if( o.num > lines || o.others )
		Con_Printf( "  and %d more owners, %u more blocks\n", Q_max( o.num - lines, 0 ), o.others );
}

/*
===========
PSP_MapHeapNewMap

a map is about to load online and the last one's assets are freed: an empty map
heap is made again, so the map gets it in one piece. What is still in it was
allocated for the map but isn't freed with it: listed, to be fixed
===========
*/
void PSP_MapHeapNewMap( int report )
{
	psp_mapscope = 0; // a Host_Error in the renderer's new map left it set

	if( !hp.space )
		return;

	// for the session heap's size: the most it held for the last map and its load
	Con_Printf( "session heap: %s at most since the last map (of %s)\n", Q_memprint( PSP_SessionPeak( )), Q_memprint( hp.session ));
	PSP_HeapResetPeak();

	if( !hp.blocks )
	{
		HEAP_LOCK();
		destroy_mspace( hp.space );
		hp.space = create_mspace_with_base( hp.base, hp.size, 0 );
		hp.used = 0;
		hp.resets++;
#if PSP_MAPHEAP_TRACE
		PSP_TraceClear();
#endif
		HEAP_UNLOCK();

		if( !hp.space )
			Sys_Error( "%s: can't make the map heap again\n", __func__ );

		Con_Reportf( "map heap: empty, made again (%s)\n", Q_memprint( hp.size ));
		return;
	}

	if( !report )
		return;

	Con_Printf( S_WARN "map heap: %u blocks, %s still in use from the last map (%s free, largest block %s):\n",
		hp.blocks, Q_memprint( hp.used ), Q_memprint( PSP_HeapFree( )), Q_memprint( PSP_LargestBlock( true )));
	PSP_MapHeapOwners( 16 );
}

// psp_mapheap: what the map heap holds, by owner
static void PSP_MapHeap_f( void )
{
	if( !hp.space )
	{
		Con_Printf( "no map heap: %s in one heap\n", Q_memprint( hp.total ));
		return;
	}

	Con_Printf( "map heap: %s, %u blocks in use (%s), %s free, largest block %s; made again %u times\n",
		Q_memprint( hp.size ), hp.blocks, Q_memprint( hp.used ), Q_memprint( PSP_HeapFree( )),
		Q_memprint( PSP_LargestBlock( true )), hp.resets );
	Con_Printf( "session heap: %s, %s in use, largest block %s; to the other heap: %u map blocks, %u session blocks\n",
		Q_memprint( hp.session ), Q_memprint( PSP_SessionUsed( )), Q_memprint( PSP_LargestBlock( false )),
		hp.to_session, hp.to_map );
	PSP_MapHeapOwners( Cmd_Argc() > 1 ? Q_atoi( Cmd_Argv( 1 )) : 16 );
}

void PSP_HeapRegisterCommands( void )
{
	Cmd_AddCommand( "psp_mapheap", PSP_MapHeap_f, "the map heap and the session heap, what the map heap holds by owner" );
}

/*
===========
PSP_MapScope

the renderer's textures are the map's when they're made while the engine loads
a map's asset (the world, a studio model, a server sprite: Mod_PSPLoadingMapAsset,
which the out of memory paths keep right) or the renderer sets up a new map
===========
*/
void PSP_MapScopeBegin( void )
{
	psp_mapscope++;
}

void PSP_MapScopeEnd( void )
{
	if( psp_mapscope > 0 )
		psp_mapscope--;
}

int PSP_MapScope( void )
{
	return psp_mapscope > 0 || Mod_PSPLoadingMapAsset();
}

// dlmalloc found a broken block: stop before it spreads
void PSP_MapHeapError( const char *what, int line )
{
	Sys_Error( "map heap %s (dlmalloc line %d)\n", what, line );
}

#if PSP_MAPHEAP_TRACE
/*
the renderer's raw map blocks by file and line (PSP_MapTag), so that what stays
in the map heap at a map change can be named: build with PSP_MAPHEAP_TRACE 1
*/
#define TRACE_SLOTS	8192
#define TRACE_DEAD	((void *)1)

static struct
{
	void	*p;
	const char	*file;
	int	line;
} trace[TRACE_SLOTS];

static uint PSP_TraceHash( const void *p )
{
	return ((uint)(size_t)p >> 3 ) * 2654435761u % TRACE_SLOTS;
}

void *PSP_MapTag( void *p, const char *file, int line )
{
	if( !p || !PSP_InMapHeap( p ))
		return p;

	HEAP_LOCK();
	for( uint i = PSP_TraceHash( p ), n = 0; n < TRACE_SLOTS; i = ( i + 1 ) % TRACE_SLOTS, n++ )
	{
		if( trace[i].p == p || !trace[i].p || trace[i].p == TRACE_DEAD )
		{
			trace[i].p = p;
			trace[i].file = file;
			trace[i].line = line;
			break;
		}
	}
	HEAP_UNLOCK();
	return p;
}

static int PSP_TraceFind( const void *p )
{
	for( uint i = PSP_TraceHash( p ), n = 0; n < TRACE_SLOTS && trace[i].p; i = ( i + 1 ) % TRACE_SLOTS, n++ )
	{
		if( trace[i].p == p )
			return i;
	}
	return -1;
}

static void PSP_TraceForget( const void *p )
{
	const int i = PSP_TraceFind( p );

	if( i >= 0 )
		trace[i].p = TRACE_DEAD;
}

static const char *PSP_TraceName( const void *p, char *buf, size_t size )
{
	const int i = PSP_TraceFind( p );
	const char *slash;

	if( i < 0 )
		return NULL;
	slash = Q_strrchr( trace[i].file, '/' );
	Q_snprintf( buf, size, "%s:%d", slash ? slash + 1 : trace[i].file, trace[i].line );
	return buf;
}

static void PSP_TraceClear( void )
{
	memset( trace, 0, sizeof( trace ));
}
#endif
