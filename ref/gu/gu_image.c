/*
gu_image.c - texture uploading and processing
Copyright (C) 2010 Uncle Mike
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
#include <malloc.h>
#include <stdarg.h>
#include "gu_local.h"
#include "crclib.h"
#include "platform/psp/memstats_psp.h"

// upload scratch buffers come from the P5 RAM when possible: they are big and short-lived,
// the heap is nearly full in game (the renderer is linked into the engine on the PSP)
void *PSP_VolatileAlloc( size_t size );
void PSP_VolatileFree( void *ptr );
qboolean PSP_IsVolatile( const void *ptr );
size_t PSP_HeapFree( void );
qboolean PSP_HeapHasBlock( size_t size );
qboolean PSP_VolatileHasRoom( size_t size, size_t reserve );
struct rgbdata_s *Image_PSPCopyKept( const struct rgbdata_s *in ); // engine/common/imagelib/img_main.c

static void *GL_TempAlloc( size_t size )
{
	void *p = PSP_VolatileAlloc( size ); // 16-byte aligned

	return p ? p : memalign( 16, size );
}

static void GL_TempFree( void *p )
{
	if( PSP_IsVolatile( p ))
		PSP_VolatileFree( p );
	else free( p );
}

#define TEXTURES_HASH_SIZE	(MAX_TEXTURES >> 2)

static gl_texture_t	gl_textures[MAX_TEXTURES];
#if XASH_PSP
static byte		gl_evicted[MAX_TEXTURES];	// GL_PSPEvictTexture: data given back, the slot kept
#endif
static gl_texture_t*	gl_texturesHashTable[TEXTURES_HASH_SIZE];
static uint		gl_numTextures;
static uint		gl_freeTexture;	// no free slot below this one (GL_AllocTexture)
static byte*		gl_palette_332 = NULL;
static byte*		gl_palette_lm = NULL;	// right after gl_palette_332: the lightmaps' (GL_SetLightmapPalette)
#define GL_SHARED_PALETTE( p )	(( p ) == gl_palette_332 || ( p ) == gl_palette_lm )
uint			gl_texframe[MAX_TEXTURES];
uint			gl_texgen;

/*
	CLUTs are 16-bit, the format is picked per texture by the alpha the palette needs
	(5650 opaque, 5551 one bit, 4444 gradients), they all cost the same.
	num_colors = PALETTE_BLOCKS x 16
*/
#define PALETTE_SIZE	( 2 * 256 )
#define PALETTE_BLOCKS	16
#define PALETTE_SIZE_T4	( 2 * 16 )

#define TEXTURE_SIZE_MIN	16

#define IsLightMap( tex )	( FBitSet(( tex )->flags, TF_ATLAS_PAGE ))

/*
rows stored at a mip level: all of them, or for an atlas page (tex->rows) the
used ones plus a row of 8x16 blocks for bilinear filtering at the bottom
*/
static int GL_TextureRows( const gl_texture_t *tex, int level )
{
	const int h = Q_max( TEXTURE_SIZE_MIN, tex->height >> level );

	if( !tex->rows )
		return h;
	return Q_min( h, (((( tex->rows + ( 1 << level ) - 1 ) >> level ) + 8 + 7 ) & ~7 ));
}

/*
=================
R_GetTexture

acess to array elem
=================
*/
gl_texture_t *R_GetTexture( unsigned int texnum )
{
	Assert( texnum < MAX_TEXTURES );
	return &gl_textures[texnum];
}

/*
=================
GL_BindCommands

the GE commands that bind a texture, at p; returns their end. The Media Engine
runs it too (R_MeWorldJob): no VFPU, no syscalls, and the display list isn't its
=================
*/
static uint *GL_TexImageCommands( uint *p, int level, int width, int height, int stride, const byte *data )
{
	*p++ = (( 0xa0 + level ) << 24 ) | ((uint)data & 0xffffff );
	*p++ = (( 0xa8 + level ) << 24 ) | ((( (uint)data >> 8 ) & 0x0f0000 ) | stride );
	*p++ = (( 0xb8 + level ) << 24 ) | (( 31 - __builtin_clz( height & 0x3ff )) << 8 ) | ( 31 - __builtin_clz( width & 0x3ff ));
	return p;
}

uint *GL_BindCommands( const gl_texture_t *texture, uint *p )
{
	// Set texture parameters
	*p++ = ( 0xc2 << 24 ) | (( texture->numMips - 1 ) << 16 ) | ( FBitSet( texture->flags, TF_IMG_SWIZZLED ) ? GU_TRUE : GU_FALSE ); // TMODE
	*p++ = ( 0xc3 << 24 ) | texture->format; // TPSM

	int min, mag;

	if( texture->numMips > 1 )
	{
		const int bias = (int)( gl_texture_lodbias.value * 16.0f );
		union { float f; uint u; } slope = { gl_texture_lodslope.value };

		min = GU_LINEAR_MIPMAP_LINEAR;
		mag = GU_LINEAR;
		if( FBitSet( texture->flags, TF_NEAREST ) || gl_texture_nearest.value )
		{
			min = GU_NEAREST_MIPMAP_NEAREST;
			mag = GU_NEAREST;
		}

		*p++ = ( 0xc8 << 24 ) | (( bound( -128, bias, 127 ) << 16 ) & 0xff0000 ) | (int)gl_texture_lodfunc.value; // TBIAS
		*p++ = ( 0xd0 << 24 ) | ( slope.u >> 8 ); // TSLOPE
	}
	else
	{
		min = mag = GU_LINEAR;
		if( FBitSet( texture->flags, TF_NEAREST ) || ( IsLightMap( texture ) && gl_lightmap_nearest.value ))
			min = mag = GU_NEAREST;
	}

	const int wrap = FBitSet( texture->flags, TF_CLAMP|TF_BORDER ) ? GU_CLAMP : GU_REPEAT;

	*p++ = ( 0xc6 << 24 ) | ( mag << 8 ) | min; // TFLT
	*p++ = ( 0xc7 << 24 ) | ( wrap << 8 ) | wrap; // TWRAP

	// Set base texture
	p = GL_TexImageCommands( p, 0, texture->width, texture->height, texture->stride ? texture->stride : texture->width, texture->dstTexture );

	// Set mip textures
	if( texture->numMips > 1 )
	{
		const qboolean dxt = texture->format == GU_PSM_DXT1; // half a byte a pixel
		int offset = texture->width * GL_TextureRows( texture, 0 );

		offset = dxt ? offset >> 1 : offset * texture->bpp;

		for( int i = 1; i < texture->numMips; i++ )
		{
			const int width = Q_max( TEXTURE_SIZE_MIN, ( texture->width >> i ));
			const int height = Q_max( TEXTURE_SIZE_MIN, ( texture->height >> i ));

			p = GL_TexImageCommands( p, i, width, height, width, &texture->dstTexture[offset] );

			const int pixels = width * GL_TextureRows( texture, i );
			offset += dxt ? pixels >> 1 : pixels * texture->bpp;
		}
	}

	*p++ = 0xcb << 24; // TFLUSH

	// the palette after TFLUSH: a CLUT load (CLOAD) right after a large draw was
	// sometimes lost, and the texture drawn with the palette before (kz_lain's water
	// after the additive rain, for 15-40 frames at a time). After TFLUSH it always
	// takes; NOPs in its place didn't help. See LM_CLOAD for the lightmaps
	if( texture->format == GU_PSM_T8 || texture->format == GU_PSM_T4 )
	{
		const qboolean t8 = texture->format == GU_PSM_T8;

		*p++ = ( 0xc5 << 24 ) | (( t8 ? 0xff : 0x0f ) << 8 ) | texture->clutFormat; // CMODE
		*p++ = ( 0xb0 << 24 ) | ((uint)texture->dstPalette & 0xffffff ); // CBP
		*p++ = ( 0xb1 << 24 ) | (((uint)texture->dstPalette >> 8 ) & 0x0f0000 ); // CBPH
		*p++ = ( 0xc4 << 24 ) | ( t8 ? PALETTE_BLOCKS : PALETTE_SIZE_T4 / 32 ); // CLOAD
	}

	return p;
}

/*
=================
GL_Bind
=================
*/
void GL_Bind( int tmu, unsigned int texnum )
{
	gl_texture_t	*texture;

	// missed or invalid texture?
	if( texnum <= 0 || texnum >= MAX_TEXTURES )
	{
		if( texnum != 0 )
			gEngfuncs.Con_DPrintf( S_ERROR "GL_Bind: invalid texturenum %d\n", texnum );
		texnum = tr.defaultTexture;
	}

	if( glState.currentTexture == texnum )
		return;

	texture = &gl_textures[texnum];

	// a freed or never uploaded slot: the GE would read from address 0
	// (or a stale pointer) and can hang the whole console
	if( !texture->dstTexture || (( texture->format == GU_PSM_T8 || texture->format == GU_PSM_T4 ) && !texture->dstPalette ))
	{
		// once per slot and caller, with the caller's address for psp-addr2line
		static unsigned int reported[MAX_TEXTURES];
		const unsigned int from = (unsigned int)(uintptr_t)__builtin_return_address( 0 );
		if( reported[texnum] != from )
		{
			reported[texnum] = from;
			gEngfuncs.Con_Printf( S_ERROR "GL_Bind: texture %d \"%s\" has no data, bound from 0x%08x\n", texnum, texture->name, from );
		}
		texnum = tr.defaultTexture;
		if( glState.currentTexture == texnum )
			return;
		texture = &gl_textures[texnum];
	}

	extGuCmdEnd( GL_BindCommands( texture, extGuCmdBegin( )));
	glState.currentTexture = texnum;
	GL_TouchTexture( texnum );
}

/*
==================
GL_CalcImageSize
==================
*/
static size_t GL_CalcImageSize( int format, int width, int height, int depth )
{
	size_t		size = 0;

	// check the depth error
	depth = Q_max( 1, depth );

	switch( format )
	{
	case PF_INDEXED_24:
	case PF_INDEXED_32:
	case PF_LUMINANCE:
	case PF_RGB_332:
		size = width * height * depth;
		break;
	case PF_RGB_5650:
	case PF_RGBA_5551:
	case PF_RGBA_4444:
		size = width * height * depth * 2;
		break;
	case PF_RGB_24:
	case PF_BGR_24:
		size = width * height * depth * 3;
		break;
	case PF_BGRA_32:
	case PF_RGBA_32:
		size = width * height * depth * 4;
		break;
	case PF_DXT1:
		size = (((width + 3) >> 2) * ((height + 3) >> 2) * 8) * depth;
		break;
	case PF_DXT3:
	case PF_DXT5:
	case PF_ATI2:
		size = (((width + 3) >> 2) * ((height + 3) >> 2) * 16) * depth;
		break;
	}

	return size;
}

/*
==================
GL_CalcTextureSize
==================
*/
static size_t GL_CalcTextureSize( int format, int width, int height, byte *outBpp )
{
	size_t		size = 0;
	byte		bpp = 0;

	switch( format )
	{
	case GU_PSM_T4:
	case GU_PSM_DXT1:
		size = (( width * height ) >> 1 );
		break;
	case GU_PSM_T8:
	case GU_PSM_DXT3:
	case GU_PSM_DXT5:
		bpp = 1;
		size = width * height;
		break;
	case GU_PSM_T16:
	case GU_PSM_4444:
	case GU_PSM_5551:
	case GU_PSM_5650:
		bpp = 2;
		size = width * height * 2;
		break;
	case GU_PSM_T32:
	case GU_PSM_8888:
		bpp = 4;
		size = width * height * 4;
		break;
	default:
		gEngfuncs.Host_Error( "GL_CalcTextureSize: bad texture internal format (%u)\n", format );
		break;
	}

	if(outBpp != NULL) *outBpp = bpp;

	return size;
}

static int GL_CalcMipmapCount( gl_texture_t *tex, qboolean haveBuffer, size_t *mipSize )
{
	int		width, height;
	int		mipCount;

	Assert( tex != NULL );

	if( !haveBuffer )
		return 1;


	// generate mip-levels by user request
	if( FBitSet( tex->flags, TF_NOMIPMAP ))
		return 1;

	// 8 levels - 7 + 1 base
	for( mipCount = 1; mipCount < 8; mipCount++ )
	{
		width = Q_max( TEXTURE_SIZE_MIN, ( tex->width >> mipCount ));
		height = Q_max( TEXTURE_SIZE_MIN, ( tex->height >> mipCount ));

		if( width == TEXTURE_SIZE_MIN && height == TEXTURE_SIZE_MIN )
			break;

		// calc without base size
		if( mipSize != NULL )
			*mipSize += GL_CalcTextureSize( tex->format, width, height, NULL );
	}
	return mipCount;
}

/*
================
GL_IsSceneTexture

world, model and world sprite textures: gu_texture_maxsize applies to them
================
*/
static qboolean GL_IsSceneTexture( const gl_texture_t *tex )
{
	if( IsLightMap( tex ))
		return false;

	// "#maps/x.bsp:name.mip" and "x.wad/name.mip" (world), "#models/x.mdl/name.bmp" (studio)
	if( Q_stristr( tex->name, ".mip" ) || Q_stristr( tex->name, ".mdl" ))
		return true;

	// HUD sprites are drawn 1:1
	if( !Q_strnicmp( tex->name, "#HUD/", 5 ))
		return false;

	return Q_stristr( tex->name, ".spr" ) != NULL;
}

static qboolean GL_IsMenuImage( const gl_texture_t *tex )
{
	return FBitSet( tex->flags, TF_IMAGE ) == TF_IMAGE && !FBitSet( tex->flags, TF_ALLOW_NEAREST )
		&& !IsLightMap( tex ) && Q_strnicmp( tex->name, "#HUD/", 5 ) && !GL_IsSceneTexture( tex );
}

/*
================
GL_AllocGEMemory / GL_AllocTextureData

texture data and palettes, VRAM first: texture fetches from main RAM compete
with the CPUs for the bus. Menu images go to RAM, they aren't drawn in game and
would take VRAM from the world and the models. GL_PlaceTextures moves the ones
that are drawn into VRAM later.
================
*/
static byte *GL_AllocGEMemory( const gl_texture_t *tex, size_t size, qboolean *inVRAM )
{
	const qboolean menuImage = GL_IsMenuImage( tex );
	byte *data;

	*inVRAM = false;

	if( gu_texture_vram.value && !menuImage )
	{
		data = (byte *)valloc( size );
		if( data )
		{
			*inVRAM = true;
			return data;
		}
	}

	data = (byte *)( tex->mapheap ? PSP_MapTag( PSP_MapMemalign( 16, size ), __FILE__, __LINE__ ) : memalign( 16, size ));
	if( !data && gu_texture_vram.value && menuImage )
	{
		data = (byte *)valloc( size );
		*inVRAM = data != NULL;
	}

	return data;
}

static byte *GL_AllocTextureData( gl_texture_t *tex, size_t size )
{
	qboolean inVRAM;
	byte *data = GL_AllocGEMemory( tex, size, &inVRAM );

	GL_TouchTexture( tex - gl_textures );
	if( inVRAM )
		SetBits( tex->flags, TF_IMG_INVRAM );
	else ClearBits( tex->flags, TF_IMG_INVRAM );

	return data;
}

int gl_modelTextureSize; // largest texture of the model being loaded, 0: no limit of its own

/*
================
GL_SetTextureDimensions
================
*/
static void GL_SetTextureDimensions( gl_texture_t *tex, int width, int height )
{
	int		maxTextureSize = glConfig.max_texture_size;
	int		step = (int)gl_round_down.value;
	int		scaled_width, scaled_height;

	Assert( tex != NULL );

	// store original sizes
	tex->srcWidth = width;
	tex->srcHeight = height;

	for( scaled_width = 1; scaled_width < width; scaled_width <<= 1 );

	if( step > 0 && width < scaled_width && ( step == 1 || ( scaled_width - width ) > ( scaled_width >> step )))
		scaled_width >>= 1;

	for( scaled_height = 1; scaled_height < height; scaled_height <<= 1 );

	if( step > 0 && height < scaled_height && ( step == 1 || ( scaled_height - height ) > ( scaled_height >> step )))
		scaled_height >>= 1;

	width = scaled_width;
	height = scaled_height;

	if( GL_IsSceneTexture( tex ))
	{
		maxTextureSize = bound( TEXTURE_SIZE_MIN, (int)gu_texture_maxsize.value, maxTextureSize );

		// the world's, see Mod_LimitTextureSize
		if( Q_stristr( tex->name, ".mip" ))
			maxTextureSize = Q_min( maxTextureSize, Q_max( TEXTURE_SIZE_MIN, (int)gu_texture_mapsize.value ));
		else if( gu_texture_mapsize.value < 256.0f && Q_stristr( tex->name, ".spr" ))
			maxTextureSize = Q_min( maxTextureSize, 64 ); // the frames of big sprites take megabytes
		else if( gl_modelTextureSize > 0 && Q_stristr( tex->name, ".mdl" ))
			maxTextureSize = Q_min( maxTextureSize, gl_modelTextureSize );
	}
	else if( !Q_strncmp( tex->name, "#atlas/", 7 ))
		maxTextureSize = 512; // studio texture atlases (R_StudioBuildAtlas), the GE's limit

	if( width > maxTextureSize || height > maxTextureSize )
	{
		while( width > maxTextureSize || height > maxTextureSize )
		{
			width >>= 1;
			height >>= 1;
		}
	}

	// set the texture dimensions
	tex->width  = Q_max( TEXTURE_SIZE_MIN, width );
	tex->height = Q_max( TEXTURE_SIZE_MIN, height );
}

/*
===============
GL_SetTextureFormat
===============
*/
static void GL_SetTextureFormat( gl_texture_t *tex, int format, int channelMask )
{
	qboolean	haveAlpha = ( channelMask & IMAGE_HAS_ALPHA );

	Assert( tex != NULL );

	switch( format )
	{
		case PF_DXT1:	// never use DXT1 with 1-bit alpha
			tex->format = GU_PSM_DXT1;
			break;
		case PF_DXT3:
			tex->format = GU_PSM_DXT3;
			break;
		case PF_DXT5:
			tex->format = GU_PSM_DXT5;
			break;
		case PF_INDEXED_24:
		case PF_INDEXED_32:
		case PF_RGB_332:
			tex->format = GU_PSM_T8;
			break;
		case PF_RGB_5650:
			tex->format = GU_PSM_5650;
			break;
		case PF_RGBA_5551:
			tex->format = GU_PSM_5551;
			break;
		case PF_RGBA_4444:
			tex->format = GU_PSM_4444;
			break;
		case PF_RGBA_32:
		case PF_BGRA_32:
		case PF_RGB_24:
		case PF_BGR_24:
			if ( IsLightMap( tex ))
				tex->format = GU_PSM_8888;
			else if( haveAlpha )
				tex->format = GU_PSM_4444;
			else
				tex->format = GU_PSM_T8; // rgb332
			break;
		default:
			gEngfuncs.Host_Error( "GL_SetTextureFormat: unknown format %i\n", format );
			break;
	}
	/*if( FBitSet( tex->flags, TF_DEPTHMAP ))
	{
		if( FBitSet( tex->flags, TF_ARB_16BIT ))
			tex->format = GL_DEPTH_COMPONENT16;
		else if( FBitSet( tex->flags, TF_ARB_FLOAT ))
			tex->format = GL_DEPTH_COMPONENT32F;
		else tex->format = GL_DEPTH_COMPONENT24;
	}*/
}

/*
=================
GL_ResampleTexture32

Assume input buffer is RGBA
=================
*/
static void GL_ResampleTexture32( const byte *source, int inWidth, int inHeight, byte *dest, int outWidth, int outHeight, qboolean isNormalMap )
{
	uint		frac, fracStep;
	uint		*in = (uint *)source;
	uint		p1[0x1000], p2[0x1000];
	byte		*pix1, *pix2, *pix3, *pix4;
	uint		*out, *inRow1, *inRow2;
	vec3_t		normal;
	int		i, x, y;

	if( !source )
		return;

	fracStep = inWidth * 0x10000 / outWidth;
	out = (uint *)dest;

	frac = fracStep >> 2;
	for( i = 0; i < outWidth; i++ )
	{
		p1[i] = 4 * (frac >> 16);
		frac += fracStep;
	}

	frac = (fracStep >> 2) * 3;
	for( i = 0; i < outWidth; i++ )
	{
		p2[i] = 4 * (frac >> 16);
		frac += fracStep;
	}

	if( isNormalMap )
	{
		for( y = 0; y < outHeight; y++, out += outWidth )
		{
			inRow1 = in + inWidth * (int)(((float)y + 0.25f) * inHeight / outHeight);
			inRow2 = in + inWidth * (int)(((float)y + 0.75f) * inHeight / outHeight);

			for( x = 0; x < outWidth; x++ )
			{
				pix1 = (byte *)inRow1 + p1[x];
				pix2 = (byte *)inRow1 + p2[x];
				pix3 = (byte *)inRow2 + p1[x];
				pix4 = (byte *)inRow2 + p2[x];

				normal[0] = MAKE_SIGNED( pix1[0] ) + MAKE_SIGNED( pix2[0] ) + MAKE_SIGNED( pix3[0] ) + MAKE_SIGNED( pix4[0] );
				normal[1] = MAKE_SIGNED( pix1[1] ) + MAKE_SIGNED( pix2[1] ) + MAKE_SIGNED( pix3[1] ) + MAKE_SIGNED( pix4[1] );
				normal[2] = MAKE_SIGNED( pix1[2] ) + MAKE_SIGNED( pix2[2] ) + MAKE_SIGNED( pix3[2] ) + MAKE_SIGNED( pix4[2] );

				if( !VectorNormalizeLength( normal ))
					VectorSet( normal, 0.5f, 0.5f, 1.0f );

				((byte *)(out+x))[0] = 128 + (byte)(127.0f * normal[0]);
				((byte *)(out+x))[1] = 128 + (byte)(127.0f * normal[1]);
				((byte *)(out+x))[2] = 128 + (byte)(127.0f * normal[2]);
				((byte *)(out+x))[3] = 255;
			}
		}
	}
	else
	{
		for( y = 0; y < outHeight; y++, out += outWidth )
		{
			inRow1 = in + inWidth * (int)(((float)y + 0.25f) * inHeight / outHeight);
			inRow2 = in + inWidth * (int)(((float)y + 0.75f) * inHeight / outHeight);

			for( x = 0; x < outWidth; x++ )
			{
				pix1 = (byte *)inRow1 + p1[x];
				pix2 = (byte *)inRow1 + p2[x];
				pix3 = (byte *)inRow2 + p1[x];
				pix4 = (byte *)inRow2 + p2[x];

				((byte *)(out+x))[0] = (pix1[0] + pix2[0] + pix3[0] + pix4[0]) >> 2;
				((byte *)(out+x))[1] = (pix1[1] + pix2[1] + pix3[1] + pix4[1]) >> 2;
				((byte *)(out+x))[2] = (pix1[2] + pix2[2] + pix3[2] + pix4[2]) >> 2;
				((byte *)(out+x))[3] = (pix1[3] + pix2[3] + pix3[3] + pix4[3]) >> 2;
			}
		}
	}
}

/*
=================
GL_ResampleTexture8

For indexed textures
=================
*/
static void GL_ResampleTexture8(const byte *source, int inWidth, int inHeight, byte *dest, int outWidth, int outHeight)
{
	uint		fracstep;
	byte		*out;
	const byte	*inrow;
	uint		frac;
	int		i, j;

	if( !source )
		return;

	fracstep = inWidth * 0x10000 / outWidth;
	out = dest;

	for (i = 0; i < outHeight ; ++i, out += outWidth)
	{
		inrow	= source + inWidth * (i * inHeight / outHeight);
		frac	= fracstep >> 1;
		for (j = 0; j < outWidth; ++j, frac += fracstep)
		{
			out[j] = inrow[frac >> 16];
		}
	}
}
/*
===============
GL_PixelConverter

32 <-> 16 bit Image converter

Macro for inFormat/outFormat:
PC_HWF - PSP Hardware format mask
PC_SWF - Xash3d Software format mask
===============
*/
// the palettes of every texture: the loop below took ~60 us for 256 colors
static qboolean GL_PixelConverterFast( byte *dst, const byte *src, int size, int inFormat, int outFormat )
{
	const qboolean in24 = inFormat == PC_SWF( PF_INDEXED_24 ) || inFormat == PC_SWF( PF_RGB_24 );
	const qboolean in32 = inFormat == PC_SWF( PF_INDEXED_32 ) || inFormat == PC_SWF( PF_RGBA_32 ) || inFormat == PC_HWF( GU_PSM_8888 );
	const qboolean out32 = outFormat == PC_SWF( PF_INDEXED_32 ) || outFormat == PC_SWF( PF_RGBA_32 ) || outFormat == PC_HWF( GU_PSM_8888 );

	if( in24 && out32 )
	{
		for( int i = 0; i < size; i++, src += 3, dst += 4 )
		{
			dst[0] = src[0];
			dst[1] = src[1];
			dst[2] = src[2];
			dst[3] = 0xff;
		}
		return true;
	}

	if( !in32 )
		return false;

	switch( outFormat )
	{
	case PC_HWF( GU_PSM_5650 ):
		for( int i = 0; i < size; i++, src += 4, dst += 2 )
		{
			dst[0] = (( src[0] >> 3 ) & 0x1f ) | (( src[1] << 3 ) & 0xe0 );
			dst[1] = (( src[1] >> 5 ) & 0x07 ) | ( src[2] & 0xf8 );
		}
		return true;
	case PC_HWF( GU_PSM_5551 ):
		for( int i = 0; i < size; i++, src += 4, dst += 2 )
		{
			dst[0] = ( src[0] >> 3 ) | (( src[1] << 2 ) & 0xe0 );
			dst[1] = (( src[1] >> 6 ) & 0x03 ) | (( src[2] >> 1 ) & 0x7c ) | ( src[3] & 0x80 );
		}
		return true;
	case PC_HWF( GU_PSM_4444 ):
		for( int i = 0; i < size; i++, src += 4, dst += 2 )
		{
			dst[0] = (( src[0] >> 4 ) & 0x0f ) | ( src[1] & 0xf0 );
			dst[1] = (( src[2] >> 4 ) & 0x0f ) | ( src[3] & 0xf0 );
		}
		return true;
	}

	return false;
}

void GL_PixelConverter( byte *dst, const byte *src, int size, int inFormat, int outFormat )
{
	int	i;
	byte	color[4];

	if( GL_PixelConverterFast( dst, src, size, inFormat, outFormat ))
		return;

	color[0] = color[1] = color[2] = color[3] = 0xff;

	for( i = 0; i < size; i++ )
	{
		// unpack
		switch( inFormat )
		{
		case PC_HWF( GU_PSM_5650 ):
			color[0]  = ( *src & 0x1f ) << 3;
			color[1]  = ( *src & 0xe0 ) >> 3; src++;
			color[1] |= ( *src & 0x07 ) << 5;
			color[2]  = ( *src & 0xf8 );      src++;
			color[3]  = 0xff;
			break;
		case PC_HWF( GU_PSM_5551 ):
			color[0]  = ( *src & 0x1f ) << 3;
			color[1]  = ( *src & 0xe0 ) >> 2; src++;
			color[1] |= ( *src & 0x03 ) << 6;
			color[2]  = ( *src & 0x7c ) << 1;
			color[3]  = ( *src & 0x80 ) ? 0xff : 0x00; src++;
			break;
		case PC_HWF( GU_PSM_4444 ):
			color[0]  = ( *src & 0x0f ) << 4;
			color[1]  = ( *src & 0xf0 );      src++;
			color[2]  = ( *src & 0x0f ) << 4;
			color[3]  = ( *src & 0xf0 );      src++;
			break;
		case PC_SWF( PF_INDEXED_24 ): // palette !!!
		case PC_SWF( PF_RGB_24 ):
			color[0] = *src; src++;
			color[1] = *src; src++;
			color[2] = *src; src++;
			color[3] = 0xff;
			break;
		case PC_SWF( PF_BGR_24 ):
			color[2] = *src; src++;
			color[1] = *src; src++;
			color[0] = *src; src++;
			color[3] = 0xff;
			src += 3;
			break;
		case PC_SWF( PF_INDEXED_32 ): // palette !!!
		case PC_SWF( PF_RGBA_32 ):
		case PC_HWF( GU_PSM_8888 ):
			color[0] = *src; src++;
			color[1] = *src; src++;
			color[2] = *src; src++;
			color[3] = *src; src++;
			break;
		case PC_SWF( PF_BGRA_32 ):
			color[2] = *src; src++;
			color[1] = *src; src++;
			color[0] = *src; src++;
			color[3] = *src; src++;
			break;
		default:
			gEngfuncs.Host_Error( "GL_PixelConverter: unknown input format\n");
			break;
		}

		// pack
		switch( outFormat )
		{
		case PC_HWF( GU_PSM_T8 ): // 332, indexing
			*dst  = ( color[0] >> 5 ) & 0x07;
			*dst |= ( color[1] >> 2 ) & 0x38;
			*dst |= ( color[2]      ) & 0xc0; dst++;
			break;
		case PC_HWF( GU_PSM_5650 ):
			*dst  = ( color[0] >> 3 ) & 0x1f;
			*dst |= ( color[1] << 3 ) & 0xe0; dst++;
			*dst  = ( color[1] >> 5 ) & 0x07;
			*dst |= ( color[2]      ) & 0xf8; dst++;
			break;
		case PC_HWF( GU_PSM_5551 ):
			*dst  = ( color[0] >> 3 );
			*dst |= ( color[1] << 2 ) & 0xe0; dst++;
			*dst  = ( color[1] >> 6 ) & 0x03;
			*dst |= ( color[2] >> 1 ) & 0x7c;
			*dst |= ( color[3]      ) & 0x80; dst++;
			break;
		case PC_HWF( GU_PSM_4444 ):
			*dst  = ( color[0] >> 4 ) & 0x0f;
			*dst |= ( color[1]      ) & 0xf0; dst++;
			*dst  = ( color[2] >> 4 ) & 0x0f;
			*dst |= ( color[3]      ) & 0xf0; dst++;
			break;
		case PC_SWF( PF_INDEXED_24 ): // palette !!!
		case PC_SWF( PF_RGB_24 ):
			*dst = color[0]; dst++;
			*dst = color[1]; dst++;
			*dst = color[2]; dst++;
			break;
		case PC_SWF( PF_BGR_24 ):
			*dst = color[2]; dst++;
			*dst = color[1]; dst++;
			*dst = color[0]; dst++;
			break;
		case PC_SWF( PF_INDEXED_32 ): // palette !!!
		case PC_SWF( PF_RGBA_32 ):
		case PC_HWF( GU_PSM_8888 ):
			*dst = color[0]; dst++;
			*dst = color[1]; dst++;
			*dst = color[2]; dst++;
			*dst = color[3]; dst++;
			break;
		case PC_SWF( PF_BGRA_32 ):
			*dst = color[3]; dst++;
			*dst = color[2]; dst++;
			*dst = color[1]; dst++;
			*dst = color[0]; dst++;
			break;
		default:
			gEngfuncs.Host_Error( "GL_PixelConverter: unknown output format\n");
			break;
		}
	}
}

/*
===============
GL_TextureSwizzle

fast swizzling
===============
*/
static void GL_TextureSwizzle( byte *dst, const byte *src, uint width, uint height )
{
	uint		blockx, blocky;
	uint		j;
	uint		width_blocks = ( width / 16 );
	uint		height_blocks = ( height / 8 );
	uint		src_pitch = ( width - 16 ) / 4;
	uint		src_row = width * 8;
	const byte*	ysrc = src;
	uint*		dst32 = ( uint* )dst;

	for ( blocky = 0; blocky < height_blocks; ++blocky )
	{
		const byte* xsrc = ysrc;
		for ( blockx = 0; blockx < width_blocks; ++blockx )
		{
			const int* src32 = ( uint* )xsrc;
			for ( j = 0; j < 8; ++j )
			{
				*( dst32++ ) = *( src32++ );
				*( dst32++ ) = *( src32++ );
				*( dst32++ ) = *( src32++ );
				*( dst32++ ) = *( src32++ );
				src32 += src_pitch;
			}
			xsrc += 16;
		}
		ysrc += src_row;
	}
}

/*
===============
GL_AllocPalette

private CLUT of the texture, VRAM first
===============
*/
static void GL_AllocPalette( gl_texture_t *tex )
{
	if( tex->dstPalette && !GL_SHARED_PALETTE( tex->dstPalette ) )
		return;

	qboolean inVRAM; // GL_FreePalette checks the address

	tex->dstPalette = GL_AllocGEMemory( tex, PALETTE_SIZE, &inVRAM );
	if( !tex->dstPalette )
		gEngfuncs.Host_Error( "%s: %s out of memory for palette\n", __func__, tex->name );
}

/*
===============
GL_FreePalette / GL_Use332Palette
===============
*/
static void GL_FreePalette( gl_texture_t *tex )
{
	if( tex->dstPalette && !GL_SHARED_PALETTE( tex->dstPalette ) )
	{
		if( vchkptr( tex->dstPalette ))
			vfree( tex->dstPalette );
		else free( tex->dstPalette );
	}
	tex->dstPalette = NULL;
}

static void GL_Use332Palette( gl_texture_t *tex )
{
	GL_FreePalette( tex );
	tex->dstPalette = gl_palette_332;
	tex->clutFormat = GU_PSM_5650;
}

static void GL_UseLightmapPalette( gl_texture_t *tex )
{
	GL_FreePalette( tex );
	tex->dstPalette = gl_palette_lm;
	tex->clutFormat = GU_PSM_5650;
}

/*
the CLUT of every lightmap (PF_RGB_332 images): 256 RGB colours, set when a map
loads (R_LmPalette), before its lightmaps are drawn
*/
void GL_SetLightmapPalette( const byte *rgb )
{
	byte rgba[256 * 4];

	for( int i = 0; i < 256; i++ )
	{
		rgba[i * 4 + 0] = rgb[i * 3 + 0];
		rgba[i * 4 + 1] = rgb[i * 3 + 1];
		rgba[i * 4 + 2] = rgb[i * 3 + 2];
		rgba[i * 4 + 3] = 0xff;
	}
	GL_PixelConverter( gl_palette_lm, rgba, 256, PC_SWF( PF_RGBA_32 ), PC_HWF( GU_PSM_5650 ));
	sceKernelDcacheWritebackRange( gl_palette_lm, PALETTE_SIZE );
}

/*
===============
GL_UploadPalette

store an RGBA32 palette in the 16-bit CLUT format with the most colour bits
that still keeps its alpha: 5650 opaque, 5551 one bit, 4444 gradients
===============
*/
static void GL_UploadPalette( gl_texture_t *tex, const byte *rgba, int numColors )
{
	qboolean opaque = true, onebit = true;
	int i;

	for( i = 0; i < numColors; i++ )
	{
		const byte a = rgba[i * 4 + 3];

		if( a != 0xff )
			opaque = false;
		if( a != 0xff && a != 0x00 )
			onebit = false;
	}

	if( opaque )
		tex->clutFormat = GU_PSM_5650;
	else if( onebit )
		tex->clutFormat = GU_PSM_5551;
	else tex->clutFormat = GU_PSM_4444;

	GL_AllocPalette( tex );
	GL_PixelConverter( tex->dstPalette, rgba, numColors, PC_SWF( PF_RGBA_32 ), PC_HWF( tex->clutFormat ));
	sceKernelDcacheWritebackRange( tex->dstPalette, PALETTE_SIZE );
}

/*
===============
GL_SingleColorAlpha

fonts and similar images are one colour with varying alpha: a 16 entry CLUT of
alpha levels (T4) holds them as well as 4444 does, at a quarter of the size
===============
*/
static qboolean GL_SingleColorAlpha( const rgbdata_t *pic, byte color[4] )
{
	const byte *p = pic->buffer;
	qboolean found = false;
	int i;

	if( pic->type != PF_RGBA_32 && pic->type != PF_BGRA_32 )
		return false;

	if( !FBitSet( pic->flags, IMAGE_HAS_ALPHA ) || FBitSet( pic->flags, IMAGE_PREMULTIPLIED ))
		return false;

	for( i = 0; i < pic->width * pic->height; i++, p += 4 )
	{
		if(( p[3] >> 4 ) == 0 )
			continue; // invisible in 4444 too

		if( !found )
		{
			color[0] = p[0];
			color[1] = p[1];
			color[2] = p[2];
			found = true;
		}
		else if((( p[0] ^ color[0] ) | ( p[1] ^ color[1] ) | ( p[2] ^ color[2] )) & 0xf0 )
			return false; // differs in 4444
	}

	if( pic->type == PF_BGRA_32 )
	{
		const byte t = color[0];
		color[0] = color[2];
		color[2] = t;
	}
	color[3] = 0xff;

	return found;
}

/*
===============
GL_PackAlphaT4

RGBA32 (or BGRA32) -> 4-bit alpha level indices, the first pixel in the low nibble
===============
*/
static void GL_PackAlphaT4( gl_texture_t *tex, const byte *src, byte *dst, const byte color[4] )
{
	byte pal[16 * 4];
	int i;

	for( i = 0; i < 16; i++ )
	{
		pal[i * 4 + 0] = color[0];
		pal[i * 4 + 1] = color[1];
		pal[i * 4 + 2] = color[2];
		pal[i * 4 + 3] = i * 17;
	}
	GL_UploadPalette( tex, pal, 16 );

	for( i = 0; i < tex->width * tex->height; i += 2, src += 8 )
		*dst++ = ( src[3] >> 4 ) | ( src[7] & 0xf0 );
}

/*
===============
GL_QuantizeTexture

RGBA32 (or BGRA32) without alpha -> 8-bit indices with a palette made for the image
(NeuQuant from imagelib), much better than the fixed 332 palette at the same size
===============
*/
static qboolean GL_QuantizeTexture( gl_texture_t *tex, int type, const byte *src, byte *dst )
{
	rgbdata_t in = { 0 }, *out;
	byte pal[256 * 4];
	int i;

	if( type != PF_RGBA_32 && type != PF_BGRA_32 )
		return false;

	in.width = tex->width;
	in.height = tex->height;
	in.type = type;
	in.flags = IMAGE_HAS_COLOR;
	in.size = tex->width * tex->height * 4;
	in.buffer = (byte *)src;

	out = gEngfuncs.FS_CopyImage( &in ); // quantizer works in place on imagelib memory
	if( !out )
		return false;

	gEngfuncs.Image_Process( &out, 0, 0, IMAGE_QUANTIZE, 0.0f );
	if( out->type != PF_INDEXED_24 || !out->palette )
	{
		gEngfuncs.FS_FreeImage( out );
		return false;
	}

	for( i = 0; i < 256; i++ )
	{
		const qboolean bgr = ( type == PF_BGRA_32 );

		pal[i * 4 + 0] = out->palette[i * 3 + ( bgr ? 2 : 0 )];
		pal[i * 4 + 1] = out->palette[i * 3 + 1];
		pal[i * 4 + 2] = out->palette[i * 3 + ( bgr ? 0 : 2 )];
		pal[i * 4 + 3] = 0xff;
	}
	GL_UploadPalette( tex, pal, 256 );
	memcpy( dst, out->buffer, tex->width * tex->height );
	gEngfuncs.FS_FreeImage( out );

	return true;
}

/*
=============================================================

DXT1

The textures of a map that has too many (gu_texture_mapsize) are compressed to 4
bits a pixel, without a palette, if they have no alpha. The GE's blocks have the
indices first.

=============================================================
*/
static qboolean GL_ShouldCompress( const gl_texture_t *tex, const rgbdata_t *pic )
{
	return gu_texture_mapsize.value < 256.0f && ImageIND( pic->type ) && pic->buffer && pic->palette
		&& !FBitSet( pic->flags, IMAGE_HAS_ALPHA ) && !FBitSet( tex->flags, TF_KEEP_SOURCE|TF_EXPAND_SOURCE|TF_NOMIPMAP )
		&& tex->width >= 16 && tex->height >= 16 && Q_stristr( tex->name, ".mip" );
}

static uint GL_Pack565( const int c[3] )
{
	return ( c[0] >> 3 ) << 11 | ( c[1] >> 2 ) << 5 | c[2] >> 3;
}

// one 4x4 block of RGB, the extremes of its bounding box as end points
static void GL_CompressBlock( const byte *rgb, int stride, byte *out )
{
	int lo[3] = { 255, 255, 255 }, hi[3] = { 0, 0, 0 }, mean[3] = { 8, 8, 8 };
	int covr = 0, covb = 0;

	for( int y = 0; y < 4; y++ )
	{
		for( int x = 0; x < 4; x++ )
		{
			const byte *p = rgb + y * stride + x * 3;

			for( int i = 0; i < 3; i++ )
			{
				lo[i] = Q_min( lo[i], p[i] );
				hi[i] = Q_max( hi[i], p[i] );
				mean[i] += p[i];
			}
		}
	}

	// which diagonal of the box
	for( int y = 0; y < 4; y++ )
	{
		for( int x = 0; x < 4; x++ )
		{
			const byte *p = rgb + y * stride + x * 3;
			const int g = p[1] - ( mean[1] >> 4 );

			covr += ( p[0] - ( mean[0] >> 4 )) * g;
			covb += ( p[2] - ( mean[2] >> 4 )) * g;
		}
	}

	for( int i = 0; i < 3; i++ )
	{
		const int inset = ( hi[i] - lo[i] ) >> 4;

		lo[i] += inset;
		hi[i] -= inset;
	}
	if( covr < 0 ) { const int t = lo[0]; lo[0] = hi[0]; hi[0] = t; }
	if( covb < 0 ) { const int t = lo[2]; lo[2] = hi[2]; hi[2] = t; }

	uint c0 = GL_Pack565( hi ), c1 = GL_Pack565( lo );
	uint bits = 0;

	// the first one is the larger, or index 3 is transparent
	if( c0 < c1 )
	{
		const uint t = c0;

		c0 = c1;
		c1 = t;
		for( int i = 0; i < 3; i++ )
		{
			const int k = lo[i];
			lo[i] = hi[i];
			hi[i] = k;
		}
	}

	if( c0 != c1 )
	{
		const int d[3] = { hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2] };
		const int len = DotProduct( d, d );
		const float scale = len > 0 ? 3.0f / len : 0.0f;

		for( int i = 15; i >= 0; i-- )
		{
			static const byte index[4] = { 1, 3, 2, 0 }; // lo to hi
			const byte *p = rgb + ( i >> 2 ) * stride + ( i & 3 ) * 3;
			const int t = (( p[0] - lo[0] ) * d[0] + ( p[1] - lo[1] ) * d[1] + ( p[2] - lo[2] ) * d[2] ) * scale + 0.5f;

			bits = bits << 2 | index[bound( 0, t, 3 )];
		}
	}

	out[0] = bits;
	out[1] = bits >> 8;
	out[2] = bits >> 16;
	out[3] = bits >> 24;
	out[4] = c0;
	out[5] = c0 >> 8;
	out[6] = c1;
	out[7] = c1 >> 8;
}

// the first level of GL_CompressTexture: the average of the pixels it covers, at most 4x4 of them.
// The per pixel divisions took most of the time (~36 cycles each): the columns' and rows'
// spans are worked out once, and sum / n is a multiply (exact for the sums of up to 16 bytes)
static void GL_CompressBox( const byte *src, int sw, int sh, const byte *rgba, byte *rgb, int w, int h )
{
	static const uint recip[17] = { 0, 65536, 32768, 21846, 16384, 13108, 10923, 9363, 8192, 7282, 6554, 5958, 5462, 5042, 4682, 4370, 4096 };
	short x0[512], x1[512], xs[512], xn[512];

	for( int x = 0; x < w; x++ )
	{
		x0[x] = x * sw / w;
		x1[x] = Q_max( x0[x] + 1, ( x + 1 ) * sw / w );
		xs[x] = ( x1[x] - x0[x] + 3 ) >> 2;
		xn[x] = ( x1[x] - x0[x] + xs[x] - 1 ) / xs[x];
	}

	for( int y = 0; y < h; y++ )
	{
		const int y0 = y * sh / h, y1 = Q_max( y0 + 1, ( y + 1 ) * sh / h );
		const int sy = ( y1 - y0 + 3 ) >> 2, yn = ( y1 - y0 + sy - 1 ) / sy;
		byte *p = rgb + y * w * 3;

		for( int x = 0; x < w; x++, p += 3 )
		{
			const uint r = recip[yn * xn[x]];
			uint sum[3] = { 0, 0, 0 };

			for( int v = y0; v < y1; v += sy )
			{
				const byte *row = src + v * sw;

				for( int u = x0[x]; u < x1[x]; u += xs[x] )
				{
					const byte *c = &rgba[row[u] * 4];

					sum[0] += c[0];
					sum[1] += c[1];
					sum[2] += c[2];
				}
			}

			p[0] = ( sum[0] * r ) >> 16;
			p[1] = ( sum[1] * r ) >> 16;
			p[2] = ( sum[2] * r ) >> 16;
		}
	}
}

/*
===============
GL_CompressMips

the blocks of all levels from the first one in rgb (overwritten with the smaller
ones), on the ME too: nothing here may call into libc or the kernel
===============
*/
static void GL_CompressMips( byte *rgb, int w, int h, int numMips, byte *out )
{
	const int width = w, height = h;

	for( int i = 0; i < numMips; i++ )
	{
		for( int y = 0; y < h; y += 4 )
		{
			for( int x = 0; x < w; x += 4, out += 8 )
				GL_CompressBlock( rgb + ( y * w + x ) * 3, w * 3, out );
		}

		// the next level, in place
		const int nw = Q_max( TEXTURE_SIZE_MIN, width >> ( i + 1 )), nh = Q_max( TEXTURE_SIZE_MIN, height >> ( i + 1 ));
		const int sx = w / nw, sy = h / nh;

		for( int y = 0; y < nh; y++ )
		{
			for( int x = 0; x < nw; x++ )
			{
				const byte *a = rgb + ( y * sy * w + x * sx ) * 3;
				const byte *b = a + ( sx - 1 ) * 3, *c = a + ( sy - 1 ) * w * 3, *d = c + ( sx - 1 ) * 3;
				byte *p = rgb + ( y * nw + x ) * 3;
				const int r = ( a[0] + b[0] + c[0] + d[0] + 2 ) >> 2;
				const int g = ( a[1] + b[1] + c[1] + d[1] + 2 ) >> 2;

				p[2] = ( a[2] + b[2] + c[2] + d[2] + 2 ) >> 2;
				p[0] = r;
				p[1] = g;
			}
		}
		w = nw;
		h = nh;
	}
}

#if XASH_PSP
/*
=============================================================

DXT1 ON THE ME

The blocks of a map's textures take ~9 ms each: the ME makes them while the main
CPU reads the next textures from the stick. The ME writes back its whole cache
after a job, so it writes into a buffer of its own (64 byte lines that nothing
else shares) and the main CPU copies that into the texture when the job is done:
before a frame, before the texture is uploaded again, moved or freed, and when the
queue comes around. Until then the texture holds garbage
=============================================================
*/
uint32_t PSP_MeRun( void (*func)( void *arg ), void *arg );
void PSP_MeWaitFor( uint32_t ticket );
qboolean PSP_MeActive( void );

#define GL_ME_JOBS	8	// as many as the ME's queue

typedef struct
{
	byte	*rgb;		// the first level, GL_TempAlloc
	byte	*out;		// the blocks, memalign( 64 )
	size_t	size;
	int	w, h, numMips;
	int	texnum;		// 0: free
	uint32_t	ticket;
} gl_mejob_t;

static struct
{
	gl_mejob_t	job;
	byte	pad[64 - sizeof( gl_mejob_t )];
} gl_mejobs[GL_ME_JOBS] __attribute__(( aligned( 64 )));
static uint gl_menext, gl_mepending;

static void GL_MeCompressJob( void *arg )
{
	gl_mejob_t *job = arg;

	GL_CompressMips( job->rgb, job->w, job->h, job->numMips, job->out );
}

static void GL_MeFinishJob( gl_mejob_t *job )
{
	if( !job->texnum )
		return;

	gl_texture_t *tex = &gl_textures[job->texnum];

	PSP_MeWaitFor( job->ticket );
	if( tex->dstTexture )
	{
		memcpy( tex->dstTexture, job->out, job->size );
		sceKernelDcacheWritebackRange( tex->dstTexture, job->size );
	}
	free( job->out );
	GL_TempFree( job->rgb );
	job->texnum = 0;
	gl_mepending--;
}

// all of them, or the ones of a texture
static void GL_MeFinish( const gl_texture_t *tex )
{
	if( !gl_mepending )
		return;

	for( int i = 0; i < GL_ME_JOBS; i++ )
	{
		gl_mejob_t *job = &gl_mejobs[( gl_menext + i ) % GL_ME_JOBS].job;

		if( !tex || job->texnum == tex - gl_textures )
			GL_MeFinishJob( job );
	}
}

static qboolean GL_MeCompress( gl_texture_t *tex, byte *rgb )
{
	if( !PSP_MeActive( ) || !tex->dstTexture )
		return false;

	gl_mejob_t *job = &gl_mejobs[gl_menext % GL_ME_JOBS].job;
	size_t size = 0;
	byte *out;

	// what GL_CompressMips writes
	for( int i = 0, w = tex->width, h = tex->height; i < tex->numMips; i++ )
	{
		size += ( w / 4 ) * ( h / 4 ) * 8;
		w = Q_max( TEXTURE_SIZE_MIN, tex->width >> ( i + 1 ));
		h = Q_max( TEXTURE_SIZE_MIN, tex->height >> ( i + 1 ));
	}

	GL_MeFinishJob( job ); // the oldest

	if( !size || !( out = memalign( 64, ( size + 63 ) & ~63 )))
		return false;

	job->rgb = rgb;
	job->out = out;
	job->size = size;
	job->w = tex->width;
	job->h = tex->height;
	job->numMips = tex->numMips;
	job->texnum = tex - gl_textures;
	gl_mepending++;
	gl_menext++;

	// writes back and drops this CPU's cache: the ME sees rgb, nothing here is stale about out
	job->ticket = PSP_MeRun( GL_MeCompressJob, job );

	// it ran here
	if( !job->ticket )
		GL_MeFinishJob( job );

	return true;
}

void GL_MeFinishAll( void )
{
	GL_MeFinish( NULL );
}
#endif

static qboolean GL_CompressTexture( gl_texture_t *tex, const rgbdata_t *pic )
{
	byte rgba[256 * 4];
	int w = tex->width, h = tex->height;
	byte *rgb = GL_TempAlloc( w * h * 3 );
	byte *out = tex->dstTexture;

	if( !rgb )
		return false;

	GL_PixelConverter( rgba, pic->palette, 256, PC_SWF( pic->type ), PC_SWF( PF_RGBA_32 ));
	GL_CompressBox( pic->buffer, pic->width, pic->height, rgba, rgb, w, h );

#if XASH_PSP
	if( GL_MeCompress( tex, rgb ))
		return true; // it owns rgb now
#endif
	GL_CompressMips( rgb, w, h, tex->numMips, out );
	GL_TempFree( rgb );
	return true;
}

/*
===============
GL_UploadTexture

upload texture into memory
===============
*/
static qboolean GL_UploadTexture( gl_texture_t *tex, rgbdata_t *pic )
{
	size_t		texSize;
	uint		width, height;
	uint		i;
	uint		offset, mipOffset;
	qboolean	normalMap;
	qboolean	swizzle;
	byte		*tempBuff;
	byte		alphaColor[4];

#if XASH_PSP
	GL_MeFinish( tex ); // uploaded again
#endif

	// dedicated server
	if( !glw_state.initialized )
		return true;

	Assert( pic != NULL );
	Assert( tex != NULL );

	GL_SetTextureDimensions( tex, pic->width, pic->height );
	GL_SetTextureFormat( tex, pic->type, pic->flags );

	// one colour with alpha (fonts): 4-bit alpha levels instead of 4444
	if( tex->format == GU_PSM_4444 && pic->buffer && !IsLightMap( tex ) && GL_SingleColorAlpha( pic, alphaColor ))
		tex->format = GU_PSM_T4;

	if( GL_ShouldCompress( tex, pic ))
		tex->format = GU_PSM_DXT1;

	tex->fogParams[0] = pic->fogParams[0];
	tex->fogParams[1] = pic->fogParams[1];
	tex->fogParams[2] = pic->fogParams[2];
	tex->fogParams[3] = pic->fogParams[3];

	if(( pic->width * pic->height ) & 3 )
	{
		// will be resampled, just tell me for debug targets
		gEngfuncs.Con_Reportf( "GL_UploadTexture: %s s&3 [%d x %d]\n", tex->name, pic->width, pic->height );
	}

	if( !pic->buffer )
		return true;

	// Prepare sizes
	offset = GL_CalcImageSize( pic->type, pic->width, pic->height, /* pic->depth */ 1 );
	texSize = GL_CalcTextureSize( tex->format, tex->width, tex->height, &tex->bpp );
	normalMap = FBitSet( tex->flags, TF_NORMALMAP ) ? true : false;
	tex->numMips = ImageIND( pic->type ) ? GL_CalcMipmapCount( tex, ( pic->buffer != NULL ), &texSize ) : 1;
	// swizzling works on 16 byte x 8 row blocks
	swizzle = !IsLightMap( tex ) && tex->format != GU_PSM_DXT1 && ( GL_CalcTextureSize( tex->format, tex->width, 1, NULL ) % 16 ) == 0 && ( tex->height % 8 ) == 0;
	mipOffset = 0;

	// a part of an atlas page (GL_AliasTexture) gets its own memory again
	if( tex->stride )
	{
		tex->dstTexture = tex->dstPalette = NULL;
		tex->stride = 0;
		ClearBits( tex->flags, TF_IMG_SWIZZLED );
	}

	// Check allocation size
	if( tex->dstTexture && ( tex->size != texSize ) )
	{
		if( FBitSet( tex->flags, TF_IMG_INVRAM ) )
			vfree( tex->dstTexture );
		else
			free( tex->dstTexture );

		tex->dstTexture = NULL;
		ClearBits( tex->flags, TF_IMG_INVRAM );
	}

	// already allocated?
	if( !tex->dstTexture )
	{
		tex->dstTexture = GL_AllocTextureData( tex, texSize );
		if( !tex->dstTexture )
		{
			// don't drop the whole game (and the server connection) for one texture,
			// the caller falls back to the default texture
			gEngfuncs.Con_Printf( S_ERROR "GL_UploadTexture: %s out of memory for texture ( %u )\n", tex->name, (uint)texSize );
			return false;
		}
	}

	if( ImageCompressed( pic->type ) )
	{
		memcpy( tex->dstTexture, pic->buffer, texSize );
	}
	else if( tex->format == GU_PSM_DXT1 )
	{
		if( !GL_CompressTexture( tex, pic ))
			gEngfuncs.Host_Error( "GL_UploadTexture: temporary memory error\n" );
	}
	else if( ImageIND( pic->type ) || pic->type == PF_RGB_332 )
	{
		if( pic->type != PF_RGB_332 )
		{
			byte rgba[256 * 4];

			GL_PixelConverter( rgba, pic->palette, 256, PC_SWF( pic->type ), PC_SWF( PF_RGBA_32 ));

			// 32-bit palettes carry garbage alpha when the image has none (e.g. BMP reserved
			// bytes are 0); ref_gl uploads such images without an alpha channel, do the same
			if( !FBitSet( pic->flags, IMAGE_HAS_ALPHA ))
			{
				for( i = 0; i < 256; i++ )
					rgba[i * 4 + 3] = 0xff;
			}

			GL_UploadPalette( tex, rgba, 256 );
		}
		else GL_UseLightmapPalette( tex ); // PF_RGB_332 is only for lightmaps

		// Volatile memory for temporary buffer
		if( swizzle )
		{
			tempBuff = GL_TempAlloc( texSize );
			if( !tempBuff ) gEngfuncs.Host_Error( "GL_UploadTexture: temporary memory error\n" );
		}

		// Load base + mip texture
		for( i = 0; i < tex->numMips; i++ )
		{
			width = Q_max( TEXTURE_SIZE_MIN, ( tex->width >> i ) );
			height = Q_max( TEXTURE_SIZE_MIN, ( tex->height >> i ) );

			if(( pic->width != width ) || ( pic->height != height ))
				GL_ResampleTexture8( pic->buffer, pic->width, pic->height, swizzle ? tempBuff : ( tex->dstTexture + mipOffset ), width, height );
			else memcpy( swizzle ? tempBuff : ( tex->dstTexture + mipOffset ), pic->buffer, offset );

			if(swizzle) GL_TextureSwizzle( tex->dstTexture + mipOffset, tempBuff, width, height );
			mipOffset += GL_CalcTextureSize( tex->format, width, height, NULL );
		}

		if( swizzle )
		{
			GL_TempFree( tempBuff );
			SetBits( tex->flags, TF_IMG_SWIZZLED );
		}
	}
	else if( pic->type == PF_RGB_5650 || pic->type == PF_RGBA_5551 || pic->type == PF_RGBA_4444 )
	{
		if( swizzle )
		{
			tempBuff = GL_TempAlloc( texSize );
			if( !tempBuff ) gEngfuncs.Host_Error( "GL_UploadTexture: temporary memory error\n" );
		}

		if(( pic->width != tex->width ) || ( pic->height != tex->height ))
		{
			for( i = 0; i < tex->height; i++ )
			{
				memcpy( swizzle ? ( tempBuff + tex->width * tex->bpp * i ) : ( tex->dstTexture + tex->width * tex->bpp * i ),
					( pic->buffer + pic->width * tex->bpp * i ), pic->width * tex->bpp );
			}
		}
		else memcpy( swizzle ? tempBuff : tex->dstTexture, pic->buffer, offset );

		if( swizzle )
		{
			GL_TextureSwizzle( tex->dstTexture, tempBuff, tex->width * tex->bpp, tex->height );
			GL_TempFree( tempBuff );
			SetBits( tex->flags, TF_IMG_SWIZZLED );
		}
	}
	else // RGBA32
	{
		if(( pic->width != tex->width ) || ( pic->height != tex->height ))
			offset = tex->width * tex->height * 4; // src size

		// 32-bit source (offset bytes), then the packed texture to swizzle from
		tempBuff = GL_TempAlloc( swizzle ? ( texSize + offset ) : offset );
		if( !tempBuff ) gEngfuncs.Host_Error( "GL_UploadTexture: temporary memory error\n" );

		if(( pic->width != tex->width ) || ( pic->height != tex->height ))
			GL_ResampleTexture32( pic->buffer, pic->width, pic->height, tempBuff, tex->width, tex->height, normalMap );
		else memcpy( tempBuff, pic->buffer, offset );
/*
		if( !FBitSet( tex->flags, TF_NOMIPMAP ) && FBitSet( pic->flags, IMAGE_ONEBIT_ALPHA ))
			tempBuff = GL_ApplyFilter( tempBuff, tex->width, tex->height );
*/
		if( tex->format == GU_PSM_8888 )
		{
			if ( swizzle )
			{
				GL_TextureSwizzle( tex->dstTexture, tempBuff, tex->width * tex->bpp, tex->height );
				SetBits( tex->flags, TF_IMG_SWIZZLED );
			}
			else memcpy( tex->dstTexture, tempBuff, texSize );
		}
		else
		{
			byte *packed = swizzle ? ( tempBuff + offset ) : tex->dstTexture;

			if( tex->format == GU_PSM_T4 )
				GL_PackAlphaT4( tex, tempBuff, packed, alphaColor );
			else if( tex->format == GU_PSM_T8 && GL_QuantizeTexture( tex, pic->type, tempBuff, packed ))
				; // own palette
			else
			{
				if( tex->format == GU_PSM_T8 )
					GL_Use332Palette( tex );

				GL_PixelConverter( packed, tempBuff, tex->width * tex->height, PC_SWF( pic->type ), PC_HWF( tex->format ) );
			}

			if( swizzle )
			{
				GL_TextureSwizzle( tex->dstTexture, packed, GL_CalcTextureSize( tex->format, tex->width, 1, NULL ), tex->height );
				SetBits( tex->flags, TF_IMG_SWIZZLED );
			}
		}
		GL_TempFree( tempBuff );
	}

	sceKernelDcacheWritebackRange( tex->dstTexture, texSize );
	tex->size = texSize;

	SetBits( tex->flags, TF_IMG_UPLOADED ); // done

	return true;
}

/*
=============================================================

TEXTURES INTO VRAM

They are loaded in any order and most of them aren't seen for long: the VRAM is
full of textures nobody looks at while the GE reads the ones in sight from RAM,
over the bus both CPUs use too (fight1: 92 fps, 98 if all of them fit). So the
ones drawn lately move into VRAM, a texture a frame, and the ones not drawn for
long out of it. No waiting for the GE: the old place is freed when it can't be
reading it anymore.

=============================================================
*/
#define TEXTURE_HOT		16	// frames since it was drawn
#define TEXTURE_COLD	300
#define TEXTURE_SCAN	32	// textures a frame
#define TEXTURE_MOVED	32
#define TEXTURE_RUN	16	// blocks to make room in

static struct
{
	byte	*data;
	uint	frame;
} gl_moved[TEXTURE_MOVED];	// to free, a ring
static uint	gl_numMoved, gl_numMovedFree;

static void GL_FreeMoved( void )
{
	while( gl_numMovedFree != gl_numMoved && gl_moved[gl_numMovedFree % TEXTURE_MOVED].frame + 2 <= guRender.vert_frame )
		free( gl_moved[gl_numMovedFree++ % TEXTURE_MOVED].data );
}

static void GL_FreeLater( byte *data )
{
	gl_moved[gl_numMoved % TEXTURE_MOVED].data = data;
	gl_moved[gl_numMoved++ % TEXTURE_MOVED].frame = guRender.vert_frame;
}

// the parts of an atlas page are pointers into it
static void GL_SetTextureData( int texnum, byte *data, byte *palette )
{
	gl_texture_t *tex = &gl_textures[texnum];

#if XASH_PSP
	GL_MeFinishAll(); // the parts of a page too
#endif

	for( int i = 1; i < gl_numTextures; i++ )
	{
		gl_texture_t *part = &gl_textures[i];

		if( part->stride && part->page == texnum )
		{
			part->dstTexture = data + ( part->dstTexture - tex->dstTexture );
			part->dstPalette = palette;
		}
	}

	tex->dstTexture = data;
	tex->dstPalette = palette;
	gl_texgen++;
	if( vchkptr( data ))
		SetBits( tex->flags, TF_IMG_INVRAM );
	else ClearBits( tex->flags, TF_IMG_INVRAM );
	glState.currentTexture = -1;
}

#define VRAM_BLOCK		512	// valloc's
#define VRAM_BLOCKS	( 4 * 1024 * 1024 / VRAM_BLOCK )
#define VRAM_PALETTE	BIT( 15 )

// which cold texture's data or palette a VRAM address is
static void GL_MapColdTextures( uint16_t *map )
{
	memset( map, 0, VRAM_BLOCKS * sizeof( *map ));

	for( int i = 1; i < gl_numTextures; i++ )
	{
		const gl_texture_t *tex = &gl_textures[i];

		if( gl_texframe[i] + TEXTURE_COLD > guRender.vert_frame || !tex->dstTexture || tex->stride || !tex->size || IsLightMap( tex ))
			continue;

		if( FBitSet( tex->flags, TF_IMG_INVRAM ))
			map[((uint)tex->dstTexture / VRAM_BLOCK ) % VRAM_BLOCKS] = i;
		if( tex->dstPalette && !GL_SHARED_PALETTE( tex->dstPalette ) && vchkptr( tex->dstPalette ))
			map[((uint)tex->dstPalette / VRAM_BLOCK ) % VRAM_BLOCKS] = i | VRAM_PALETTE;
	}
}

/*
================
GU_MemStats

the memory graph (psp_memgraph): what the VRAM blocks hold, and the textures and
palettes that are in RAM. Atlas parts are in their page, they count once
================
*/
static int GL_MemKind( const gl_texture_t *tex )
{
	if( !Q_strncmp( tex->name, "*lightmap", 9 ))
		return GUMEM_LIGHTMAPS;
	if( Q_stristr( tex->name, ".mip" ))
		return GUMEM_WORLD;
	if( Q_stristr( tex->name, ".mdl" ) || !Q_strncmp( tex->name, "#atlas/", 7 ))
		return GUMEM_MODELS;
	if( Q_strnicmp( tex->name, "#HUD/", 5 ) && Q_stristr( tex->name, ".spr" ))
		return GUMEM_SPRITES;
	return GUMEM_IMAGES;
}

// the VRAM pointers of guRender may be uncached aliases
#define GU_VRAM_ADDR( p )	((uint)( p ) & ~0x40000000u )

void GU_MemStats( gu_memstats_t *out )
{
	uint16_t *map = GL_TempAlloc( VRAM_BLOCKS * sizeof( *map ));

	memset( out, 0, sizeof( *out ));
	if( map )
		memset( map, 0, VRAM_BLOCKS * sizeof( *map ));

	for( int i = 1; i < gl_numTextures; i++ )
	{
		const gl_texture_t *tex = &gl_textures[i];

		if( tex->stride )
			continue;

		if( tex->dstTexture && tex->size )
		{
			if( !FBitSet( tex->flags, TF_IMG_INVRAM ))
			{
				out->ram[GL_MemKind( tex )] += tex->size;
				if( tex->mapheap )
					out->ram_map[GL_MemKind( tex )] += tex->size;
			}
			else if( map )
				map[((uint)tex->dstTexture / VRAM_BLOCK ) % VRAM_BLOCKS] = i;
		}

		if( tex->dstPalette && !GL_SHARED_PALETTE( tex->dstPalette ) )
		{
			if( !vchkptr( tex->dstPalette ))
			{
				out->ram[GUMEM_PALETTES] += PALETTE_SIZE;
				if( tex->mapheap )
					out->ram_map[GUMEM_PALETTES] += PALETTE_SIZE;
			}
			else if( map )
				map[((uint)tex->dstPalette / VRAM_BLOCK ) % VRAM_BLOCKS] = i | VRAM_PALETTE;
		}
	}

	if( gl_palette_332 && !vchkptr( gl_palette_332 ))
		out->ram[GUMEM_PALETTES] += PALETTE_SIZE * 2;

	void *ptr;
	size_t bytes;
	int isfree;

	for( int block = 0, next; ( next = vnextblock( block, &ptr, &bytes, &isfree )) >= 0; block = next )
	{
		const uint addr = GU_VRAM_ADDR( ptr );
		int kind = GUMEM_OTHER;

		out->vram_total += bytes;
		if( isfree )
		{
			out->vram_free += bytes;
			continue;
		}

		if( addr == GU_VRAM_ADDR( guRender.draw_buffer ) || addr == GU_VRAM_ADDR( guRender.disp_buffer )
			|| ( guRender.fb[2] && addr == GU_VRAM_ADDR( guRender.fb[2] )) || addr == GU_VRAM_ADDR( guRender.depth_buffer ))
			kind = GUMEM_SCREEN;
		else if( guRender.vert_vram && addr == GU_VRAM_ADDR( guRender.vert_vram ))
			kind = GUMEM_VERTS;
		else if( guRender.lightmap_vram && addr == GU_VRAM_ADDR( guRender.lightmap_vram ))
			kind = GUMEM_LIGHTMAPS;
		else if( gl_palette_332 && addr == GU_VRAM_ADDR( gl_palette_332 ))
			kind = GUMEM_PALETTES;
		else if( map )
		{
			const int owner = map[( addr / VRAM_BLOCK ) % VRAM_BLOCKS];

			if( FBitSet( owner, VRAM_PALETTE ))
				kind = GUMEM_PALETTES;
			else if( owner && owner < gl_numTextures )
				kind = GL_MemKind( &gl_textures[owner] );
		}

		out->vram[kind] += bytes;
	}

	if( map )
		GL_TempFree( map );
}

/*
makes room in VRAM: takes out the textures of a run of cold ones and free
blocks, the one with the least to take out. False if there's none
*/
static qboolean GL_EvictTextures( size_t size )
{
	uint16_t *map = GL_TempAlloc( VRAM_BLOCKS * sizeof( *map ));
	struct { int tex; size_t size; } run[TEXTURE_RUN];	// the last blocks
	int first = 0, num = 0, best[TEXTURE_RUN], numbest = 0;
	size_t total = 0, cost = 0, bestcost = size * 2;

	if( !map )
		return false;
	GL_MapColdTextures( map );

	for( int block = 0; block >= 0; )
	{
		void *ptr;
		size_t bytes;
		int isfree, tex = 0;

		if(( block = vnextblock( block, &ptr, &bytes, &isfree )) < 0 )
			break;

		if( !isfree && !( tex = map[((uint)ptr / VRAM_BLOCK ) % VRAM_BLOCKS] ))
		{
			num = 0;
			total = cost = 0;
			continue;
		}

		if( num == TEXTURE_RUN )
		{
			total -= run[first].size;
			cost -= run[first].tex ? run[first].size : 0;
			first = ( first + 1 ) % TEXTURE_RUN;
			num--;
		}

		const int last = ( first + num++ ) % TEXTURE_RUN;

		run[last].tex = tex;
		run[last].size = bytes;
		total += bytes;
		cost += tex ? bytes : 0;

		// as few as it takes
		while( num > 1 && total - run[first].size >= size )
		{
			total -= run[first].size;
			cost -= run[first].tex ? run[first].size : 0;
			first = ( first + 1 ) % TEXTURE_RUN;
			num--;
		}

		if( total >= size && cost < bestcost )
		{
			bestcost = cost;
			numbest = 0;
			for( int i = 0; i < num; i++ )
			{
				if( run[( first + i ) % TEXTURE_RUN].tex )
					best[numbest++] = run[( first + i ) % TEXTURE_RUN].tex;
			}
		}
	}

	GL_TempFree( map );
	if( !numbest )
		return false;

	byte *data[TEXTURE_RUN];

	for( int i = 0; i < numbest; i++ )
	{
		const gl_texture_t *moved = &gl_textures[best[i] & ~VRAM_PALETTE];
		const size_t bytes = FBitSet( best[i], VRAM_PALETTE ) ? PALETTE_SIZE : moved->size;

		if(( data[i] = moved->mapheap ? PSP_MapTag( PSP_MapMemalign( 16, bytes ), __FILE__, __LINE__ ) : memalign( 16, bytes )))
			continue;

		while( --i >= 0 )
			free( data[i] );
		return false;
	}

	// the GE isn't reading them
	for( int i = 0; i < numbest; i++ )
	{
		const qboolean palette = FBitSet( best[i], VRAM_PALETTE );
		const int texnum = best[i] & ~VRAM_PALETTE;
		gl_texture_t *tex = &gl_textures[texnum];
		const size_t bytes = palette ? PALETTE_SIZE : tex->size;
		byte *old = palette ? tex->dstPalette : tex->dstTexture;

		memcpy( data[i], old, bytes );
		sceKernelDcacheWritebackRange( data[i], bytes );
		GL_SetTextureData( texnum, palette ? tex->dstTexture : data[i], palette ? data[i] : tex->dstPalette );
		vfree( old );
	}

	return true;
}

/*
===============
GL_PlaceTextures

once a frame
===============
*/
void GL_PlaceTextures( void )
{
	static uint retry[MAX_TEXTURES];	// frame to try again
	static int cursor;

	GL_FreeMoved();

	if( !gu_texture_vram.value || gl_numMoved - gl_numMovedFree > TEXTURE_MOVED - 2 )
		return;

	for( int n = 0; n < TEXTURE_SCAN; n++ )
	{
		if( ++cursor >= gl_numTextures )
			cursor = 1;
		if( gl_texframe[cursor] + TEXTURE_HOT < guRender.vert_frame )
			continue;

		gl_texture_t *tex = &gl_textures[cursor];

		if( !tex->dstTexture || tex->stride || !tex->size || IsLightMap( tex ) || GL_IsMenuImage( tex ))
			continue;

		byte *palette = tex->dstPalette;
		byte *data = tex->dstTexture;

		if( !FBitSet( tex->flags, TF_IMG_INVRAM ))
		{
			if( vlargestblock() < tex->size )
			{
				// looking for some takes a while: not often if there are none
				if( retry[cursor] > guRender.vert_frame )
					continue;
				retry[cursor] = guRender.vert_frame + TEXTURE_COLD;
				if( !GL_EvictTextures( tex->size ))
					return;
			}

			byte *vram = vlargestblock() >= tex->size ? valloc( tex->size ) : NULL;
			if( vram )
			{
				memcpy( vram, data, tex->size );
				sceKernelDcacheWritebackRange( vram, tex->size );
				GL_FreeLater( data );
				data = vram;
			}
		}

		if( palette && !GL_SHARED_PALETTE( palette ) && !vchkptr( palette ) && vlargestblock() >= PALETTE_SIZE )
		{
			byte *vram = valloc( PALETTE_SIZE );

			if( vram )
			{
				memcpy( vram, palette, PALETTE_SIZE );
				sceKernelDcacheWritebackRange( vram, PALETTE_SIZE );
				GL_FreeLater( palette );
				palette = vram;
			}
		}

		if( data != tex->dstTexture || palette != tex->dstPalette )
		{
			GL_SetTextureData( cursor, data, palette );
			return;
		}
	}
}

/*
===============
GL_AliasTexture

make a texture the part of an atlas page at x, y (the same size, base level
only): its own pixels and palette are freed. The page must outlive it.
===============
*/
qboolean GL_AliasTexture( int texnum, int atlas, int x, int y )
{
	if( texnum <= 0 || texnum >= MAX_TEXTURES || atlas <= 0 || atlas >= MAX_TEXTURES || texnum == atlas )
		return false;

	gl_texture_t *tex = &gl_textures[texnum];
	const gl_texture_t *page = &gl_textures[atlas];
	const qboolean swizzled = FBitSet( page->flags, TF_IMG_SWIZZLED ) != 0;

	if( page->format != GU_PSM_T8 || tex->format != GU_PSM_T8 || !page->dstTexture || !page->dstPalette || tex->stride || page->stride )
		return false;
	if( x < 0 || y < 0 || x + tex->width > page->width || y + tex->height > page->height )
		return false;
	// swizzled pages are 16 byte x 8 row blocks, a row of blocks after another
	if( swizzled && (( x & 15 ) || ( y & 7 )))
		return false;

	if( tex->original )
	{
		gEngfuncs.FS_FreeImage( tex->original );
		tex->original = NULL;
	}
	GL_FreePalette( tex );
	if( tex->dstTexture )
	{
		if( FBitSet( tex->flags, TF_IMG_INVRAM ))
			vfree( tex->dstTexture );
		else free( tex->dstTexture );
	}

	tex->dstTexture = page->dstTexture + ( swizzled ? y * page->width + x * 8 : y * page->width + x );
	tex->dstPalette = page->dstPalette;
	tex->clutFormat = page->clutFormat;
	tex->stride = page->width;
	tex->page = atlas;
	tex->numMips = 1;
	tex->size = 0;
	ClearBits( tex->flags, TF_IMG_SWIZZLED|TF_IMG_INVRAM );
	if( swizzled )
		SetBits( tex->flags, TF_IMG_SWIZZLED );
	return true;
}

/*
===============
GL_UpdateTexture

===============
*/
qboolean GU_UpdateTextureRect( int texnum, int xoff, int yoff, int width, int height, const void *buffer )
{
	// the GE isn't reading it: only for tr.dlightTextures
	gl_texture_t	*tex;
	byte		*dst, *src;

	// missed or invalid texture?
	if(( texnum <= 0 ) || ( texnum >= MAX_TEXTURES ))
	{
		if( texnum != 0 )
		{
			gEngfuncs.Con_DPrintf( S_ERROR "GL_UpdateTexture: invalid texture num %d\n", texnum );
			return false;
		}
	}
	tex = &gl_textures[texnum];

	if(( tex->width < width + xoff ) || ( tex->height < height + yoff ))
	{
		gEngfuncs.Con_DPrintf( S_ERROR "GL_UpdateTexture: %s invalid update area size XY[%d x %d] WH[%d x %d]\n", tex->name, width, height, xoff, yoff );
		return false;
	}

	if( FBitSet( tex->flags, TF_IMG_SWIZZLED ) || ( FBitSet( tex->flags, TF_IMG_UPLOADED ) && !tex->bpp ))
	{
		// only linear 8, 16 and 32-bit textures (lightmaps) can be patched in place
		gEngfuncs.Con_DPrintf( S_ERROR "GL_UpdateTexture: %s has a packed format\n", tex->name );
		return false;
	}

	if( !FBitSet( tex->flags, TF_IMG_UPLOADED ))
	{
		tex->size	= GL_CalcTextureSize( tex->format, tex->width, tex->height, &tex->bpp );
		tex->numMips	= 1;
		if( tex->format == GU_PSM_T8 )
			GL_UseLightmapPalette( tex ); // lightmaps (GU_UpdateTextureRect)

		tex->dstTexture = GL_AllocTextureData( tex, tex->size );
		if( !tex->dstTexture )
			gEngfuncs.Host_Error( "GL_UpdateTexture: out of memory! ( texture: %i %s )\n", tex->size, tex->name );

		memset( tex->dstTexture, 0x00, tex->size );
		SetBits( tex->flags, TF_IMG_UPLOADED ); // done
	}

	src = ( byte* )buffer;
	dst = tex->dstTexture + ( yoff * tex->width + xoff ) * tex->bpp;
	while( height-- )
	{
		memcpy( dst, src, width * tex->bpp );
		dst += tex->width * tex->bpp;
		src += width * tex->bpp;
	}

	sceKernelDcacheWritebackRange( tex->dstTexture, tex->size );
	return true;
}

/*
===============
GL_ProcessImage

do specified actions on pixels
===============
*/
static void GL_ProcessImage( gl_texture_t *tex, rgbdata_t *pic )
{
	uint		img_flags = 0;

	// force upload texture as RGB or RGBA (detail textures requires this)
	if( tex->flags & TF_FORCE_COLOR ) pic->flags |= IMAGE_HAS_COLOR;
	if( pic->flags & IMAGE_HAS_ALPHA ) tex->flags |= TF_HAS_ALPHA;
	if( FBitSet( pic->flags, IMAGE_PREMULTIPLIED ))
		SetBits( tex->flags, TF_PREMULTIPLIED );

	if( ImageCompressed( pic->type ))
	{
		if( !pic->numMips )
			tex->flags |= TF_NOMIPMAP; // disable mipmapping by user request

		// clear all the unsupported flags
		tex->flags &= ~TF_KEEP_SOURCE;
	}
	else
	{
		// copy flag about luma pixels
		if( pic->flags & IMAGE_HAS_LUMA )
			tex->flags |= TF_HAS_LUMA;

		if( pic->flags & IMAGE_QUAKEPAL )
			tex->flags |= TF_QUAKEPAL;

		// create luma texture from quake texture
		if( tex->flags & TF_MAKELUMA )
		{
			img_flags |= IMAGE_MAKE_LUMA;
			tex->flags &= ~TF_MAKELUMA;
		}

		if( !FBitSet( tex->flags, TF_IMG_UPLOADED ) && FBitSet( tex->flags, TF_KEEP_SOURCE ))
#if XASH_PSP
			tex->original = Image_PSPCopyKept( pic ); // kept: in the heap, not P5 RAM
#else
			tex->original = gEngfuncs.FS_CopyImage( pic );
#endif

		// indexed images are kept indexed and uploaded as 8-bit CLUT textures

		// processing image before uploading (make luma etc)
		if( pic->buffer ) gEngfuncs.Image_Process( &pic, 0, 0, img_flags, 0 );

		if( FBitSet( tex->flags, TF_LUMINANCE ))
			ClearBits( pic->flags, IMAGE_HAS_COLOR );
	}
}

/*
================
GL_CheckTexName
================
*/
static qboolean GL_CheckTexName( const char *name )
{
	if( !name || COM_StringEmpty( name ))
		return false;

	// because multi-layered textures can exceed name string
	if( Q_strlen( name ) >= sizeof( gl_textures->name ))
	{
		gEngfuncs.Con_Printf( S_ERROR "LoadTexture: too long name %s (%d)\n", name, Q_strlen( name ));
		return false;
	}

	return true;
}

/*
================
GL_TextureForName
================
*/
static gl_texture_t *GL_TextureForName( const char *name )
{
	gl_texture_t	*tex;
	uint		hash;

	// find the texture in array
	hash = COM_HashKey( name, TEXTURES_HASH_SIZE );

	for( tex = gl_texturesHashTable[hash]; tex != NULL; tex = tex->nextHash )
	{
		if( !Q_stricmp( tex->name, name ))
			return tex;
	}

	return NULL;
}

/*
================
GL_AllocTexture

NULL if all slots are taken: a map with many models (each of their textures has a
slot, also in an atlas) can take them all on the PSP, which models are loaded
depends on the memory. They get the default texture then. The last
TEXTURES_INTERNAL slots are for the renderer's own ("*name": lightmaps)
================
*/
#define TEXTURES_INTERNAL	32

static gl_texture_t *GL_AllocTexture( const char *name, texFlags_t flags )
{
	gl_texture_t	*tex;
	uint		i;

	// find a free texture_t slot: the structures are big, looking at all of them
	// from the start took ~130 us
	for( i = gl_freeTexture, tex = gl_textures + i; i < gl_numTextures; i++, tex++ )
		if( !tex->name[0] ) break;

#if XASH_PSP
	// all taken: idle models give theirs back (a few, a model may have only one)
	for( int tries = 0; i == gl_numTextures && tries < 16 && gl_numTextures >= ( name[0] == '*' ? MAX_TEXTURES : MAX_TEXTURES - TEXTURES_INTERNAL ); tries++ )
	{
		if( !Mod_PSPFreeTextureSlots( ))
			break;
		for( i = gl_freeTexture, tex = gl_textures + i; i < gl_numTextures; i++, tex++ )
			if( !tex->name[0] ) break;
	}
#endif

	if( i == gl_numTextures )
	{
		if( gl_numTextures >= ( name[0] == '*' ? MAX_TEXTURES : MAX_TEXTURES - TEXTURES_INTERNAL ))
		{
			static int warned;

			if( !warned++ )
				gEngfuncs.Con_Printf( S_WARN "%s: all %d texture slots are taken, %s and the next ones get the default texture\n", __func__, gl_numTextures, name );
			return NULL;
		}
		gl_numTextures++;
	}

	tex = &gl_textures[i];
	gl_freeTexture = i + 1;

	// copy initial params
	Q_strncpy( tex->name, name, sizeof( tex->name ));
	tex->flags = flags;
#if XASH_PSP
	tex->mapheap = PSP_MapScope( );
	// the client's sprites (HUD) are drawn 1:1 or bigger: no mip levels (a quarter of their memory)
	if( !Q_strncmp( name, "#HUD/", 5 ))
		SetBits( tex->flags, TF_NOMIPMAP );
#endif
	tex->depth = 1;

	// add to hash table
	tex->hashValue = COM_HashKey( name, TEXTURES_HASH_SIZE );
	tex->nextHash = gl_texturesHashTable[tex->hashValue];
	gl_texturesHashTable[tex->hashValue] = tex;

	return tex;
}

/*
================
GL_DeleteTexture
================
*/
static void GL_DeleteTexture( gl_texture_t *tex )
{
	gl_texture_t	**prev;
	gl_texture_t	*cur;

	Assert( tex != NULL );
#if XASH_PSP
	GL_MeFinish( tex );
#endif

	// already freed?
	if( !tex->dstTexture && !tex->name[0] ) return;

	// debug
	if( !tex->name[0] )
	{
		gEngfuncs.Con_Printf( S_ERROR "GL_DeleteTexture: trying to free unnamed texture\n");
		return;
	}

	// remove from hash table
	prev = &gl_texturesHashTable[tex->hashValue];
	while( 1 )
	{
		cur = *prev;
		if( !cur ) break;

		if( cur == tex )
		{
			*prev = cur->nextHash;
			break;
		}
		prev = &cur->nextHash;
	}

	// release source
	if( tex->original )
		gEngfuncs.FS_FreeImage( tex->original );

	// a part of an atlas page: the page owns the memory
	if( tex->stride )
		tex->dstTexture = tex->dstPalette = NULL;

	GL_FreePalette( tex );

	if( tex->dstTexture )
	{
		if( FBitSet( tex->flags, TF_IMG_INVRAM ) )
			vfree( tex->dstTexture );
		else
			free( tex->dstTexture );
	}
	gl_freeTexture = Q_min( gl_freeTexture, (uint)( tex - gl_textures ));
#if XASH_PSP
	gl_evicted[tex - gl_textures] = 0;
#endif
	memset( tex, 0, sizeof( *tex ));
}

/*
================
GL_UpdateTexSize

recalc image room
================
*/
void GL_UpdateTexSize( int texnum, int width, int height, int depth )
{
}

/*
================
GL_LoadTexture
================
*/
int GL_LoadTexture( const char *name, const byte *buf, size_t size, int flags )
{
	gl_texture_t	*tex;
	rgbdata_t	*pic;
	uint		picFlags = 0;

	if( !GL_CheckTexName( name ))
		return 0;

	// see if already loaded
	if(( tex = GL_TextureForName( name )))
		return (tex - gl_textures);

	if( FBitSet( flags, TF_NOFLIP_TGA ))
		SetBits( picFlags, IL_DONTFLIP_TGA );
	SetBits( picFlags, IL_KEEP_8BIT );
	// set some image flags
	gEngfuncs.Image_SetForceFlags( picFlags );

	pic = gEngfuncs.FS_LoadImage( name, buf, size );
	if( !pic ) return 0; // couldn't loading image

	// allocate the new one
	if( !( tex = GL_AllocTexture( name, flags )))
	{
		gEngfuncs.FS_FreeImage( pic );
		return 0;
	}
	GL_ProcessImage( tex, pic );

	if( !GL_UploadTexture( tex, pic ))
	{
		GL_DeleteTexture( tex ); // unlink from the hash table, free the palette
		gEngfuncs.FS_FreeImage( pic ); // release source texture
		return 0;
	}

	gEngfuncs.FS_FreeImage( pic ); // release source texture

	// NOTE: always return texnum as index in array or engine will stop work !!!
	return tex - gl_textures;
}

/*
================
GL_LoadTextureArray
================
*/
int GL_LoadTextureArray( const char **names, int flags )
{
	return 0;
}

/*
================
GL_LoadTextureFromBuffer
================
*/
int GL_LoadTextureFromBuffer( const char *name, rgbdata_t *pic, texFlags_t flags, qboolean update )
{
	gl_texture_t	*tex;

	if( !GL_CheckTexName( name ))
		return 0;

	// see if already loaded
	if(( tex = GL_TextureForName( name )) && !update )
		return (tex - gl_textures);

	// couldn't loading image
	if( !pic ) return 0;

	if( update )
	{
		if( tex == NULL )
			gEngfuncs.Host_Error( "GL_LoadTextureFromBuffer: couldn't find texture %s for update\n", name );
		SetBits( tex->flags, flags );
	}
	else if( !( tex = GL_AllocTexture( name, flags )))
		return 0;

	GL_ProcessImage( tex, pic );

	if( !GL_UploadTexture( tex, pic ))
	{
		GL_DeleteTexture( tex ); // unlink from the hash table, free the palette
		return 0;
	}

	return (tex - gl_textures);
}

/*
================
GL_CreateAtlasPage

an 8-bit texture of width x height (powers of two) that stores only its first
rows at every mip level (GL_TextureRows): the GE reads only what it samples.
pixels: width x rows, palette: 256 RGB. Mipmapped and swizzled.
================
*/
int GL_CreateAtlasPage( const char *name, int width, int height, int rows, const byte *pixels, const byte *palette )
{
	if( !GL_CheckTexName( name ) || GL_TextureForName( name ) || rows <= 0 || rows > height )
		return 0;

	gl_texture_t *tex = GL_AllocTexture( name, 0 );
	size_t size = 0, offset = 0;

	if( !tex )
		return 0;

	tex->width = tex->srcWidth = width;
	tex->height = tex->srcHeight = height;
	tex->depth = 1;
	tex->format = GU_PSM_T8;
	tex->bpp = 1;
	tex->rows = rows;
	tex->numMips = GL_CalcMipmapCount( tex, true, NULL );
	for( int i = 0; i < tex->numMips; i++ )
		size += Q_max( TEXTURE_SIZE_MIN, width >> i ) * GL_TextureRows( tex, i );

	tex->dstTexture = GL_AllocTextureData( tex, size );
	byte *temp = tex->dstTexture ? GL_TempAlloc( width * GL_TextureRows( tex, 0 )) : NULL;
	if( !temp )
	{
		GL_DeleteTexture( tex );
		return 0;
	}

	// point sampled from the base level, like GL_ResampleTexture8
	for( int i = 0; i < tex->numMips; i++ )
	{
		const int w = Q_max( TEXTURE_SIZE_MIN, width >> i ), h = Q_max( TEXTURE_SIZE_MIN, height >> i );
		const int r = GL_TextureRows( tex, i );
		const uint fracstep = width * 0x10000 / w;

		for( int y = 0; y < r; y++ )
		{
			const byte *in = pixels + width * Q_min( y * height / h, rows - 1 );
			uint frac = fracstep >> 1;

			for( int x = 0; x < w; x++, frac += fracstep )
				temp[y * w + x] = in[frac >> 16];
		}
		GL_TextureSwizzle( tex->dstTexture + offset, temp, w, r );
		offset += w * r;
	}
	GL_TempFree( temp );
	sceKernelDcacheWritebackRange( tex->dstTexture, size );
	tex->size = size;
	SetBits( tex->flags, TF_IMG_SWIZZLED|TF_IMG_UPLOADED );

	byte rgba[256 * 4];
	for( int i = 0; i < 256; i++ )
	{
		rgba[i * 4 + 0] = palette[i * 3 + 0];
		rgba[i * 4 + 1] = palette[i * 3 + 1];
		rgba[i * 4 + 2] = palette[i * 3 + 2];
		rgba[i * 4 + 3] = 0xff;
	}
	GL_UploadPalette( tex, rgba, 256 );

	return tex - gl_textures;
}

/*
================
GL_CreateTexture

creates texture from buffer
================
*/
int GL_CreateTexture( const char *name, int width, int height, const void *buffer, texFlags_t flags )
{
	qboolean	update = FBitSet( flags, TF_UPDATE ) ? true : false;
	int		datasize = 1;
	rgbdata_t	r_empty;

	if( FBitSet( flags, TF_ARB_16BIT ))
		datasize = 2;
	else if( FBitSet( flags, TF_ARB_FLOAT ))
		datasize = 4;

	ClearBits( flags, TF_UPDATE );
	memset( &r_empty, 0, sizeof( r_empty ));
	r_empty.width = width;
	r_empty.height = height;
	r_empty.type = PF_RGBA_32;
	r_empty.size = r_empty.width * r_empty.height * datasize * 4;
	r_empty.buffer = (byte *)buffer;

	// clear invalid combinations
	ClearBits( flags, TF_TEXTURE_3D );

	// if image not luminance and not alphacontrast it will have color
	if( !FBitSet( flags, TF_LUMINANCE ) && !FBitSet( flags, TF_ALPHACONTRAST ))
		SetBits( r_empty.flags, IMAGE_HAS_COLOR );

	if( FBitSet( flags, TF_HAS_ALPHA ))
		SetBits( r_empty.flags, IMAGE_HAS_ALPHA );
	if( FBitSet( flags, TF_CUBEMAP ))
		return 0;

	int texnum = GL_LoadTextureFromBuffer( name, &r_empty, flags, update );

	// builtin textures are created by the engine
	if( !Q_strcmp( name, REF_DEFAULT_TEXTURE ))
		tr.defaultTexture = texnum;
	else if( !Q_strcmp( name, REF_PARTICLE_TEXTURE ))
		tr.particleTexture = texnum;
	else if( !Q_strcmp( name, REF_WHITE_TEXTURE ))
		tr.whiteTexture = texnum;
	else if( !Q_strcmp( name, REF_GRAY_TEXTURE ))
		tr.grayTexture = texnum;
	else if( !Q_strcmp( name, REF_BLACK_TEXTURE ))
		tr.blackTexture = texnum;

	return texnum;
}

/*
================
GL_CreateTextureArray

creates texture array from buffer
================
*/
int GL_CreateTextureArray( const char *name, int width, int height, int depth, const void *buffer, texFlags_t flags )
{
	return 0;
}

/*
================
GL_FindTexture
================
*/
int GL_FindTexture( const char *name )
{
	gl_texture_t	*tex;

	if( !GL_CheckTexName( name ))
		return 0;

	// see if already loaded
	if(( tex = GL_TextureForName( name )))
		return (tex - gl_textures);

	return 0;
}

/*
================
GL_FreeTexture
================
*/
void GL_FreeTexture( unsigned int texnum )
{
	R_WaitFrame(); // the GE may still be reading it
	// number 0 it's already freed
	if( texnum <= 0 ) return;

	if( texnum >= MAX_TEXTURES )
	{
		gEngfuncs.Con_Printf( S_ERROR "%s: bad texture number %u\n", __func__, texnum );
		return;
	}

	GL_DeleteTexture( &gl_textures[texnum] );
}

/*
================
GL_ProcessTexture
================
*/
void GL_ProcessTexture( int texnum, float gamma, int topColor, int bottomColor )
{
	gl_texture_t	*image;
	rgbdata_t		*pic;
	int		flags = 0;

	if( texnum <= 0 || texnum >= MAX_TEXTURES )
		return; // missed image
	image = &gl_textures[texnum];

	// select mode
	if( gamma != -1.0f )
	{
		flags = IMAGE_LIGHTGAMMA;
	}
	else if( topColor != -1 && bottomColor != -1 )
	{
		flags = IMAGE_REMAP;
	}
	else
	{
		gEngfuncs.Con_Printf( S_ERROR "GL_ProcessTexture: bad operation for %s\n", image->name );
		return;
	}

	if( !image->original )
	{
		gEngfuncs.Con_Printf( S_ERROR "GL_ProcessTexture: no input data for %s\n", image->name );
		return;
	}

	if( ImageCompressed( image->original->type ))
	{
		gEngfuncs.Con_Printf( S_ERROR "GL_ProcessTexture: can't process compressed texture %s\n", image->name );
		return;
	}

	// all the operations makes over the image copy not an original
	pic = gEngfuncs.FS_CopyImage( image->original );
	gEngfuncs.Image_Process( &pic, topColor, bottomColor, flags, 0.0f );

	GL_UploadTexture( image, pic );

	gEngfuncs.FS_FreeImage( pic );
}

/*
================
GL_TexMemory

return size of all uploaded textures
================
*/
int GL_TexMemory( void )
{
	int	i, total = 0;

	for( i = 0; i < gl_numTextures; i++ )
		total += gl_textures[i].size;

	return total;
}

/*
==============================================================================

INTERNAL TEXTURES

==============================================================================
*/
/*
==================
R_InitDlightTexture
==================
*/
void R_InitDlightTexture( void )
{
	rgbdata_t	r_image;

	if( tr.dlightTexture != 0 )
		return; // already initialized

	memset( &r_image, 0, sizeof( r_image ));
	r_image.width = BLOCK_SIZE;
	r_image.height = BLOCK_SIZE;
	r_image.flags = IMAGE_HAS_COLOR;
	r_image.type = LIGHTMAP_FORMAT;
	r_image.size = r_image.width * r_image.height * LIGHTMAP_BPP;

	tr.dlightTextures[0] = GL_LoadTextureInternal( "*dlight", &r_image, TF_NOMIPMAP|TF_CLAMP|TF_ATLAS_PAGE );
	tr.dlightTextures[1] = GL_LoadTextureInternal( "*dlight2", &r_image, TF_NOMIPMAP|TF_CLAMP|TF_ATLAS_PAGE );
	tr.dlightTexture = tr.dlightTextures[0];
}

/*
==================
GL_Create332Palette
==================
*/
static void GL_Create332Palette( void )
{
	gl_palette_332 = ( byte* )valloc( PALETTE_SIZE * 2 );
	if( !gl_palette_332 )
	{
		gl_palette_332 = ( byte* )memalign( 16, PALETTE_SIZE * 2 );
		if ( !gl_palette_332 )
			gEngfuncs.Host_Error( "GL_Create332Palette: out of memory!\n" );
	}

	// expand to the full range: 7 (or 3 for blue) must become 255, otherwise lightmaps
	// (multiplied with the textures) come out darker and tinted
	byte rgba[256 * 4];

	for( int i = 0; i < 256; i++ )
	{
		rgba[i * 4 + 0] = (( i >> 0 ) & 7 ) * 255 / 7;
		rgba[i * 4 + 1] = (( i >> 3 ) & 7 ) * 255 / 7;
		rgba[i * 4 + 2] = (( i >> 6 ) & 3 ) * 255 / 3;
		rgba[i * 4 + 3] = 0xff;
	}
	GL_PixelConverter( gl_palette_332, rgba, 256, PC_SWF( PF_RGBA_32 ), PC_HWF( GU_PSM_5650 ));
	sceKernelDcacheWritebackRange( gl_palette_332, PALETTE_SIZE );

	// lightmaps: the same until a map sets its own
	gl_palette_lm = gl_palette_332 + PALETTE_SIZE;
	GL_PixelConverter( gl_palette_lm, rgba, 256, PC_SWF( PF_RGBA_32 ), PC_HWF( GU_PSM_5650 ));
	sceKernelDcacheWritebackRange( gl_palette_lm, PALETTE_SIZE );
}


/*
===============
R_TextureList_f
===============
*/
void R_TextureList_f( void )
{
	gl_texture_t	*image;
	int		i, texCount, ram_bytes = 0, vram_bytes = 0;

	gEngfuncs.Con_Printf( "\n" );
	gEngfuncs.Con_Printf( " -id- -w- -h- -size- -fmt- -s- -wrap- -name--------\n" );

	// texturelist <part of the name>: only those (the whole list is too long for the debug console)
	const char *filter = gEngfuncs.Cmd_Argc() > 1 ? gEngfuncs.Cmd_Argv( 1 ) : NULL;

	for( i = texCount = 0, image = gl_textures; i < gl_numTextures; i++, image++ )
	{
		if( !image->dstTexture ) continue;
		if( filter && !Q_stristr( image->name, filter )) continue;

		if( image->dstPalette && !GL_SHARED_PALETTE( image->dstPalette ) )
		{
			if( vchkptr( image->dstPalette ))
				vram_bytes += PALETTE_SIZE;
			else ram_bytes += PALETTE_SIZE;
		}

		vram_bytes += ( FBitSet( image->flags, TF_IMG_INVRAM ) ) ? image->size : 0;
		ram_bytes += ( FBitSet( image->flags, TF_IMG_INVRAM ) ) ? 0 : image->size;
		texCount++;

		gEngfuncs.Con_Printf( "%4i: ", i );
		gEngfuncs.Con_Printf( "%3i %3i ", image->width, image->height );
		gEngfuncs.Con_Printf( "%12s ", Q_memprint( image->size ));

		switch( image->format )
		{
		case GU_PSM_T4:
			gEngfuncs.Con_Printf( "T4   " );
			break;
		case GU_PSM_T8:
			gEngfuncs.Con_Printf( "T8   " );
			break;
		case GU_PSM_T16:
			gEngfuncs.Con_Printf( "T16  " );
			break;
		case GU_PSM_T32:
			gEngfuncs.Con_Printf( "T32  " );
			break;
		case GU_PSM_DXT1:
			gEngfuncs.Con_Printf( "DXT1 " );
			break;
		case GU_PSM_DXT3:
			gEngfuncs.Con_Printf( "DXT3 " );
			break;
		case GU_PSM_DXT5:
			gEngfuncs.Con_Printf( "DXT5 " );
			break;
		case GU_PSM_4444:
			gEngfuncs.Con_Printf( "4444 " );
			break;
		case GU_PSM_5551:
			gEngfuncs.Con_Printf( "5551 " );
			break;
		case GU_PSM_5650:
			gEngfuncs.Con_Printf( "5650 " );
			break;
		case GU_PSM_8888:
			gEngfuncs.Con_Printf( "8888 " );
			break;
		default:
			gEngfuncs.Con_Printf( " ^1ERR^7  " );
			break;
		}

		gEngfuncs.Con_Printf( "%s ", FBitSet( image->flags, TF_IMG_SWIZZLED ) ? "Y" : "N" );

		if( image->flags & TF_CLAMP )
			gEngfuncs.Con_Printf( "clamp  " );
		else if( image->flags & TF_BORDER )
			gEngfuncs.Con_Printf( "border " );
		else gEngfuncs.Con_Printf( "repeat " );

		gEngfuncs.Con_Printf( "  %s\n", image->name );
	}

	gEngfuncs.Con_Printf( "---------------------------------------------------------\n" );
	gEngfuncs.Con_Printf( "%i total textures\n", texCount );
	gEngfuncs.Con_Printf( "%i max index\n", gl_numTextures );
	gEngfuncs.Con_Printf( "%s total ram memory used\n", Q_memprint( ram_bytes ));
	gEngfuncs.Con_Printf( "%s total vram memory used\n", Q_memprint( vram_bytes ));
	gEngfuncs.Con_Printf( "\n" );
}


/*
===============
R_DumpTexture_f

debugging aid: decode a texture back from its GU format (unswizzle, CLUT lookup)
and save the base level as scrshots/texdump_<num>.png
===============
*/
static void R_DumpTexture_f( void )
{
	if( gEngfuncs.Cmd_Argc() < 2 )
	{
		gEngfuncs.Con_Printf( S_USAGE "gu_dumptexture <texture number from texturelist>\n" );
		return;
	}

	int texnum = Q_atoi( gEngfuncs.Cmd_Argv( 1 ));
	if( texnum <= 0 || texnum >= gl_numTextures || !gl_textures[texnum].dstTexture )
	{
		gEngfuncs.Con_Printf( S_ERROR "%s: bad texture %d\n", __func__, texnum );
		return;
	}

	const gl_texture_t *tex = &gl_textures[texnum];
	int width = tex->width, height = tex->height;
	int stride = GL_CalcTextureSize( tex->format, width, 1, NULL ); // bytes per row

	if( tex->bpp == 0 && tex->format != GU_PSM_T4 )
	{
		gEngfuncs.Con_Printf( S_ERROR "%s: %s has a compressed format\n", __func__, tex->name );
		return;
	}

	// unswizzle: 16 bytes x 8 rows blocks, row major
	byte *linear = malloc( stride * height );
	if( !linear )
		return;

	if( FBitSet( tex->flags, TF_IMG_SWIZZLED ))
	{
		const byte *src = tex->dstTexture;
		int blocks_x = stride / 16;

		for( int by = 0; by < height / 8; by++ )
		{
			for( int bx = 0; bx < blocks_x; bx++ )
			{
				for( int row = 0; row < 8; row++, src += 16 )
					memcpy( &linear[( by * 8 + row ) * stride + bx * 16], src, 16 );
			}
		}
	}
	else memcpy( linear, tex->dstTexture, stride * height );

	rgbdata_t *pic = Mem_Calloc( r_temppool, sizeof( rgbdata_t ));
	pic->width = width;
	pic->height = height;
	pic->type = PF_RGBA_32;
	pic->flags = IMAGE_HAS_COLOR|IMAGE_HAS_ALPHA;
	pic->size = width * height * 4;
	pic->buffer = Mem_Malloc( r_temppool, pic->size );

	if( tex->format == GU_PSM_T8 || tex->format == GU_PSM_T4 )
	{
		// expand the CLUT first, then look the indices up
		const int numColors = tex->format == GU_PSM_T8 ? 256 : 16;
		uint32_t clut[256];

		GL_PixelConverter( (byte *)clut, tex->dstPalette, numColors, PC_HWF( tex->clutFormat ), PC_SWF( PF_RGBA_32 ));
		for( int i = 0; i < width * height; i++ )
		{
			const int index = tex->format == GU_PSM_T8 ? linear[i] : ( linear[i >> 1] >> (( i & 1 ) * 4 )) & 15;
			((uint32_t *)pic->buffer)[i] = clut[index];
		}
	}
	else GL_PixelConverter( pic->buffer, linear, width * height, PC_HWF( tex->format ), PC_SWF( PF_RGBA_32 ));

	free( linear );

	char name[MAX_QPATH];
	Q_snprintf( name, sizeof( name ), "scrshots/texdump_%d.png", texnum );
	if( gEngfuncs.FS_SaveImage( name, pic ))
		gEngfuncs.Con_Printf( "Write %s (%s, %dx%d, format %d%s)\n", name, tex->name, width, height,
			tex->format, FBitSet( tex->flags, TF_IMG_SWIZZLED ) ? ", swizzled" : "" );
	Mem_Free( pic->buffer );
	Mem_Free( pic );
}
/*
===============
R_InitImages
===============
*/
void R_InitImages( void )
{
	memset( gl_textures, 0, sizeof( gl_textures ));
	memset( gl_texturesHashTable, 0, sizeof( gl_texturesHashTable ));
	gl_numTextures = 0;
	gl_freeTexture = 0;

	// create unused 0-entry
	Q_strncpy( gl_textures->name, "*unused*", sizeof( gl_textures->name ));
	gl_textures->hashValue = COM_HashKey( gl_textures->name, TEXTURES_HASH_SIZE );
	gl_textures->nextHash = gl_texturesHashTable[gl_textures->hashValue];
	gl_texturesHashTable[gl_textures->hashValue] = gl_textures;
	gl_numTextures = 1;

	// create 332 palette
	GL_Create332Palette();


	gEngfuncs.Cmd_AddCommand( "texturelist", R_TextureList_f, "display loaded textures list" );
	gEngfuncs.Cmd_AddCommand( "gu_dumptexture", R_DumpTexture_f, "save a texture as decoded from GU memory (debugging)" );
	gEngfuncs.Cmd_AddCommand( "gu_meminfo", GU_MemInfo_f, "the renderer's memory: textures by kind, world polygons, meshes" );
}

/*
===============
R_ShutdownImages
===============
*/
void R_ShutdownImages( void )
{
	gl_texture_t	*tex;
	int		i;

#if XASH_PSP
	GL_MeFinishAll();
#endif

	gEngfuncs.Cmd_RemoveCommand( "texturelist" );
	gEngfuncs.Cmd_RemoveCommand( "gu_dumptexture" );
	GL_CleanupAllTextureUnits();

	for( i = 0, tex = gl_textures; i < gl_numTextures; i++, tex++ )
		GL_DeleteTexture( tex );

	if( gl_palette_332 )
	{
		if( vchkptr( gl_palette_332 ))
			vfree( gl_palette_332 );
		else free( gl_palette_332 );
	}

	memset( tr.lightmapTextures, 0, sizeof( tr.lightmapTextures ));
	memset( gl_texturesHashTable, 0, sizeof( gl_texturesHashTable ));
	memset( gl_textures, 0, sizeof( gl_textures ));
	gl_numTextures = 0;
	gl_freeTexture = 0;
}

/*
===============
R_TextureReplacementReport
===============
*/
void R_TextureReplacementReport( const char *modelname, int gl_texturenum, const char *foundpath )
{
	if( host_allow_materials->value != 2.0f )
		return;

	if( gl_texturenum > 0 )
		gEngfuncs.Con_Printf( "Looking for %s tex replacement..." S_GREEN "OK (%s)\n", modelname, foundpath );
	else if( gl_texturenum < 0 )
		gEngfuncs.Con_Printf( "Looking for %s tex replacement..." S_YELLOW "MISS (%s)\n", modelname, foundpath );
	else
		gEngfuncs.Con_Printf( "Looking for %s tex replacement..." S_RED "FAIL (%s)\n", modelname, foundpath );
}

/*
===============
R_SearchForTextureReplacement
===============
*/
qboolean R_SearchForTextureReplacement( char *out, size_t size, const char *modelname, const char *fmt, ... )
{
	va_list ap;
	va_start( ap, fmt );
	int ret = Q_vsnprintf( out, size, fmt, ap );
	va_end( ap );

	if( ret < 0 )
	{
		R_TextureReplacementReport( modelname, -1, "overflow" );
		return false;
	}

	if( gEngfuncs.fsapi->FileExists( out, false ))
		return true;

	R_TextureReplacementReport( modelname, -1, out );
	return false;
}

/*
===============
R_ShowTextures

Draw all the images to the screen, on top of whatever
was there. This is used to test for texture thrashing.
===============
*/
void R_ShowTextures( void )
{
	static qboolean showHelp = true;

	if( !r_showtextures->value )
		return;

	if( showHelp )
	{
		gEngfuncs.CL_CenterPrint( "use '<-' and '->' keys to change atlas page, ESC to quit", 0.25f );
		showHelp = false;
	}

	sceGuClear( GU_COLOR_BUFFER_BIT );

	int charHeight;
	gEngfuncs.Con_DrawStringLen( NULL, NULL, &charHeight );

	const int base_w = 6, base_h = 3;
	const int per_page = base_w * base_h;
	const float w = gpGlobals->width / base_w;
	const float h = gpGlobals->height / base_h - charHeight;

	// find the first texture of the page
	int start = 1, page = 1;
	for( int i = 1, count = 0; i < gl_numTextures && page < r_showtextures->value; i++ )
	{
		if( !gl_textures[i].dstTexture )
			continue;

		if( ++count == per_page )
		{
			count = 0;
			page++;
			start = i + 1;
		}
	}

	GL_SetRenderMode( kRenderTransTexture );

	const rgba_t color = { 255, 255, 255, 255 };
	for( int i = start, k = 0; i < gl_numTextures && k < per_page; i++ )
	{
		const gl_texture_t *image = &gl_textures[i];

		if( !image->dstTexture )
			continue;

		float x = k % base_w * w;
		float y = k / base_w * ( h + charHeight );

		sceGuColor( 0xffffffff );
		R_DrawStretchPic( x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, i );

		string shortname;
		COM_FileBase( image->name, shortname, sizeof( shortname ));
		shortname[12] = '\0'; // cutoff too long names, it looks ugly
		gEngfuncs.Con_DrawString( x + 1, y + h, shortname, color );
		k++;
	}

	gEngfuncs.CL_DrawCenterPrint();
}

/*
=================
GU_MemInfo_f

the renderer's memory: the textures by kind (RAM, VRAM), the world polygons, the
GE copies of the meshes
=================
*/
void GU_MemInfo_f( void )
{
	enum { K_WORLD, K_LIGHTMAP, K_MODEL, K_ATLAS, K_SPRITE, K_HUD, K_OTHER, K_NUM };
	static const char *kinds[K_NUM] = { "world", "lightmaps", "models", "model atlases", "sprites", "HUD sprites", "other" };
	uint count[K_NUM] = { 0 }, ram[K_NUM] = { 0 }, vram[K_NUM] = { 0 }, mipkb[K_NUM] = { 0 };
	int top[K_NUM][4]; // the biggest in RAM of each kind

	memset( top, 0, sizeof( top ));

	for( int i = 1; i < gl_numTextures; i++ )
	{
		const gl_texture_t *tex = &gl_textures[i];
		const size_t len = Q_strlen( tex->name );
		int k;

		if( !tex->name[0] || !tex->dstTexture )
			continue;

		if( !Q_strncmp( tex->name, "#maps/", 6 ))
			k = K_WORLD;
		else if( IsLightMap( tex ))
			k = K_LIGHTMAP;
		else if( len > 4 && !Q_stricmp( tex->name + len - 4, ".mdl" ))
			k = K_MODEL;
		else if( tex->stride == 0 && Q_strstr( tex->name, "atlas" ))
			k = K_ATLAS;
		else if( !Q_strncmp( tex->name, "#HUD/", 5 ))
			k = K_HUD;
		else if( Q_strstr( tex->name, ".spr" ))
			k = K_SPRITE;
		else k = K_OTHER;

		count[k]++;
		if( tex->stride )
			continue; // a part of an atlas page: the page has the memory

		const size_t base = GL_CalcTextureSize( tex->format, tex->width, tex->height, NULL );
		if( tex->size > base )
			mipkb[k] += tex->size - base;

		if( FBitSet( tex->flags, TF_IMG_INVRAM ))
			vram[k] += tex->size;
		else
		{
			ram[k] += tex->size;
			for( int j = 0; j < 4; j++ )
			{
				if( top[k][j] && gl_textures[top[k][j]].size >= tex->size )
					continue;
				memmove( &top[k][j + 1], &top[k][j], sizeof( int ) * ( 3 - j ));
				top[k][j] = i;
				break;
			}
		}

		if( tex->dstPalette && !GL_SHARED_PALETTE( tex->dstPalette ) )
		{
			if( vchkptr( tex->dstPalette ))
				vram[k] += PALETTE_SIZE;
			else ram[k] += PALETTE_SIZE;
		}
	}

	gEngfuncs.Con_Printf( "textures:      count   RAM KB  VRAM KB  mips KB\n" );
	for( int k = 0; k < K_NUM; k++ )
	{
		gEngfuncs.Con_Printf( "  %-13s %5u %8u %8u %8u\n", kinds[k], count[k], ram[k] >> 10, vram[k] >> 10, mipkb[k] >> 10 );
		for( int j = 0; j < 4 && top[k][j]; j++ )
			gEngfuncs.Con_Printf( "      %s %dx%d %u KB\n", gl_textures[top[k][j]].name, gl_textures[top[k][j]].width, gl_textures[top[k][j]].height, (uint)( gl_textures[top[k][j]].size >> 10 ));
	}
	R_SurfMemInfo();
	R_StudioGEMemInfo();

	// gu_meminfo groups: the sprites and the other textures in RAM, by file
	if( gEngfuncs.Cmd_Argc() < 2 )
		return;

	static struct { char name[64]; uint bytes, count; } groups[256];
	int numgroups = 0;

	for( int i = 1; i < gl_numTextures; i++ )
	{
		const gl_texture_t *tex = &gl_textures[i];
		char key[64];
		char *cut;
		int g;

		if( !tex->name[0] || !tex->dstTexture || tex->stride || FBitSet( tex->flags, TF_IMG_INVRAM ) || IsLightMap( tex )
			|| !Q_strncmp( tex->name, "#maps/", 6 ) || Q_strstr( tex->name, ".mdl" ) || Q_strstr( tex->name, "#atlas/" ))
			continue;

		Q_strncpy( key, tex->name, sizeof( key ));
		if(( cut = Q_strstr( key, "(frame" )))
			*cut = 0;
		else if( !Q_strncmp( key, "resource/", 9 ) && ( cut = Q_strrchr( key, '/' )))
			Q_strncpy( cut, "/*", sizeof( key ) - ( cut - key ));

		for( g = 0; g < numgroups && Q_strcmp( groups[g].name, key ); g++ );
		if( g == numgroups )
		{
			if( numgroups == ARRAYSIZE( groups ))
				continue;
			Q_strncpy( groups[numgroups].name, key, sizeof( groups[0].name ));
			groups[numgroups].bytes = groups[numgroups].count = 0;
			numgroups++;
		}
		groups[g].bytes += tex->size + ( tex->dstPalette && !GL_SHARED_PALETTE( tex->dstPalette ) && !vchkptr( tex->dstPalette ) ? PALETTE_SIZE : 0 );
		groups[g].count++;
	}

	gEngfuncs.Con_Printf( "sprites and other textures in RAM, the biggest of %d files:\n", numgroups );
	for( int n = 0; n < 24 && numgroups; n++ )
	{
		int best = 0;

		for( int g = 1; g < numgroups; g++ )
			if( groups[g].bytes > groups[best].bytes ) best = g;
		if( !groups[best].bytes )
			break;
		gEngfuncs.Con_Printf( "  %5u KB %3u  %s\n", groups[best].bytes >> 10, groups[best].count, groups[best].name );
		groups[best].bytes = 0;
	}
}

#if XASH_PSP
/*
=================
GL_PSPEvictTexture / GL_PSPRestoreTexture

an image loaded from a file gives back its memory and keeps its slot (the menu's
pictures while a game runs: ~730 KB on dis_hl), and is read from the file again
into the same slot. Binding it in between draws the default texture
=================
*/

size_t GL_PSPEvictTexture( int texnum )
{
	gl_texture_t *tex;
	size_t size;

	if( texnum <= 0 || texnum >= gl_numTextures || gl_evicted[texnum] )
		return 0;

	tex = &gl_textures[texnum];
	if( !tex->name[0] || tex->name[0] == '#' || tex->name[0] == '*' || !tex->dstTexture || tex->stride || tex->original || IsLightMap( tex ))
		return 0;

	R_WaitFrame(); // the GE may still be reading it
	GL_MeFinish( tex );

	size = tex->size + ( tex->dstPalette && !GL_SHARED_PALETTE( tex->dstPalette ) ? PALETTE_SIZE : 0 );
	if( FBitSet( tex->flags, TF_IMG_INVRAM ))
		vfree( tex->dstTexture );
	else free( tex->dstTexture );
	GL_FreePalette( tex );
	tex->dstTexture = NULL;
	tex->size = 0;
	ClearBits( tex->flags, TF_IMG_UPLOADED|TF_IMG_INVRAM|TF_IMG_SWIZZLED );
	if( glState.currentTexture == texnum )
		glState.currentTexture = -1;

	gl_evicted[texnum] = 1;
	return size;
}

qboolean GL_PSPTextureEvicted( int texnum )
{
	return texnum > 0 && texnum < gl_numTextures && gl_evicted[texnum];
}

qboolean GL_PSPRestoreTexture( int texnum, uint forceflags )
{
	gl_texture_t *tex;
	rgbdata_t *pic;
	qboolean ok;

	if( texnum <= 0 || texnum >= gl_numTextures || !gl_evicted[texnum] )
		return true;

	tex = &gl_textures[texnum];
	if( !tex->name[0] ) // freed meanwhile
	{
		gl_evicted[texnum] = 0;
		return true;
	}

	// the image is read and decoded at its own size: not now when there's no room for
	// that (a disconnect from dis_hl: 491 KB for a menu TGA, Host_Error), later. The
	// file is read into the heap, the caller (UI_PSPImages) has the imagelib decode it
	// in P5 RAM: two heap blocks without room there (268 KB failed with one checked)
	const size_t decoded = (size_t)tex->srcWidth * tex->srcHeight * 4 + 64 * 1024;
	qboolean room;

	if( PSP_VolatileHasRoom( decoded, 512 * 1024 ))
		room = PSP_HeapHasBlock( decoded );
	else
	{
		// the file in the session heap, the picture in the map heap (cl_gameui.c)
		room = PSP_HeapFree() >= decoded + 256 * 1024 && PSP_SessionHasBlock( decoded ) && PSP_HeapHasBlock( decoded );
	}
	if( !room )
		return false;

	gEngfuncs.Image_SetForceFlags( forceflags | IL_KEEP_8BIT | ( FBitSet( tex->flags, TF_NOFLIP_TGA ) ? IL_DONTFLIP_TGA : 0 ));
	pic = gEngfuncs.FS_LoadImage( tex->name, NULL, 0 );
	gEngfuncs.Image_ClearForceFlags();
	if( !pic )
		return false;

	GL_ProcessImage( tex, pic );
	ok = GL_UploadTexture( tex, pic );
	gEngfuncs.FS_FreeImage( pic );

	if( ok )
		gl_evicted[texnum] = 0;
	return ok;
}
#endif
