/*
sndcache_psp.h - PSP: compressed and streamed sounds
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

#ifndef SNDCACHE_PSP_H
#define SNDCACHE_PSP_H

/*
IMA ADPCM, mono: blocks of S_ADPCM_BLOCK samples, each with the predictor (the
sample before it, exact) and the step index, then a nibble per sample, the low
one first. A quarter of 16 bit, half of 8 bit PCM. Decoded into 16 bit samples
by the mixer, S_ADPCM_RUN at most at once
*/
#define S_ADPCM_BLOCK		256
#define S_ADPCM_BLOCKBYTES	( 4 + S_ADPCM_BLOCK / 2 )
#define S_ADPCM_RUN		2048

// a WF_PSPADPCM sound from a WF_PCMDATA mono one, NULL if there's no memory
wavdata_t *S_AdpcmEncode( const wavdata_t *pcm, poolhandle_t pool );

// count samples from start into out; no libc and no syscalls, it runs on the ME too
void S_AdpcmDecode( const byte *data, uint start, uint count, int16_t *out );

/*
Streamed sounds (WF_PSPSTREAM): big WAV files stay on the stick. Their wavdata_t
has the sound's format and length and an s_streaminfo_t as its buffer. A
channel that plays one gets a slot with a ring buffer, a thread fills it from
the file. Positions in the ring are counted from the channel's start ("virtual"
frames, they don't wrap at the loop)
*/
typedef struct
{
	char	path[256];	// the full path for sceIoOpen
	int	data_ofs;	// of the samples in the file
} s_streaminfo_t;

// from the file's first and last bytes (S_STREAM_HEAD and S_STREAM_TAIL of them),
// NULL if it can't be streamed (not PCM, or a part of the header is elsewhere)
#define S_STREAM_HEAD	8192
#define S_STREAM_TAIL	4096
wavdata_t *S_StreamProbe( const char *path, const byte *head, int headsize, const byte *tail, int tailsize, int filesize, poolhandle_t pool );

typedef struct s_stream_s s_stream_t;

// a slot for a channel, from the sound's frame start, NULL if there is none free
s_stream_t *S_StreamOpen( const wavdata_t *wav, uint start, qboolean loop );

// the channel's done with it (it's freed later, when the thread has let it go)
void S_StreamClose( s_stream_t *s );

// frames from virtual position pos in one piece, with *audio pointing to them;
// 0 for now when *eof is false. The thread may then write up to pos + ring size
int S_StreamSamples( s_stream_t *s, uint pos, int count, const void **audio, qboolean *eof );

// once per paint chunk, before S_StreamSamples: the Media Engine is done with what
// it was given before, it reads from pos on
void S_StreamMark( s_stream_t *s, uint pos );

// the sound's frame at virtual position pos (to start again from there later)
uint S_StreamSoundPosition( const s_stream_t *s, uint pos );

// once a frame: wakes the thread, frees what it has let go
void S_StreamThink( void );

// all slots closed and freed (map change, shutdown); the channels must not use them anymore
void S_StreamShutdown( void );

// streams open, bytes in their rings
int S_StreamInfo( size_t *bytes );

#endif // SNDCACHE_PSP_H
