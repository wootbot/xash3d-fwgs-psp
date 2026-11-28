/*
memstats_psp.h - what the GE memory holds, for the memory graph (psp_memgraph)
Copyright (C) 2026 Xash3D FWGS contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
GNU General Public License for more details.
*/
#ifndef MEMSTATS_PSP_H
#define MEMSTATS_PSP_H

#include <stddef.h>

// the renderer is linked into the engine on the PSP: the engine calls GU_MemStats directly
enum
{
	GUMEM_SCREEN = 0,	// frame and depth buffers
	GUMEM_VERTS,	// per-frame vertices
	GUMEM_LIGHTMAPS,	// lightmap pages, and the VRAM kept for them
	GUMEM_WORLD,	// world textures
	GUMEM_MODELS,	// studio textures and their atlas pages
	GUMEM_SPRITES,
	GUMEM_IMAGES,	// HUD, fonts, menu images, sky, internal textures
	GUMEM_PALETTES,
	GUMEM_OTHER,	// VRAM that none of the above owns
	GUMEM_KINDS
};

typedef struct
{
	size_t	vram_total;
	size_t	vram_free;
	size_t	vram[GUMEM_KINDS];	// VRAM blocks by owner
	size_t	ram[GUMEM_KINDS];	// textures and palettes that are in RAM (the heap)
	size_t	ram_map[GUMEM_KINDS];	// the part of ram in the map heap (heap_psp.c)
} gu_memstats_t;

void GU_MemStats( gu_memstats_t *out );

#endif // MEMSTATS_PSP_H
