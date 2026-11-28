/*
heap_psp.h - the session heap and the map heap (heap_psp.c), also for the renderer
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
#ifndef HEAP_PSP_H
#define HEAP_PSP_H

#include <stddef.h>

// a pool flag (common.h has the others): a map's assets, from the map heap
#ifndef MEM_MAP
#define MEM_MAP ( 1U << 2 )
#endif

typedef struct
{
	int	split;	// false: one heap as before (no room for the map heap)
	size_t	session_size, session_used, session_peak;
	size_t	map_size, map_used;
	unsigned int	map_blocks;
	unsigned int	to_session, to_map;	// blocks that went to the other heap
	unsigned int	resets;	// times the map heap was made again
} psp_heapinfo_t;

void PSP_HeapSplit( size_t total );
void PSP_HeapRegisterCommands( void );
void PSP_HeapInfo( psp_heapinfo_t *out );
size_t PSP_SessionLargestBlock( void );
int PSP_SessionHasBlock( size_t size ); // tried, not counted for the high-water mark
size_t PSP_MapLargestBlock( void );

// the map heap, the session heap when it's full
void *PSP_MapMalloc( size_t size );
void *PSP_MapCalloc( size_t count, size_t size );
void *PSP_MapMemalign( size_t align, size_t size );
void *PSP_MapRealloc( void *p, size_t size ); // a NULL block comes from the map heap
// the map heap only, NULL when it's full; align 0 is the default (8)
void *PSP_MapAllocOnly( size_t size, size_t align );
// the zone's blocks: from the pool's heap, then the other one
void *PSP_HeapAlloc( int map, size_t size );
void *PSP_HeapAllocOther( int map, size_t size );
// any block of the two heaps (or of the P5 RAM, for free)
void PSP_MemFree( void *p );
void *PSP_MemRealloc( void *p, size_t size ); // a NULL block comes from the session heap
int PSP_IsMapHeap( const void *p );
// 1: the renderer's blocks in the map heap are named by file and line in the
// psp_mapheap and map change lists (a table of 96 KB), 0: only the pools' blocks
#ifndef PSP_MAPHEAP_TRACE
#define PSP_MAPHEAP_TRACE 0
#endif
#if PSP_MAPHEAP_TRACE
void *PSP_MapTag( void *p, const char *file, int line );
#else
#define PSP_MapTag( p, file, line ) ( p )
#endif

// the heap the assets load into: the map heap
size_t PSP_HeapFree( void );
size_t PSP_HeapSize( void );
int PSP_HeapHasBlock( size_t size );

// a map's asset is loading: its textures are the map's
void PSP_MapScopeBegin( void );
void PSP_MapScopeEnd( void );
int PSP_MapScope( void );
// a map loads online and the last one's assets are gone
void PSP_MapHeapNewMap( int report );
size_t PSP_SessionPeak( void ); // since the last PSP_HeapResetPeak, the last map
void PSP_HeapResetPeak( void );

#endif // HEAP_PSP_H
