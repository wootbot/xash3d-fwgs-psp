/*
sndcache_psp.c - PSP: compressed and streamed sounds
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

#include "common.h"
#include "sound.h"
#include "platform/platform.h"
#include "platform/psp/sndcache_psp.h"
#include <pspkernel.h>

/*
=============================================================================

IMA ADPCM

=============================================================================
*/
static const int16_t s_adpcm_steps[89] =
{
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
	50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
	253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
	1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
	3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
	12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static const int8_t s_adpcm_index[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

// the difference a code stands for, the same in the encoder and the decoder
static inline int S_AdpcmDiff( int step, int code )
{
	int diff = step >> 3;

	if( code & 4 ) diff += step;
	if( code & 2 ) diff += step >> 1;
	if( code & 1 ) diff += step >> 2;

	return code & 8 ? -diff : diff;
}

static inline int S_PcmSample( const wavdata_t *pcm, uint i )
{
	if( pcm->width == 1 )
		return ((const int8_t *)pcm->buffer )[i] * 256;
	return ((const int16_t *)pcm->buffer )[i];
}

// one block from pred and index on; the squared error, nib NULL: only that
static uint64_t S_AdpcmBlock( const wavdata_t *pcm, uint first, int *ppred, int *pindex, byte *nib )
{
	const uint n = pcm->samples;
	int pred = *ppred, index = *pindex;
	uint64_t err = 0;

	for( uint i = 0; i < S_ADPCM_BLOCK; i++ )
	{
		const int s = first + i < n ? S_PcmSample( pcm, first + i ) : pred;
		const int step = s_adpcm_steps[index];
		int diff = s - pred, code = 0;

		// midpoint reconstruction (step / 8 in S_AdpcmDiff): this is the nearest code
		if( diff < 0 )
		{
			code = 8;
			diff = -diff;
		}

		if( diff >= step )
		{
			code |= 4;
			diff -= step;
		}
		if( diff >= ( step >> 1 ))
		{
			code |= 2;
			diff -= step >> 1;
		}
		if( diff >= ( step >> 2 ))
			code |= 1;

		pred = bound( -32768, pred + S_AdpcmDiff( step, code ), 32767 );
		index = bound( 0, index + s_adpcm_index[code], 88 );
		if( !nib )
		{
			err += (int64_t)( s - pred ) * ( s - pred );
			continue;
		}

		if( i & 1 )
			nib[i >> 1] |= code << 4;
		else nib[i >> 1] = code;
	}

	*ppred = pred;
	*pindex = index;
	return err;
}

wavdata_t *S_AdpcmEncode( const wavdata_t *pcm, poolhandle_t pool )
{
	const uint n = pcm->samples;
	const uint blocks = ( n + S_ADPCM_BLOCK - 1 ) / S_ADPCM_BLOCK;
	const size_t size = (size_t)blocks * S_ADPCM_BLOCKBYTES;
	int pred = 0, index = 0;

	if( pcm->type != WF_PCMDATA || pcm->channels != 1 || ( pcm->width != 1 && pcm->width != 2 ) || !n )
		return NULL;

	Mem_SetSoftFail( true );
	wavdata_t *out = Mem_Malloc( pool, sizeof( *out ) + size );
	Mem_SetSoftFail( false );
	if( !out )
		return NULL;

	*out = *pcm;
	out->type = WF_PSPADPCM;
	out->size = size;
	out->width = 2;

	// the first block from its first sample, at the step that suits its start best
	if( n )
	{
		uint64_t best = UINT64_MAX;

		pred = S_PcmSample( pcm, 0 );
		for( int i = 0; i < ARRAYSIZE( s_adpcm_steps ); i++ )
		{
			int p = pred, x = i;
			const uint64_t err = S_AdpcmBlock( pcm, 0, &p, &x, NULL );

			if( err < best )
			{
				best = err;
				index = i;
			}
		}
	}

	for( uint b = 0; b < blocks; b++ )
	{
		byte *p = out->buffer + b * S_ADPCM_BLOCKBYTES;
		const uint first = b * S_ADPCM_BLOCK;

		// the sample before the block, exact: errors don't carry over
		if( first )
			pred = S_PcmSample( pcm, first - 1 );

		p[0] = pred & 0xff;
		p[1] = ( pred >> 8 ) & 0xff;
		p[2] = index;
		p[3] = 0;
		S_AdpcmBlock( pcm, first, &pred, &index, p + 4 );
	}

	return out;
}

void S_AdpcmDecode( const byte *data, uint start, uint count, int16_t *out )
{
	uint block = start / S_ADPCM_BLOCK;
	uint skip = start % S_ADPCM_BLOCK;

	while( count > 0 )
	{
		const byte *p = data + block * S_ADPCM_BLOCKBYTES;
		const byte *nib = p + 4;
		int pred = (int16_t)( p[0] | ( p[1] << 8 ));
		int index = p[2];

		for( uint i = 0; i < S_ADPCM_BLOCK && count > 0; i++ )
		{
			const int code = ( nib[i >> 1] >> (( i & 1 ) << 2 )) & 15;

			pred += S_AdpcmDiff( s_adpcm_steps[index], code );
			pred = pred < -32768 ? -32768 : pred > 32767 ? 32767 : pred;
			index += s_adpcm_index[code];
			index = index < 0 ? 0 : index > 88 ? 88 : index;

			if( i >= skip )
			{
				*out++ = pred;
				count--;
			}
		}

		skip = 0;
		block++;
	}
}

/*
=============================================================================

the header of a WAV file from its first and last bytes, the way Sound_LoadWAV
reads it

=============================================================================
*/
typedef struct
{
	const byte	*head, *tail;
	int		headsize, tailsize, filesize;
} s_probe_t;

// n bytes at ofs in the file, NULL if they weren't read
static const byte *S_ProbeAt( const s_probe_t *p, int ofs, int n )
{
	if( ofs < 0 || n < 0 || ofs + n > p->filesize )
		return NULL;
	if( ofs + n <= p->headsize )
		return p->head + ofs;
	if( ofs >= p->filesize - p->tailsize )
		return p->tail + ( ofs - ( p->filesize - p->tailsize ));
	return NULL;
}

static int S_ProbeLong( const byte *b )
{
	return (int)((uint)b[0] | ((uint)b[1] << 8 ) | ((uint)b[2] << 16 ) | ((uint)b[3] << 24 ));
}

static int S_ProbeShort( const byte *b )
{
	return (int16_t)( b[0] | ( b[1] << 8 ));
}

// FindNextChunk: the chunk's offset, or -1; *next after it. *broken: a header wasn't read
static int S_ProbeChunk( const s_probe_t *p, int from, const char *id, int *next, qboolean *broken )
{
	int last = from;

	while( 1 )
	{
		int remaining = p->filesize - last;
		const byte *h;

		if( remaining < 8 )
			return -1;

		if( !( h = S_ProbeAt( p, last, 8 )))
		{
			*broken = true;
			return -1;
		}

		int len = S_ProbeLong( h + 4 );
		if( len < 0 )
			return -1;

		remaining -= 8;
		if( len > remaining )
			len = remaining;
		remaining -= len;

		const int ofs = last;
		last = ofs + 8 + len;
		if(( len & 1 ) && remaining )
			last++;

		if( !memcmp( h, id, 4 ))
		{
			*next = last;
			return ofs;
		}
	}
}

wavdata_t *S_StreamProbe( const char *path, const byte *head, int headsize, const byte *tail, int tailsize, int filesize, poolhandle_t pool )
{
	const s_probe_t p = { head, tail, Q_min( headsize, filesize ), Q_min( tailsize, filesize ), filesize };
	qboolean broken = false, looped = false;
	const byte *b;
	int next, ofs, loopstart = 0, samples = 0;

	if( !( b = S_ProbeAt( &p, 0, 12 )) || memcmp( b, "RIFF", 4 ) || memcmp( b + 8, "WAVE", 4 ))
		return NULL;

	if(( ofs = S_ProbeChunk( &p, 12, "fmt ", &next, &broken )) < 0 || !( b = S_ProbeAt( &p, ofs + 8, 16 )))
		return NULL;

	const int fmt = S_ProbeShort( b );
	const int channels = S_ProbeShort( b + 2 );
	const int rate = S_ProbeLong( b + 4 );
	const int width = S_ProbeShort( b + 14 ) / 8;

	// not mp3 in a WAV either: Sound_LoadWAV decodes that
	if( fmt != 1 || ( channels != 1 && channels != 2 ) || ( width != 1 && width != 2 ) || rate <= 0 )
		return NULL;

	if(( ofs = S_ProbeChunk( &p, 12, "cue ", &next, &broken )) >= 0 && filesize - ofs >= 36 )
	{
		if( !( b = S_ProbeAt( &p, ofs + 32, 4 )))
			return NULL;

		loopstart = S_ProbeLong( b );
		looped = true;

		// a cue length marker, the way CoolEdit writes it
		if(( ofs = S_ProbeChunk( &p, next, "LIST", &next, &broken )) >= 0 && filesize - ofs >= 32 )
		{
			if( !( b = S_ProbeAt( &p, ofs + 24, 8 )))
				return NULL;
			if( !memcmp( b + 4, "mark", 4 ))
				samples = loopstart + S_ProbeLong( b );
		}
	}

	// a chunk header that wasn't read: the cue chunk may be there
	if( broken )
		return NULL;

	if(( ofs = S_ProbeChunk( &p, 12, "data", &next, &broken )) < 0 || broken || !( b = S_ProbeAt( &p, ofs + 4, 4 )))
		return NULL;

	const int data_ofs = ofs + 8;
	const int data_samples = Q_min( S_ProbeLong( b ), filesize - data_ofs ) / width;

	if( samples )
	{
		if( data_samples < samples )
			return NULL; // a bad loop length, it doesn't load
	}
	else samples = data_samples;

	samples /= channels;
	if( samples <= 0 )
		return NULL;

	if( looped && ( loopstart < 0 || loopstart >= samples ))
	{
		looped = false;
		loopstart = 0;
	}

	Mem_SetSoftFail( true );
	wavdata_t *wav = Mem_Calloc( pool, sizeof( *wav ) + sizeof( s_streaminfo_t ));
	Mem_SetSoftFail( false );
	if( !wav )
		return NULL;

	s_streaminfo_t *info = (s_streaminfo_t *)wav->buffer;

	wav->type = WF_PSPSTREAM;
	wav->size = sizeof( *info );
	wav->loop_start = loopstart;
	wav->samples = samples;
	wav->flags = looped ? SOUND_LOOPED : 0;
	wav->rate = rate;
	wav->width = width;
	wav->channels = channels;
	Q_strncpy( info->path, path, sizeof( info->path ));
	info->data_ofs = data_ofs;

	return wav;
}

/*
=============================================================================

the stream thread fills the slots' rings from their files. It runs at a higher
priority than the main thread, so the main thread only runs while it waits in
the kernel (opening, reading); it uses no engine functions and only memcpy
of libc. A slot's
ring is freed by the main thread once the thread has closed the file
(SS_CLOSED), after the Media Engine is done with it

=============================================================================
*/
#define S_STREAM_SLOTS	4
#define S_STREAM_RING	( 64 * 1024 )	// a power of 2: 1.5 s of 22 kHz 16 bit mono
#define S_STREAM_CHUNK	8192		// read at once, once there is room for it

enum
{
	SS_FREE = 0,
	SS_OPENING,
	SS_RUNNING,
	SS_CLOSING,
	SS_CLOSED,
};

struct s_stream_s
{
	volatile int	state;
	char		path[256];
	int		data_ofs;	// frame 0 in the file
	uint		frames;		// the sound's length
	uint		loop_start;
	qboolean	loop;
	int		frame;		// bytes
	qboolean	unsigned8;	// 8 bit WAV samples are unsigned, the mixer's signed
	uint		start;		// the sound's frame at virtual 0
	byte		*ring;
	uint		ring_frames;
	volatile uint	written;	// virtual frames in the ring so far
	volatile uint	read_lo;	// the mixer reads from here on
	volatile int	eof;

	// the thread's
	SceUID		fd;
	uint		file_frame;	// the next one it reads
};

static struct
{
	s_stream_t	slots[S_STREAM_SLOTS];
	SceUID		thread, sema;
	poolhandle_t	pool;
} s_streams = { .thread = -1, .sema = -1 };

// whole cache lines of its own: the stick's driver drops them from the cache while it reads
static byte s_stream_staging[S_STREAM_CHUNK] __attribute__(( aligned( 64 )));

static void S_StreamSeek( s_stream_t *s, uint frame )
{
	s->file_frame = frame;
	if( sceIoLseek32( s->fd, s->data_ofs + frame * s->frame, PSP_SEEK_SET ) < 0 )
		s->eof = true;
}

// room in the ring for a whole chunk: a read of the stick costs the main thread
// ~0.3 ms whatever its size (the thread runs above it), so they're few and big
static qboolean S_StreamRoom( const s_stream_t *s )
{
	return s->read_lo + s->ring_frames - s->written >= (uint)( S_STREAM_CHUNK / s->frame );
}

// one chunk into the ring, false if there was nothing to do
static qboolean S_StreamFill( s_stream_t *s )
{
	const uint space = s->read_lo + s->ring_frames - s->written;

	if( s->eof || !S_StreamRoom( s ))
		return false;

	uint n = Q_min( space, (uint)( S_STREAM_CHUNK / s->frame ));
	n = Q_min( n, s->frames - s->file_frame );

	const int got = n ? sceIoRead( s->fd, s_stream_staging, n * s->frame ) : 0;
	if( got <= 0 )
	{
		s->eof = true;
		return false;
	}

	const uint frames = got / s->frame;
	const uint bytes = frames * s->frame;
	const uint ring_bytes = s->ring_frames * s->frame;
	uint at = ( s->written & ( s->ring_frames - 1 )) * s->frame;

	// in two pieces when it wraps; 8 bit to signed
	for( uint done = 0; done < bytes; )
	{
		const uint piece = Q_min( bytes - done, ring_bytes - at );
		byte *dst = s->ring + at;
		const byte *src = s_stream_staging + done;

		if( s->unsigned8 )
		{
			for( uint i = 0; i < piece; i++ )
				dst[i] = src[i] ^ 0x80;
		}
		else memcpy( dst, src, piece );

		done += piece;
		at = ( at + piece ) % ring_bytes;
	}

	s->written += frames; // after the samples are there
	s->file_frame += frames;

	if( s->file_frame >= s->frames )
	{
		if( s->loop )
			S_StreamSeek( s, s->loop_start );
		else s->eof = true;
	}

	return true;
}

static int S_StreamThread( SceSize args, void *argp )
{
	while( sceKernelWaitSema( s_streams.sema, 1, NULL ) >= 0 )
	{
		qboolean progress = true;

		for( int i = 0; i < S_STREAM_SLOTS; i++ )
		{
			s_stream_t *s = &s_streams.slots[i];

			if( s->state == SS_OPENING )
			{
				const SceUID fd = sceIoOpen( s->path, PSP_O_RDONLY, 0 );

				s->fd = fd;
				if( fd < 0 )
					s->eof = true;
				else S_StreamSeek( s, s->start );

				// it may have been closed meanwhile
				if( s->state == SS_OPENING )
					s->state = SS_RUNNING;
			}

			if( s->state == SS_CLOSING )
			{
				if( s->fd >= 0 )
					sceIoClose( s->fd );
				s->fd = -1;
				s->state = SS_CLOSED;
			}
		}

		// a chunk for each in turn
		while( progress )
		{
			progress = false;

			for( int i = 0; i < S_STREAM_SLOTS; i++ )
			{
				s_stream_t *s = &s_streams.slots[i];

				if( s->state == SS_RUNNING && s->fd >= 0 && S_StreamFill( s ))
					progress = true;
			}
		}
	}

	return 0;
}

static qboolean S_StreamStartThread( void )
{
	if( s_streams.thread >= 0 )
		return true;

	if( s_streams.sema < 0 )
		s_streams.sema = sceKernelCreateSema( "xash_sndstream", 0, 0, 1, NULL );
	if( s_streams.sema < 0 )
		return false;

	// it hardly runs, but must not wait for the main thread to sleep
	s_streams.thread = sceKernelCreateThread( "xash_sndstream", S_StreamThread, 0x1c, 0x1000, PSP_THREAD_ATTR_USER, NULL );
	if( s_streams.thread < 0 )
		return false;

	if( sceKernelStartThread( s_streams.thread, 0, NULL ) < 0 )
	{
		sceKernelDeleteThread( s_streams.thread );
		s_streams.thread = -1;
		return false;
	}

	return true;
}

static void S_StreamWake( void )
{
	if( s_streams.sema >= 0 )
		sceKernelSignalSema( s_streams.sema, 1 ); // fails when it's signalled already
}

s_stream_t *S_StreamOpen( const wavdata_t *wav, uint start, qboolean loop )
{
	const s_streaminfo_t *info = (const s_streaminfo_t *)wav->buffer;
	s_stream_t *s = NULL;

	if( wav->type != WF_PSPSTREAM )
		return NULL;

	for( int i = 0; i < S_STREAM_SLOTS && !s; i++ )
	{
		if( s_streams.slots[i].state == SS_FREE )
			s = &s_streams.slots[i];
	}

	if( !s || !S_StreamStartThread( ))
		return NULL;

	loop = loop && FBitSet( wav->flags, SOUND_LOOPED );
	if( start >= wav->samples )
	{
		if( !loop )
			return NULL;
		start = wav->loop_start + ( start - wav->samples ) % ( wav->samples - wav->loop_start );
	}

	if( !s_streams.pool )
		s_streams.pool = Mem_AllocPoolExt( "Sound Streams", MEM_MAP );

	Mem_SetSoftFail( true );
	s->ring = Mem_Malloc( s_streams.pool, S_STREAM_RING );
	Mem_SetSoftFail( false );
	if( !s->ring )
		return NULL;

	Q_strncpy( s->path, info->path, sizeof( s->path ));
	s->data_ofs = info->data_ofs;
	s->frames = wav->samples;
	s->loop_start = wav->loop_start;
	s->loop = loop;
	s->frame = wav->width * wav->channels;
	s->unsigned8 = wav->width == 1;
	s->start = start;
	s->ring_frames = S_STREAM_RING / s->frame;
	s->written = s->read_lo = 0;
	s->eof = false;
	s->fd = -1;
	s->state = SS_OPENING;

	S_StreamWake();
	return s;
}

void S_StreamClose( s_stream_t *s )
{
	if( !s )
		return;

	// the thread runs before the main thread does again: it isn't between
	// reading the state and setting it
	if( s->state == SS_OPENING || s->state == SS_RUNNING )
		s->state = SS_CLOSING;
	S_StreamWake();
}

int S_StreamSamples( s_stream_t *s, uint pos, int count, const void **audio, qboolean *eof )
{
	*eof = false;

	if( s->state != SS_RUNNING )
		return 0;

	const uint avail = s->written - pos;

	if( !avail || count <= 0 )
	{
		*eof = s->eof;
		return 0;
	}

	const uint at = pos & ( s->ring_frames - 1 );
	const uint n = Q_min( Q_min( (uint)count, avail ), s->ring_frames - at );

	*audio = s->ring + at * s->frame;
	return n;
}

void S_StreamMark( s_stream_t *s, uint pos )
{
	s->read_lo = pos;
}

uint S_StreamSoundPosition( const s_stream_t *s, uint pos )
{
	const uint f = s->start + pos;

	if( f < s->frames )
		return f;
	if( !s->loop )
		return s->frames;
	return s->loop_start + ( f - s->frames ) % ( s->frames - s->loop_start );
}

void S_StreamThink( void )
{
	qboolean active = false;

	for( int i = 0; i < S_STREAM_SLOTS; i++ )
	{
		s_stream_t *s = &s_streams.slots[i];

		if( s->state == SS_CLOSED )
		{
			S_PaintSync(); // the Media Engine may be mixing it
			Mem_Free( s->ring );
			s->ring = NULL;
			s->state = SS_FREE;
		}
		else if( s->state == SS_RUNNING && !s->eof && S_StreamRoom( s ))
			active = true;
	}

	// opening and closing wake it themselves
	if( active )
		S_StreamWake();
}

void S_StreamShutdown( void )
{
	for( int i = 0; i < S_STREAM_SLOTS; i++ )
		S_StreamClose( &s_streams.slots[i] );

	// ~2 s at most, it's waiting for the stick
	for( int tries = 0; tries < 2000; tries++ )
	{
		qboolean busy = false;

		for( int i = 0; i < S_STREAM_SLOTS; i++ )
		{
			const int state = s_streams.slots[i].state;

			if( state == SS_OPENING || state == SS_RUNNING || state == SS_CLOSING )
				busy = true;
		}

		if( !busy )
			break;

		S_StreamWake();
		sceKernelDelayThread( 1000 );
	}

	S_StreamThink();
}

int S_StreamInfo( size_t *bytes )
{
	int count = 0;

	*bytes = 0;
	for( int i = 0; i < S_STREAM_SLOTS; i++ )
	{
		if( s_streams.slots[i].state != SS_FREE )
		{
			count++;
			*bytes += S_STREAM_RING;
		}
	}

	return count;
}
