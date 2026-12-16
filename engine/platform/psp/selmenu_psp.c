/*
selmenu_psp.c - SELECT action overlay
Copyright (C) 2026 the Xash3D FWGS PSP port contributors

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
In a game, SELECT opens an overlay with the D-pad, the face buttons and L/R, each
with the action it runs. A button runs its command and closes the overlay, SELECT
closes it without one; then the buttons do what they're bound to again.

The actions are in psp_select.txt in the game directory, read each time the overlay
opens (it can be edited while the game runs), a line each:
	<button> : <text> : <command>
	Down : Flashlight : impulse 100
	Triangle : Command Menu : +commandmenu
Buttons: Up Down Left Right Triangle Circle Cross Square L R Start. A command starting
with + gets its - when the button is let go, like a bind. Without the file (or
without a line in it) SELECT does what it's bound to.
*/

#include "common.h"
#include "client.h"
#include "keydefs.h"
#include "platform/platform.h"

#define SELMENU_FILE	"psp_select.txt"

enum
{
	SB_UP, SB_DOWN, SB_LEFT, SB_RIGHT,
	SB_TRIANGLE, SB_CIRCLE, SB_CROSS, SB_SQUARE,
	SB_L, SB_R, SB_START,
	SB_COUNT
};

static const struct
{
	const char *name;
	const char *glyph;
	int key;
} sel_buttons[SB_COUNT] =
{
{ "Up",       "^",  K_UPARROW },
{ "Down",     "v",  K_DOWNARROW },
{ "Left",     "<",  K_LEFTARROW },
{ "Right",    ">",  K_RIGHTARROW },
{ "Triangle", "/\\", K_Y_BUTTON },
{ "Circle",   "O",  K_B_BUTTON },
{ "Cross",    "X",  K_A_BUTTON },
{ "Square",   "[]", K_X_BUTTON },
{ "L",        "L",  K_L1_BUTTON },
{ "R",        "R",  K_R1_BUTTON },
{ "Start",    "ST", K_START_BUTTON },
};

static struct
{
	qboolean open;
	char text[SB_COUNT][32];
	char cmd[SB_COUNT][128];
	int release_key;	// a key whose release is ours (pressed while open)
	char release_cmd[128];	// the - of a + command, when release_key goes up
} sel;

static int SelMenu_ButtonForKey( int key )
{
	for( int i = 0; i < SB_COUNT; i++ )
	{
		if( sel_buttons[i].key == key )
			return i;
	}
	return -1;
}

static char *SelMenu_Trim( char *s )
{
	while( *s == ' ' || *s == '\t' )
		s++;

	char *end = s + Q_strlen( s );
	while( end > s && ( end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' ))
		*--end = '\0';

	return s;
}

// the actions from the file, false when there are none
static qboolean SelMenu_Load( void )
{
	fs_offset_t len;
	byte *file = FS_LoadFile( SELMENU_FILE, &len, false );
	int count = 0;

	memset( sel.text, 0, sizeof( sel.text ));
	memset( sel.cmd, 0, sizeof( sel.cmd ));

	if( !file )
		return false;

	char *text = Mem_Malloc( host.mempool, len + 1 );
	memcpy( text, file, len );
	text[len] = '\0';
	Mem_Free( file );

	for( char *line = text, *next; line; line = next )
	{
		next = Q_strchr( line, '\n' );
		if( next )
			*next++ = '\0';

		line = SelMenu_Trim( line );
		if( !*line || *line == '#' || ( line[0] == '/' && line[1] == '/' ))
			continue;

		char *sep1 = Q_strchr( line, ':' );
		char *sep2 = sep1 ? Q_strchr( sep1 + 1, ':' ) : NULL;

		if( !sep2 )
		{
			Con_Printf( S_WARN SELMENU_FILE ": not <button> : <text> : <command>: %s\n", line );
			continue;
		}

		*sep1 = *sep2 = '\0';

		const char *name = SelMenu_Trim( line );
		int b;

		for( b = 0; b < SB_COUNT; b++ )
		{
			if( !Q_stricmp( name, sel_buttons[b].name ))
				break;
		}

		if( b == SB_COUNT )
		{
			Con_Printf( S_WARN SELMENU_FILE ": unknown button %s\n", name );
			continue;
		}

		Q_strncpy( sel.text[b], SelMenu_Trim( sep1 + 1 ), sizeof( sel.text[b] ));
		Q_strncpy( sel.cmd[b], SelMenu_Trim( sep2 + 1 ), sizeof( sel.cmd[b] ));
		if( sel.cmd[b][0] )
			count++;
	}

	Mem_Free( text );
	return count > 0;
}

static qboolean SelMenu_CanOpen( void )
{
	return cls.key_dest == key_game && cls.state == ca_active && !cl.background;
}

/*
from Key_Event, before anything else gets the key: true when the overlay took it
*/
qboolean PSP_SelMenuKey( int key, int down )
{
	if( sel.open && !SelMenu_CanOpen( ))
		sel.open = false; // the menu or the console came up

	// the release of a key the overlay took
	if( !down && sel.release_key && key == sel.release_key )
	{
		sel.release_key = 0;
		if( sel.release_cmd[0] )
		{
			Cbuf_AddText( sel.release_cmd );
			sel.release_cmd[0] = '\0';
		}
		return true;
	}

	if( !down )
		return false; // keys held from before let go as usual

	if( key == K_MODE_BUTTON )
	{
		if( sel.open )
		{
			sel.open = false;
			sel.release_key = key;
			return true;
		}

		if( !SelMenu_CanOpen( ) || !SelMenu_Load( ))
			return false; // SELECT's own bind

		sel.open = true;
		sel.release_key = key;
		return true;
	}

	if( !sel.open )
		return false;

	// every other press is the overlay's while it's open
	const int b = SelMenu_ButtonForKey( key );

	if( b < 0 || !sel.cmd[b][0] )
		return true;

	sel.open = false;
	sel.release_key = key;
	sel.release_cmd[0] = '\0';

	Cbuf_AddText( va( "%s\n", sel.cmd[b] ));

	// +command: its - when the button is let go, as a bind does
	if( sel.cmd[b][0] == '+' && !Q_strchr( sel.cmd[b], ';' ))
		Q_snprintf( sel.release_cmd, sizeof( sel.release_cmd ), "-%s\n", sel.cmd[b] + 1 );

	return true;
}

/*
==============
drawing: the D-pad on the left and the face buttons on the right, each as a cross
of boxes with its text on the outside; L and R above them
==============
*/
#define SEL_BOX	16

static void SelMenu_DrawText( int x, int y, const char *text, int align, qboolean dim )
{
	rgba_t color;
	int w, h;

	if( dim )
		MakeRGBA( color, 140, 140, 140, 255 );
	else MakeRGBA( color, 255, 255, 255, 255 );

	Con_DrawStringLen( text, &w, &h );

	// align: -1 ends at x, 0 is centred on x, 1 starts at x; y is the middle
	if( align < 0 )
		x -= w;
	else if( align == 0 )
		x -= w / 2;

	Con_DrawString( x, y - h / 2, text, color );
}

static const char *SelMenu_ButtonText( int b )
{
	return sel.text[b][0] ? sel.text[b] : sel.cmd[b];
}

static int SelMenu_TextWidth( int b )
{
	int w = 0, h;

	if( sel.cmd[b][0] )
		Con_DrawStringLen( SelMenu_ButtonText( b ), &w, &h );
	return w;
}

static void SelMenu_DrawButton( int b, int cx, int cy, int textdir_x, int textdir_y )
{
	const qboolean used = sel.cmd[b][0] != '\0';
	const int x = cx - SEL_BOX / 2, y = cy - SEL_BOX / 2;

	if( used )
		ref.dllFuncs.FillRGBA( kRenderTransTexture, x, y, SEL_BOX, SEL_BOX, 255, 160, 0, 200 );
	else ref.dllFuncs.FillRGBA( kRenderTransTexture, x, y, SEL_BOX, SEL_BOX, 90, 90, 90, 160 );

	SelMenu_DrawText( cx, cy, sel_buttons[b].glyph, 0, !used );

	if( !used )
		return;

	const char *text = SelMenu_ButtonText( b );
	const int gap = SEL_BOX / 2 + 4;

	if( textdir_x )
		SelMenu_DrawText( cx + textdir_x * gap, cy, text, textdir_x, false );
	else SelMenu_DrawText( cx, cy + textdir_y * ( gap + 4 ), text, 0, false );
}

static void SelMenu_DrawCross( int up, int down, int left, int right, int cx, int cy )
{
	const int step = SEL_BOX + 2;

	SelMenu_DrawButton( up, cx, cy - step, 0, -1 );
	SelMenu_DrawButton( down, cx, cy + step, 0, 1 );
	SelMenu_DrawButton( left, cx - step, cy, -1, 0 );
	SelMenu_DrawButton( right, cx + step, cy, 1, 0 );
}

void PSP_SelMenuDraw( void )
{
	if( !sel.open )
		return;

	if( !SelMenu_CanOpen( ))
	{
		sel.open = false;
		return;
	}

	const int w = refState.width, h = refState.height;

	// the game stays in view; the crosses are low, the text under their bottom
	// buttons just above the HUD's icons
	const int cy = h - SEL_BOX * 2 - 40;

	SelMenu_DrawButton( SB_L, w / 8, h * 20 / 100, 1, 0 );
	SelMenu_DrawButton( SB_R, w - w / 8, h * 20 / 100, -1, 0 );
	// and out at the sides, with just room for the text of the outer buttons
	const int reach = SEL_BOX + 2 + SEL_BOX / 2 + 4 + 6; // centre to button text, a margin

	SelMenu_DrawCross( SB_UP, SB_DOWN, SB_LEFT, SB_RIGHT, reach + SelMenu_TextWidth( SB_LEFT ), cy );
	SelMenu_DrawCross( SB_TRIANGLE, SB_CROSS, SB_SQUARE, SB_CIRCLE, w - reach - SelMenu_TextWidth( SB_CIRCLE ), cy );

	SelMenu_DrawText( w / 2, h * 20 / 100, "SELECT: close", 0, true );
	SelMenu_DrawButton( SB_START, w / 2, h * 20 / 100 + SEL_BOX + 4, 0, 1 );
}
