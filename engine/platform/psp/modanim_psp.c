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
block is made without it (Mod_StudioSplitAnims), which is a smaller block to find in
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
typedef void ( *mod_ofsfunc_t )( int32_t *ofs, void *ctx );

#define IN_FILE( ofs, size ) ( (size_t)( ofs ) <= length && (size_t)( size ) <= length - (size_t)( ofs ))

/*
every field that is an offset into the file, but the sequences' animindex: the header's
first, then those of the arrays it points at (with the header as it is after func)
*/
static qboolean Mod_StudioOffsets( studiohdr_t *hdr, size_t length, mod_ofsfunc_t func, void *ctx )
{
	func( &hdr->boneindex, ctx );
	func( &hdr->bonecontrollerindex, ctx );
	func( &hdr->hitboxindex, ctx );
	func( &hdr->seqindex, ctx );
	func( &hdr->seqgroupindex, ctx );
	func( &hdr->textureindex, ctx );
	func( &hdr->texturedataindex, ctx );
	func( &hdr->skinindex, ctx );
	func( &hdr->bodypartindex, ctx );
	func( &hdr->attachmentindex, ctx );
	func( &hdr->unused, ctx );	// soundindex
	func( &hdr->unused3, ctx );	// soundgroupindex
	func( &hdr->transitionindex, ctx );

	if( hdr->numseq < 0 || !IN_FILE( hdr->seqindex, (size_t)hdr->numseq * sizeof( mstudioseqdesc_t )))
		return false;

	for( int i = 0; i < hdr->numseq; i++ )
	{
		mstudioseqdesc_t *seq = (mstudioseqdesc_t *)((byte *)hdr + hdr->seqindex ) + i;

		func( &seq->eventindex, ctx );
		func( &seq->iklockindex, ctx );	// pivotindex
		func( &seq->autolayerindex, ctx );	// automoveposindex
		func( &seq->keyvalueindex, ctx );	// automoveangleindex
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

		func( &part->modelindex, ctx );
		if( part->nummodels < 0 || !IN_FILE( part->modelindex, (size_t)part->nummodels * sizeof( mstudiomodel_t )))
			return false;

		for( int j = 0; j < part->nummodels; j++ )
		{
			mstudiomodel_t *m = (mstudiomodel_t *)((byte *)hdr + part->modelindex ) + j;

			func( &m->meshindex, ctx );
			func( &m->vertinfoindex, ctx );
			func( &m->vertindex, ctx );
			func( &m->norminfoindex, ctx );
			func( &m->normindex, ctx );
			func( &m->blendvertinfoindex, ctx );	// numgroups
			func( &m->blendnorminfoindex, ctx );	// groupindex
			if( m->nummesh < 0 || !IN_FILE( m->meshindex, (size_t)m->nummesh * sizeof( mstudiomesh_t )))
				return false;

			for( int k = 0; k < m->nummesh; k++ )
			{
				mstudiomesh_t *mesh = (mstudiomesh_t *)((byte *)hdr + m->meshindex ) + k;

				func( &mesh->triindex, ctx );
				func( &mesh->unused, ctx );	// normindex
			}
		}
	}

	return true;
}

typedef struct
{
	int32_t	a0, a1;	// the animations
	qboolean	bad;
} mod_animspan_t;

// a1: the first thing after a0
static void Mod_StudioNextOffset( int32_t *ofs, void *ctx )
{
	mod_animspan_t *s = ctx;

	// == a0: an empty array's
	if( *ofs > s->a0 && *ofs < s->a1 )
		s->a1 = *ofs;
}

static void Mod_StudioRebaseOffset( int32_t *ofs, void *ctx )
{
	mod_animspan_t *s = ctx;

	if( *ofs >= s->a1 )
		*ofs -= s->a1 - s->a0;
	else if( *ofs > s->a0 )
		s->bad = true;
}

static qboolean Mod_StudioArrayBelow( int32_t index, int count, size_t size, int32_t a0 )
{
	return count <= 0 || index >= a0 || (size_t)index + (size_t)count * size <= (size_t)a0;
}

// the region of the first length bytes of the file that has the model's own animations
static qboolean Mod_StudioAnimSpan( const studiohdr_t *hdr, size_t length, mod_animspan_t *s )
{
	memset( s, 0, sizeof( *s ));
	if( length < sizeof( *hdr ) || hdr->ident != IDSTUDIOHEADER || hdr->version != STUDIO_VERSION || hdr->studiohdr2index != 0 )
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

/*
==================
Mod_StudioAnimBytes

of the first length bytes of the file (its part without pixels): the animations
that stay on the stick
==================
*/
size_t Mod_StudioAnimBytes( const studiohdr_t *hdr, size_t length )
{
	mod_animspan_t s;

	return Mod_StudioAnimSpan( hdr, length, &s ) ? (size_t)( s.a1 - s.a0 ) : 0;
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

/*
==================
Mod_StudioSplitAnims

the model's block from the first length bytes of the file, without the animations:
NULL when it can't be done, then it's all of them. The animations point into the
file until Mod_StudioAnimsDetach
==================
*/
void *Mod_StudioSplitAnims( model_t *mod, const byte *file, size_t length )
{
	const studiohdr_t *fhdr = (const studiohdr_t *)file;
	mod_animspan_t s;
	int maxblends = 1;

	// a weapon in view would start its draw in the default pose; theirs are small
	if( !Q_strnicmp( COM_FileWithoutPath( mod->name ), "v_", 2 ))
		return NULL;

	if( !Mod_StudioAnimSpan( fhdr, length, &s ))
		return NULL;

	const mstudioseqdesc_t *fseq = (const mstudioseqdesc_t *)( file + fhdr->seqindex );
	mod_anims_t *a = Mem_Calloc( mod->mempool, sizeof( *a ) + fhdr->numseq * sizeof( a->seq[0] ));

	a->numseq = fhdr->numseq;

	// each sequence's part: up to the next one's, or the end
	for( int i = 0; i < fhdr->numseq; i++ )
	{
		int end = s.a1;

		if( fseq[i].seqgroup != 0 || fseq[i].animindex == 0 )
			continue;

		maxblends = Q_max( maxblends, fseq[i].numblends );
		for( int j = 0; j < fhdr->numseq; j++ )
		{
			if( fseq[j].seqgroup == 0 && fseq[j].animindex > fseq[i].animindex && fseq[j].animindex < end )
				end = fseq[j].animindex;
		}

		if( fseq[i].numblends < 1 || fseq[i].numblends > 16 || fseq[i].numframes < 0 || ( fseq[i].animindex & 1 )
			|| !Mod_StudioAnimInside( file + fseq[i].animindex, file + end, fhdr->numbones, fseq[i].numblends, fseq[i].numframes ))
		{
			Con_Reportf( S_WARN "%s: sequence %s has its animation elsewhere, all stay\n", mod->name, fseq[i].label );
			Mem_Free( a );
			return NULL;
		}

		a->seq[i].ofs = fseq[i].animindex;
		a->seq[i].size = end - fseq[i].animindex;
	}

	byte *block = Mem_Malloc( mod->mempool, length - ( s.a1 - s.a0 ));
	studiohdr_t *hdr = (studiohdr_t *)block;

	memcpy( block, file, s.a0 );
	memcpy( block + s.a0, file + s.a1, length - s.a1 );

	s.bad = false;
	if( !Mod_StudioOffsets( hdr, length - ( s.a1 - s.a0 ), Mod_StudioRebaseOffset, &s ) || s.bad )
	{
		Con_Reportf( S_WARN "%s: can't take its animations out\n", mod->name );
		Mem_Free( block );
		Mem_Free( a );
		return NULL;
	}

	mstudioseqdesc_t *seq = (mstudioseqdesc_t *)( block + hdr->seqindex );
	for( int i = 0; i < hdr->numseq; i++ )
	{
		if( a->seq[i].size )
			seq[i].animindex = (int32_t)(( file + a->seq[i].ofs ) - block );
	}

	a->bind = Mem_Calloc( mod->mempool, maxblends * hdr->numbones * sizeof( mstudioanim_t ));
	mod->texinfo = (mtexinfo_t *)a;
	Con_Reportf( "%s: %d KB of animations stay on the stick\n", mod->name, ( s.a1 - s.a0 ) >> 10 );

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
	if( !mod || !Mod_AnimsUsable( mod, seq ))
		return;

	mod_seqanim_t *s = &MOD_ANIMS( mod )->seq[seq];

	s->used = host.realtime;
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
