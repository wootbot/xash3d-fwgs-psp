/*
modanim_psp.c - PSP: studio model animations on demand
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
Most of a monster's model is its animations (rmk_doc: 392 of the 508 KB that stay
of the file), and one plays a few of its 30-70 sequences at a time. They are one
region of the file, between the hitboxes and the sequence descriptions: the model's
block is made without it (Mod_StudioSplit), which is a smaller block to find in
a heap that is in pieces, and each sequence's part of it is read from the file when
an entity plays it (Mod_UseSequence, Mod_LoadAnims).

Everything that reads animations (the engine, the renderer, the client library)
takes hdr + animindex for the model's own sequences. A sequence that isn't loaded
points at zeros (an animation without values: the bones' default pose, for any
frame), a loaded one at its part. While the model loads, they point into the file,
which is still there (the renderer looks at them when it prepares the model).
*/

#include "common.h"
#include "mod_local.h"
#include "studio.h"
#include "platform/platform.h"
#include <pspkernel.h>

typedef struct
{
	int	ofs, size;	// in the file, 0: not one of these
	byte	*data;	// loaded: where animindex points
	byte	*alloc;
	float	used;	// host.realtime
} mod_seqanim_t;

typedef struct mod_anims_s
{
	int		numseq;
	byte		*bind;	// zeros, as big as the most blends of a sequence
	size_t		loaded;	// bytes
	mod_seqanim_t	seq[];
} mod_anims_t;

#define MOD_ANIMS( mod )	((mod_anims_t *)( mod )->texinfo )	// unused by studio models
#define MOD_ANIM_REQUESTS	32
#define MOD_ANIM_IDLE	10.0f	// not played for that long: freed
#define MOD_ANIM_ALIGNED( p )	((byte *)(((uintptr_t)( p ) + 63 ) & ~63 ))

static struct
{
	model_t	*mod;
	int	seq;
} mod_animreq[MOD_ANIM_REQUESTS];
static int mod_numanimreq;

// the one being read
static struct
{
	model_t	*mod;
	int	seq;
	byte	*alloc;
} mod_animio;

static double mod_animcheck; // when idle ones were last looked for

/*
==============================================================================

THE OFFSETS IN A MODEL

==============================================================================
*/
// mesh: a field of a submodel or a mesh (its vertices, normals, meshes, triangles)
typedef void ( *mod_ofsfunc_t )( int32_t *ofs, qboolean mesh, void *ctx );

// length 0: not checked (the offsets were checked on the file, they point out of it now)
#define IN_FILE( ofs, size ) ( !length || ( (size_t)( ofs ) <= length && (size_t)( size ) <= length - (size_t)( ofs )))

/*
every field that is an offset into the file, but the sequences' animindex: the header's
first, then those of the arrays it points at (with the header as it is after func)
*/
static qboolean Mod_StudioOffsets( studiohdr_t *hdr, size_t length, mod_ofsfunc_t func, void *ctx )
{
	func( &hdr->boneindex, false, ctx );
	func( &hdr->bonecontrollerindex, false, ctx );
	func( &hdr->hitboxindex, false, ctx );
	func( &hdr->seqindex, false, ctx );
	func( &hdr->seqgroupindex, false, ctx );
	func( &hdr->textureindex, false, ctx );
	func( &hdr->texturedataindex, false, ctx );
	func( &hdr->skinindex, false, ctx );
	func( &hdr->bodypartindex, false, ctx );
	func( &hdr->attachmentindex, false, ctx );
	func( &hdr->unused, false, ctx );	// soundindex
	func( &hdr->unused3, false, ctx );	// soundgroupindex
	func( &hdr->transitionindex, false, ctx );

	if( hdr->numseq < 0 || !IN_FILE( hdr->seqindex, (size_t)hdr->numseq * sizeof( mstudioseqdesc_t )))
		return false;

	for( int i = 0; i < hdr->numseq; i++ )
	{
		mstudioseqdesc_t *seq = (mstudioseqdesc_t *)((byte *)hdr + hdr->seqindex ) + i;

		func( &seq->eventindex, false, ctx );
		func( &seq->iklockindex, false, ctx );	// pivotindex
		func( &seq->autolayerindex, false, ctx );	// automoveposindex
		func( &seq->keyvalueindex, false, ctx );	// automoveangleindex
	}

	// not the textures' index: the textures are loaded before the split, it's their
	// texture number then (rebased, a model drew and freed a lightmap's or a sprite's
	// slot), and the pixels past texturedataindex aren't copied anyway
	if( hdr->numtextures < 0 || !IN_FILE( hdr->textureindex, (size_t)hdr->numtextures * sizeof( mstudiotexture_t )))
		return false;

	if( hdr->numbodyparts < 0 || !IN_FILE( hdr->bodypartindex, (size_t)hdr->numbodyparts * sizeof( mstudiobodyparts_t )))
		return false;

	for( int i = 0; i < hdr->numbodyparts; i++ )
	{
		mstudiobodyparts_t *part = (mstudiobodyparts_t *)((byte *)hdr + hdr->bodypartindex ) + i;

		func( &part->modelindex, false, ctx );
		if( part->nummodels < 0 || !IN_FILE( part->modelindex, (size_t)part->nummodels * sizeof( mstudiomodel_t )))
			return false;

		for( int j = 0; j < part->nummodels; j++ )
		{
			mstudiomodel_t *m = (mstudiomodel_t *)((byte *)hdr + part->modelindex ) + j;

			func( &m->meshindex, true, ctx );
			func( &m->vertinfoindex, true, ctx );
			func( &m->vertindex, true, ctx );
			func( &m->norminfoindex, true, ctx );
			func( &m->normindex, true, ctx );
			func( &m->blendvertinfoindex, false, ctx );	// numgroups
			func( &m->blendnorminfoindex, false, ctx );	// groupindex
			if( m->nummesh < 0 || !IN_FILE( m->meshindex, (size_t)m->nummesh * sizeof( mstudiomesh_t )))
				return false;

			for( int k = 0; k < m->nummesh; k++ )
			{
				mstudiomesh_t *mesh = (mstudiomesh_t *)((byte *)hdr + m->meshindex ) + k;

				func( &mesh->triindex, true, ctx );
				func( &mesh->unused, true, ctx );	// normindex
			}
		}
	}

	return true;
}

static void Mod_StudioNoOffset( int32_t *ofs, qboolean mesh, void *ctx )
{
}

typedef struct
{
	int32_t	a0, a1;	// the animations
	qboolean	bad;
} mod_animspan_t;

// a1: the first thing after a0
static void Mod_StudioNextOffset( int32_t *ofs, qboolean mesh, void *ctx )
{
	mod_animspan_t *s = ctx;

	// == a0: an empty array's
	if( *ofs > s->a0 && *ofs < s->a1 )
		s->a1 = *ofs;
}

static qboolean Mod_StudioArrayBelow( int32_t index, int count, size_t size, int32_t a0 )
{
	return count <= 0 || index >= a0 || (size_t)index + (size_t)count * size <= (size_t)a0;
}

static qboolean Mod_StudioIsModel( const studiohdr_t *hdr, size_t length )
{
	return length >= sizeof( *hdr ) && hdr->ident == IDSTUDIOHEADER && hdr->version == STUDIO_VERSION && hdr->studiohdr2index == 0;
}

// the region of the first length bytes of the file that has the model's own animations
static qboolean Mod_StudioAnimSpan( const studiohdr_t *hdr, size_t length, mod_animspan_t *s )
{
	memset( s, 0, sizeof( *s ));
	if( !Mod_StudioIsModel( hdr, length ))
		return false;

	if( hdr->numseq <= 0 || hdr->numbones <= 0 || hdr->seqindex < 0 || !IN_FILE( hdr->seqindex, (size_t)hdr->numseq * sizeof( mstudioseqdesc_t )))
		return false;

	s->a0 = INT32_MAX;
	for( int i = 0; i < hdr->numseq; i++ )
	{
		const mstudioseqdesc_t *seq = (const mstudioseqdesc_t *)((const byte *)hdr + hdr->seqindex ) + i;

		if( seq->seqgroup == 0 && seq->numframes > 0 && seq->animindex > 0 )
			s->a0 = Q_min( s->a0, seq->animindex );
	}

	if( s->a0 == INT32_MAX || s->a0 < (int32_t)sizeof( *hdr ))
		return false;

	// what comes after them (Mod_StudioNextOffset changes nothing)
	s->a1 = length;
	if( !Mod_StudioOffsets( (studiohdr_t *)hdr, length, Mod_StudioNextOffset, s ))
		return false;

	// the arrays before them end before them
	if( !Mod_StudioArrayBelow( hdr->boneindex, hdr->numbones, sizeof( mstudiobone_t ), s->a0 )
		|| !Mod_StudioArrayBelow( hdr->bonecontrollerindex, hdr->numbonecontrollers, sizeof( mstudiobonecontroller_t ), s->a0 )
		|| !Mod_StudioArrayBelow( hdr->hitboxindex, hdr->numhitboxes, sizeof( mstudiobbox_t ), s->a0 )
		|| !Mod_StudioArrayBelow( hdr->attachmentindex, hdr->numattachments, sizeof( mstudioattachment_t ), s->a0 )
		|| !Mod_StudioArrayBelow( hdr->seqgroupindex, hdr->numseqgroups, sizeof( mstudioseqgroup_t ), s->a0 ))
		return false;

	// the sequences' own start inside
	for( int i = 0; i < hdr->numseq; i++ )
	{
		const mstudioseqdesc_t *seq = (const mstudioseqdesc_t *)((const byte *)hdr + hdr->seqindex ) + i;

		if( seq->seqgroup == 0 && seq->animindex != 0 && ( seq->animindex < s->a0 || seq->animindex >= s->a1 ))
			return false;
	}

	return s->a1 > s->a0;
}

// the values of each bone's channels for all frames are in [start, end)
static qboolean Mod_StudioAnimInside( const byte *start, const byte *end, int numbones, int numblends, int numframes )
{
	for( int b = 0; b < numblends * numbones; b++ )
	{
		const mstudioanim_t *panim = (const mstudioanim_t *)start + b;

		if( (const byte *)( panim + 1 ) > end )
			return false;

		for( int k = 0; k < 6; k++ )
		{
			const mstudioanimvalue_t *v;
			int frames = numframes;

			if( !panim->offset[k] )
				continue;

			// a broken file: reading a short there would be an exception
			if( panim->offset[k] & 1 )
				return false;

			v = (const mstudioanimvalue_t *)((const byte *)panim + panim->offset[k] );
			while( frames > 0 )
			{
				if( (const byte *)( v + 1 ) > end )
					return false;
				if( !v->num.total )
					break;
				frames -= v->num.total;
				v += v->num.valid + 1;
				if( (const byte *)v > end )
					return false;
			}
		}
	}

	return true;
}

// where sequence i's part of the animations ends: up to the next one's, or a1
static int32_t Mod_StudioSeqAnimEnd( const studiohdr_t *hdr, int i, int32_t a1 )
{
	const mstudioseqdesc_t *seq = (const mstudioseqdesc_t *)((const byte *)hdr + hdr->seqindex );
	int32_t end = a1;

	for( int j = 0; j < hdr->numseq; j++ )
	{
		if( seq[j].seqgroup == 0 && seq[j].animindex > seq[i].animindex && seq[j].animindex < end )
			end = seq[j].animindex;
	}

	return end;
}

// each sequence's animation is in its part
static qboolean Mod_StudioAnimsSplittable( const char *name, const studiohdr_t *hdr, const mod_animspan_t *s )
{
	const mstudioseqdesc_t *seq = (const mstudioseqdesc_t *)((const byte *)hdr + hdr->seqindex );

	for( int i = 0; i < hdr->numseq; i++ )
	{
		if( seq[i].seqgroup != 0 || seq[i].animindex == 0 )
			continue;

		const int32_t end = Mod_StudioSeqAnimEnd( hdr, i, s->a1 );

		if( seq[i].numblends < 1 || seq[i].numblends > 16 || seq[i].numframes < 0 || ( seq[i].animindex & 1 )
			|| !Mod_StudioAnimInside( (const byte *)hdr + seq[i].animindex, (const byte *)hdr + end, hdr->numbones, seq[i].numblends, seq[i].numframes ))
		{
			Con_Reportf( S_WARN "%s: sequence %s has its animation elsewhere, all stay\n", name, seq[i].label );
			return false;
		}
	}

	return true;
}

/*
==============================================================================

MESHES IN PIECES

After the animations, the submodels' vertices, normals, meshes and triangle commands
are most of a model (and only the renderer reads them, the client library walks the
bones, sequences and body parts). They are one region of the file too: it is cut into
pieces of up to MOD_MESH_PIECE where no array goes over, each one is a block of its own
and the offsets into it point there. The heap is in pieces of 16-256 KB late in a big
map: rmk_doc waited for a 572 KB block with 3 MB free.

==============================================================================
*/
#define MOD_MESH_PIECE	( 64 * 1024 )
#define MOD_MESH_MIN	( 16 * 1024 )	// less isn't worth it

typedef struct
{
	int32_t	ofs, end;
} mod_meshitem_t;

typedef struct
{
	mod_meshitem_t	*items;
	int		num, max;
	size_t		length;
} mod_meshitems_t;

static qboolean Mod_MeshItemAdd( mod_meshitems_t *it, int32_t ofs, uint64_t size )
{
	if( !size )
		return true;

	if( it->num == it->max || ofs < (int32_t)sizeof( studiohdr_t ) || (uint64_t)ofs + size > it->length )
		return false;

	it->items[it->num].ofs = ofs;
	it->items[it->num].end = ofs + (int32_t)size;
	it->num++;
	return true;
}

// the bytes of a mesh's triangle commands, with the 0 that ends them: 0 if broken
static size_t Mod_StudioTriCmdsSize( const byte *file, size_t length, int32_t ofs )
{
	size_t pos = ofs;

	if( ofs < (int32_t)sizeof( studiohdr_t ) || ( ofs & 1 ))
		return 0;

	for( ;; )
	{
		int n;

		if( pos + sizeof( short ) > length )
			return 0;
		n = *(const short *)( file + pos );
		pos += sizeof( short );
		if( !n )
			break;
		pos += (size_t)abs( n ) * 4 * sizeof( short );
		if( pos > length )
			return 0;
	}

	return pos - ofs;
}

// the submodels' arrays: false if one is out of the file
static qboolean Mod_StudioMeshItems( const byte *file, size_t length, mod_meshitems_t *it )
{
	const studiohdr_t *hdr = (const studiohdr_t *)file;

	for( int i = 0; i < hdr->numbodyparts; i++ )
	{
		const mstudiobodyparts_t *part = (const mstudiobodyparts_t *)( file + hdr->bodypartindex ) + i;

		for( int j = 0; j < part->nummodels; j++ )
		{
			const mstudiomodel_t *m = (const mstudiomodel_t *)( file + part->modelindex ) + j;

			if( m->numverts < 0 || m->numnorms < 0 )
				return false;

			if( !Mod_MeshItemAdd( it, m->meshindex, (uint64_t)m->nummesh * sizeof( mstudiomesh_t ))
				|| !Mod_MeshItemAdd( it, m->vertinfoindex, (uint64_t)m->numverts )
				|| !Mod_MeshItemAdd( it, m->vertindex, (uint64_t)m->numverts * sizeof( vec3_t ))
				|| !Mod_MeshItemAdd( it, m->norminfoindex, (uint64_t)m->numnorms )
				|| !Mod_MeshItemAdd( it, m->normindex, (uint64_t)m->numnorms * sizeof( vec3_t )))
				return false;

			for( int k = 0; k < m->nummesh; k++ )
			{
				const mstudiomesh_t *mesh = (const mstudiomesh_t *)( file + m->meshindex ) + k;
				const size_t size = Mod_StudioTriCmdsSize( file, length, mesh->triindex );

				if( !size || !Mod_MeshItemAdd( it, mesh->triindex, size ))
					return false;
			}
		}
	}

	return true;
}

static int Mod_MeshItemCmp( const void *a, const void *b )
{
	const mod_meshitem_t *x = a, *y = b;

	if( x->ofs != y->ofs )
		return x->ofs < y->ofs ? -1 : 1;
	return x->end < y->end ? -1 : x->end > y->end;
}

typedef struct
{
	int32_t	m0, m1;
	qboolean	bad;
} mod_meshspan_t;

// something else points in there
static void Mod_StudioMeshConflict( int32_t *ofs, qboolean mesh, void *ctx )
{
	mod_meshspan_t *s = ctx;

	if( !mesh && *ofs >= s->m0 && *ofs < s->m1 )
		s->bad = true;
}

// the region the arrays are in and where it's cut (it.items sorted): false if it isn't
static qboolean Mod_StudioMeshCut( const studiohdr_t *hdr, size_t length, const mod_meshitems_t *it, mod_studiosplit_t *plan )
{
	const byte *file = (const byte *)hdr;
	mod_meshspan_t s = { 0 };

	s.m0 = s.m1 = it->items[0].ofs;
	for( int i = 0; i < it->num; i++ )
	{
		// two arrays in one place: a mesh array would be rebased twice
		if( i > 0 && it->items[i].ofs == it->items[i - 1].ofs )
			return false;
		s.m1 = Q_max( s.m1, it->items[i].end );
	}

	if( s.m1 - s.m0 < MOD_MESH_MIN )
		return false;

	// not the animations, nothing else points in there
	if( plan->a1 > plan->a0 && plan->a0 < s.m1 && plan->a1 > s.m0 )
		return false;

	const mstudioseqdesc_t *seq = (const mstudioseqdesc_t *)( file + hdr->seqindex );
	for( int i = 0; i < hdr->numseq; i++ )
	{
		if( seq[i].seqgroup == 0 && seq[i].animindex >= s.m0 && seq[i].animindex < s.m1 )
			return false;
	}

	Mod_StudioOffsets( (studiohdr_t *)hdr, length, Mod_StudioMeshConflict, &s );
	if( s.bad )
		return false;

	// cut where no array before goes over, the pieces up to MOD_MESH_PIECE (or one array)
	int32_t start = s.m0, prev = s.m0, reach = s.m0;
	int np = 1;

	plan->piece[0] = s.m0;
	for( int i = 0; i < it->num; i++ )
	{
		const int32_t c = it->items[i].ofs;

		if( c > start && c >= reach && it->items[i - 1].ofs != c )
		{
			if( c - start > MOD_MESH_PIECE && prev > start && np < MOD_STUDIO_PIECES )
			{
				plan->piece[np++] = prev;
				start = prev;
			}
			prev = c;
		}
		reach = Q_max( reach, it->items[i].end );
	}

	if( s.m1 - start > MOD_MESH_PIECE && prev > start && np < MOD_STUDIO_PIECES )
		plan->piece[np++] = prev;

	plan->piece[np] = s.m1;
	plan->numpieces = np;
	plan->m0 = s.m0;
	plan->m1 = s.m1;
	return true;
}

static void Mod_StudioMeshPlan( const studiohdr_t *hdr, size_t length, mod_studiosplit_t *plan )
{
	const byte *file = (const byte *)hdr;
	mod_meshitems_t it = { 0 };

	if( !Mod_StudioIsModel( hdr, length ) || !Mod_StudioOffsets( (studiohdr_t *)hdr, length, Mod_StudioNoOffset, NULL ))
		return;

	// checked by the walk: the body parts, submodels and meshes are in the file
	for( int i = 0; i < hdr->numbodyparts; i++ )
	{
		const mstudiobodyparts_t *part = (const mstudiobodyparts_t *)( file + hdr->bodypartindex ) + i;

		for( int j = 0; j < part->nummodels; j++ )
			it.max += 5 + ((const mstudiomodel_t *)( file + part->modelindex ) + j )->nummesh;
	}

	if( it.max <= 0 || !( it.items = malloc( it.max * sizeof( *it.items ))))
		return;

	it.length = length;
	if( Mod_StudioMeshItems( file, length, &it ) && it.num )
	{
		qsort( it.items, it.num, sizeof( *it.items ), Mod_MeshItemCmp );
		if( !Mod_StudioMeshCut( hdr, length, &it, plan ))
			plan->numpieces = 0;
	}
	free( it.items );
}

// what a region takes out of the block: what comes after it stays at its alignment
// (rmk_doc's triangle commands end at 2 bytes, its textures after them were misaligned)
static int32_t Mod_StudioCut( int32_t lo, int32_t hi )
{
	return hi > lo ? ( hi - lo ) & ~15 : 0;
}

/*
==================
Mod_StudioSplitPlan

how the first length bytes of the file (its part without pixels) are taken apart:
false if they stay in one block
==================
*/
qboolean Mod_StudioSplitPlan( const char *name, const studiohdr_t *hdr, size_t length, mod_studiosplit_t *plan )
{
	mod_animspan_t s;

	memset( plan, 0, sizeof( *plan ));

	// a weapon in view would start its draw in the default pose; theirs are small
	if( Q_strnicmp( COM_FileWithoutPath( name ), "v_", 2 ) && Mod_StudioAnimSpan( hdr, length, &s ) && Mod_StudioAnimsSplittable( name, hdr, &s ))
	{
		plan->a0 = s.a0;
		plan->a1 = s.a1;
	}

	Mod_StudioMeshPlan( hdr, length, plan );
	plan->block = length - Mod_StudioCut( plan->a0, plan->a1 ) - Mod_StudioCut( plan->m0, plan->m1 );

	return plan->a1 > plan->a0 || plan->m1 > plan->m0;
}

typedef struct
{
	const mod_studiosplit_t	*plan;
	byte		*block;
	byte		**pieces;
	qboolean		bad;
} mod_rebase_t;

// where an offset into the file points now, from the block
static int32_t Mod_StudioMapOffset( const mod_rebase_t *r, int32_t ofs, qboolean *bad )
{
	const mod_studiosplit_t *p = r->plan;
	int32_t d = 0;

	if( ofs > p->a0 && ofs < p->a1 )
	{
		*bad = true;
		return ofs;
	}

	if( ofs >= p->m0 && ofs < p->m1 )
	{
		int k = 0;

		while( k < p->numpieces - 1 && ofs >= p->piece[k + 1] )
			k++;
		return (int32_t)(( r->pieces[k] + ( ofs - p->piece[k] )) - r->block );
	}

	// == a0, m0 (empty arrays') stay
	if( ofs >= p->a1 )
		d += Mod_StudioCut( p->a0, p->a1 );
	if( ofs >= p->m1 )
		d += Mod_StudioCut( p->m0, p->m1 );
	return ofs - d;
}

static void Mod_StudioRebaseOffset( int32_t *ofs, qboolean mesh, void *ctx )
{
	mod_rebase_t *r = ctx;

	*ofs = Mod_StudioMapOffset( r, *ofs, &r->bad );
}

// the file without the two regions (but the few bytes that keep the alignment)
static void Mod_StudioCopyRest( byte *block, const byte *file, size_t length, const mod_studiosplit_t *p )
{
	int32_t lo[2] = { p->a0, p->m0 }, hi[2] = { p->a1, p->m1 };
	size_t pos = 0, out = 0;

	if( lo[1] < lo[0] )
	{
		int32_t t = lo[0]; lo[0] = lo[1]; lo[1] = t;
		t = hi[0]; hi[0] = hi[1]; hi[1] = t;
	}

	for( int i = 0; i < 2; i++ )
	{
		if( hi[i] <= lo[i] )
			continue;
		memcpy( block + out, file + pos, lo[i] - pos );
		out += lo[i] - pos;
		pos = lo[i] + Mod_StudioCut( lo[i], hi[i] );
	}
	memcpy( block + out, file + pos, length - pos );
}

/*
==================
Mod_StudioSplit

the model's block from the first length bytes of the file, without the animations
and the meshes (Mod_StudioSplitPlan): NULL when it can't be done, then it's all of
them. The animations point into the file until Mod_StudioAnimsDetach
==================
*/
void *Mod_StudioSplit( model_t *mod, const byte *file, size_t length )
{
	const studiohdr_t *fhdr = (const studiohdr_t *)file;
	mod_studiosplit_t plan;
	byte *alloc[MOD_STUDIO_PIECES], *pieces[MOD_STUDIO_PIECES];
	mod_anims_t *a = NULL;
	int maxblends = 1;

	if( !Mod_StudioSplitPlan( mod->name, fhdr, length, &plan ))
		return NULL;

	const mstudioseqdesc_t *fseq = (const mstudioseqdesc_t *)( file + fhdr->seqindex );

	if( plan.a1 > plan.a0 )
	{
		a = Mem_Calloc( mod->mempool, sizeof( *a ) + fhdr->numseq * sizeof( a->seq[0] ));
		a->numseq = fhdr->numseq;

		for( int i = 0; i < fhdr->numseq; i++ )
		{
			if( fseq[i].seqgroup != 0 || fseq[i].animindex == 0 )
				continue;

			maxblends = Q_max( maxblends, fseq[i].numblends );
			a->seq[i].ofs = fseq[i].animindex;
			a->seq[i].size = Mod_StudioSeqAnimEnd( fhdr, i, plan.a1 ) - fseq[i].animindex;
		}
	}

	// at the same alignment as in the file
	for( int k = 0; k < plan.numpieces; k++ )
	{
		const int32_t start = plan.piece[k], size = plan.piece[k + 1] - start;

		alloc[k] = Mem_Malloc( mod->mempool, size + 32 );
		pieces[k] = (byte *)(((uintptr_t)alloc[k] + 15 ) & ~15 ) + ( start & 15 );
		memcpy( pieces[k], file + start, size );
	}

	byte *block = Mem_Malloc( mod->mempool, plan.block );
	studiohdr_t *hdr = (studiohdr_t *)block;
	mod_rebase_t r = { &plan, block, pieces, false };

	Mod_StudioCopyRest( block, file, length, &plan );

	if( !Mod_StudioOffsets( hdr, 0, Mod_StudioRebaseOffset, &r ) || r.bad )
	{
		Con_Reportf( S_WARN "%s: can't take its animations and meshes out\n", mod->name );
		Mem_Free( block );
		for( int k = 0; k < plan.numpieces; k++ )
			Mem_Free( alloc[k] );
		if( a )
			Mem_Free( a );
		return NULL;
	}

	mstudioseqdesc_t *seq = (mstudioseqdesc_t *)( block + hdr->seqindex );
	for( int i = 0; i < hdr->numseq; i++ )
	{
		if( a && a->seq[i].size )
			seq[i].animindex = (int32_t)(( file + a->seq[i].ofs ) - block );
		else if( seq[i].seqgroup == 0 && seq[i].animindex > 0 )
			seq[i].animindex = Mod_StudioMapOffset( &r, seq[i].animindex, &r.bad );
	}

	if( a )
	{
		a->bind = Mem_Calloc( mod->mempool, maxblends * hdr->numbones * sizeof( mstudioanim_t ));
		mod->texinfo = (mtexinfo_t *)a;
	}

	Con_Reportf( "%s: %d KB of animations stay on the stick, %d KB of meshes in %d pieces, %d KB in one\n", mod->name,
		( plan.a1 - plan.a0 ) >> 10, ( plan.m1 - plan.m0 ) >> 10, plan.numpieces, (int)( plan.block >> 10 ));

	return block;
}

/*
==================
Mod_StudioAnimsDetach

the file is going away: the sequences are in the default pose until they're loaded
==================
*/
void Mod_StudioAnimsDetach( model_t *mod )
{
	mod_anims_t *a = MOD_ANIMS( mod );
	studiohdr_t *hdr = mod->cache.data;

	if( !a || !hdr || mod->type != mod_studio )
		return;

	mstudioseqdesc_t *seq = (mstudioseqdesc_t *)((byte *)hdr + hdr->seqindex );
	for( int i = 0; i < a->numseq; i++ )
	{
		if( a->seq[i].size && !a->seq[i].data )
			seq[i].animindex = (int32_t)( a->bind - (byte *)hdr );
	}
}

/*
==============================================================================

LOADING AND FREEING

==============================================================================
*/
static qboolean Mod_AnimsUsable( model_t *mod, int seq )
{
	const mod_anims_t *a = MOD_ANIMS( mod );

	return a && mod->type == mod_studio && mod->cache.data && seq >= 0 && seq < a->numseq && a->seq[seq].size > 0;
}

/*
==================
Mod_UseSequence

an entity plays it: loaded soon if it isn't
==================
*/
void Mod_UseSequence( model_t *mod, int seq )
{
	const studiohdr_t *hdr;

	if( !mod || mod->type != mod_studio || !( hdr = mod->cache.data ))
		return;

	// the renderers draw one the model doesn't have as its first (R_StudioSetupBones),
	// e.g. kz_lain's cycler_sprite grass asks for 1 of 1
	if( seq < 0 || seq >= hdr->numseq )
		seq = 0;

	if( !Mod_AnimsUsable( mod, seq ))
		return;

	mod_seqanim_t *s = &MOD_ANIMS( mod )->seq[seq];

	s->used = host.realtime_f;
	if( s->data || ( mod_animio.mod == mod && mod_animio.seq == seq ) || mod_numanimreq == MOD_ANIM_REQUESTS )
		return;

	for( int i = 0; i < mod_numanimreq; i++ )
	{
		if( mod_animreq[i].mod == mod && mod_animreq[i].seq == seq )
			return;
	}

	mod_animreq[mod_numanimreq].mod = mod;
	mod_animreq[mod_numanimreq].seq = seq;
	mod_numanimreq++;
}

// it's in memory: the sequence plays it
static void Mod_AnimLoaded( model_t *mod, int seq, byte *alloc, byte *data )
{
	mod_anims_t *a = MOD_ANIMS( mod );
	studiohdr_t *hdr = mod->cache.data;
	mstudioseqdesc_t *pseq = (mstudioseqdesc_t *)((byte *)hdr + hdr->seqindex ) + seq;

	// the Media Engine reads it from memory
	sceKernelDcacheWritebackRange( data, a->seq[seq].size );
	a->seq[seq].alloc = alloc;
	a->seq[seq].data = data;
	a->loaded += a->seq[seq].size;
	pseq->animindex = (int32_t)( data - (byte *)hdr );
	sceKernelDcacheWritebackRange( pseq, sizeof( *pseq ));
	Con_Reportf( "%s: %s loaded, %d KB\n", mod->name, pseq->label, ( a->seq[seq].size + 1023 ) >> 10 );
}

static byte *Mod_AnimAlloc( model_t *mod, int size )
{
	byte *p;

	Mem_SetSoftFail( true );
	p = Mem_Malloc( mod->mempool, size + 128 );
	if( Mem_SetSoftFail( false ))
		return NULL;

	return p;
}

// in an archive: here and now
static void Mod_AnimLoadNow( model_t *mod, int seq )
{
	const mod_seqanim_t *s = &MOD_ANIMS( mod )->seq[seq];
	file_t *f = FS_Open( mod->name, "rb", false );
	byte *alloc;

	if( !f )
		return;

	if(( alloc = Mod_AnimAlloc( mod, s->size )))
	{
		if( FS_Seek( f, s->ofs, SEEK_SET ) >= 0 && FS_Read( f, MOD_ANIM_ALIGNED( alloc ), s->size ) == s->size )
			Mod_AnimLoaded( mod, seq, alloc, MOD_ANIM_ALIGNED( alloc ));
		else Mem_Free( alloc );
	}
	FS_Close( f );
}

static void Mod_AnimCancel( void )
{
	PSP_AioReset( PSP_AIO_ANIMS );
	if( mod_animio.alloc )
		Mem_Free( mod_animio.alloc );
	memset( &mod_animio, 0, sizeof( mod_animio ));
}

/*
==================
Mod_AnimsForget

the model's memory is freed
==================
*/
void Mod_AnimsForget( model_t *mod )
{
	if( mod_animio.mod == mod )
		Mod_AnimCancel();

	for( int i = 0; i < mod_numanimreq; i++ )
	{
		if( mod_animreq[i].mod == mod )
		{
			memmove( &mod_animreq[i], &mod_animreq[i + 1], ( mod_numanimreq - i - 1 ) * sizeof( mod_animreq[0] ));
			mod_numanimreq--;
			i--;
		}
	}

	mod->texinfo = NULL;
}

// back to the default pose
static size_t Mod_AnimFree( model_t *mod, int seq )
{
	mod_anims_t *a = MOD_ANIMS( mod );
	studiohdr_t *hdr = mod->cache.data;
	mstudioseqdesc_t *pseq = (mstudioseqdesc_t *)((byte *)hdr + hdr->seqindex ) + seq;
	const size_t size = a->seq[seq].size;

	pseq->animindex = (int32_t)( a->bind - (byte *)hdr );
	sceKernelDcacheWritebackRange( pseq, sizeof( *pseq )); // before the Media Engine reads it again
	Mem_Free( a->seq[seq].alloc );
	a->seq[seq].alloc = a->seq[seq].data = NULL;
	a->loaded -= size;
	return size;
}

/*
==================
Mod_FreeIdleAnims

the sequences no entity played for idle seconds: bytes freed
==================
*/
size_t Mod_FreeIdleAnims( float idle )
{
	const float before = host.realtime - idle;
	qboolean waited = false;
	size_t freed = 0;
	model_t *mod;

	for( int i = 0; ( mod = Mod_PSPKnown( i )); i++ )
	{
		mod_anims_t *a;

		if( mod->type != mod_studio || !mod->cache.data || !( a = MOD_ANIMS( mod )) || !a->loaded )
			continue;

		for( int j = 0; j < a->numseq; j++ )
		{
			if( !a->seq[j].data || a->seq[j].used >= before )
				continue;

			// the Media Engine may still read it
			if( !waited )
			{
				PSP_MeWait();
				waited = true;
			}
			freed += Mod_AnimFree( mod, j );
		}
	}

	return freed;
}

/*
==================
Mod_LoadAnims

between two frames: the sequences that were asked for are read in the background
==================
*/
void Mod_LoadAnims( void )
{
	model_t *mod = mod_animio.mod;

	if( host.realtime > mod_animcheck + 1.0 || host.realtime < mod_animcheck )
	{
		mod_animcheck = host.realtime;
		Mod_FreeIdleAnims( MOD_ANIM_IDLE );
	}

	if( !mod )
	{
		string diskpath;
		int seq = -1;

		while( !mod && mod_numanimreq > 0 )
		{
			mod = mod_animreq[0].mod;
			seq = mod_animreq[0].seq;
			mod_numanimreq--;
			memmove( mod_animreq, mod_animreq + 1, mod_numanimreq * sizeof( mod_animreq[0] ));

			if( !Mod_AnimsUsable( mod, seq ) || MOD_ANIMS( mod )->seq[seq].data )
				mod = NULL;
		}

		if( !mod )
			return;

		if( !g_fsapi.GetFullDiskPath( diskpath, sizeof( diskpath ), mod->name, false ) || !PSP_AioOpen( PSP_AIO_ANIMS, diskpath ))
		{
			Mod_AnimLoadNow( mod, seq );
			return;
		}

		mod_animio.mod = mod;
		mod_animio.seq = seq;
		return;
	}

	const mod_seqanim_t *s = &MOD_ANIMS( mod )->seq[mod_animio.seq];

	switch( PSP_AioState( PSP_AIO_ANIMS ))
	{
	case PSP_AIO_OPEN:
		if( PSP_AioSize( PSP_AIO_ANIMS ) < s->ofs + s->size )
		{
			Con_Reportf( S_WARN "%s: the file is %d bytes, not what it was\n", mod->name, PSP_AioSize( PSP_AIO_ANIMS ));
			break;
		}
		if( !( mod_animio.alloc = Mod_AnimAlloc( mod, s->size )) && Mod_FreeIdleAnims( 1.0f ))
			mod_animio.alloc = Mod_AnimAlloc( mod, s->size );
		if( !mod_animio.alloc )
			break; // asked for again while it's played
		PSP_AioReadRange( PSP_AIO_ANIMS, MOD_ANIM_ALIGNED( mod_animio.alloc ), s->ofs, s->size );
		return;
	case PSP_AIO_DONE:
		Mod_AnimLoaded( mod, mod_animio.seq, mod_animio.alloc, MOD_ANIM_ALIGNED( mod_animio.alloc ));
		mod_animio.alloc = NULL;
		break;
	case PSP_AIO_FAILED:
		Con_Reportf( S_WARN "%s: can't read sequence %d\n", mod->name, mod_animio.seq );
		break;
	default:
		return;
	}

	Mod_AnimCancel();
}

/*
==================
Mod_AnimsInfo_f

psp_anims: what is loaded
==================
*/
void Mod_AnimsInfo_f( void )
{
	size_t total = 0;
	int seqs = 0;
	model_t *mod;

	for( int i = 0; ( mod = Mod_PSPKnown( i )); i++ )
	{
		const mod_anims_t *a;
		int n = 0;

		if( mod->type != mod_studio || !mod->cache.data || !( a = MOD_ANIMS( mod )))
			continue;

		for( int j = 0; j < a->numseq; j++ )
			n += a->seq[j].data != NULL;
		if( n )
			Con_Printf( "%s: %d of %d sequences, %d KB\n", mod->name, n, a->numseq, (int)( a->loaded >> 10 ));
		total += a->loaded;
		seqs += n;
	}

	Con_Printf( "animations: %d sequences loaded, %d KB; %d asked for, reading %s\n", seqs, (int)( total >> 10 ), mod_numanimreq,
		mod_animio.mod ? va( "%s %d (state %d)", mod_animio.mod->name, mod_animio.seq, PSP_AioState( PSP_AIO_ANIMS )) : "nothing" );
}
