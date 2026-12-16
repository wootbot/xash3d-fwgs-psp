/*
clientlib_psp.c - choose the client library (Half-Life's or a mod's) from the menu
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
The client library is loaded once, at startup, before the configs run, so the
choice can't be an archived cvar: it is kept in psp_client.txt in the game
directory. It holds a library name: "client" (cl_dlls/client_psp_mipsel.prx,
the default) or e.g. "sevenkewp" (cl_dlls/sevenkewp_psp_mipsel.prx).
"psp_setclient <name>" saves it and restarts the game; the read-only cvar
psp_client tells the menu which one is loaded. -clientlib still overrides it.

A mod's client that crashes at startup must not lock the player out: while it
loads, psp_client.try exists. Found at startup, the last try didn't get through
the client's initialisation, so the Half-Life client is loaded instead and the
choice is reset.
*/

#include "common.h"
#include "platform/platform.h"
#include "library.h"

#define CLIENTLIB_FILE    "psp_client.txt"
#define CLIENTLIB_DEFAULT "client"
#define CLIENTLIB_TRY     "psp_client.try"

static CVAR_DEFINE_AUTO( psp_client, CLIENTLIB_DEFAULT, FCVAR_READ_ONLY, "the client library loaded at startup (psp_setclient changes it)" );

static qboolean PSP_ClientLibValidName( const char *name )
{
	const char *p;

	if( COM_StringEmpty( name ) || Q_strlen( name ) > 32 )
		return false;

	for( p = name; *p; p++ )
	{
		if( !isalnum( *p ) && *p != '_' )
			return false;
	}
	return true;
}

static void PSP_SetClient_f( void )
{
	file_t *f;
	const char *name;

	if( Cmd_Argc() != 2 )
	{
		Con_Printf( S_USAGE "psp_setclient <client|sevenkewp|...>\n" );
		Con_Printf( "loaded now: %s\n", psp_client.string );
		return;
	}

	name = Cmd_Argv( 1 );
	if( !PSP_ClientLibValidName( name ))
	{
		Con_Printf( S_ERROR "psp_setclient: bad library name \"%s\"\n", name );
		return;
	}

	if( !Q_strcmp( name, psp_client.string ))
	{
		Con_Printf( "%s is already loaded\n", name );
		return;
	}

	f = FS_Open( CLIENTLIB_FILE, "w", true );
	if( !f )
	{
		Con_Printf( S_ERROR "psp_setclient: can't write %s\n", CLIENTLIB_FILE );
		return;
	}
	FS_Printf( f, "%s\n", name );
	FS_Close( f );

	Con_Printf( "client library: %s, restarting\n", name );
	PSP_RestartGame();
}

/*
==================
PSP_ClientLibInit

Called by CL_Init before it loads the client library
==================
*/
void PSP_ClientLibInit( void )
{
	char name[64], libpath[MAX_SYSPATH];
	byte *data;
	fs_offset_t len;
	file_t *f;

	Cvar_RegisterVariable( &psp_client );
	Cmd_AddCommand( "psp_setclient", PSP_SetClient_f, "choose the client library and restart the game" );

	if( !COM_StringEmpty( host.clientlib ))
		return; // -clientlib

	data = FS_LoadFile( CLIENTLIB_FILE, &len, true );
	if( !data )
		return;

	Q_strncpy( name, (char *)data, Q_min( sizeof( name ), len + 1 ));
	Mem_Free( data );
	COM_RemoveLineFeed( name, sizeof( name ));

	if( !PSP_ClientLibValidName( name ) || !Q_strcmp( name, CLIENTLIB_DEFAULT ))
		return;

	if( FS_FileExists( CLIENTLIB_TRY, true ))
	{
		Con_Printf( S_WARN "the %s client didn't start last time, loading the Half-Life client\n", name );
		FS_Delete( CLIENTLIB_TRY );
		FS_Delete( CLIENTLIB_FILE );
		return;
	}

	Q_snprintf( host.clientlib, sizeof( host.clientlib ), "@%s", name );

	COM_GetCommonLibraryPath( LIBRARY_CLIENT, libpath, sizeof( libpath ));
	if( !FS_FileExists( libpath, false ))
	{
		Con_Printf( S_WARN "%s is missing, loading the Half-Life client\n", libpath );
		host.clientlib[0] = 0;
		return;
	}

	Cvar_FullSet( psp_client.name, name, psp_client.flags ); // read-only: Cvar_DirectSet refuses it

	f = FS_Open( CLIENTLIB_TRY, "w", true );
	if( f )
		FS_Close( f );
}

/*
==================
PSP_ClientLibLoaded

Called by CL_Init when the client library has initialised
==================
*/
void PSP_ClientLibLoaded( void )
{
	if( FS_FileExists( CLIENTLIB_TRY, true ))
		FS_Delete( CLIENTLIB_TRY );
}
