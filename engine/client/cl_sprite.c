/*
cl_sprite.c - sprite loading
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

#include "common.h"
#include "client.h"
#include "sprite.h"
#include "ref_common.h"

static char  sprite_name[MAX_QPATH];
static char  group_suffix[8];
static uint  r_texFlags = 0;
static int   sprite_version;
#if XASH_PSP
static qboolean sprite_reload; // Mod_SpriteReloadTextures: the frames are there, not their textures
#endif

/*
================
R_GetSpriteFrame

assume pModel is valid
================
*/
mspriteframe_t *R_GetSpriteFrame( const model_t *pModel, int frame, float yaw )
{
	msprite_t      *psprite;
	mspriteframe_t *pspriteframe = NULL;

	if( !pModel )
		return NULL;

#if XASH_PSP
	// every draw of it asks for its frames (beams, TriAPI too): a cold one gets them read
	// again, it has texture 0 until then
	Mod_Use( (model_t *)pModel );
#endif
	psprite = pModel->cache.data;

	if( frame < 0 )
	{
		frame = 0;
	}
	else if( frame >= psprite->numframes )
	{
		if( frame > psprite->numframes )
			Con_Printf( S_WARN "%s: no such frame %d (%s)\n", __func__, frame, pModel->name );
		frame = psprite->numframes - 1;
	}

	if( psprite->frames[frame].type == SPR_SINGLE )
	{
		pspriteframe = psprite->frames[frame].frameptr;
	}
	else if( psprite->frames[frame].type == SPR_GROUP )
	{
		mspritegroup_t *pspritegroup = (mspritegroup_t *)psprite->frames[frame].frameptr;
		float          *pintervals = pspritegroup->intervals;
		int             numframes = pspritegroup->numframes;
		float           fullinterval = pintervals[numframes - 1];

		// when loading in Mod_LoadSpriteGroup, we guaranteed all interval values
		// are positive, so we don't have to worry about division by zero
		float targettime = cl.time - ((int)( cl.time / fullinterval )) * fullinterval;
		int i;

		for( i = 0; i < ( numframes - 1 ); i++ )
		{
			if( pintervals[i] > targettime )
				break;
		}
		pspriteframe = pspritegroup->frames[i];
	}
	else if( psprite->frames[frame].type == FRAME_ANGLED )
	{
		int angleframe = (int)( Q_rint(( refState.viewangles[1] - yaw + 45.0f ) / 360 * 8 ) - 4 ) & 7;

		// e.g. doom-style sprite monsters
		mspritegroup_t *pspritegroup = (mspritegroup_t *)psprite->frames[frame].frameptr;
		pspriteframe = pspritegroup->frames[angleframe];
	}

	return pspriteframe;
}

void R_GetSpriteParms( int *frameWidth, int *frameHeight, int *numFrames, int currentFrame, const model_t *pSprite )
{
	mspriteframe_t *pFrame;

	if( !pSprite || pSprite->type != mod_sprite )
		return;

	pFrame = R_GetSpriteFrame( pSprite, currentFrame, 0.0f );

	if( frameWidth )
		*frameWidth = pFrame->width;
	if( frameHeight )
		*frameHeight = pFrame->height;
	if( numFrames )
		*numFrames = pSprite->numframes;
}

int R_GetSpriteTexture( const model_t *m_pSpriteModel, int frame )
{
	if( !m_pSpriteModel || m_pSpriteModel->type != mod_sprite || !m_pSpriteModel->cache.data )
		return 0;

	return R_GetSpriteFrame( m_pSpriteModel, frame, 0.0f )->gl_texturenum;
}

static void Mod_SpriteTextureReplacementReport( const char *modelname, int gl_texturenum, const char *foundpath )
{
	if( host_allow_materials.value != 2.0f )
		return;

	if( gl_texturenum > 0 )
		Con_Printf( "Looking for %s tex replacement..." S_GREEN "OK (%s)\n", modelname, foundpath );
	else if( gl_texturenum < 0 )
		Con_Printf( "Looking for %s tex replacement..." S_YELLOW "MISS (%s)\n", modelname, foundpath );
	else
		Con_Printf( "Looking for %s tex replacement..." S_RED "FAIL (%s)\n", modelname, foundpath );
}

static qboolean Mod_SpriteSearchForTextureReplacement( char *out, size_t size, const char *modelname, const char *fmt, ... )
{
	va_list ap;
	int ret;

	va_start( ap, fmt );
	ret = Q_vsnprintf( out, size, fmt, ap );
	va_end( ap );

	if( ret < 0 )
	{
		Mod_SpriteTextureReplacementReport( modelname, -1, "overflow" );
		return false;
	}

	if( FS_FileExists( out, false ))
		return true;

	Mod_SpriteTextureReplacementReport( modelname, -1, out );
	return false;
}

static const byte *Mod_SpriteLoadFrame( model_t *mod, const void *pin, mspriteframe_t **ppframe, int num )
{
	dspriteframe_t pinframe;
	mspriteframe_t *pspriteframe;
	int gl_texturenum = 0;
	char texname[128];
	int bytes = 1;

	memcpy( &pinframe, pin, sizeof( dspriteframe_t ));

	if( sprite_version == SPRITE_VERSION_32 )
		bytes = 4;

	// build unique frame name
	if( FBitSet( mod->flags, MODEL_CLIENT )) // it's a HUD sprite
	{
		Q_snprintf( texname, sizeof( texname ), "#HUD/%s(%s:%i%i).spr", sprite_name, group_suffix, num / 10, num % 10 );
		gl_texturenum = ref.dllFuncs.GL_LoadTexture( texname, pin, pinframe.width * pinframe.height * bytes, r_texFlags );
	}
	else
	{
		// partial HD-textures support
		if( Mod_AllowMaterials( ))
		{
			if( Mod_SpriteSearchForTextureReplacement( texname, sizeof( texname ), sprite_name, "materials/%s/%s%i%i.tga", sprite_name, group_suffix, num / 10, num % 10 ))
			{
				gl_texturenum = ref.dllFuncs.GL_LoadTexture( texname, NULL, 0, r_texFlags );
				Mod_SpriteTextureReplacementReport( sprite_name, gl_texturenum, texname );
			}
		}

		if( gl_texturenum == 0 )
		{
			Q_snprintf( texname, sizeof( texname ), "#%s(%s:%i%i).spr", sprite_name, group_suffix, num / 10, num % 10 );
			gl_texturenum = ref.dllFuncs.GL_LoadTexture( texname, pin, pinframe.width * pinframe.height * bytes, r_texFlags );
		}
	}

#if XASH_PSP
	if( sprite_reload )
	{
		if( *ppframe )
			(*ppframe)->gl_texturenum = gl_texturenum;
		return (const byte *)pin + sizeof( dspriteframe_t ) + pinframe.width * pinframe.height * bytes;
	}
#endif

	// setup frame description
	pspriteframe = Mem_Malloc( mod->mempool, sizeof( mspriteframe_t ));
	pspriteframe->width = pinframe.width;
	pspriteframe->height = pinframe.height;
	pspriteframe->up = pinframe.origin[1];
	pspriteframe->left = pinframe.origin[0];
	pspriteframe->down = pinframe.origin[1] - pinframe.height;
	pspriteframe->right = pinframe.width + pinframe.origin[0];
	pspriteframe->gl_texturenum = gl_texturenum;
	*ppframe = pspriteframe;

	return (const byte *)pin + sizeof( dspriteframe_t ) + pinframe.width * pinframe.height * bytes;
}

static const byte *Mod_SpriteLoadGroup( model_t *mod, const void *pin, mspriteframe_t **ppframe, int framenum )
{
	const dspritegroup_t    *pingroup = (const dspritegroup_t *)pin;
	mspritegroup_t          *pspritegroup;
	const dspriteinterval_t *pin_intervals;
	float      *poutintervals;
	int         groupsize, numframes = pingroup->numframes;
	const void *ptemp;

#if XASH_PSP
	if( sprite_reload )
	{
		pspritegroup = (mspritegroup_t *)*ppframe;
		ptemp = (const dspriteinterval_t *)( pingroup + 1 ) + numframes;
		for( int i = 0; i < numframes; i++ )
		{
			mspriteframe_t *none = NULL;
			ptemp = Mod_SpriteLoadFrame( mod, ptemp, pspritegroup && i < pspritegroup->numframes ? &pspritegroup->frames[i] : &none, framenum * 10 + i );
		}
		return ptemp;
	}
#endif

	groupsize = sizeof( mspritegroup_t ) + ( numframes - 1 ) * sizeof( pspritegroup->frames[0] );
	pspritegroup = Mem_Calloc( mod->mempool, groupsize );
	pspritegroup->numframes = numframes;

	*ppframe = (mspriteframe_t *)pspritegroup;
	pin_intervals = (const dspriteinterval_t *)( pingroup + 1 );
	poutintervals = Mem_Calloc( mod->mempool, numframes * sizeof( float ));
	pspritegroup->intervals = poutintervals;

	for( int i = 0; i < numframes; i++ )
	{
		*poutintervals = pin_intervals->interval;
		if( *poutintervals <= 0.0f )
			*poutintervals = 1.0f; // set error value
		poutintervals++;
		pin_intervals++;
	}

	ptemp = (const void *)pin_intervals;
	for( int i = 0; i < numframes; i++ )
	{
		ptemp = Mod_SpriteLoadFrame( mod, ptemp, &pspritegroup->frames[i], framenum * 10 + i );
	}

	return ptemp;
}

#if XASH_PSP
/*
================
Mod_SpriteCropFromFile

a frame's rectangle as a texture of its own, from the sprite file
================
*/
static int Mod_SpriteCropFromFile( model_t *mod, const byte *buf, fs_offset_t size, int frame, int x, int y, int w, int h, const char *name )
{
	const dsprite_hl_t *pin = (const dsprite_hl_t *)buf;
	const byte *end = buf + size;
	const byte *p;
	rgbdata_t *pal;
	short numi;

	if( size < (fs_offset_t)( sizeof( dsprite_hl_t ) + sizeof( short )) || pin->ident != IDSPRITEHEADER || pin->version != SPRITE_VERSION_HL )
		return 0;

	if( frame < 0 || frame >= pin->numframes )
		return 0;

	memcpy( &numi, buf + sizeof( dsprite_hl_t ), sizeof( numi ));
	p = buf + sizeof( dsprite_hl_t ) + sizeof( short );
	if( numi <= 0 || numi > 256 || p + numi * 3 > end )
		return 0;

	// the palette as Mod_SpriteLoadTextures installs it
	switch( pin->texFormat )
	{
	case SPR_INDEXALPHA:
		pal = FS_LoadImage( "#gradient.pal", p, numi * 3 );
		break;
	case SPR_ALPHTEST:
		pal = FS_LoadImage( "#masked.pal", p, numi * 3 );
		break;
	default:
		pal = FS_LoadImage( "#texgamma.pal", p, numi * 3 );
		break;
	}
	FS_FreeImage( pal );
	p += numi * 3;

	// single frames only up to the one drawn
	for( int i = 0; ; i++ )
	{
		dframetype_t type;
		dspriteframe_t frm;

		if( p + sizeof( type ) + sizeof( frm ) > end )
			return 0;

		memcpy( &type, p, sizeof( type ));
		if( type.type != FRAME_SINGLE )
			return 0;

		memcpy( &frm, p + sizeof( type ), sizeof( frm ));
		p += sizeof( type ) + sizeof( frm );

		if( frm.width <= 0 || frm.height <= 0 || p + (size_t)frm.width * frm.height > end )
			return 0;

		if( i < frame )
		{
			p += (size_t)frm.width * frm.height;
			continue;
		}

		if( x + w > frm.width || y + h > frm.height )
			return -1; // not this sprite's fault

		// a power of two, with what's around the rectangle in the frame: the renderer would
		// resample it otherwise
		int tw = 1, th = 1;
		while( tw < w ) tw <<= 1;
		while( th < h ) th <<= 1;

		byte *crop = Mem_Calloc( host.mempool, sizeof( dspriteframe_t ) + tw * th );
		dspriteframe_t out = { { -tw / 2, th / 2 }, tw, th };
		const int cw = Q_min( tw, frm.width - x ), ch = Q_min( th, frm.height - y );
		int tex;

		memcpy( crop, &out, sizeof( out ));
		for( int row = 0; row < ch; row++ )
			memcpy( crop + sizeof( out ) + row * tw, p + ( y + row ) * frm.width + x, cw );

		tex = ref.dllFuncs.GL_LoadTexture( name, crop, sizeof( out ) + tw * th, mod->numtexinfo );
		Mem_Free( crop );
		return tex;
	}
}

/*
================
Mod_SpriteCropTexture

the PSP renderer halves textures bigger than 256 (the 512x512 HUD sheets of custom
weapons): the rectangles the HUD draws from them are cut out of the file at full
resolution once, textures of their own named after the rectangle
================
*/
int Mod_SpriteCropTexture( model_t *mod, int frame, int x, int y, int w, int h, int *texw, int *texh )
{
	static const model_t *failed[8];
	static int numfailed;
	char name[MAX_QPATH * 2];
	byte *buf;
	fs_offset_t size;
	int tex;

	// hud.txt entries of no size (aomdc's flashlight) draw nothing anyway
	if( x < 0 || y < 0 || w <= 0 || h <= 0 )
		return 0;

	Q_snprintf( name, sizeof( name ), "#HUD/%s(crop%i:%i,%i,%i,%i).spr", mod->name, frame, x, y, w, h );
	*texw = 1;
	*texh = 1;
	while( *texw < w ) *texw <<= 1;
	while( *texh < h ) *texh <<= 1;

	if(( tex = ref.dllFuncs.GL_FindTexture( name )))
		return tex;

	for( int i = 0; i < Q_min( numfailed, (int)ARRAYSIZE( failed )); i++ )
	{
		if( failed[i] == mod )
			return 0;
	}

	tex = 0;
	if(( buf = FS_LoadFile( mod->name, &size, false )))
	{
		tex = Mod_SpriteCropFromFile( mod, buf, size, frame, x, y, w, h, name );
		Mem_Free( buf );
	}

	// a file it can't read or cut from: no more tries
	if( !tex )
		failed[numfailed++ % ARRAYSIZE( failed )] = mod;
	return Q_max( tex, 0 );
}
#endif

void Mod_SpriteLoadTextures( model_t *mod, const void *buffer )
{
	const dsprite_t *pin = buffer;
	const short     *numi = NULL;
	const byte      *pframetype;
	msprite_t       *psprite = mod->cache.data;
	int i;

	if( pin->version == SPRITE_VERSION_Q1 || pin->version == SPRITE_VERSION_32 )
		numi = NULL;
	else if( pin->version == SPRITE_VERSION_HL )
		numi = (const short *)((const byte *)buffer + sizeof( dsprite_hl_t ));

	r_texFlags = mod->numtexinfo;
	sprite_version = pin->version;
	Q_strncpy( sprite_name, mod->name, sizeof( sprite_name ));
	COM_StripExtension( sprite_name );

	if( numi == NULL )
	{
		rgbdata_t *pal;

		pal = FS_LoadImage( "#id.pal", (byte *)&i, 768 );
		pframetype = (const byte *)buffer + sizeof( dsprite_q1_t );
		FS_FreeImage( pal );
	}
	else if( *numi <= 256 )
	{
		const byte *src = (const byte *)( numi + 1 );
		rgbdata_t  *pal;
		size_t      pal_bytes = *numi * 3;

		// install palette
		switch( psprite->texFormat )
		{
		case SPR_INDEXALPHA:
			pal = FS_LoadImage( "#gradient.pal", src, pal_bytes );
			break;
		case SPR_ALPHTEST:
			pal = FS_LoadImage( "#masked.pal", src, pal_bytes );
			break;
		default:
			pal = FS_LoadImage( "#texgamma.pal", src, pal_bytes );
			break;
		}

		pframetype = (const byte *)( src + pal_bytes );
		FS_FreeImage( pal );
	}
	else
	{
		Con_DPrintf( S_ERROR "%s has wrong number of palette colors %i (should be less or equal than 256)\n", mod->name, *numi );
		return;
	}

	if( mod->numframes < 1 )
		return;

	for( i = 0; i < mod->numframes; i++ )
	{
		frametype_t  frametype;
		dframetype_t dframetype;

		memcpy( &dframetype, pframetype, sizeof( dframetype ));
		frametype = dframetype.type;
		psprite->frames[i].type = (spriteframetype_t)frametype;

		switch( frametype )
		{
		case FRAME_SINGLE:
			Q_strncpy( group_suffix, "frame", sizeof( group_suffix ));
			pframetype = Mod_SpriteLoadFrame( mod, pframetype + sizeof( dframetype_t ), &psprite->frames[i].frameptr, i );
			break;
		case FRAME_GROUP:
			Q_strncpy( group_suffix, "group", sizeof( group_suffix ));
			pframetype = Mod_SpriteLoadGroup( mod, pframetype + sizeof( dframetype_t ), &psprite->frames[i].frameptr, i );
			break;
		case FRAME_ANGLED:
			Q_strncpy( group_suffix, "angle", sizeof( group_suffix ));
			pframetype = Mod_SpriteLoadGroup( mod, pframetype + sizeof( dframetype_t ), &psprite->frames[i].frameptr, i );
			break;
		}
		if( pframetype == NULL )
			break;
	}
}

void Mod_SpriteUnloadTextures( void *data )
{
	msprite_t *psprite = data;

	if( !data )
		return;

	// release all textures
	for( int i = 0; i < psprite->numframes; i++ )
	{
		if( !psprite->frames[i].frameptr )
			continue;

		if( psprite->frames[i].type == SPR_SINGLE )
		{
			ref.dllFuncs.GL_FreeTexture( psprite->frames[i].frameptr->gl_texturenum );
			psprite->frames[i].frameptr->gl_texturenum = 0; // a cold sprite on the PSP keeps its frames
		}
		else
		{
			mspritegroup_t *pspritegroup = (mspritegroup_t *)psprite->frames[i].frameptr;

			for( int j = 0; j < pspritegroup->numframes; j++ )
			{
				if( pspritegroup->frames[j] )
				{
					ref.dllFuncs.GL_FreeTexture( pspritegroup->frames[j]->gl_texturenum );
					pspritegroup->frames[j]->gl_texturenum = 0;
				}
			}
		}
	}
}

#if XASH_PSP
/*
====================
Mod_SpriteReloadTextures

a cold sprite's file was read again: its frames get their textures back
====================
*/
void Mod_SpriteReloadTextures( model_t *mod, const void *buffer )
{
	sprite_reload = true;
	Mod_SpriteLoadTextures( mod, buffer );
	sprite_reload = false;
}
#endif
