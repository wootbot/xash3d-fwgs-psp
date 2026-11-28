/*
dlmalloc_psp.c - Doug Lea's malloc as the map heap's allocator (heap_psp.c)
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

// dlmalloc/malloc.c is dlmalloc 2.8.6 as released (MIT-0, see its header), here
// only its mspaces: a heap in a block given to it, which can be made again in
// place. No system memory of its own, no locks (heap_psp.c takes newlib's).

void PSP_MapHeapError( const char *what, int line ); // heap_psp.c

#define ONLY_MSPACES	1
#define MSPACES	1
#define HAVE_MMAP	0
#define HAVE_MREMAP	0
#define HAVE_MORECORE	0
#define USE_LOCKS	0
#define NO_MALLINFO	1
#define NO_MALLOC_STATS	1
#define MALLOC_INSPECT_ALL	1
#define LACKS_SYS_PARAM_H	1
#define LACKS_SCHED_H	1
#define malloc_getpagesize	( (size_t)4096U ) // no sysconf, only the alignment of internal sizes
#define MALLOC_FAILURE_ACTION
#define CORRUPTION_ERROR_ACTION( m )	PSP_MapHeapError( "corrupted", __LINE__ )
#define USAGE_ERROR_ACTION( m, p )	PSP_MapHeapError( "bad free or realloc", __LINE__ )

#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wnull-dereference"
#pragma GCC diagnostic ignored "-Wstrict-prototypes"
#pragma GCC diagnostic ignored "-Wmissing-prototypes"
#pragma GCC diagnostic ignored "-Wold-style-definition"

#include "dlmalloc/malloc.c"
