/*
snd_mp3.c - mp3 format loading and streaming
Copyright (C) 2010 Uncle Mike

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#include "soundlib.h"

#define MPG123_PORTABLE_API 1
#include <mpg123.h>

#pragma pack( push, 1 )
typedef struct did3v2_header_s
{
	char     ident[3];  // must be "ID3"
	uint8_t  major_ver; // must be 4
	uint8_t  minor_ver; // must be 0
	uint8_t  flags;
	uint32_t length; // size of extended header, padding and frames
} did3v2_header_t;
STATIC_CHECK_SIZEOF( did3v2_header_t, 10, 10 );

typedef struct did3v2_extended_header_s
{
	uint32_t length;
	uint8_t  flags_length;
	uint8_t  flags[1];
} did3v2_extended_header_t;
STATIC_CHECK_SIZEOF( did3v2_extended_header_t, 6, 6 );

typedef struct did3v2_frame_s
{
	char     frame_id[4];
	uint32_t length;
	uint8_t  flags[2];
} did3v2_frame_t;
STATIC_CHECK_SIZEOF( did3v2_frame_t, 10, 10 );
#pragma pack( pop )

typedef enum did3v2_header_flags_e
{
	ID3V2_HEADER_UNSYHCHRONIZATION = BIT( 7U ),
	ID3V2_HEADER_EXTENDED_HEADER   = BIT( 6U ),
	ID3V2_HEADER_EXPERIMENTAL      = BIT( 5U ),
	ID3V2_HEADER_FOOTER_PRESENT    = BIT( 4U ),
} did3v2_header_flags_t;

#define CHECK_IDENT( ident, b0, b1, b2 )        ((( ident )[0]) == ( b0 ) && (( ident )[1]) == ( b1 ) && (( ident )[2]) == ( b2 ))
#define CHECK_FRAME_ID( ident, b0, b1, b2, b3 ) ( CHECK_IDENT( ident, b0, b1, b2 ) && (( ident )[3]) == ( b3 ))

static uint32_t Sound_ParseSynchInteger( uint32_t v )
{
	uint32_t res = 0;

	// read as big endian
	res |= (( v >> 24 ) & 0x7f ) << 0;
	res |= (( v >> 16 ) & 0x7f ) << 7;
	res |= (( v >> 8  ) & 0x7f ) << 14;
	res |= (( v >> 0  ) & 0x7f ) << 21;

	return res;
}

static void Sound_HandleCustomID3Comment( const char *key, const char *value )
{
	if( !Q_strcmp( key, "LOOP_START" ) || !Q_strcmp( key, "LOOPSTART" ))
	{
		sound.loopstart = Q_atoi( value );
		SetBits( sound.flags, SOUND_LOOPED );
	}
	// unknown comment is not an error
}

static qboolean Sound_ParseID3Frame( const did3v2_frame_t *frame, const byte *buffer, size_t frame_length )
{
	if( CHECK_FRAME_ID( frame->frame_id, 'T', 'X', 'X', 'X' ))
	{
		string key, value;
		int32_t key_len, value_len;

		if( buffer[0] == 0x00 || buffer[0] == 0x03 )
		{
			key_len = Q_strncpy( key, &buffer[1], sizeof( key ));
			value_len = frame_length - (1 + key_len + 1);
			if( value_len <= 0 || value_len >= sizeof( value ) - 1 )
			{
				Con_Printf( S_ERROR "%s: invalid TXXX description, possibly broken file.\n", __func__ );
				return false;
			}

			memcpy( value, &buffer[1 + key_len + 1], value_len );
			value[value_len + 1] = 0;

			Sound_HandleCustomID3Comment( key, value );
		}
		else
		{
			if( buffer[0] == 0x01 || buffer[0] == 0x02 ) // UTF-16 with BOM
				Con_Printf( S_ERROR "%s: UTF-16 encoding is unsupported. Use UTF-8 or ISO-8859!\n", __func__ );
			else
				Con_Printf( S_ERROR "%s: unknown TXXX tag encoding %d, possibly broken file.\n", __func__, buffer[0] );
			return false;
		}
	}

	return true;
}

static qboolean Sound_ParseID3Tag( const byte *buffer, fs_offset_t filesize )
{
	const did3v2_header_t *header = (const did3v2_header_t *)buffer;
	const byte *buffer_begin = buffer;
	uint32_t tag_length;

	if( filesize < sizeof( *header ))
		 return false;

	buffer += sizeof( *header );

	// support only id3v2
	if( !CHECK_IDENT( header->ident, 'I', 'D', '3' ))
	{
		// old id3v1 header found
		if( CHECK_IDENT( header->ident, 'T', 'A', 'G' ))
			Con_Printf( S_ERROR "%s: ID3v1 is not supported! Convert to ID3v2.4!\n", __func__ );

		return true; // missing tag header is not an error
	}

	// support only latest id3 v2.4
	if( header->major_ver != 4 || header->minor_ver == 0xff )
	{
		Con_Printf( S_ERROR "%s: invalid ID3v2 tag version 2.%d.%d. Convert to ID3v2.4!\n", __func__, header->major_ver, header->minor_ver );
		return false;
	}

	tag_length = Sound_ParseSynchInteger( header->length );
	if( tag_length > filesize - sizeof( *header ))
	{
		Con_Printf( S_ERROR "%s: invalid tag length %u, possibly broken file.\n", __func__, tag_length );
		return false;
	}

	// just skip extended header
	if( FBitSet( header->flags, ID3V2_HEADER_EXTENDED_HEADER ))
	{
		const did3v2_extended_header_t *ext_header = (const did3v2_extended_header_t *)buffer;
		uint32_t ext_length = Sound_ParseSynchInteger( ext_header->length );

		if( ext_length > tag_length )
		{
			Con_Printf( S_ERROR "%s: invalid extended header length %u, possibly broken file.\n", __func__, ext_length );
			return false;
		}

		buffer += ext_length;
	}

	while( buffer - buffer_begin < tag_length )
	{
		const did3v2_frame_t *frame = (const did3v2_frame_t *)buffer;
		uint32_t frame_length = Sound_ParseSynchInteger( frame->length );

		if( frame_length > tag_length )
		{
			Con_Printf( S_ERROR "%s: invalid frame length %u, possibly broken file.\n", __func__, frame_length );
			return false;
		}

		buffer += sizeof( *frame );

		// parse can fail, but it's ok to continue
		Sound_ParseID3Frame( frame, buffer, frame_length );

		buffer += frame_length;
	}

	return true;
}

/*
=================================================================

	MPEG decompression

=================================================================
*/
// error codes
#define MP3_ERR       -1
#define MP3_OK        0
#define MP3_NEED_MORE 1

typedef struct
{
	int rate;     // num samples per second (e.g. 11025 - 11 khz)
	int channels; // num channels (1 - mono, 2 - stereo)
	int playtime; // stream size in milliseconds
} wavinfo_t;

static int MPG_Read( void *file, void *buf, size_t count, size_t *got )
{
	fs_offset_t ret = g_fsapi.Read( file, buf, count );

	if( ret < 0 )
		return -1;

	*got = ret;
	return 0;
}

static int64_t MPG_Seek( void *file, int64_t offset, int whence )
{
	return g_fsapi.Seek( file, offset, whence ) == -1 ? -1 : g_fsapi.Tell( file );
}

static int MPG_GetFormat( mpg123_handle *mh, fs_offset_t streamsize, wavinfo_t *sc )
{
	long rate;
	int channels, encoding;

	if( mpg123_getformat( mh, &rate, &channels, &encoding ) != MPG123_OK )
		return 0;

	mpg123_format_none( mh );
	mpg123_format( mh, rate, channels, MPG123_ENC_SIGNED_16 );

	sc->rate = rate;
	sc->channels = channels;
	sc->playtime = 0;

	int64_t length = mpg123_length64( mh );
	if( length > 0 && rate > 0 )
	{
		int64_t playtime = ( length * 1000 + rate - 1 ) / rate;

		// length can come from Xing header, don't let it claim more than
		// the lowest MP3 bitrate (8 kbit/s, one byte per millisecond) allows
		if( streamsize > 0 && playtime > streamsize )
			playtime = streamsize;

		sc->playtime = Q_min( playtime, INT_MAX );
	}

	return 1;
}

static mpg123_handle *create_decoder( int *error )
{
	mpg123_handle *mh;
	int ret;

	if( error )
		*error = 0;

	mh = mpg123_new( NULL, &ret );
	if( !mh )
		return NULL;

	ret = mpg123_param2( mh, MPG123_FLAGS, MPG123_FUZZY | MPG123_SEEKBUFFER | MPG123_GAPLESS | MPG123_QUIET, 0.0 );
	if( ret != MPG123_OK && error )
		*error = 1;

#if XASH_PSP
	// it grows by one entry: a realloc and a copy of all of it every frame (~1.5 ms a frame
	// 2 minutes into a track, 90 KB for 5 minutes). 1000 entries: the step doubles when
	// it's full, seeks decode forward from the entry before, as exact
	ret = mpg123_param2( mh, MPG123_INDEX_SIZE, 1000, 0.0 );
#else
	// let the seek index auto-grow and contain an entry for every frame
	ret = mpg123_param2( mh, MPG123_INDEX_SIZE, -1, 0.0 );
#endif
	if( ret != MPG123_OK && error )
		*error = 1;

	return mh;
}

static int feed_mpeg_header( mpg123_handle *mh, const byte *data, long bufsize, long streamsize, wavinfo_t *sc )
{
	size_t done;

	if( !mh || !sc )
		return 0;

	if( mpg123_open_feed( mh ) != MPG123_OK )
		return 0;

	mpg123_set_filesize64( mh, streamsize );

	// feed input chunk and get first chunk of decoded audio.
	if( mpg123_decode( mh, data, bufsize, NULL, 0, &done ) != MPG123_NEW_FORMAT )
		return 0; // there were errors

	return MPG_GetFormat( mh, streamsize, sc );
}

static int feed_mpeg_stream( mpg123_handle *mh, const byte *data, long bufsize, byte *outbuf, size_t *outsize )
{
	switch( mpg123_decode( mh, data, bufsize, outbuf, OUTBUF_SIZE, outsize ))
	{
	case MPG123_NEED_MORE:
		return MP3_NEED_MORE;
	case MPG123_OK:
		return MP3_OK;
	default:
		return MP3_ERR;
	}
}

#if XASH_PSP
static int MPG_ReadPSP( void *handle, void *buf, size_t count, size_t *got );
static int64_t MPG_SeekPSP( void *handle, int64_t offset, int whence );
#endif

// PSP: file is an mpg_reader_t
static int open_mpeg_stream( mpg123_handle *mh, void *file, wavinfo_t *sc )
{
	if( !mh || !sc )
		return 0;

#if XASH_PSP
	if( mpg123_reader64( mh, MPG_ReadPSP, MPG_SeekPSP, NULL ) != MPG123_OK )
#else
	if( mpg123_reader64( mh, MPG_Read, MPG_Seek, NULL ) != MPG123_OK )
#endif
		return 0;

	if( mpg123_open_handle64( mh, file ) != MPG123_OK )
		return 0;

	return MPG_GetFormat( mh, -1, sc );
}

static int read_mpeg_stream( mpg123_handle *mh, byte *outbuf, size_t *outsize )
{
	switch( mpg123_read( mh, outbuf, OUTBUF_SIZE, outsize ))
	{
	case MPG123_OK:
		return MP3_OK;
	default:
		return MP3_ERR;
	}
}

static int get_stream_pos( mpg123_handle *mh )
{
	return mpg123_tell64( mh );
}

static int set_stream_pos( mpg123_handle *mh, int curpos )
{
	return mpg123_seek64( mh, curpos, SEEK_SET );
}

static void close_decoder( mpg123_handle *mh )
{
	mpg123_delete( mh );
}

static const char *get_error( mpg123_handle *mh )
{
	if( !mh )
		return mpg123_plain_strerror( MPG123_BAD_HANDLE );

	return mpg123_strerror( mh );
}

qboolean Sound_LoadMPG( const char *name, const byte *buffer, fs_offset_t filesize )
{
	mpg123_handle *mpeg;
	size_t	pos = 0;
	size_t	bytesWrite = 0;
	byte	out[OUTBUF_SIZE];
	size_t	outsize, padsize;
	int	ret;
	wavinfo_t	sc;

	// load the file
	if( !buffer || filesize < FRAME_SIZE )
		return false;

	// couldn't create decoder
	if(( mpeg = create_decoder( &ret )) == NULL )
		return false;

	if( ret ) Con_DPrintf( S_ERROR "%s\n", get_error( mpeg ));

	// trying to read header
	if( !feed_mpeg_header( mpeg, buffer, FRAME_SIZE, filesize, &sc ))
	{
		Con_DPrintf( S_ERROR "%s: failed to load (%s): %s\n", __func__, name, get_error( mpeg ));
		close_decoder( mpeg );
		return false;
	}

	sound.channels = sc.channels;
	sound.rate = sc.rate;
	sound.width = 2; // always 16-bit PCM
	sound.size = (int64_t)sound.channels * sound.rate * sound.width * sc.playtime / 1000; // in bytes
	padsize = sound.size % FRAME_SIZE;
	pos += FRAME_SIZE; // evaluate pos

	if( !Sound_ParseID3Tag( buffer, filesize ))
	{
		Con_DPrintf( S_WARN "%s: (%s) failed to extract LOOP_START tag\n", __func__, name );
	}

	if( !sound.size )
	{
		// bad mpeg file ?
		Con_DPrintf( S_ERROR "%s: (%s) is probably corrupted\n", __func__, name );
		close_decoder( mpeg );
		return false;
	}

	// add sentinel make sure we not overrun
	sound.wav = (byte *)Mem_Calloc( host.soundpool, sound.size + padsize );
#if XASH_PSP
	if( !sound.wav ) // out of memory in game, see S_LoadSound
	{
		close_decoder( mpeg );
		return false;
	}
#endif
	sound.type = WF_PCMDATA;

	// decompress mpg into pcm wav format
	while( bytesWrite < sound.size )
	{
		int	size;

		if( feed_mpeg_stream( mpeg, NULL, 0, out, &outsize ) != MP3_OK && outsize <= 0 )
		{
			const byte *data = buffer + pos;
			int	bufsize;

			// if there are no bytes remainig so we can decompress the new frame
			if( pos + FRAME_SIZE > filesize )
				bufsize = ( filesize - pos );
			else bufsize = FRAME_SIZE;
			pos += bufsize;

			if( feed_mpeg_stream( mpeg, data, bufsize, out, &outsize ) != MP3_OK )
				break; // there was end of the stream
		}

		if( bytesWrite + outsize > sound.size )
			size = ( sound.size - bytesWrite );
		else size = outsize;

		memcpy( &sound.wav[bytesWrite], out, size );
		bytesWrite += size;
	}

	sound.samples = bytesWrite / ( sound.width * sound.channels );
	close_decoder( mpeg );

	return true;
}

/*
=================
Stream_OpenMPG
=================
*/
#if XASH_PSP
#include <malloc.h>
#include <pspthreadman.h>
#include "platform/platform.h"

/*
=================================================================

the music on the Media Engine

A 44.1 kHz stereo track cost the main CPU ~4 ms a frame of 1152 samples, 15% of
it (coldburn_hl: 5 ms of a 33 ms frame). This CPU reads and parses the next
frame (mpg123_framebyframe_next: the file, the headers, the frame index), the
ME decodes it (mpg123_framebyframe_decode64: no calls into the system, no
allocations) while the client runs: Stream_PrefetchMPG posts it at the start of
the client frame and after each read, and takes the samples of the last one when
the ME is done, Stream_ReadMPG takes them from there. Two ME frames a client
frame: the client reads the track once a frame, and a 22050 Hz frame is only
576 samples. With little queued (stream->nowait false) a frame is decoded here,
one a call.

The ME writes mpg123's memory while this CPU runs on: mpg123 allocates through
PSP_MpgMalloc and friends (3rdparty/mpg123/wscript), in cache lines of their
own, and this CPU doesn't touch it while a job runs (mpg_async_t.pending)

=================================================================
*/
#define MPG_LINE		64
#define MPG_FRAME_BYTES	( 1152 * 2 * 2 )	// a layer III frame, 16 bit stereo

void *PSP_MpgMalloc( size_t size );
void *PSP_MpgCalloc( size_t n, size_t size );
void *PSP_MpgRealloc( void *p, size_t size );
void PSP_MpgFree( void *p );

void *PSP_MpgMalloc( size_t size )
{
	byte *p = memalign( MPG_LINE, MPG_LINE + (( size + MPG_LINE - 1 ) & ~( MPG_LINE - 1 )));

	if( !p )
		return NULL;

	*(size_t *)p = size; // the line in front: the size, for realloc
	return p + MPG_LINE;
}

void PSP_MpgFree( void *p )
{
	if( p )
		free( (byte *)p - MPG_LINE );
}

void *PSP_MpgCalloc( size_t n, size_t size )
{
	if( size && n > SIZE_MAX / size )
		return NULL;

	void *p = PSP_MpgMalloc( n * size );

	if( p )
		memset( p, 0, n * size );
	return p;
}

void *PSP_MpgRealloc( void *p, size_t size )
{
	if( !p )
		return PSP_MpgMalloc( size );

	if( !size )
	{
		PSP_MpgFree( p );
		return NULL;
	}

	const size_t old = *(size_t *)((byte *)p - MPG_LINE );
	void *n = PSP_MpgMalloc( size );

	if( !n )
		return NULL;

	memcpy( n, p, Q_min( old, size ));
	PSP_MpgFree( p );
	return n;
}

typedef struct
{
	mpg123_handle	*mh;
	unsigned char	*audio;	// the ME: the samples, in mh's buffer
	size_t		bytes;
	int		ret;
	byte		pad[MPG_LINE - 16];
} mpg_job_t; // the ME writes it: a cache line of its own (PSP_MpgMalloc)

/*
the file read ahead in the background (PSP_AIO_MUSIC): a read on the memory stick
blocks for ~5 ms, FS_Read's 2 KB every 5 frames cost 1.2 ms of each game frame
*/
#define MPG_CHUNK		( 16 * 1024 )	// ~1 s at 128 kbit/s

typedef struct
{
	file_t		*file;	// until the slot is open, and if the reads fail
	int		filepos;	// file's
	int		pos;	// mpg123's
	int		size;
	byte		*chunk[2];	// PSP_MpgMalloc: the AIO thread writes them
	int		ofs[2], len[2];	// what they hold, len 0 nothing
	int		reading;	// the chunk the AIO thread reads into, -1 none
	int		want;	// its length
	int		aio;	// 0 FS_Read, 1 the slot opens, 2 it's open
} mpg_reader_t;

// a chunk that has pos in it, or -1
static int Stream_MpgChunk( const mpg_reader_t *r, int pos )
{
	for( int i = 0; i < 2; i++ )
	{
		if( i != r->reading && r->len[i] && pos >= r->ofs[i] && pos < r->ofs[i] + r->len[i] )
			return i;
	}
	return -1;
}

// what the AIO thread did; its next read: the chunk pos is in, then the one after it
static void Stream_MpgReadAhead( mpg_reader_t *r )
{
	if( !r->aio )
		return;

	const int state = PSP_AioState( PSP_AIO_MUSIC );

	if( state == PSP_AIO_OPENING || state == PSP_AIO_READING )
		return;

	if( state != PSP_AIO_OPEN )
	{
		// it failed and closed the file: FS_Read from now on
		PSP_AioReset( PSP_AIO_MUSIC );
		if( r->reading >= 0 )
			r->len[r->reading] = 0;
		r->reading = -1;
		r->aio = 0;
		return;
	}

	if( r->aio == 1 )
	{
		r->aio = 2;
		r->size = PSP_AioSize( PSP_AIO_MUSIC );
	}

	if( r->reading >= 0 )
	{
		r->len[r->reading] = r->want;
		r->reading = -1;
	}

	int ofs = r->pos - r->pos % MPG_CHUNK;

	if( Stream_MpgChunk( r, ofs ) >= 0 )
		ofs += MPG_CHUNK;

	if( ofs >= r->size || Stream_MpgChunk( r, ofs ) >= 0 )
		return;

	// into the one pos isn't in
	const int i = Stream_MpgChunk( r, r->pos ) == 0 ? 1 : 0;

	r->ofs[i] = ofs;
	r->len[i] = 0;
	r->want = Q_min( MPG_CHUNK, r->size - ofs );
	r->reading = i;
	PSP_AioReadPart( PSP_AIO_MUSIC, r->chunk[i], ofs, r->want );
}

static int MPG_ReadPSP( void *handle, void *buf, size_t count, size_t *got )
{
	mpg_reader_t *r = handle;
	size_t done = 0;

	while( done < count )
	{
		Stream_MpgReadAhead( r );

		const int i = Stream_MpgChunk( r, r->pos );

		if( i >= 0 )
		{
			const size_t n = Q_min( count - done, (size_t)( r->ofs[i] + r->len[i] - r->pos ));

			memcpy( (byte *)buf + done, r->chunk[i] + ( r->pos - r->ofs[i] ), n );
			r->pos += n;
			done += n;
			continue;
		}

		// being read: the start, after a seek, or it fell behind
		if( r->reading >= 0 && r->pos >= r->ofs[r->reading] && r->pos < r->ofs[r->reading] + r->want )
		{
			while( PSP_AioState( PSP_AIO_MUSIC ) == PSP_AIO_READING )
				sceKernelDelayThread( 200 );
			continue;
		}

		if( r->aio == 2 && r->pos >= r->size )
			break;

		// the slot opens, or no reads ahead
		if( r->filepos != r->pos )
		{
			if( MPG_Seek( r->file, r->pos, SEEK_SET ) != r->pos )
				return -1;
			r->filepos = r->pos;
		}

		size_t n;

		if( MPG_Read( r->file, (byte *)buf + done, count - done, &n ) < 0 )
			return -1;
		if( !n )
			break;

		r->pos += n;
		r->filepos += n;
		done += n;
	}

	*got = done;
	return 0;
}

static int64_t MPG_SeekPSP( void *handle, int64_t offset, int whence )
{
	mpg_reader_t *r = handle;
	int64_t pos;

	switch( whence )
	{
	case SEEK_SET: pos = offset; break;
	case SEEK_CUR: pos = r->pos + offset; break;
	case SEEK_END: pos = r->size + offset; break;
	default: return -1;
	}

	if( pos < 0 || pos > INT_MAX )
		return -1;

	r->pos = pos;
	return pos;
}

static void Stream_MpgReaderInit( mpg_reader_t *r, const char *filename, file_t *file )
{
	string diskpath;

	r->file = file;
	r->size = g_fsapi.FileLength( file );
	r->reading = -1;

	// a loose file, the slot free
	if( PSP_AioState( PSP_AIO_MUSIC ) != PSP_AIO_IDLE || !g_fsapi.GetFullDiskPath( diskpath, sizeof( diskpath ), filename, false ))
		return;

	r->chunk[0] = PSP_MpgMalloc( MPG_CHUNK );
	r->chunk[1] = PSP_MpgMalloc( MPG_CHUNK );

	if( r->chunk[0] && r->chunk[1] && PSP_AioOpen( PSP_AIO_MUSIC, diskpath ))
	{
		r->aio = 1;
		return;
	}

	PSP_MpgFree( r->chunk[0] );
	PSP_MpgFree( r->chunk[1] );
	r->chunk[0] = r->chunk[1] = NULL;
}

static void Stream_MpgReaderFree( mpg_reader_t *r )
{
	if( r->aio )
		PSP_AioReset( PSP_AIO_MUSIC );
	r->aio = 0;
	PSP_MpgFree( r->chunk[0] );
	PSP_MpgFree( r->chunk[1] );
	r->chunk[0] = r->chunk[1] = NULL;
}

typedef struct
{
	mpg_reader_t	rd;
	mpg_job_t		*job;
	uint32_t		ticket;
	qboolean		pending;	// posted, the samples not taken yet
	qboolean		eof;	// or an error: no more frames
	size_t		ofs, len;	// the samples taken, not read yet
	byte		staging[MPG_FRAME_BYTES * 2];
} mpg_async_t;

static CVAR_DEFINE_AUTO( s_mp3me, "1", 0, "decode the music's mp3 frames on the Media Engine" );

static void Stream_MpgJob( void *arg )
{
	mpg_job_t *job = arg;

	job->ret = mpg123_framebyframe_decode64( job->mh, NULL, &job->audio, &job->bytes );
}

// the next frame read and parsed: false at the end, or on an error (mpg123_read's callers end the track too)
static qboolean Stream_MpgNext( stream_t *stream, mpg_async_t *as )
{
	const int ret = mpg123_framebyframe_next( stream->ptr );

	if( ret == MPG123_OK || ret == MPG123_NEW_FORMAT )
		return true;

	as->eof = true;
	return false;
}

static void Stream_MpgTake( mpg_async_t *as, const unsigned char *audio, size_t bytes )
{
	if( as->ofs )
	{
		memmove( as->staging, as->staging + as->ofs, as->len );
		as->ofs = 0;
	}

	bytes = Q_min( bytes, sizeof( as->staging ) - as->len );
	memcpy( as->staging + as->len, audio, bytes );
	as->len += bytes;
}

// before this CPU touches the handle; the room for the samples was there when it was posted
static void Stream_MpgCollect( mpg_async_t *as )
{
	if( !as || !as->pending )
		return;

	PSP_MeWaitFor( as->ticket );
	as->pending = false;

	// the job's line and the samples come from RAM: this CPU dropped its cache when it posted (PSP_MeRun)
	if( as->job->ret == MPG123_OK )
		Stream_MpgTake( as, as->job->audio, as->job->bytes );
	else as->eof = true;
}

/*
=================
Stream_PrefetchMPG

the next frame to the Media Engine
=================
*/
void Stream_PrefetchMPG( stream_t *stream )
{
	mpg_async_t *as = stream ? stream->async : NULL;

	if( !as || as->eof || !s_mp3me.value )
		return;

	// a frame the ME is done with: its samples into the staging buffer, the next one posted
	if( as->pending )
	{
		if( !PSP_MeDone( as->ticket ) || as->len > sizeof( as->staging ) - MPG_FRAME_BYTES )
			return;
		Stream_MpgCollect( as );
		if( as->pending || as->eof )
			return;
	}

	// room for its samples when they're taken
	if( as->len > sizeof( as->staging ) - MPG_FRAME_BYTES )
		return;

	if( !PSP_MeStart( ))
		return;
	if( !Stream_MpgNext( stream, as ))
		return;

	as->job->mh = stream->ptr;
	as->ticket = PSP_MeRun( Stream_MpgJob, as->job );
	as->pending = true;
}

static int Stream_ReadMPGAsync( stream_t *stream, mpg_async_t *as, int needBytes, byte *buffer )
{
	qboolean decoded = false;
	int written = 0;

	while( written < needBytes )
	{
		if( as->len )
		{
			const size_t n = Q_min( as->len, (size_t)( needBytes - written ));

			memcpy( buffer + written, as->staging + as->ofs, n );
			written += n;
			as->ofs += n;
			as->len -= n;
			if( !as->len )
				as->ofs = 0;
			continue;
		}

		if( as->pending )
		{
			// plenty queued: no waiting for the ME
			if( stream->nowait && !PSP_MeDone( as->ticket ))
				break;

			Stream_MpgCollect( as );
			continue;
		}

		// one frame a call here, the next ones come from the ME
		if( as->eof || decoded || ( stream->nowait && s_mp3me.value ))
			break;

		decoded = true;
		if( Stream_MpgNext( stream, as ))
		{
			unsigned char *audio;
			size_t bytes;

			if( mpg123_framebyframe_decode64( stream->ptr, NULL, &audio, &bytes ) == MPG123_OK )
				Stream_MpgTake( as, audio, bytes );
			else as->eof = true;
		}
	}

	// the next frame to the ME now, not at the start of the next client frame: with
	// one ME frame a client frame (576 samples at 22050 Hz) the queue ran down below
	// 44 fps and this CPU decoded the rest (~2 ms a client frame at 24 fps)
	Stream_PrefetchMPG( stream );

	// not the end yet
	if( !written && ( !as->eof || as->pending || as->len ))
		return -1;

	return written;
}
#endif // XASH_PSP

stream_t *Stream_OpenMPG( const char *filename )
{
	stream_t	*stream;
	mpg123_handle *mpeg;
	file_t	*file;
	int	ret;
	wavinfo_t	sc;

	file = FS_Open( filename, "rb", false );
	if( !file ) return NULL;

	// at this point we have valid stream
	stream = Mem_Calloc( host.soundpool, sizeof( stream_t ));
	stream->file = file;
	stream->pos = 0;

	// couldn't create decoder
	if(( mpeg = create_decoder( &ret )) == NULL )
	{
		Con_DPrintf( S_ERROR "%s: couldn't create decoder: %s\n", __func__, get_error( mpeg ) );
		Mem_Free( stream );
		FS_Close( file );
		return NULL;
	}

	if( ret ) Con_DPrintf( S_ERROR "%s\n", get_error( mpeg ));

#if XASH_PSP
	mpg_async_t *as = Mem_Calloc( host.soundpool, sizeof( *as ));

	Stream_MpgReaderInit( &as->rd, filename, file );
	as->job = PSP_MpgMalloc( sizeof( *as->job ));

	// trying to open stream and read header
	if( !as->job || !open_mpeg_stream( mpeg, &as->rd, &sc ))
	{
		Con_DPrintf( S_ERROR "%s: failed to load (%s): %s\n", __func__, filename, get_error( mpeg ));
		close_decoder( mpeg );
		Stream_MpgReaderFree( &as->rd );
		PSP_MpgFree( as->job );
		Mem_Free( as );
		Mem_Free( stream );
		FS_Close( file );

		return NULL;
	}
	stream->async = as;
#else
	// trying to open stream and read header
	if( !open_mpeg_stream( mpeg, file, &sc ))
	{
		Con_DPrintf( S_ERROR "%s: failed to load (%s): %s\n", __func__, filename, get_error( mpeg ));
		close_decoder( mpeg );
		Mem_Free( stream );
		FS_Close( file );

		return NULL;
	}
#endif

	stream->buffsize = 0; // how many samples left from previous frame
	stream->channels = sc.channels;
	stream->rate = sc.rate;
	stream->width = 2;	// always 16 bit
	stream->ptr = mpeg;
	stream->type = WF_MPGDATA;

#if XASH_PSP
	static qboolean registered;

	if( !registered )
	{
		Cvar_RegisterVariable( &s_mp3me );
		registered = true;
	}
#endif

	return stream;
}

/*
=================
Stream_ReadMPG

assume stream is valid
=================
*/
int Stream_ReadMPG( stream_t *stream, int needBytes, void *buffer )
{
	// buffer handling
	int	bytesWritten = 0;
	mpg123_handle *mpg = stream->ptr;

#if XASH_PSP
	if( stream->async )
		return Stream_ReadMPGAsync( stream, stream->async, needBytes, buffer );
#endif

	while( 1 )
	{
		byte	*data;
		int	outsize;

		if( !stream->buffsize )
		{
			if( read_mpeg_stream( mpg, (byte*)stream->temp, &stream->pos ) != MP3_OK )
				break; // there was end of the stream
		}

		// check remaining size
		if( bytesWritten + stream->pos > needBytes )
			outsize = ( needBytes - bytesWritten );
		else outsize = stream->pos;

		// copy raw sample to output buffer
		data = (byte *)buffer + bytesWritten;
		memcpy( data, &stream->temp[stream->buffsize], outsize );
		bytesWritten += outsize;
		stream->pos -= outsize;
		stream->buffsize += outsize;

		// continue from this sample on a next call
		if( bytesWritten >= needBytes )
			return bytesWritten;

		stream->buffsize = 0; // no bytes remaining
	}

	return 0;
}

/*
=================
Stream_SetPosMPG

assume stream is valid
=================
*/
int Stream_SetPosMPG( stream_t *stream, int newpos )
{
#if XASH_PSP
	mpg_async_t *as = stream->async;

	Stream_MpgCollect( as );
	if( as )
	{
		as->ofs = as->len = 0;
		as->eof = false;
	}
#endif
	if( set_stream_pos( stream->ptr, newpos ) != -1 )
	{
		// flush any previous data
		stream->buffsize = 0;
		return true;
	}

	// failed to seek for some reasons
	return false;
}

/*
=================
Stream_GetPosMPG

assume stream is valid
=================
*/
int Stream_GetPosMPG( stream_t *stream )
{
#if XASH_PSP
	Stream_MpgCollect( stream->async );
#endif
	return get_stream_pos( stream->ptr );
}

/*
=================
Stream_FreeMPG

assume stream is valid
=================
*/
void Stream_FreeMPG( stream_t *stream )
{
#if XASH_PSP
	mpg_async_t *as = stream->async;

	Stream_MpgCollect( as );
#endif
	if( stream->ptr )
	{
		close_decoder( stream->ptr );
		stream->ptr = NULL;
	}

#if XASH_PSP
	if( as )
	{
		Stream_MpgReaderFree( &as->rd );
		PSP_MpgFree( as->job );
		Mem_Free( as );
		stream->async = NULL;
	}
#endif

	if( stream->file )
	{
		FS_Close( stream->file );
		stream->file = NULL;
	}

	Mem_Free( stream );
}

#if XASH_LLVM_LIBFUZZER
int EXPORT Fuzz_Sound_ParseID3Tag( const uint8_t *Data, size_t Size );
int EXPORT Fuzz_Sound_ParseID3Tag( const uint8_t *Data, size_t Size )
{
	memset( &sound, 0, sizeof( sound ));
	Sound_ParseID3Tag( Data, Size );
	return 0;
}
#endif // XASH_LLVM_LIBFUZZER
