/*
s_load.c - sounds managment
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
#include "client.h"
#include "sound.h"
#if XASH_PSP
#include "platform/psp/sndcache_psp.h"
#include <unistd.h>

CVAR_DEFINE_AUTO( s_adpcm, "1", FCVAR_ARCHIVE, "keep mono sounds as IMA ADPCM, a quarter of 16 bit (sounds loaded from then on)" );
CVAR_DEFINE_AUTO( s_streamsize, "256", FCVAR_ARCHIVE, "WAV files bigger than this many KB play from the memory stick (0 = none)" );
#endif

// during registration it is possible to have more sounds
// than could actually be referenced during gameplay,
// because we don't want to free anything until we are
// sure we won't need it.
#define MAX_SFX      8192
#define MAX_SFX_HASH (MAX_SFX/4)

static int      s_numSfx = 0;

// in chunks, they stay where they are. Most maps have a few hundred
#define SFX_CHUNK_BITS 7
#define SFX_CHUNK_SIZE ( 1 << SFX_CHUNK_BITS )
static sfx_t    s_firstSfx[SFX_CHUNK_SIZE];
static sfx_t    *s_sfxChunks[MAX_SFX >> SFX_CHUNK_BITS] = { s_firstSfx };

static sfx_t    *s_sfxHashList[MAX_SFX_HASH];
static qboolean s_registering = false;

#define SENTENCE_INDEX -99999 // unique sentence index
static string   s_sentenceImmediateName;	// keep dummy sentence name

static inline sfx_t *S_KnownSfx( int i )
{
	return &s_sfxChunks[i >> SFX_CHUNK_BITS][i & ( SFX_CHUNK_SIZE - 1 )];
}

static int S_SfxIndex( const sfx_t *sfx )
{
	for( int i = 0; i < ARRAYSIZE( s_sfxChunks ) && s_sfxChunks[i]; i++ )
	{
		if( sfx >= s_sfxChunks[i] && sfx < s_sfxChunks[i] + SFX_CHUNK_SIZE )
			return ( i << SFX_CHUNK_BITS ) + ( sfx - s_sfxChunks[i] );
	}

	return -1;
}

/*
=================
S_SoundList_f
=================
*/
void S_SoundList_f( void )
{
	sfx_t	*sfx;
	int	i, totalSfx = 0;
	int	totalSize = 0;

	for( i = 0; i < s_numSfx; i++ )
	{
		sfx = S_KnownSfx( i );
		if( !sfx->name[0] )
			continue;

		wavdata_t *sc = sfx->cache;
		if( sc )
		{
			totalSize += sc->size;

			if( FBitSet( sc->flags, SOUND_LOOPED ))
				Con_Printf( "L" );
			else
				Con_Printf( " " );

			if( sfx->name[0] == '*' || !Q_strncmp( sfx->name, DEFAULT_SOUNDPATH, sizeof( DEFAULT_SOUNDPATH ) - 1 ))
				Con_Printf( " (%2db) %s : %s\n", sc->width * 8, Q_memprint( sc->size ), sfx->name );
			else Con_Printf( " (%2db) %s : " DEFAULT_SOUNDPATH "%s\n", sc->width * 8, Q_memprint( sc->size ), sfx->name );
			totalSfx++;
		}
	}

	Con_Printf( "-------------------------------------------\n" );
	Con_Printf( "%i total sounds\n", totalSfx );
	Con_Printf( "%s total memory\n", Q_memprint( totalSize ));
	Con_Printf( "\n" );
}

/*
=================
S_CreateDefaultSound
=================
*/
static wavdata_t *S_CreateDefaultSound( void )
{
	uint samples = SOUND_DMA_SPEED;
	uint channels = 1;
	uint width = 2;
	size_t size = samples * width * channels;

	wavdata_t *sc = Mem_Calloc( sndpool, sizeof( wavdata_t ) + size );

	sc->width = width;
	sc->channels = channels;
	sc->rate = SOUND_DMA_SPEED;
	sc->samples = samples;
	sc->size = size;

	return sc;
}

static wavdata_t *S_ProcessSound( wavdata_t *sc )
{
#if XASH_PSP
	if( sc->type == WF_PSPSTREAM )
		return sc; // the mixer steps through any rate
#endif
	if( sc->rate < SOUND_11k ) // some bad sounds
		Sound_Process( &sc, SOUND_11k, sc->width, sc->channels, SOUND_RESAMPLE );
	else if( sc->rate > SOUND_11k && sc->rate < SOUND_22k ) // some bad sounds
		Sound_Process( &sc, SOUND_22k, sc->width, sc->channels, SOUND_RESAMPLE );
	else if( sc->rate > SOUND_22k && sc->rate != SOUND_44k ) // some bad sounds
		Sound_Process( &sc, SOUND_44k, sc->width, sc->channels, SOUND_RESAMPLE );

#if XASH_PSP
	if( s_adpcm.value && sc->type == WF_PCMDATA && sc->channels == 1 )
	{
		wavdata_t *adpcm = S_AdpcmEncode( sc, host.soundpool ); // the map heap

		// or it stays PCM
		if( adpcm )
		{
			FS_FreeSound( sc );
			sc = adpcm;
		}
	}
#endif

	return sc;
}

#if XASH_PSP
/*
=============================================================================

the heap may be almost full in a big map: sounds leave S_RESERVE of it alone, the
ones nobody hears go first, then the models nobody sees. A sound that doesn't fit is
tried again later, not every time it's played.

S_RESERVE is the room models leave too (MOD_MARGIN): with less, sounds took what
models couldn't get back (they keep S_KEEP_CACHED of sounds), and models that are
seen didn't load. Before sounds could free models, a map full of them had no room
for a new sound: the pistol stayed silent.

=============================================================================
*/
#define S_RESERVE		( 1536 * 1024 )
#define S_DENY_TIME		5.0f
#define S_MAX_DENIED	16

static struct
{
	const sfx_t	*sfx;
	double	time;
} s_denied[S_MAX_DENIED];
static uint s_numdenied;

static qboolean S_IsDenied( const sfx_t *sfx )
{
	for( int i = 0; i < S_MAX_DENIED; i++ )
	{
		if( s_denied[i].sfx == sfx && s_denied[i].time > host.realtime && s_denied[i].time < host.realtime + S_DENY_TIME * 2 )
			return true;
	}

	return false;
}

static void S_Deny( const sfx_t *sfx )
{
	Con_Reportf( "%s: no memory for now\n", sfx->name );
	s_denied[s_numdenied % S_MAX_DENIED].sfx = sfx;
	s_denied[s_numdenied % S_MAX_DENIED].time = host.realtime + S_DENY_TIME;
	s_numdenied++;
}

// is it played? Not the ambient ones that are too far away to be heard
static qboolean S_SoundUsed( const sfx_t *sfx )
{
	for( int i = 0; i < snd.total_channels; i++ )
	{
		const channel_t *ch = &snd.channels[i];

		if( ch->words )
		{
			for( const voxword_t *word = ch->words; word->sfx; word++ )
			{
				if( word->sfx == sfx )
					return true;
			}
		}

		if( ch->sfx == sfx && ( ch->words || ch->entchannel != CHAN_STATIC || ch->leftvol >= 8 || ch->rightvol >= 8 ))
			return true;
	}

	return false;
}

/*
=================
S_FreeIdleSound

the largest sound that isn't played, false if there is none or the loaded
sounds take less than S_KEEP_CACHED: freeing small ones hardly helps, and they
come back from the stick with a hitch the next time they're played. all: also
then, the game ends without the memory
=================
*/
#define S_KEEP_CACHED	( 2 * 1024 * 1024 )

qboolean S_FreeIdleSound( qboolean all )
{
	sfx_t *best = NULL;
	size_t cached = 0;

	for( int i = 1; i < s_numSfx; i++ )
	{
		const sfx_t *sfx = S_KnownSfx( i );

		if( sfx->cache && sfx->name[0] )
			cached += sfx->cache->size;
	}

	if( !all && cached < S_KEEP_CACHED )
		return false;

	for( int i = 1; i < s_numSfx; i++ )
	{
		sfx_t *sfx = S_KnownSfx( i );

		if( !sfx->cache || !sfx->name[0] || ( best && sfx->cache->size <= best->cache->size ) || S_SoundUsed( sfx ))
			continue;
		best = sfx;
	}

	if( !best )
		return false;

	Con_Reportf( "%s: freed, %s\n", best->name, Q_memprint( best->cache->size ));
	S_PaintSync(); // the Media Engine may be mixing it
	FS_FreeSound( best->cache );
	best->cache = NULL;

	for( int i = 0; i < snd.total_channels; i++ )
	{
		channel_t *ch = &snd.channels[i];

		if( ch->sfx == best )
			SetBits( ch->flags, FL_CHAN_PENDING ); // see S_MixNormalChannelsToRoombuffer
	}

	return true;
}

static qboolean S_MakeRoom( size_t size )
{
	while( PSP_HeapFree() < size + S_RESERVE || !PSP_HeapHasBlock( size + 4096 ))
	{
		if( !S_FreeIdleSound( false ) && !Mod_FreeIdleModel( ))
			return false;
	}

	return true;
}
#endif

/*
=================
S_LoadSound
=================
*/
wavdata_t *S_LoadSound( sfx_t *sfx )
{
	wavdata_t	*sc = NULL;

	if( !sfx ) return NULL;

	// see if still in memory
	if( sfx->cache )
		return sfx->cache;

	if( COM_StringEmptyOrNULL( sfx->name ))
		return NULL;

#if XASH_PSP
	if( cls.state == ca_active && Q_stricmp( sfx->name, "*default" ))
	{
		if( S_IsDenied( sfx ))
			return NULL;

		// its size isn't known yet
		if( !S_MakeRoom( 128 * 1024 ))
		{
			S_Deny( sfx );
			return NULL;
		}
	}
#endif

	// load it from disk
	if( Q_stricmp( sfx->name, "*default" ))
	{
		// load it from disk
		if( s_warn_late_precache.value > 0 && cls.state == ca_active )
			Con_Printf( S_WARN "%s: late precache of %s\n", __func__, sfx->name );

#if XASH_PSP
		// sounds load on first use (see S_EndRegistration), when the heap may
		// be full: skip the sound then instead of stopping the game, it's
		// tried again next time it plays
		Mem_SetSoftFail( true );
#endif
		if( sfx->name[0] == '*' )
			sc = FS_LoadSound( sfx->name + 1, NULL, 0 );
		else
			sc = FS_LoadSound( sfx->name, NULL, 0 );
#if XASH_PSP
		if( Mem_SetSoftFail( false ) && !sc )
		{
			S_Deny( sfx );
			return NULL;
		}
#endif
	}

	if( !sc ) sc = S_CreateDefaultSound();

	sfx->cache = S_ProcessSound( sc );

	return sfx->cache;
}

#if XASH_PSP
/*
=============================================================================

Sounds load when they're first played (S_EndRegistration), and most of the
~40 ms that takes is the memory stick looking for the file. So in a game they're
requested: a thread reads the file, their channels wait for it.

=============================================================================
*/
#define S_LOAD_QUEUE	64	// a power of 2

// cache lines of its own: the stick's driver drops them from the cache while the main thread
// runs, what it wrote next to the buffer would be lost
#define S_LOAD_ALIGNED( p )	((byte *)(((uintptr_t)( p ) + 63 ) & ~63 ))

CVAR_DEFINE_AUTO( s_async, "1", FCVAR_ARCHIVE, "load sounds in the background" );

static struct
{
	struct
	{
		sfx_t	*sfx;
		char	name[MAX_QPATH];	// it may be another sound's by then
	} queue[S_LOAD_QUEUE];
	uint	head, tail;
	byte	*buffer;
	string	path;	// of the one being read, as FS_LoadSound wants it
	char	fullpath[256];	// for the stream thread
	qboolean	probing;	// only the ends of a big WAV file are read
	qboolean	nostream;	// it can't be streamed: all of it
} s_loadq;

qboolean S_SoundPending( const sfx_t *sfx )
{
	for( uint i = s_loadq.head; i != s_loadq.tail; i++ )
	{
		if( s_loadq.queue[i % S_LOAD_QUEUE].sfx == sfx )
			return true;
	}

	return false;
}

// true: it's on its way. False: it's there, or S_LoadSound it
qboolean S_RequestSound( sfx_t *sfx )
{
	if( !sfx || sfx->cache )
		return false;

	if( S_SoundPending( sfx ))
		return true;

	if( S_IsDenied( sfx ))
		return false;

	if( !s_async.value || cls.state != ca_active || s_registering
		|| s_loadq.tail - s_loadq.head >= S_LOAD_QUEUE || COM_StringEmpty( sfx->name ) || sfx->name[0] == '!' || !Q_stricmp( sfx->name, "*default" ))
		return false;

	s_loadq.queue[s_loadq.tail % S_LOAD_QUEUE].sfx = sfx;
	Q_strncpy( s_loadq.queue[s_loadq.tail % S_LOAD_QUEUE].name, sfx->name, sizeof( s_loadq.queue[0].name ));
	s_loadq.tail++;
	return true;
}

// the sounds they're for go, or the files; and the streams
static void S_LoadCancel( void )
{
	PSP_AioReset( PSP_AIO_SOUNDS );
	if( s_loadq.buffer )
		Mem_Free( s_loadq.buffer );
	s_loadq.buffer = NULL;
	s_loadq.head = s_loadq.tail = 0;
	s_loadq.probing = s_loadq.nostream = false;

	for( int i = 0; snd.channels && i < snd.max_channels; i++ )
	{
		channel_t *ch = &snd.channels[i];

		// from the start again, if they play on
		if( ch->engine_reserved[0] )
		{
			S_StreamClose( (s_stream_t *)ch->engine_reserved[0] );
			ch->engine_reserved[0] = 0;
			ch->sample = 0.0;
		}
	}
	S_StreamShutdown();
}

/*
=================
S_FreeAllSoundData

before a new map is loaded: the sounds of the last ones come back from the stick
when they're played again. Kept, they split the heap the map loads into (a long
session left 2.3 MB of them between its free blocks)
=================
*/
size_t S_FreeAllSoundData( void )
{
	size_t freed = 0;

	if( !snd.initialized )
		return 0;

	S_StopAllSounds( true );
	S_LoadCancel();
	S_PaintSync(); // the Media Engine may be mixing them

	for( int i = 1; i < s_numSfx; i++ )
	{
		sfx_t *sfx = S_KnownSfx( i );

		if( !sfx->cache || !sfx->name[0] )
			continue;

		freed += sfx->cache->size;
		FS_FreeSound( sfx->cache );
		sfx->cache = NULL;
	}
	vox_kept_bytes = 0;

	return freed;
}

// the next one in the queue
static void S_LoadNext( void )
{
	PSP_AioReset( PSP_AIO_SOUNDS );
	if( s_loadq.buffer )
		Mem_Free( s_loadq.buffer );
	s_loadq.buffer = NULL;
	s_loadq.probing = s_loadq.nostream = false;
	s_loadq.head++;
}

// the same one again, all of it this time
static void S_LoadAgain( void )
{
	PSP_AioReset( PSP_AIO_SOUNDS );
	if( s_loadq.buffer )
		Mem_Free( s_loadq.buffer );
	s_loadq.buffer = NULL;
	s_loadq.probing = false;
	s_loadq.nostream = true;
}

// big WAV files are streamed
static qboolean S_StreamIt( const char *path, int size )
{
	return s_streamsize.value > 0 && size > s_streamsize.value * 1024 && size > S_STREAM_HEAD + S_STREAM_TAIL
		&& !Q_stricmp( COM_FileExtension( path ), "wav" );
}

// a file of the sound on the stick
static qboolean S_LoadPath( const char *name, string diskpath )
{
	static const char *const exts[] = { "wav", "mp3" };
	const char *ext = COM_FileExtension( name );

	if( name[0] == '*' )
		name++;

	for( int i = 0; i < ARRAYSIZE( exts ); i++ )
	{
		const qboolean has = !Q_stricmp( ext, exts[i] );

		// another extension is part of the name
		if( !has && ( !Q_stricmp( ext, "wav" ) || !Q_stricmp( ext, "mp3" )))
			continue;

		if( Q_snprintf( s_loadq.path, sizeof( s_loadq.path ), has ? "%s%s" : "%s%s.%s", DEFAULT_SOUNDPATH, name, exts[i] ) < 0 )
			return false;

		if( g_fsapi.GetFullDiskPath( diskpath, sizeof( string ), s_loadq.path, false ))
			return true;
	}

	return false;
}

// once a frame
void S_LoadThink( void )
{
	string diskpath;

	S_StreamThink();

	if( s_loadq.head == s_loadq.tail )
		return;

	sfx_t *sfx = s_loadq.queue[s_loadq.head % S_LOAD_QUEUE].sfx;
	const qboolean wanted = !sfx->cache && !Q_strcmp( sfx->name, s_loadq.queue[s_loadq.head % S_LOAD_QUEUE].name );

	switch( PSP_AioState( PSP_AIO_SOUNDS ))
	{
	case PSP_AIO_IDLE:
		if( !wanted )
		{
			S_LoadNext();
			return;
		}

		// in an archive, or not there
		if( !S_LoadPath( sfx->name, diskpath ) || !PSP_AioOpen( PSP_AIO_SOUNDS, diskpath ))
		{
			s_loadq.head++;
			s_loadq.nostream = false;
			S_LoadSound( sfx );
			return;
		}

		// the way the AIO thread opens it, the stream thread too
		{
			char cwd[MAX_SYSPATH];

			if( !Q_strchr( diskpath, ':' ) && getcwd( cwd, sizeof( cwd )))
				Q_snprintf( s_loadq.fullpath, sizeof( s_loadq.fullpath ), "%s/%s", cwd, diskpath );
			else Q_strncpy( s_loadq.fullpath, diskpath, sizeof( s_loadq.fullpath ));
		}
		return;
	case PSP_AIO_OPEN:
		// only the header: the samples stay on the stick
		if( wanted && !s_loadq.nostream && S_StreamIt( s_loadq.path, PSP_AioSize( PSP_AIO_SOUNDS )))
		{
			Mem_SetSoftFail( true );
			s_loadq.buffer = Mem_Malloc( host.volatilepool, S_STREAM_HEAD + S_STREAM_TAIL + 192 );
			Mem_SetSoftFail( false );

			if( s_loadq.buffer )
			{
				s_loadq.probing = true;
				PSP_AioReadEnds( PSP_AIO_SOUNDS, S_LOAD_ALIGNED( s_loadq.buffer ), S_STREAM_HEAD, S_STREAM_TAIL );
				return;
			}
		}

		Mem_SetSoftFail( true );
		// the file in P5 RAM, if it fits there
		if( wanted && PSP_AioSize( PSP_AIO_SOUNDS ) > 0 )
		{
			if( S_MakeRoom( PSP_AioSize( PSP_AIO_SOUNDS )))
				s_loadq.buffer = Mem_Malloc( host.volatilepool, PSP_AioSize( PSP_AIO_SOUNDS ) + 128 );
			if( !s_loadq.buffer )
				S_Deny( sfx );
		}
		Mem_SetSoftFail( false );

		if( s_loadq.buffer )
		{
			PSP_AioRead( PSP_AIO_SOUNDS, S_LOAD_ALIGNED( s_loadq.buffer ));
			return;
		}
		break; // no memory, no sound this time
	case PSP_AIO_DONE:
		if( wanted && s_loadq.probing )
		{
			const byte *head = S_LOAD_ALIGNED( s_loadq.buffer );
			wavdata_t *sc = S_StreamProbe( s_loadq.fullpath, head, S_STREAM_HEAD,
				head + (( S_STREAM_HEAD + 63 ) & ~63 ), S_STREAM_TAIL, PSP_AioSize( PSP_AIO_SOUNDS ), host.soundpool );

			if( !sc )
			{
				S_LoadAgain();
				return;
			}

			Con_Reportf( "%s: streamed, %s\n", sfx->name, Q_memprint( PSP_AioSize( PSP_AIO_SOUNDS )));
			sfx->cache = sc;
		}
		else if( wanted )
		{
			string name;
			wavdata_t *sc;

			Q_snprintf( name, sizeof( name ), "#%s", s_loadq.path );
			Mem_SetSoftFail( true );
			sc = FS_LoadSound( name, S_LOAD_ALIGNED( s_loadq.buffer ), PSP_AioSize( PSP_AIO_SOUNDS ));
			if( !Mem_SetSoftFail( false ) || sc )
				sfx->cache = S_ProcessSound( sc ? sc : S_CreateDefaultSound( ));
			else S_Deny( sfx );
		}
		break;
	case PSP_AIO_FAILED:
		if( wanted && s_loadq.probing )
		{
			S_LoadAgain();
			return;
		}
		if( wanted )
			sfx->cache = S_ProcessSound( S_CreateDefaultSound( ));
		break;
	default:
		return;
	}

	S_LoadNext();
}
#endif

/*
==================
S_FindName

==================
*/
sfx_t *S_FindName( const char *pname, qboolean *pfInCache )
{
	sfx_t	*sfx;
	uint	i;
	string	name;

	if( COM_StringEmptyOrNULL( pname ) || !snd.initialized )
		return NULL;

	if( Q_strlen( pname ) >= sizeof( sfx->name ))
		return NULL;

	Q_strncpy( name, pname, sizeof( name ));
	COM_FixSlashes( name );

	// see if already loaded
	uint hash = COM_HashKey( name, MAX_SFX_HASH );
	for( sfx = s_sfxHashList[hash]; sfx; sfx = sfx->hashNext )
	{
		if( !Q_strcmp( sfx->name, name ))
		{
			if( pfInCache )
			{
				// indicate whether or not sound is currently in the cache.
				*pfInCache = ( sfx->cache != NULL ) ? true : false;
			}
			// prolonge registration
			sfx->servercount = cl.servercount;
			return sfx;
		}
	}

	// find a free sfx slot spot
	for( i = 0; i < s_numSfx; i++ )
		if( !S_KnownSfx( i )->name[0] ) break; // free spot

	if( i == s_numSfx )
	{
		if( s_numSfx == MAX_SFX )
			return NULL;
		if( !s_sfxChunks[i >> SFX_CHUNK_BITS] )
			s_sfxChunks[i >> SFX_CHUNK_BITS] = Mem_Calloc( host.mempool, sizeof( sfx_t ) * SFX_CHUNK_SIZE );
		s_numSfx++;
	}

	sfx = S_KnownSfx( i );
	memset( sfx, 0, sizeof( *sfx ));
	if( pfInCache ) *pfInCache = false;
	Q_strncpy( sfx->name, name, sizeof( sfx->name ));
	sfx->servercount = cl.servercount;
	sfx->hashValue = COM_HashKey( sfx->name, MAX_SFX_HASH );

	// link it in
	sfx->hashNext = s_sfxHashList[sfx->hashValue];
	s_sfxHashList[sfx->hashValue] = sfx;

	return sfx;
}

/*
==================
S_FreeSound
==================
*/
void S_FreeSound( sfx_t *sfx )
{
	if( !sfx || !sfx->name[0] )
		return;

	// de-link it from the hash tree
	sfx_t **prev = &s_sfxHashList[sfx->hashValue];
	while( 1 )
	{
		sfx_t *hashSfx = *prev;
		if( !hashSfx )
			break;

		if( hashSfx == sfx )
		{
			*prev = hashSfx->hashNext;
			break;
		}
		prev = &hashSfx->hashNext;
	}

	if( clgame.soundFuncs.pfnS_FreeSound )
	{
		clgame.soundFuncs.pfnS_FreeSound( sfx, S_SfxIndex( sfx ));
		return;
	}

#if XASH_PSP
	S_PaintSync(); // the Media Engine may be mixing it
#endif
	if( sfx->cache )
		FS_FreeSound( sfx->cache );
	memset( sfx, 0, sizeof( *sfx ));
}

/*
=====================
S_BeginRegistration

=====================
*/
void S_BeginRegistration( void )
{
	snd.have_ambient_sfx = false;

	// check for automatic ambient sounds
	for( int i = 0; i < NUM_AMBIENTS; i++ )
	{
		if( !GI->ambientsound[i][0] )
			continue;	// empty slot

		snd.ambient_sfx[i] = S_RegisterSound( GI->ambientsound[i] );
		if( snd.ambient_sfx[i] )
			snd.have_ambient_sfx = true; // allow auto-ambients
	}

	s_registering = true;
}

/*
=====================
S_EndRegistration

=====================
*/
void S_EndRegistration( void )
{
	sfx_t	*sfx;
	int	i;

	if( !s_registering || !snd.initialized )
		return;

#if XASH_PSP
	S_LoadCancel();
#endif

	// free any sounds not from this registration sequence
	for( i = 0; i < s_numSfx; i++ )
	{
		sfx = S_KnownSfx( i );
		if( !sfx->name[0] || !Q_stricmp( sfx->name, "*default" ))
			continue; // don't release default sound

		if( sfx->servercount != cl.servercount )
			S_FreeSound( sfx ); // don't need this sound
	}

#if XASH_PSP
	// list their directories now (dir.c): the first lookup in one takes ~40 ms
	for( i = 0; i < s_numSfx; i++ )
	{
		sfx = S_KnownSfx( i );
		string path;

		if( sfx->name[0] && sfx->name[0] != '!' && Q_snprintf( path, sizeof( path ), DEFAULT_SOUNDPATH "%s", sfx->name[0] == '*' ? sfx->name + 1 : sfx->name ) > 0 )
			g_fsapi.FileExists( path, false );
	}
	g_fsapi.FileExists( DEFAULT_SOUNDPATH "fvox/bell.wav", false );

	vox_kept_bytes = 0; // the sentence words kept by VOX_FreeWord went with the old map's sounds
#endif

#if !XASH_PSP
	// load everything in
	// (not on the PSP: big co-op maps precache hundreds of sounds, many never play,
	// they're loaded on first use instead)
	for( i = 0; i < s_numSfx; i++ )
	{
		sfx = S_KnownSfx( i );
		if( !sfx->name[0] )
			continue;
		S_LoadSound( sfx );
	}
#endif
	s_registering = false;
}

/*
==================
S_RegisterSound

==================
*/
sound_t S_RegisterSound( const char *name )
{
	sfx_t	*sfx;

	if( COM_StringEmptyOrNULL( name ) || !snd.initialized )
		return -1;

	if( S_TestSoundChar( name, '!' ))
	{
		Q_strncpy( s_sentenceImmediateName, name, sizeof( s_sentenceImmediateName ));
		return SENTENCE_INDEX;
	}

	// some stupid mappers used leading '/' or '\' in path to models or sounds
	if( name[0] == '/' || name[0] == '\\' ) name++;
	if( name[0] == '/' || name[0] == '\\' ) name++;

	sfx = S_FindName( name, NULL );
	if( !sfx ) return -1;

	sfx->servercount = cl.servercount;
	if( !s_registering && !S_RequestSound( sfx )) S_LoadSound( sfx );

	return S_SfxIndex( sfx );
}

sfx_t *S_GetSfxByHandle( sound_t handle )
{
	if( !snd.initialized )
		return NULL;

	// create new sfx
	if( handle == SENTENCE_INDEX )
		return S_FindName( s_sentenceImmediateName, NULL );

	if( handle < 0 || handle >= s_numSfx )
		return NULL;

	return S_KnownSfx( handle );
}

/*
=================
S_InitSounds
=================
*/
void S_InitSounds( void )
{
	// create unused 0-entry
	Q_strncpy( s_firstSfx->name, "*default", sizeof( s_firstSfx->name ));
	s_firstSfx->hashValue = COM_HashKey( s_firstSfx->name, MAX_SFX_HASH );
	s_firstSfx->hashNext = s_sfxHashList[s_firstSfx->hashValue];
	s_sfxHashList[s_firstSfx->hashValue] = s_firstSfx;
	s_firstSfx->cache = S_CreateDefaultSound();
	s_numSfx = 1;
}

/*
=================
S_FreeSounds
=================
*/
void S_FreeSounds( void )
{
	if( !snd.initialized )
		return;

	// stop all sounds
	S_StopAllSounds( true );

#if XASH_PSP
	S_LoadCancel();
#endif

	// free all sounds
	for( int i = 0; i < s_numSfx; i++ )
		S_FreeSound( S_KnownSfx( i ));


	for( int i = 0; i < ARRAYSIZE( s_sfxChunks ) && s_sfxChunks[i]; i++ )
		memset( s_sfxChunks[i], 0, sizeof( sfx_t ) * SFX_CHUNK_SIZE );
	memset( s_sfxHashList, 0, sizeof( s_sfxHashList ));

	s_numSfx = 0;
}
