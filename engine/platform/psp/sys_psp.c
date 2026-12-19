/*
sys_psp.c - PSP system utils
Copyright (C) 2021 Sergey Galushko

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#include "platform/platform.h"
#include "platform/psp/ka/ka.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wstrict-prototypes"
#include <pspsdk.h>
#pragma GCC diagnostic pop
#include <pspkernel.h>
#include <psppower.h>
#include <pspge.h>
#include <pspctrl.h>
#include <pspdebug.h>
#include <ctype.h>
#include <unistd.h>
#include <fcntl.h>
#include <malloc.h>

PSP_MODULE_INFO( "Xash3D", PSP_MODULE_USER, 1, 0 );
PSP_MAIN_THREAD_ATTR( PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU );
PSP_MAIN_THREAD_STACK_SIZE_KB( 512 );
// current pspsdk: any negative heap size means "all free memory minus the threshold",
// the threshold is left for the game PRX modules (server and client, ~2.6 MB of files) and the
// Wi-Fi modules, loaded later: with 3 MB only ~32 KB were left once Wi-Fi was up, and a
// client PRX 24 KB bigger made the inet module fail to load (0x800208d9)
PSP_HEAP_SIZE_KB( -1 );
PSP_HEAP_THRESHOLD_SIZE_KB( 3 * 1024 + 256 );

#define PSP_MAX_ARGV     32
#define PSP_CMDLINE_FILE "start.cmd"

static int PSP_PowerCallback( int count, int arg, void *common )
{
	// TODO: suspend/resume, see P5 RAM in the old port
	return 0;
}

/*
===========
PSP_ExitCallback

HOME, then Yes in the system's dialog. The main thread quits on its next frame
the normal way (config saved, Wi-Fi left); if it doesn't within 5 s (stuck,
or in a long load), the game is ended from here
===========
*/
static volatile qboolean psp_exit_requested;

static int PSP_ExitCallback( int count, int arg, void *common )
{
	psp_exit_requested = true;
	sceKernelDelayThread( 5 * 1000 * 1000 );
	PSP_MeShutdown();
	sceKernelExitGame();
	return 0;
}

qboolean PSP_ExitRequested( void )
{
	return psp_exit_requested;
}

static int PSP_CallbackThread( SceSize args, void *argp )
{
	int cbid = sceKernelCreateCallback( "Exit Callback", PSP_ExitCallback, NULL );
	sceKernelRegisterExitCallback( cbid );

	cbid = sceKernelCreateCallback( "Power Callback", PSP_PowerCallback, NULL );
	scePowerRegisterCallback( 0, cbid );

	sceKernelSleepThreadCB();

	return 0;
}

static void PSP_SetupCallbacks( void )
{
	int thid = sceKernelCreateThread( "update_thread", PSP_CallbackThread, 0x11, 0xFA0, 0, NULL );

	if( thid >= 0 )
		sceKernelStartThread( thid, 0, NULL );
}

/*
===========
PSP_WatchdogThread

a main thread spinning without ever blocking starves every lower priority
thread, PSPLink's shell and the network stack included, and looks like a hard
freeze. If frames stop for a while, PSP_DemoteThread drops the main thread to
the lowest priority so PSPLink and the Wi-Fi console can answer again (thctx
<main uid> shows where it is stuck), and restores it once frames come back
(long map loads trigger this too, harmlessly)
===========
*/
#define PSP_WATCHDOG_SECONDS 15

static SceUID psp_main_thread;

// -nostdout: console and watchdog output only go to the log files, so a PSPLink
// run from ms0: leaves the USB link idle
qboolean psp_nostdout;
static size_t PSP_LargestFreeBlock( void );

// to stdout and to watchdog.log next to the game, for runs without PSPLink
void PSP_WatchdogLog( qboolean truncate, const char *fmt, ... )
{
	char buf[1100];
	va_list args;
	int len;

	va_start( args, fmt );
	len = vsnprintf( buf, sizeof( buf ), fmt, args );
	va_end( args );

	if( len < 0 )
		return;
	if( len >= sizeof( buf ))
		len = sizeof( buf ) - 1;

	if( !psp_nostdout )
		printf( "%s", buf );
	PSP_DbgConSendNow( buf ); // straight out, the main thread may be stuck

	// the last run's log stays for after a crash: its fatal error, crash report or stall
	if( truncate )
	{
		remove( "watchdog.prev.log" );
		rename( "watchdog.log", "watchdog.prev.log" );
	}

	// libc open: it resolves relative paths against the libc cwd, sceIoOpen
	// in a new thread doesn't
	int fd = open( "watchdog.log", O_WRONLY | O_CREAT | ( truncate ? O_TRUNC : O_APPEND ), 0777 );
	if( fd >= 0 )
	{
		write( fd, buf, len );
		close( fd );
	}
}

// main thread stack high-water mark, the stack starts out filled with 0xff
static void PSP_CheckMainStack( void )
{
	static SceKernelThreadInfo info;
	static size_t reported;

	if( !info.size )
	{
		info.size = sizeof( info );
		if( sceKernelReferThreadStatus( psp_main_thread, &info ) < 0 || !info.stack )
			return;
	}

	const uint32_t *p = (const uint32_t *)info.stack + 4; // skip the thread id at the bottom
	const uint32_t *end = (const uint32_t *)((byte *)info.stack + info.stackSize );

	while( p < end && *p == 0xffffffff )
		p++;

	size_t used = (byte *)end - (byte *)p;

	if( used >= reported + 8 * 1024 )
	{
		reported = used;
		PSP_WatchdogLog( false, "STACK: main thread used %u of %u KB\n", (uint)( used >> 10 ), (uint)( info.stackSize >> 10 ));
	}
}

const char * volatile psp_stage[PSP_STAGE_MAX] = { "-", "-", "-", "-" };
volatile int psp_stage_depth = PSP_STAGE_FIXED; // the fixed slots are always there

// what the stuck main thread is doing: the engine stages it entered last and its kernel
// state (waiting on what, or running: then the run clocks keep growing between reports)
static void PSP_WatchdogReportStall( void )
{
	static SceKernelThreadInfo info;
	char stages[512];
	int len = 0, depth = psp_stage_depth;

	stages[0] = 0;
	for( int i = 0; i < depth && i < PSP_STAGE_MAX && len < (int)sizeof( stages ); i++ )
		len += snprintf( stages + len, sizeof( stages ) - len, "%s%s", i ? " > " : "", psp_stage[i] ? psp_stage[i] : "?" );

	memset( &info, 0, sizeof( info ));
	info.size = sizeof( info );
	if( sceKernelReferThreadStatus( psp_main_thread, &info ) < 0 )
	{
		PSP_WatchdogLog( false, "STALL: stage %s (depth %d), no thread status\n", stages, depth );
		return;
	}

	PSP_WatchdogLog( false, "STALL: stage %s (depth %d) | status 0x%x wait type %d id 0x%x prio %d run clocks %u ms, preempted intr %u thread %u, release %u | ME %s\n",
		stages, depth, info.status, info.waitType, (uint)info.waitId, info.currentPriority,
		(uint)( info.runClocks.low / 1000 ), info.intrPreemptCount, info.threadPreemptCount, info.releaseCount, PSP_MeDescribe( ));
}

/*
===========
PSP_DemoteThread

the main thread below everything else after 2 s without a frame. Not in the
watchdog: the network stack's threads run below the main thread, so one that
spins starves them, and the watchdog's next sendto or sceNetGetMallocStat
waits for them forever (the kz_lain freezes: no stall report, the sound
thread looping the mix buffer). This one waits for nothing else
===========
*/
static volatile qboolean psp_main_demoted;
static int psp_demote_result;
static char psp_stall_path[288];

// below the network stack (0x27-0x30) and everything else; user threads go down to 0x77
#define PSP_DEMOTED_PRIO 0x70

// stall.log next to the game, kept across runs (up to 64 KB). sceIo, not libc: no lock
// the stuck thread could hold
static void PSP_StallWrite( const char *buf, int len )
{
	SceUID fd = sceIoOpen( psp_stall_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777 );

	if( fd < 0 )
		return;

	if( sceIoLseek32( fd, 0, PSP_SEEK_END ) > 64 * 1024 )
	{
		sceIoClose( fd );
		if(( fd = sceIoOpen( psp_stall_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777 )) < 0 )
			return;
	}

	sceIoWrite( fd, buf, len );
	sceIoClose( fd );
}

// every thread's state: a thread that spins is running or ready, and its run clocks
// grow by the time between two of these
static void PSP_StallSnapshot( int still_ms )
{
	static SceUID ids[64];
	static SceKernelThreadInfo info;
	static char buf[4096];
	const int size = sizeof( buf ) - 160; // room for one more line
	int count = 0, len;

	len = Q_snprintf( buf, sizeof( buf ), "STALL %d ms without a frame (frame %d, time %u ms): stage",
		still_ms, host.framecount, (uint)( sceKernelGetSystemTimeWide() / 1000 ));
	for( int i = 0; i < psp_stage_depth && i < PSP_STAGE_MAX && len < size; i++ )
		len += Q_snprintf( buf + len, sizeof( buf ) - len, "%s %s", i ? " >" : "", psp_stage[i] ? psp_stage[i] : "?" );
	if( len < size )
		len += Q_snprintf( buf + len, sizeof( buf ) - len, " | ME %s | demoted %d (0x%08x)\n", PSP_MeDescribe( ), psp_main_demoted, psp_demote_result );

	if( sceKernelGetThreadmanIdList( SCE_KERNEL_TMID_Thread, ids, ARRAYSIZE( ids ), &count ) < 0 )
		count = 0;

	for( int i = 0; i < count && i < (int)ARRAYSIZE( ids ) && len < size; i++ )
	{
		memset( &info, 0, sizeof( info ));
		info.size = sizeof( info );
		if( sceKernelReferThreadStatus( ids[i], &info ) < 0 )
			continue;

		const uint64_t run = ((uint64_t)info.runClocks.hi << 32 ) | info.runClocks.low;

		len += Q_snprintf( buf + len, sizeof( buf ) - len, "  %-24.24s 0x%08x status 0x%02x prio 0x%02x (0x%02x) wait %d id 0x%08x run %u ms, preempted intr %u thread %u%s\n",
			info.name, (uint)ids[i], info.status, info.currentPriority, info.initPriority, info.waitType, (uint)info.waitId,
			(uint)( run / 1000 ), info.intrPreemptCount, info.threadPreemptCount, ids[i] == psp_main_thread ? " (main)" : "" );
	}

	PSP_StallWrite( buf, Q_min( len, (int)sizeof( buf ) - 1 ));
}

static int PSP_DemoteThread( SceSize args, void *argp )
{
	int last = -1, still = 0;

	while( 1 )
	{
		sceKernelDelayThread( 250 * 1000 );

		if( host.framecount != last )
		{
			last = host.framecount;
			still = 0;
			if( psp_main_demoted )
			{
				sceKernelChangeThreadPriority( psp_main_thread, 0x20 );
				psp_main_demoted = false;
			}
			continue;
		}

		if( ++still == 8 && !psp_main_demoted )
		{
			psp_demote_result = sceKernelChangeThreadPriority( psp_main_thread, PSP_DEMOTED_PRIO );
			psp_main_demoted = true;
		}

		// the threads into stall.log after 15, 25 and 45 s: which one spins, if the
		// watchdog's report can't go out (it may wait for the network stack forever)
		if( still == 60 || still == 100 || still == 180 )
			PSP_StallSnapshot( still * 250 );
	}

	return 0;
}

static void PSP_CrashCheck( void );
static int PSP_WatchdogThread( SceSize args, void *argp )
{
	int last = -1, still = 0, seconds = 0;

	while( 1 )
	{
		sceKernelDelayThread( 1000 * 1000 );
		PSP_CheckMainStack();
		PSP_CrashCheck(); // a crash caught by the exception handler: report it

		// heartbeat, the last one tells when a hard freeze happened. On the
		// stick only without the PC console, once a minute: each append
		// holds up the game's own file reads for ~130 ms
		if( ++seconds % 5 == 0 )
		{
			char msg[128];

			Q_snprintf( msg, sizeof( msg ), "WATCHDOG: %d s, frame %d, net pool %d bytes free\n", seconds, host.framecount, PSP_NetPoolFree( ));
			if( !PSP_DbgConSendNow( msg ) && seconds % 60 == 0 )
				PSP_WatchdogLog( false, "%s", msg );
			else if( !psp_nostdout )
				printf( "%s", msg );
		}

		if( host.framecount != last )
		{
			last = host.framecount;
			if( still >= PSP_WATCHDOG_SECONDS )
				PSP_WatchdogLog( false, "WATCHDOG: frames again, main thread priority restored\n" );
			still = 0;
			continue;
		}

		if( ++still == PSP_WATCHDOG_SECONDS )
		{
			PSP_WatchdogLog( false, "WATCHDOG: no frame for %d s (frame %d), main thread 0x%08x %s\n",
				PSP_WATCHDOG_SECONDS, last, (uint)psp_main_thread, psp_main_demoted ? "demoted" : "not demoted" );
		}

		if( still >= PSP_WATCHDOG_SECONDS && ( still - PSP_WATCHDOG_SECONDS ) % 10 == 0 )
			PSP_WatchdogReportStall();

		if( still >= PSP_WATCHDOG_SECONDS )
			PSP_DbgConPollStalled(); // psp_restart from the PC
	}

	return 0;
}

static void PSP_StartWatchdog( void )
{
	psp_main_thread = sceKernelGetThreadId();

	int thid = sceKernelCreateThread( "xash_watchdog", PSP_WatchdogThread, 0x12, 0x8000, 0, NULL ); // vsnprintf + open() need a few KB each

	if( thid >= 0 )
		sceKernelStartThread( thid, 0, NULL );

	if( !getcwd( psp_stall_path, sizeof( psp_stall_path ) - 16 ))
		Q_strncpy( psp_stall_path, "ms0:/PSP/GAME/Xash3D", sizeof( psp_stall_path ));
	Q_strncat( psp_stall_path, "/stall.log", sizeof( psp_stall_path ));

	thid = sceKernelCreateThread( "xash_demote", PSP_DemoteThread, 0x11, 0x2000, 0, NULL ); // Q_snprintf
	if( thid >= 0 )
		sceKernelStartThread( thid, 0, NULL );
}

#if XASH_TIMER == TIMER_PSP
double Platform_DoubleTime( void )
{
	return (double)sceKernelGetSystemTimeWide() * 0.000001; // microseconds to seconds
}

void Platform_Sleep( int msec )
{
	sceKernelDelayThreadCB( msec * 1000 );
}
#endif // XASH_TIMER == TIMER_PSP

void PSP_DelayMicroseconds( int usec )
{
	sceKernelDelayThreadCB( usec > 0 ? usec : 1 );
}

void Platform_ShellExecute( const char *path, const char *parms )
{
}

#if XASH_MESSAGEBOX == MSGBOX_PSP
void Platform_MessageBox( const char *title, const char *message, qboolean parentMainWindow )
{
	static qboolean init = false;
	SceCtrlData pad;

	// also to watchdog.log and the Wi-Fi debug console: the dialog blocks the main thread
	PSP_WatchdogLog( false, "%s: %s\n", title, message );

	if( !init )
	{
		pspDebugScreenInit();
		init = true;
	}

	pspDebugScreenSetTextColor( 0x0080ff );
	pspDebugScreenPrintf( "\n\n\n\n%s:\n", title );
	pspDebugScreenSetTextColor( 0x0000ff );
	pspDebugScreenPrintData( message, Q_strlen( message ));
	pspDebugScreenSetTextColor( 0xffffff );
	pspDebugScreenPrintf( "\n\nPress X to continue.\n" );

	// under PSPLink nobody may be looking at the screen, don't block the engine forever
	char cwd[16] = "";
	const qboolean psplink = getcwd( cwd, sizeof( cwd )) && !Q_strnicmp( cwd, "host", 4 );
	const SceUInt64 deadline = sceKernelGetSystemTimeWide() + 10 * 1000 * 1000;

	// wait for the button to be released first, then pressed
	do
	{
		sceCtrlReadBufferPositive( &pad, 1 );
	} while( pad.Buttons & PSP_CTRL_CROSS );

	do
	{
		sceCtrlReadBufferPositive( &pad, 1 );

		if( psplink && sceKernelGetSystemTimeWide() > deadline )
			break;
	} while( !( pad.Buttons & PSP_CTRL_CROSS ));

	pspDebugScreenClear();
}
#endif // XASH_MESSAGEBOX == MSGBOX_PSP

/*
===========
PSP_GetArgv

The XMB starts us with only argv[0]. Additional arguments are read
from start.cmd next to the EBOOT, whitespace separated.
===========
*/
int PSP_GetArgv( int in_argc, char **in_argv, char ***out_argv )
{
	static char *argv[PSP_MAX_ARGV];
	int argc = 0, fd, size;
	char *buf, *p;

	*out_argv = in_argv;

	if( in_argc > 1 ) // started by PSPLink with arguments
		return in_argc;

	fd = sceIoOpen( PSP_CMDLINE_FILE, PSP_O_RDONLY, 0777 );
	if( fd < 0 )
		return in_argc;

	size = sceIoLseek( fd, 0, PSP_SEEK_END );
	sceIoLseek( fd, 0, PSP_SEEK_SET );

	buf = size > 0 ? malloc( size + 1 ) : NULL;
	if( !buf || sceIoRead( fd, buf, size ) != size )
	{
		free( buf );
		sceIoClose( fd );
		return in_argc;
	}
	sceIoClose( fd );
	buf[size] = 0;

	argv[argc++] = in_argc > 0 ? in_argv[0] : (char *)"xash";

	for( p = buf; *p && argc < PSP_MAX_ARGV - 1; )
	{
		while( *p && isspace( (unsigned char)*p ))
			*p++ = 0;

		if( !*p )
			break;

		argv[argc++] = p;

		while( *p && !isspace( (unsigned char)*p ))
			p++;
	}

	argv[argc] = NULL;
	*out_argv = argv;

	printf( "%s: %d arguments\n", PSP_CMDLINE_FILE, argc - 1 );

	return argc; // buf is never freed, argv points into it
}

/*
===========
PSP_LoadModule / PSP_UnloadModule

Load and start a PRX module, used by the library loader too
===========
*/
int PSP_LoadModule( const char *filename, int mpid, size_t argsize, void *argp )
{
	SceKernelLMOption option = { 0 };
	SceUID modid;
	int ret, status;

	option.size = sizeof( option );
	option.mpidtext = mpid;
	option.mpiddata = mpid;
	option.position = 0;
	option.access = 1;

	modid = sceKernelLoadModule( filename, 0, mpid ? &option : NULL );
	if( modid < 0 )
		return modid;

	ret = sceKernelStartModule( modid, argsize, argp, &status, NULL );
	if( ret < 0 )
	{
		sceKernelUnloadModule( modid );
		return ret;
	}

	return modid;
}

int PSP_UnloadModule( int modid, int *sce_code )
{
	int status = 0;
	SceKernelSMOption option = { 0 };

	// module_stop runs in a thread of its own: with the default stack the stop failed
	// with SCE_KERNEL_ERROR_NO_MEMORY once the server library was loaded (300 KB of
	// kernel memory left, the largest block 168 KB). It only runs the destructors
	option.size = sizeof( option );
	option.stacksize = 16 * 1024;
	option.priority = 0x20;

	*sce_code = sceKernelStopModule( modid, 0, NULL, &status, &option );

	if( *sce_code < 0 )
		return -2;
	else if( status == SCE_KERNEL_ERROR_NOT_STOPPED )
		return -1;

	*sce_code = sceKernelUnloadModule( modid );

	return *sce_code < 0 ? -2 : 0;
}

/*
===========
PSP_UnlockVRAM

PSP-2000 and later have 4 MB of VRAM, only 2 MB are mapped by default.
sceGeEdramSetSize changes that, it's a kernel function: through ka.prx (a small
kernel module, optional), the user stub or the custom firmware's kernel call
bridge, whichever works. A PSP-1000 refuses 4 MB.
===========
*/
#define PSP_VRAM_FULL_SIZE	0x400000
#define PSP_NID_GE_EDRAM_SET_SIZE	0x5BAA5439

// SystemCtrlForUser and KUBridge from PRO/ARK, declared here: their headers clash with pspsdk ones
typedef struct
{
	uint32_t arg[12];
	uint32_t ret1, ret2;
} psp_kcall_args_t;
unsigned int sctrlHENFindFunction( const char *mod_name, const char *library, unsigned int nid );
int kuKernelCall( void *func_addr, psp_kcall_args_t *args );

static char psp_vram_status[128] = "not tried";

static void PSP_UnlockVRAM( void )
{
	psp_kcall_args_t args = { 0 };
	int ret, code = 0, mod;
	unsigned int func;

	if( sceGeEdramGetSize() >= PSP_VRAM_FULL_SIZE )
	{
		Q_strncpy( psp_vram_status, "4 MB already mapped", sizeof( psp_vram_status ));
		return;
	}

	mod = PSP_LoadModule( "ka.prx", 1, 0, NULL );
	if( mod >= 0 )
	{
		ret = kaGeEdramGetHwSize();
		if( ret > 0 )
			kaGeEdramSetSize( ret );

		PSP_UnloadModule( mod, &code );

		if( sceGeEdramGetSize() >= PSP_VRAM_FULL_SIZE )
		{
			Q_strncpy( psp_vram_status, "4 MB through ka.prx", sizeof( psp_vram_status ));
			return;
		}
	}

	ret = sceGeEdramSetSize( PSP_VRAM_FULL_SIZE );
	if( sceGeEdramGetSize() >= PSP_VRAM_FULL_SIZE )
	{
		Q_strncpy( psp_vram_status, "4 MB through sceGe_user", sizeof( psp_vram_status ));
		return;
	}

	// kernel address of sceGeEdramSetSize, error codes are below 0x88000000
	func = sctrlHENFindFunction( "sceGE_Manager", "sceGe_driver", PSP_NID_GE_EDRAM_SET_SIZE );
	if( func >= 0x88000000 && func < 0x8C000000 )
	{
		args.arg[0] = PSP_VRAM_FULL_SIZE;
		code = kuKernelCall( (void *)func, &args );

		if( sceGeEdramGetSize() >= PSP_VRAM_FULL_SIZE )
		{
			Q_strncpy( psp_vram_status, "4 MB through the kernel call bridge", sizeof( psp_vram_status ));
			return;
		}
	}

	Q_snprintf( psp_vram_status, sizeof( psp_vram_status ),
		"2 MB (ka.prx 0x%08x, sceGe_user 0x%08x, sceGe_driver 0x%08x, kernel call 0x%08x ret 0x%08x)",
		mod, ret, func, code, (uint)args.ret1 );
}

/*
==================
crash handler

An unhandled CPU exception freezes the whole PSP (the watchdog and network
threads too), so a crash without PSPLink left nothing to go on. With -dbgcon
this handler is the kernel's default exception handler (as PSPLink's is): it
saves the registers of the first fault, skips the faulting instruction and
returns, so the game limps on long enough for the watchdog thread to send a
report (PSP_CrashCheck) to the Wi-Fi console. Later faults are only counted
until the report is out, then the next one is caught. EPC offsets in a module
go to psp-addr2line with the unstripped ELF.
==================
*/
#define PSP_NID_REGISTER_DEFAULT_EXC_HANDLER	0x565C0B0E

typedef struct
{
	volatile uint32_t	taken;		// 0
	uint32_t		gpr[32];	// 4 + 4 * n
	uint32_t		status;		// 132
	uint32_t		badvaddr;	// 136
	uint32_t		cause;		// 140
	uint32_t		epc;		// 144
	volatile uint32_t	skips;		// 148: faults skipped, the first one included
	int			reports;
} psp_crash_t;

psp_crash_t psp_crash __attribute__(( aligned( 64 ))); // global: the handler below uses it
void PSP_CrashHandler( void );

// entered in kernel mode with v0 and v1 in COP0 control registers 4 and 5; the
// two nops at the start are for the exception manager (as in pspsdk's handler).
// Saves the registers only when the record is free (taken == 0).
__asm__(
"	.set push\n"
"	.set noreorder\n"
"	.set noat\n"
"	.global PSP_CrashHandler\n"
"	.ent PSP_CrashHandler\n"
"PSP_CrashHandler:\n"
"	nop\n"
"	nop\n"
"	lui	$v0, %hi(psp_crash)\n"
"	addiu	$v0, $v0, %lo(psp_crash)\n"
"	lw	$v1, 0($v0)\n"
"	bnez	$v1, 1f\n"
"	nop\n"
"	li	$v1, 1\n"
"	sw	$v1, 0($v0)\n"
"	sw	$zero, 4($v0)\n"
"	sw	$at, 8($v0)\n"
"	cfc0	$v1, $4\n"
"	sw	$v1, 12($v0)\n"
"	cfc0	$v1, $5\n"
"	sw	$v1, 16($v0)\n"
"	sw	$a0, 20($v0)\n"
"	sw	$a1, 24($v0)\n"
"	sw	$a2, 28($v0)\n"
"	sw	$a3, 32($v0)\n"
"	sw	$t0, 36($v0)\n"
"	sw	$t1, 40($v0)\n"
"	sw	$t2, 44($v0)\n"
"	sw	$t3, 48($v0)\n"
"	sw	$t4, 52($v0)\n"
"	sw	$t5, 56($v0)\n"
"	sw	$t6, 60($v0)\n"
"	sw	$t7, 64($v0)\n"
"	sw	$s0, 68($v0)\n"
"	sw	$s1, 72($v0)\n"
"	sw	$s2, 76($v0)\n"
"	sw	$s3, 80($v0)\n"
"	sw	$s4, 84($v0)\n"
"	sw	$s5, 88($v0)\n"
"	sw	$s6, 92($v0)\n"
"	sw	$s7, 96($v0)\n"
"	sw	$t8, 100($v0)\n"
"	sw	$t9, 104($v0)\n"
"	sw	$k0, 108($v0)\n"
"	sw	$k1, 112($v0)\n"
"	sw	$gp, 116($v0)\n"
"	sw	$sp, 120($v0)\n"
"	sw	$fp, 124($v0)\n"
"	sw	$ra, 128($v0)\n"
"	mfc0	$v1, $12\n"
"	sw	$v1, 132($v0)\n"
"	mfc0	$v1, $8\n"
"	sw	$v1, 136($v0)\n"
"	mfc0	$v1, $13\n"
"	sw	$v1, 140($v0)\n"
"	mfc0	$v1, $14\n"
"	sw	$v1, 144($v0)\n"
"1:\n"
// skip the faulting instruction, or the branch and its delay slot (Cause.BD)
"	mfc0	$v1, $13\n"
"	bltz	$v1, 2f\n"
"	mfc0	$v1, $14\n"
"	b	3f\n"
"	addiu	$v1, $v1, 4\n"
"2:\n"
"	addiu	$v1, $v1, 8\n"
"3:\n"
"	mtc0	$v1, $14\n"
"	lw	$v1, 148($v0)\n"
"	addiu	$v1, $v1, 1\n"
"	sw	$v1, 148($v0)\n"
"	cfc0	$v0, $4\n"
"	cfc0	$v1, $5\n"
"	nop\n"
"	nop\n"
"	eret\n"
"	nop\n"
"	.end PSP_CrashHandler\n"
"	.set pop\n"
);

static void PSP_CrashInstall( void )
{
	psp_kcall_args_t args = { 0 };
	unsigned int func = sctrlHENFindFunction( "sceExceptionManager", "ExceptionManagerForKernel", PSP_NID_REGISTER_DEFAULT_EXC_HANDLER );
	int code;

	if( func < 0x88000000 || func >= 0x8C000000 )
	{
		Con_Printf( "crash handler: sceKernelRegisterDefaultExceptionHandler not found (0x%08x)\n", func );
		return;
	}

	args.arg[0] = (uint32_t)PSP_CrashHandler | 0x80000000; // its kernel segment address, as pspDebugInstallErrorHandler does
	code = kuKernelCall( (void *)func, &args );
	if( code < 0 || (int)args.ret1 < 0 )
		Con_Printf( "crash handler: not installed, kernel call 0x%08x ret 0x%08x\n", code, (uint)args.ret1 );
	else Con_Reportf( "crash handler installed\n" );
}

// the module a code address is in, as name+offset for psp-addr2line
static qboolean PSP_CrashWhere( uint32_t addr, char *out, size_t size )
{
	SceUID ids[64];
	int count = 0;

	if( sceKernelGetModuleIdList( ids, sizeof( ids ), &count ) < 0 )
		return false;

	for( int i = 0; i < count && i < 64; i++ )
	{
		SceKernelModuleInfo info;

		memset( &info, 0, sizeof( info ));
		info.size = sizeof( info );
		if( sceKernelQueryModuleInfo( ids[i], &info ) < 0 )
			continue;

		if( addr >= info.text_addr && addr < info.text_addr + info.text_size )
		{
			Q_snprintf( out, size, "%s+0x%x", info.name, (uint)( addr - info.text_addr ));
			return true;
		}
	}

	return false;
}

static void PSP_CrashTest_f( void )
{
	PSP_DbgConSendNow( "crash test: writing to address 4\n" );
	*(volatile int *)4 = 0;
	Con_Printf( "crash test: survived\n" );
}

static void PSP_CrashStatus_f( void )
{
	Con_Printf( "crash handler: %u faults skipped, %d reported, last reported epc 0x%08x\n", (uint)psp_crash.skips, psp_crash.reports, (uint)psp_crash.epc );
}

static void PSP_Threads_f( void )
{
	SceUID ids[64];
	int count = 0;

	if( sceKernelGetThreadmanIdList( SCE_KERNEL_TMID_Thread, ids, 64, &count ) < 0 )
		return;

	for( int i = 0; i < count && i < 64; i++ )
	{
		SceKernelThreadInfo info;
		uint32_t p, end;

		memset( &info, 0, sizeof( info ));
		info.size = sizeof( info );
		if( sceKernelReferThreadStatus( ids[i], &info ) < 0 )
			continue;

		p = (uint32_t)info.stack;
		end = p + info.stackSize;
		if( p < 0x08800000 || end > 0x0C000000 )
		{
			Con_Printf( "thread %-28s prio 0x%02x stack %6d at 0x%08x\n", info.name, info.currentPriority, info.stackSize, (uint)p );
			continue;
		}

		while( p < end && *(volatile uint32_t *)p == 0xffffffff )
			p += 4;
		Con_Printf( "thread %-28s prio 0x%02x stack %6d used %6d at 0x%08x\n", info.name, info.currentPriority, info.stackSize, (int)( end - p ), (uint)info.stack );
	}
}

static void PSP_CrashCheck( void )
{
	static const char *names[32] = { "zr", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
		"s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra" };
	char where[64], line[256];
	SceKernelThreadInfo info;
	uint32_t sp;
	int len = 0;

	if( !psp_crash.taken || psp_crash.reports >= 4 ) // a fault in a loop: the first few
		return;
	psp_crash.reports++;

	// the crashed thread: the one whose stack has the saved sp
	memset( &info, 0, sizeof( info ));
	{
		SceUID ids[64];
		int count = 0;

		sceKernelGetThreadmanIdList( SCE_KERNEL_TMID_Thread, ids, 64, &count );
		for( int i = 0; i < count && i < 64; i++ )
		{
			SceKernelThreadInfo ti;

			memset( &ti, 0, sizeof( ti ));
			ti.size = sizeof( ti );
			if( sceKernelReferThreadStatus( ids[i], &ti ) < 0 )
				continue;
			if( psp_crash.gpr[29] >= (uint32_t)ti.stack && psp_crash.gpr[29] < (uint32_t)ti.stack + ti.stackSize )
			{
				info = ti;
				break;
			}
		}
	}

	PSP_WatchdogLog( false, "CRASH: thread \"%s\", cause 0x%08x (exc %u), badvaddr 0x%08x, status 0x%08x, %u faults skipped\n",
		info.name, (uint)psp_crash.cause, (uint)(( psp_crash.cause >> 2 ) & 31 ),
		(uint)psp_crash.badvaddr, (uint)psp_crash.status, (uint)psp_crash.skips );

	if( !PSP_CrashWhere( psp_crash.epc, where, sizeof( where )))
		Q_strncpy( where, "?", sizeof( where ));
	PSP_WatchdogLog( false, "CRASH: epc 0x%08x %s\n", (uint)psp_crash.epc, where );
	if( !PSP_CrashWhere( psp_crash.gpr[31], where, sizeof( where )))
		Q_strncpy( where, "?", sizeof( where ));
	PSP_WatchdogLog( false, "CRASH: ra 0x%08x %s\n", (uint)psp_crash.gpr[31], where );

	for( int i = 0; i < 32; i++ )
	{
		len += Q_snprintf( line + len, sizeof( line ) - len, "%s %08x ", names[i], (uint)psp_crash.gpr[i] );
		if( i % 8 == 7 )
		{
			PSP_WatchdogLog( false, "CRASH: %s\n", line );
			len = 0;
		}
	}

	// poor man's backtrace: the code addresses on the crashed thread's stack
	sp = psp_crash.gpr[29];
	if( sp >= 0x08800000 && sp < 0x0C000000 && !( sp & 3 ))
	{
		int found = 0;

		for( uint32_t p = sp; p < sp + 4096 && p < 0x0C000000 && found < 24; p += 4 )
		{
			uint32_t v = *(volatile uint32_t *)p;

			if( v < 0x08800000 || v >= 0x0C000000 || ( v & 3 ))
				continue;
			if( !PSP_CrashWhere( v, where, sizeof( where )))
				continue;
			PSP_WatchdogLog( false, "CRASH: stack +0x%03x 0x%08x %s\n", (uint)( p - sp ), (uint)v, where );
			found++;
		}
	}
	PSP_WatchdogLog( false, "CRASH: end of report\n" );
	psp_crash.taken = 0; // catch the next one
}


/*
===========
PSP_MemInfo_f

the engine heap is one newlib arena sized at startup (all free memory minus
PSP_HEAP_THRESHOLD_SIZE_KB), memlist only shows what the engine pools hold
===========
*/
static size_t PSP_LargestFreeBlock( void )
{
	size_t lo = 0, hi = 64 << 20;

	// binary search for the biggest malloc that still succeeds
	while( hi - lo > 4096 )
	{
		size_t mid = lo + ( hi - lo ) / 2;

		if( PSP_SessionHasBlock( mid ))
			lo = mid;
		else hi = mid;
	}

	return lo;
}

static size_t psp_heap_size; // at startup, both heaps (heap_psp.c)

/*
===========
PSP_PlayerModelFits

players bring their own models: not over the memory the map needs
===========
*/
qboolean PSP_PlayerModelFits( const char *name )
{
	// the file in one piece, its textures and 1.5 MB for the rest of the game
	const size_t size = FS_FileSize( name, false ), total = size * 2 + 1536 * 1024;

	return PSP_HeapFree() >= total && PSP_HeapHasBlock( size + 256 * 1024 );
}

/*
===========
PSP_StickFreeBytes

free space on the device the game runs from (ms0: or ef0:), -1 if unknown
(host0: under PSPLink)
===========
*/
int64_t PSP_StickFreeBytes( void )
{
	struct
	{
		uint max_clusters;
		uint free_clusters;
		uint max_sectors;
		uint sector_size;
		uint sectors_per_cluster;
	} info, *pinfo = &info;
	char cwd[256], dev[16];
	const char *colon;

	if( !getcwd( cwd, sizeof( cwd )) || !( colon = Q_strchr( cwd, ':' )) || colon - cwd + 2 > sizeof( dev ))
		return -1;

	if( Q_strnicmp( cwd, "ms", 2 ) && Q_strnicmp( cwd, "ef", 2 ))
		return -1;

	Q_strncpy( dev, cwd, colon - cwd + 2 ); // with the colon

	// MScmGetFreeSpace: the argument is a pointer to the struct
	if( sceIoDevctl( dev, 0x02425818, &pinfo, sizeof( pinfo ), NULL, 0 ) < 0 )
		return -1;

	return (int64_t)info.free_clusters * info.sectors_per_cluster * info.sector_size;
}

void PSP_PrintMemInfo( void )
{
	struct mallinfo mi = mallinfo();
	psp_heapinfo_t hi;

	PSP_HeapInfo( &hi );
	if( hi.split )
	{
		Con_Printf( "session heap: %u of %u KB in use, %u KB at most since the last map, largest block %u KB\n",
			(uint)( hi.session_used >> 10 ), (uint)( hi.session_size >> 10 ), (uint)( hi.session_peak >> 10 ),
			(uint)( PSP_LargestFreeBlock() >> 10 ));
		Con_Printf( "map heap: %u of %u KB in use in %u blocks, largest block %u KB, made again %u times\n",
			(uint)( hi.map_used >> 10 ), (uint)( hi.map_size >> 10 ), hi.map_blocks,
			(uint)( PSP_MapLargestBlock() >> 10 ), hi.resets );
		if( hi.to_session || hi.to_map )
			Con_Printf( "  in the other heap: %u map blocks, %u session blocks\n", hi.to_session, hi.to_map );
	}
	else
	{
		Con_Printf( "heap: %u KB in use, %u KB free inside the arena (arena %u KB)\n",
			(uint)( mi.uordblks >> 10 ), (uint)( mi.fordblks >> 10 ), (uint)( mi.arena >> 10 ));
		Con_Printf( "heap: largest malloc %u KB\n", (uint)( PSP_LargestFreeBlock() >> 10 ));
	}
	Con_Printf( "kernel: %u KB free, largest block %u KB (game modules come from here)\n",
		(uint)( sceKernelTotalFreeMemSize() >> 10 ), (uint)( sceKernelMaxFreeMemSize() >> 10 ));

	size_t vused, vtotal;
	int vblocks;

	PSP_VolatileInfo( &vused, &vblocks, &vtotal );
	Con_Printf( "P5 RAM: %u KB in use in %d blocks (of %u KB)\n", (uint)( vused >> 10 ), vblocks, (uint)( vtotal >> 10 ));
	Con_Printf( "VRAM: %s\n", psp_vram_status );
	Con_Printf( "memory stick: %d KB free\n", (int)( PSP_StickFreeBytes() >> 10 ));
	Con_Printf( "battery: %d%%, %d mV, %s\n", scePowerGetBatteryLifePercent(), scePowerGetBatteryVolt(), scePowerIsPowerOnline() ? "plugged in" : "not plugged in" );
}

/*
===========
PSP_HeapMap_f

newlib's malloc (mallocr) from the inside: the free blocks by size, the blocks in use
by size, the small ones that split big free spaces, and a map of the arena
===========
*/
extern char *__malloc_sbrk_base;
extern void *__malloc_av_[];
void __malloc_lock( struct _reent * );
void __malloc_unlock( struct _reent * );

#define HEAPMAP_BUCKETS	9
#define HEAPMAP_CELLS	128

static const uint heapmap_limits[HEAPMAP_BUCKETS] = { 256, 1024, 4096, 16384, 65536, 131072, 262144, 524288, 0xffffffff };
static const char *heapmap_names[HEAPMAP_BUCKETS] = { "<256", "<1K", "<4K", "<16K", "<64K", "<128K", "<256K", "<512K", ">=512K" };

typedef struct
{
	uint count[2][HEAPMAP_BUCKETS];	// free, in use
	uint bytes[2][HEAPMAP_BUCKETS];
	uint pins, pinbytes;	// in-use runs under 4 KB between two free blocks of 32 KB or more
	uint pinhist[HEAPMAP_BUCKETS];
	uint cellfree[HEAPMAP_CELLS];
	uint chunks, top, span;
	qboolean ok;
} heapmap_t;

static int PSP_HeapBucket( uint size )
{
	int b = 0;

	while( size >= heapmap_limits[b] )
		b++;
	return b;
}

// from the first chunk to the top one, false if the sizes don't lead there
static qboolean PSP_HeapWalk( heapmap_t *m, byte *start, byte *top )
{
	byte *p = start;
	uint lastfree = 0, run = 0;

	memset( m, 0, sizeof( *m ));
	m->span = top - start;
	if( m->span == 0 || m->span > 64 * 1024 * 1024 )
		return false;

	while( p < top )
	{
		const uint size = ((uint *)p)[1] & ~3u;

		if( size < 16 || ( size & 7 ) || p + size > top )
			return false;

		const qboolean inuse = ( ((uint *)( p + size ))[1] & 1 ) != 0;
		const int b = PSP_HeapBucket( size );

		m->count[inuse][b]++;
		m->bytes[inuse][b] += size;
		m->chunks++;

		if( inuse )
			run += size;
		else
		{
			if( run && run < 4096 && lastfree >= 32768 && size >= 32768 )
			{
				m->pins++;
				m->pinbytes += run;
				m->pinhist[PSP_HeapBucket( run )]++;
			}
			run = 0;
			lastfree = size;

			// the free bytes per cell of the map
			for( uint ofs = p - start, end = ofs + size; ofs < end; )
			{
				const uint cell = Q_min( (uint)(( uint64_t )ofs * HEAPMAP_CELLS / m->span ), HEAPMAP_CELLS - 1 );
				const uint cellend = (uint)((( uint64_t )( cell + 1 ) * m->span + HEAPMAP_CELLS - 1 ) / HEAPMAP_CELLS );
				const uint n = cellend > ofs ? Q_min( end, cellend ) - ofs : end - ofs;

				m->cellfree[cell] += n;
				ofs += n;
			}
		}
		p += size;
	}

	m->top = ((uint *)top)[1] & ~3u;
	return p == top;
}

const char *Mem_PSPOwner( const void *data, char *buf, size_t size ); // engine/common/zone.c

#define HEAPOWN_MAX	48

typedef struct
{
	char	name[80];
	uint	count, bytes;
} heapowner_t;

/*
the blocks in use of 4 KB or more next to a free one of 32 KB or more (what keeps the
free ones apart), by owner: a pool and the line that allocated it, or a malloc
(the renderer's own: polygon chunks, mesh copies...) by size
*/
static int PSP_HeapOwners( byte *start, byte *top, heapowner_t *own )
{
	uint prevsize = 0;
	qboolean prevfree = false;
	int num = 0;

	for( byte *p = start; p < top; )
	{
		const uint size = ((uint *)p)[1] & ~3u;
		const qboolean inuse = ( ((uint *)( p + size ))[1] & 1 ) != 0;
		byte *next = p + size;

		if( inuse && size >= 4096 )
		{
			qboolean nextfree = false;

			if( next < top )
			{
				const uint nsize = ((uint *)next)[1] & ~3u;
				nextfree = nsize >= 32768 && !( ((uint *)( next + nsize ))[1] & 1 );
			}

			if(( prevfree && prevsize >= 32768 ) || nextfree )
			{
				char buf[80];
				const char *name = Mem_PSPOwner( p + 8, buf, sizeof( buf ));
				int i;

				if( !name )
				{
					Q_snprintf( buf, sizeof( buf ), "malloc %s", heapmap_names[PSP_HeapBucket( size )] );
					name = buf;
				}

				for( i = 0; i < num && Q_strcmp( own[i].name, name ); i++ );
				if( i == num && num < HEAPOWN_MAX )
				{
					Q_strncpy( own[num].name, name, sizeof( own[num].name ));
					own[num].count = own[num].bytes = 0;
					num++;
				}
				if( i < num )
				{
					own[i].count++;
					own[i].bytes += size;
				}
			}
		}

		prevfree = !inuse;
		prevsize = size;
		p = next;
	}

	return num;
}

static int PSP_HeapOwnerCmp( const void *a, const void *b )
{
	const heapowner_t *x = a, *y = b;

	return x->bytes < y->bytes ? 1 : x->bytes > y->bytes ? -1 : 0;
}

static void PSP_HeapMap_f( void )
{
	static heapmap_t m;
	static heapowner_t own[HEAPOWN_MAX];
	const qboolean owners = Cmd_Argc() > 1 && !Q_stricmp( Cmd_Argv( 1 ), "owners" );
	byte *base = (byte *)__malloc_sbrk_base;
	byte *start = NULL;
	int numown = 0;

	__malloc_lock( _REENT );
	byte *top = (byte *)__malloc_av_[2]; // mallocr: top is bin_at( 0 )->fd
	m.ok = false;
	// the alignment correction mallocr did at the start isn't kept: the start that walks to top
	for( int corr = 0; corr < 16 && !m.ok && base != (byte *)-1 && base && top > base; corr += 4 )
	{
		m.ok = PSP_HeapWalk( &m, base + corr, top );
		start = base + corr;
	}
	if( m.ok && owners )
		numown = PSP_HeapOwners( start, top, own );
	__malloc_unlock( _REENT );

	if( !m.ok )
	{
		Con_Printf( "heap map: can't walk the heap (base %p, top %p)\n", (void *)base, (void *)top );
		return;
	}

	Con_Printf( "heap map: %u KB from %p, %u blocks, %u KB not touched yet (top)\n", m.span >> 10, (void *)base, m.chunks, m.top >> 10 );
	Con_Printf( "  size      free: count      KB   in use: count      KB\n" );
	for( int b = 0; b < HEAPMAP_BUCKETS; b++ )
		Con_Printf( "  %-7s %12u %7u %14u %7u\n", heapmap_names[b], m.count[0][b], m.bytes[0][b] >> 10, m.count[1][b], m.bytes[1][b] >> 10 );
	Con_Printf( "  pins (in use < 4 KB between free >= 32 KB): %u, %u KB: <256 %u, <1K %u, <4K %u\n", m.pins, m.pinbytes >> 10, m.pinhist[0], m.pinhist[1], m.pinhist[2] );

	// a character per 1/128 of the arena: ' ' > 90 % free, '.' > 50 %, ':' > 10 %, '#' less
	char line[HEAPMAP_CELLS / 2 + 1];
	const uint cellsize = m.span / HEAPMAP_CELLS;

	for( int half = 0; half < 2; half++ )
	{
		for( int i = 0; i < HEAPMAP_CELLS / 2; i++ )
		{
			const uint f = cellsize ? (uint)(( uint64_t )m.cellfree[half * HEAPMAP_CELLS / 2 + i] * 100 / cellsize ) : 0;

			line[i] = f > 90 ? ' ' : f > 50 ? '.' : f > 10 ? ':' : '#';
		}
		line[HEAPMAP_CELLS / 2] = 0;
		Con_Printf( "  |%s| %u KB each\n", line, cellsize >> 10 );
	}

	if( !owners )
		return;

	qsort( own, numown, sizeof( own[0] ), PSP_HeapOwnerCmp );
	Con_Printf( "  in use (>= 4 KB) next to free blocks of 32 KB or more, by owner:\n" );
	for( int i = 0; i < numown; i++ )
		Con_Printf( "  %6u KB %4u  %s\n", own[i].bytes >> 10, own[i].count, own[i].name );
}

void PSP_RegisterCommands( void )
{
	Cmd_AddCommand( "psp_meminfo", PSP_PrintMemInfo, "print free heap and kernel memory" );
	Cmd_AddCommand( "psp_crashtest", PSP_CrashTest_f, "write to address 4 in the main thread (tests the crash handler)" );
	Cmd_AddCommand( "psp_crashstatus", PSP_CrashStatus_f, "faults the crash handler caught" );
	Cmd_AddCommand( "psp_threads", PSP_Threads_f, "threads, their priority and stack use" );
	PSP_HeapRegisterCommands();
	Cmd_AddCommand( "psp_heapmap", PSP_HeapMap_f, "free and used heap blocks by size, a map of the heap; owners: who keeps the free ones apart" );
	PSP_NetRegisterCommands();
	PSP_MeRegisterCommands();
	PSP_MemGraphInit();
	PSP_DbgConInit();
}

void PSP_Init( void )
{
	// disable FPU exceptions (division by zero and etc...)
	pspSdkDisableFPUExceptions();

	psp_nostdout = Sys_CheckParm( "-nostdout" );
	if( psp_nostdout ) // stray printf()s too
		freopen( "stdout.log", "w", stdout );

	PSP_SetupCallbacks();
	// reports crashes over the Wi-Fi console; before the game libraries load
	if( Sys_CheckParm( "-dbgcon" ))
		PSP_CrashInstall();

	psp_heap_size = mallinfo().uordblks + PSP_LargestFreeBlock();

	// the map heap from the rest, before the engine allocates its pools
	PSP_HeapSplit( psp_heap_size );

	// compare XMB and PSPLink launches, they don't get the same memory
	PSP_WatchdogLog( true, "start: heap %u KB free (largest malloc), kernel %u KB free (largest block %u KB)\n",
		(uint)( PSP_LargestFreeBlock() >> 10 ), (uint)( sceKernelTotalFreeMemSize() >> 10 ),
		(uint)( sceKernelMaxFreeMemSize() >> 10 ));

	PSP_StartWatchdog();

	// set max CPU/GPU frequency
	scePowerSetClockFrequency( 333, 333, 166 );

	PSP_UnlockVRAM();
	PSP_WatchdogLog( false, "VRAM: %s\n", psp_vram_status );

	// P5 RAM for MEM_VOLATILE pools
	PSP_VolatileInit();
}

void PSP_Shutdown( void )
{
	PSP_MeShutdown();
	PSP_NetShutdown();
	PSP_VolatileShutdown();
}
