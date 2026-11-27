/*
aio_psp.c - PSP: reads a file in the background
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
Opening a file on the memory stick takes ~30 ms, reading it a few more. One
file at a time in each slot (PSP_AIO_SOUNDS, PSP_AIO_MODELS, PSP_AIO_ANIMS): PSP_AioOpen,
then PSP_AioRead (or a part of it: PSP_AioReadEnds, PSP_AioReadRange) once its size is
known, or PSP_AioReset. A slot has a thread of its
own, it only waits in the kernel and uses no engine or libc functions.
*/

#include "common.h"
#include "platform/platform.h"
#include <pspkernel.h>
#include <unistd.h>

typedef struct
{
	SceUID		thread, sema;	// the semaphore: a command
	volatile int	state;		// PSP_AIO
	char		path[MAX_SYSPATH * 2];
	SceUID		fd;
	int		size;
	byte		*buffer;
	int		head, tail;	// PSP_AioReadEnds: bytes from the start and the end, 0 for all
	int		range_ofs, range_size;	// PSP_AioReadRange: range_size bytes from range_ofs on, 0 for all
} psp_aio_t;

static psp_aio_t aio_slots[PSP_AIO_SLOTS] = { { -1, -1 }, { -1, -1 }, { -1, -1 } };

static int PSP_AioThread( SceSize args, void *argp )
{
	psp_aio_t *const p = &aio_slots[*(const int *)argp];
#define aio ( *p )

	while( sceKernelWaitSema( aio.sema, 1, NULL ) >= 0 )
	{
		if( aio.state == PSP_AIO_OPENING )
		{
			aio.fd = sceIoOpen( aio.path, PSP_O_RDONLY, 0 );
			aio.size = 0;
			if( aio.fd < 0 )
			{
				aio.state = PSP_AIO_FAILED;
				continue;
			}

			aio.size = sceIoLseek32( aio.fd, 0, PSP_SEEK_END );
			sceIoLseek32( aio.fd, 0, PSP_SEEK_SET );
			aio.state = PSP_AIO_OPEN;
		}
		else if( aio.state == PSP_AIO_READING && aio.range_size )
		{
			qboolean ok = sceIoLseek32( aio.fd, aio.range_ofs, PSP_SEEK_SET ) == aio.range_ofs
				&& sceIoRead( aio.fd, aio.buffer, aio.range_size ) == aio.range_size;

			sceIoClose( aio.fd );
			aio.fd = -1;
			aio.state = ok ? PSP_AIO_DONE : PSP_AIO_FAILED;
		}
		else if( aio.state == PSP_AIO_READING && aio.head )
		{
			int n = sceIoRead( aio.fd, aio.buffer, aio.head );
			qboolean ok = n == aio.head;

			if( ok && sceIoLseek32( aio.fd, aio.size - aio.tail, PSP_SEEK_SET ) >= 0 )
				ok = sceIoRead( aio.fd, aio.buffer + (( aio.head + 63 ) & ~63 ), aio.tail ) == aio.tail;
			else ok = false;

			sceIoClose( aio.fd );
			aio.fd = -1;
			aio.state = ok ? PSP_AIO_DONE : PSP_AIO_FAILED;
		}
		else if( aio.state == PSP_AIO_READING )
		{
			int done = 0;

			while( done < aio.size )
			{
				const int n = sceIoRead( aio.fd, aio.buffer + done, aio.size - done );

				if( n <= 0 )
					break;
				done += n;
			}

			sceIoClose( aio.fd );
			aio.fd = -1;
			aio.state = done == aio.size ? PSP_AIO_DONE : PSP_AIO_FAILED;
		}
	}

	return 0;
#undef aio
}

#define aio aio_slots[slot]

int PSP_AioState( int slot )
{
	return aio.state;
}

int PSP_AioSize( int slot )
{
	return aio.size;
}

// only when idle
qboolean PSP_AioOpen( int slot, const char *path )
{
	char cwd[MAX_SYSPATH];

	if( aio.state != PSP_AIO_IDLE )
		return false;

	if( aio.thread < 0 )
	{
		if( aio.sema < 0 )
			aio.sema = sceKernelCreateSema( "xash_aio", 0, 0, 1, NULL );
		if( aio.sema < 0 )
			return false;

		// it hardly runs, but must not wait for the main thread to sleep
		aio.thread = sceKernelCreateThread( "xash_aio", PSP_AioThread, 0x1c, 0x1000, PSP_THREAD_ATTR_USER, NULL );
		if( aio.thread < 0 )
			return false;

		if( sceKernelStartThread( aio.thread, sizeof( slot ), &slot ) < 0 )
		{
			sceKernelDeleteThread( aio.thread );
			aio.thread = -1;
			return false;
		}
	}

	// the working directory is a thread's own
	if( !Q_strchr( path, ':' ) && getcwd( cwd, sizeof( cwd )))
	{
		if( Q_snprintf( aio.path, sizeof( aio.path ), "%s/%s", cwd, path ) < 0 )
			return false;
	}
	else Q_strncpy( aio.path, path, sizeof( aio.path ));

	aio.fd = -1;
	aio.state = PSP_AIO_OPENING;
	sceKernelSignalSema( aio.sema, 1 );
	return true;
}

// PSP_AIO_OPEN: all of it into buffer, that stays until PSP_AIO_DONE or PSP_AIO_FAILED
// and has whole cache lines of its own
void PSP_AioRead( int slot, void *buffer )
{
	if( aio.state != PSP_AIO_OPEN )
		return;

	aio.buffer = buffer;
	aio.head = aio.tail = 0;
	aio.range_size = 0;
	aio.state = PSP_AIO_READING;
	sceKernelSignalSema( aio.sema, 1 );
}

// PSP_AIO_OPEN: head bytes from the start into buffer, tail bytes from the end after
// them (from the next cache line on); both no more than the file
void PSP_AioReadEnds( int slot, void *buffer, int head, int tail )
{
	if( aio.state != PSP_AIO_OPEN || head <= 0 || tail <= 0 || head > aio.size || tail > aio.size )
		return;

	aio.buffer = buffer;
	aio.head = head;
	aio.tail = tail;
	aio.range_size = 0;
	aio.state = PSP_AIO_READING;
	sceKernelSignalSema( aio.sema, 1 );
}

// PSP_AIO_OPEN: size bytes from offset on into buffer, all inside the file
void PSP_AioReadRange( int slot, void *buffer, int offset, int size )
{
	if( aio.state != PSP_AIO_OPEN || offset < 0 || size <= 0 || offset > aio.size || size > aio.size - offset )
		return;

	aio.buffer = buffer;
	aio.head = aio.tail = 0;
	aio.range_ofs = offset;
	aio.range_size = size;
	aio.state = PSP_AIO_READING;
	sceKernelSignalSema( aio.sema, 1 );
}

// idle again, waits for what's being done
void PSP_AioReset( int slot )
{
	while( aio.state == PSP_AIO_OPENING || aio.state == PSP_AIO_READING )
		sceKernelDelayThread( 1000 );

	if( aio.state == PSP_AIO_OPEN && aio.fd >= 0 )
		sceIoClose( aio.fd );

	aio.fd = -1;
	aio.state = PSP_AIO_IDLE;
}
