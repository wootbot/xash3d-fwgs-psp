/*
pm_trace.c - pmove player trace code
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
#include "xash3d_mathlib.h"
#include "mod_local.h"
#include "pm_local.h"
#include "enginefeatures.h"
#include "studio.h"
#include "world.h"

#define PM_AllowHitBoxTrace( model, hull ) ( model && model->type == mod_studio && ( FBitSet( model->flags, STUDIO_TRACE_HITBOX ) || hull == 2 ))

static mplane_t	pm_boxplanes[6];
static hull_t pm_boxhull;

// default hullmins
static const vec3_t pm_hullmins[MAX_MAP_HULLS] =
{
{ -16, -16, -36 },
{ -16, -16, -18 },
{   0,   0,   0 },
{ -32, -32, -32 },
};

// defualt hullmaxs
static const vec3_t pm_hullmaxs[MAX_MAP_HULLS] =
{
{  16,  16,  36 },
{  16,  16,  18 },
{   0,   0,   0 },
{  32,  32,  32 },
};

void Pmove_Init( void )
{
	PM_InitBoxHull ();

	// init default hull sizes
	memcpy( host.player_mins, pm_hullmins, sizeof( pm_hullmins ));
	memcpy( host.player_maxs, pm_hullmaxs, sizeof( pm_hullmaxs ));
}

/*
===================
PM_InitBoxHull

Set up the planes and clipnodes so that the six floats of a bounding box
can just be stored out and get a proper hull_t structure.
===================
*/
void PM_InitBoxHull( void )
{
	pm_boxhull.clipnodes16 = (mclipnode16_t *)box_clipnodes16;
	pm_boxhull.planes = pm_boxplanes;
	pm_boxhull.firstclipnode = 0;
	pm_boxhull.lastclipnode = 5;

	for( int i = 0; i < 6; i++ )
	{
		pm_boxplanes[i].type = i>>1;
		pm_boxplanes[i].normal[i>>1] = 1.0f;
		pm_boxplanes[i].signbits = 0;
	}

}

/*
===================
PM_HullForBox

To keep everything totally uniform, bounding boxes are turned into small
BSP trees instead of being compared directly.
===================
*/
static hull_t *PM_HullForBox( const vec3_t mins, const vec3_t maxs )
{
	pm_boxplanes[0].dist = maxs[0];
	pm_boxplanes[1].dist = mins[0];
	pm_boxplanes[2].dist = maxs[1];
	pm_boxplanes[3].dist = mins[1];
	pm_boxplanes[4].dist = maxs[2];
	pm_boxplanes[5].dist = mins[2];

	if( world.version == QBSP2_VERSION )
		pm_boxhull.clipnodes32 = (mclipnode32_t *)box_clipnodes32;
	else
		pm_boxhull.clipnodes16 = (mclipnode16_t *)box_clipnodes16;

	return &pm_boxhull;
}

/*
==================
PM_HullPointContents

==================
*/
int GAME_EXPORT PM_HullPointContents( hull_t *hull, int num, const vec3_t p )
{
	if( !hull || !hull->planes )	// fantom bmodels?
		return CONTENTS_NONE;

	if( world.version == QBSP2_VERSION )
	{
		while( num >= 0 )
		{
			mplane_t *plane = &hull->planes[hull->clipnodes32[num].planenum];
			num = hull->clipnodes32[num].children[PlaneDiff( p, plane ) < 0];
		}
	}
	else
	{
		while( num >= 0 )
		{
			mplane_t *plane = &hull->planes[hull->clipnodes16[num].planenum];
			num = hull->clipnodes16[num].children[PlaneDiff( p, plane ) < 0];
		}
	}
	return num;
}

/*
==================
PM_HullForBsp

assume physent is valid
==================
*/
hull_t *PM_HullForBsp( physent_t *pe, playermove_t *pmove, float *offset )
{
	Assert( pe != NULL );
	Assert( pe->model != NULL );

	hull_t *hull;
	switch( pmove->usehull )
	{
	case 1:
		hull = &pe->model->hulls[3];
		break;
	case 2:
		hull = &pe->model->hulls[0];
		break;
	case 3:
		hull = &pe->model->hulls[2];
		break;
	default:
		hull = &pe->model->hulls[1];
		break;
	}

	Assert( hull != NULL );

	// calculate an offset value to center the origin
	VectorSubtract( hull->clip_mins, host.player_mins[pmove->usehull], offset );
	VectorAdd( offset, pe->origin, offset );

	return hull;
}

/*
==================
PM_HullForStudio

generate multiple hulls as hitboxes
==================
*/
static hull_t *PM_HullForStudio( physent_t *pe, playermove_t *pmove, int *numhitboxes )
{
	vec3_t size;
	VectorSubtract( host.player_maxs[pmove->usehull], host.player_mins[pmove->usehull], size );
	VectorScale( size, 0.5f, size );

	return Mod_HullForStudio( pe->studiomodel, pe->frame, pe->sequence, pe->angles, pe->origin, size, pe->controller, pe->blending, numhitboxes, NULL );
}

/*
==================
PM_RecursiveHullCheck
==================
*/
qboolean PM_RecursiveHullCheck( hull_t *hull, int num, float p1f, float p2f, vec3_t p1, vec3_t p2, pmtrace_t *trace )
{
	int children[2];
	mplane_t		*plane;
	float		t1, t2;
	float		frac, midf;
	int		side;
	vec3_t		mid;
loc0:
	// check for empty
	if( num < 0 )
	{
		if( num != CONTENTS_SOLID )
		{
			trace->allsolid = false;
			if( num == CONTENTS_EMPTY )
				trace->inopen = true;
			else trace->inwater = true;
		}
		else trace->startsolid = true;
		return true; // empty
	}

	if( hull->firstclipnode >= hull->lastclipnode )
	{
		// empty hull?
		trace->allsolid = false;
		trace->inopen = true;
		return true;
	}

	if( num < hull->firstclipnode || num > hull->lastclipnode )
		Host_Error( "%s: bad node number %i\n", __func__, num );

	// find the point distances
	if( world.version == QBSP2_VERSION )
	{
		children[0] = hull->clipnodes32[num].children[0];
		children[1] = hull->clipnodes32[num].children[1];
		plane = hull->planes + hull->clipnodes32[num].planenum;
	}
	else
	{
		children[0] = hull->clipnodes16[num].children[0];
		children[1] = hull->clipnodes16[num].children[1];
		plane = hull->planes + hull->clipnodes16[num].planenum;
	}

	t1 = PlaneDiff( p1, plane );
	t2 = PlaneDiff( p2, plane );

	if( t1 >= 0.0f && t2 >= 0.0f )
	{
		num = children[0];
		goto loc0;
	}

	if( t1 < 0.0f && t2 < 0.0f )
	{
		num = children[1];
		goto loc0;
	}

	// put the crosspoint DIST_EPSILON pixels on the near side
	side = (t1 < 0.0f);

	if( side ) frac = ( t1 + DIST_EPSILON ) / ( t1 - t2 );
	else frac = ( t1 - DIST_EPSILON ) / ( t1 - t2 );

	// NaN (e.g. from a non-finite trace passed in by the game dll) otherwise
	// slips through both clamps and turns the backing-up loop below into an
	// infinite loop, hanging the host
	if( IS_NAN( frac ) || frac < 0.0f )
		frac = 0.0f;
	if( frac > 1.0f ) frac = 1.0f;

	midf = p1f + ( p2f - p1f ) * frac;
	VectorLerp( p1, frac, p2, mid );

	// move up to the node
	if( !PM_RecursiveHullCheck( hull, children[side], p1f, midf, p1, mid, trace ))
		return false;

	// this recursion can not be optimized because mid would need to be duplicated on a stack
	if( PM_HullPointContents( hull, children[side^1], mid ) != CONTENTS_SOLID )
	{
		// go past the node
		return PM_RecursiveHullCheck( hull, children[side^1], midf, p2f, mid, p2, trace );
	}

	// never got out of the solid area
	if( trace->allsolid )
		return false;

	// the other side of the node is solid, this is the impact point
	if( !side )
	{
		VectorCopy( plane->normal, trace->plane.normal );
		trace->plane.dist = plane->dist;
	}
	else
	{
		VectorNegate( plane->normal, trace->plane.normal );
		trace->plane.dist = -plane->dist;
	}

	while( PM_HullPointContents( hull, hull->firstclipnode, mid ) == CONTENTS_SOLID )
	{
		// shouldn't really happen, but does occasionally
		frac -= 0.1f;

		if( IS_NAN( frac ) || frac < 0.0f )
		{
			trace->fraction = midf;
			VectorCopy( mid, trace->endpos );
			Con_Reportf( S_WARN "trace backed up past 0.0\n" );
			return false;
		}

		midf = p1f + ( p2f - p1f ) * frac;
		VectorLerp( p1, frac, p2, mid );
	}

	trace->fraction = midf;
	VectorCopy( mid, trace->endpos );

	return false;
}

#if XASH_PSP
/*
==================
PM_PhysEntOutOfReach

broad phase: true when the player box swept from start to end can't touch this physent,
so tracing against it can't change the result. The server culls the same way: its traces
only clip against entities whose link box (SV_LinkEdict: origin + mins/maxs, a cube of
the radius for rotated brush models, one unit larger) touches the move.
==================
*/
// the physent's link box relative to its origin, false when it can't be culled
static qboolean PM_PhysEntLinkBox( const physent_t *pe, vec3_t emins, vec3_t emaxs )
{
	if( pe->solid == SOLID_CUSTOM )
		return false;

	if( pe->model )
	{
		// brush models: the server's size is the model's bounds, take them from the model.
		// The bounds sent can be garbage: delta.lst packs mins/maxs into 16 bits * 8 (+-4095),
		// and a brush entity whose origin is far from its brushes has bounds past that
		// (mario_puzzle_tr_hla: a platform at x -3500 with origin -17829, mins 14284)
		const float *mins = pe->mins, *maxs = pe->maxs;

		if( pe->model->type == mod_brush )
		{
			mins = pe->model->mins;
			maxs = pe->model->maxs;
		}
		else if( VectorIsNull( mins ) && VectorIsNull( maxs ))
			return false; // no bounds sent, nothing to cull by

		if( !VectorIsNull( pe->angles ))
		{
			// any rotation stays inside the bounds' radius (the server's cube of the
			// largest component is a little too small for the corners)
			const float r = RadiusFromBounds( mins, maxs );

			VectorSet( emins, -r, -r, -r );
			VectorSet( emaxs, r, r, r );
		}
		else
		{
			VectorCopy( mins, emins );
			VectorCopy( maxs, emaxs );
		}

		// the link box is one unit larger
		for( int j = 0; j < 3; j++ )
		{
			emins[j] -= 1.0f;
			emaxs[j] += 1.0f;
		}
	}
	else
	{
		VectorCopy( pe->mins, emins );
		VectorCopy( pe->maxs, emaxs );
	}
	return true;
}

/*
the physents don't change while client prediction runs its commands, but each
trace and position test walked all of them, two cache misses each (~60 us a
trace with ~37 physents). Between PM_BeginReachCache and PM_EndReachCache their
absolute link boxes are kept in one small array (an infinite box for the ones
that can't be culled), and so is the list of the physents that can have contents.
Room for all of them: converted maps have hundreds of brush entities (mario_puzzle_tr_hla:
~245 in view: prediction took 4 ms a frame walking physent_t, 1.2 ms with the cache).
The first `keep` physents are the same as at the last PM_BeginReachCache: their boxes
stay (the packet's entities, built again only for a new packet: 64 physents on
coldburn_hl were ~2.8 us each, twice a frame).
*/
#define PM_REACH_MAX MAX_PHYSENTS
static struct
{
	const playermove_t *pmove;	// while it's on
	const playermove_t *built;	// what the boxes are of
	int	num;
	float	box[PM_REACH_MAX][6]; // mins, maxs
	int	numcontents;
	short	contents[PM_REACH_MAX];
} pm_reach;

void PM_BeginReachCache( const playermove_t *pmove, int keep )
{
	if( pmove->numphysent > PM_REACH_MAX )
	{
		pm_reach.pmove = pm_reach.built = NULL;
		return;
	}

	if( pm_reach.built != pmove )
		keep = 0;
	keep = bound( 0, keep, Q_min( pm_reach.num, pmove->numphysent ));

	// in the order of the physents
	int n = 0;
	while( n < pm_reach.numcontents && pm_reach.contents[n] < keep )
		n++;
	pm_reach.numcontents = n;

	for( int i = keep; i < pmove->numphysent; i++ )
	{
		const physent_t *pe = &pmove->physents[i];
		float *box = pm_reach.box[i];
		vec3_t emins, emaxs;

		if( i != 0 && PM_PhysEntLinkBox( pe, emins, emaxs ))
		{
			VectorAdd( pe->origin, emins, box );
			VectorAdd( pe->origin, emaxs, box + 3 );
		}
		else
		{
			VectorSet( box, -1e30f, -1e30f, -1e30f );
			VectorSet( box + 3, 1e30f, 1e30f, 1e30f );
		}

		// what PM_PointContents tests
		if( i != 0 && pe->solid == SOLID_NOT && pe->model )
			pm_reach.contents[pm_reach.numcontents++] = i;
	}
	pm_reach.num = pmove->numphysent;
	pm_reach.pmove = pm_reach.built = pmove;
}

void PM_EndReachCache( void )
{
	pm_reach.pmove = NULL;
}

static qboolean PM_ReachCached( const playermove_t *pmove, const physent_t *ents )
{
	return pm_reach.pmove == pmove && ents == pmove->physents && pmove->numphysent == pm_reach.num;
}

// the player box swept from start to end, one unit larger like the server's link boxes
typedef struct
{
	qboolean	cached;
	float	lo[3], hi[3];

	// a long trace (SevenKewp's HUD looks 8192 units ahead): its segment against the link
	// box grown by the player's box, from the start to the nearest hit so far. The box of
	// the sweep takes in most of the map then, and a physent the segment meets only further
	// on can't change the result: PM_PlayerTraceExt keeps the nearest
	qboolean	segment;
	float	start[3], inv[3];	// 1 / ( end - start ), 0 for (next to) no movement along it
	float	grow_lo[3], grow_hi[3];
	float	margin;		// a unit of the trace
} pm_sweep_t;

static void PM_SweepInit( pm_sweep_t *sw, const playermove_t *pmove, const physent_t *ents, const vec3_t start, const vec3_t end )
{
	const float *pmins = host.player_mins[pmove->usehull];
	const float *pmaxs = host.player_maxs[pmove->usehull];

	vec3_t delta;

	for( int j = 0; j < 3; j++ )
	{
		sw->lo[j] = Q_min( start[j], end[j] ) + pmins[j] - 1.0f;
		sw->hi[j] = Q_max( start[j], end[j] ) + pmaxs[j] + 1.0f;
	}
	sw->cached = PM_ReachCached( pmove, ents );

	VectorSubtract( end, start, delta );
	const float len = VectorLength( delta );

	sw->segment = len > 64.0f;
	if( !sw->segment )
		return;

	for( int j = 0; j < 3; j++ )
	{
		sw->start[j] = start[j];
		sw->inv[j] = fabsf( delta[j] ) > 0.001f ? 1.0f / delta[j] : 0.0f;
		sw->grow_lo[j] = pmaxs[j] + 1.0f;
		sw->grow_hi[j] = 1.0f - pmins[j];
	}
	sw->margin = 1.0f / len;
}

// nearest: the fraction of the nearest hit so far
static qboolean PM_PhysEntOutOfReach( const pm_sweep_t *sw, const physent_t *ents, int i, float nearest )
{
	vec3_t emins, emaxs;
	const float *box;
	float ebox[6];

	if( i == 0 )
		return false;

	if( sw->cached )
	{
		box = pm_reach.box[i];
	}
	else
	{
		if( !PM_PhysEntLinkBox( &ents[i], emins, emaxs ))
			return false;
		VectorAdd( ents[i].origin, emins, ebox );
		VectorAdd( ents[i].origin, emaxs, ebox + 3 );
		box = ebox;
	}

	if( sw->lo[0] > box[3] || sw->hi[0] < box[0]
		|| sw->lo[1] > box[4] || sw->hi[1] < box[1]
		|| sw->lo[2] > box[5] || sw->hi[2] < box[2] )
		return true;

	if( !sw->segment )
		return false;

	float t0 = 0.0f, t1 = nearest + sw->margin;

	for( int j = 0; j < 3; j++ )
	{
		const float lo = box[j] - sw->grow_lo[j];
		const float hi = box[j + 3] + sw->grow_hi[j];

		// the box test took care of it
		if( sw->inv[j] == 0.0f )
			continue;

		float ta = ( lo - sw->start[j] ) * sw->inv[j];
		float tb = ( hi - sw->start[j] ) * sw->inv[j];

		if( ta > tb )
		{
			const float t = ta;
			ta = tb;
			tb = t;
		}

		if( ta > t0 )
			t0 = ta;
		if( tb < t1 )
			t1 = tb;
		if( t0 > t1 )
			return true;
	}
	return false;
}
#endif

pmtrace_t PM_PlayerTraceExt( playermove_t *pmove, vec3_t start, vec3_t end, int flags, int numents, physent_t *ents, int ignore_pe, pfnIgnore pmFilter )
{
	pmtrace_t trace_total;

	memset( &trace_total, 0, sizeof( trace_total ));
	VectorCopy( end, trace_total.endpos );
	trace_total.fraction = 1.0f;
	trace_total.ent = -1;

#if XASH_PSP
	pm_sweep_t sweep;
	PM_SweepInit( &sweep, pmove, ents, start, end );
#endif
	for( int i = 0; i < numents; i++ )
	{
		physent_t *pe = &ents[i];
		matrix4x4 matrix;
		vec3_t offset, start_l, end_l;
		vec3_t mins, maxs;
		int hullcount;
		qboolean rotated, transform_bbox;
		hull_t *hull = NULL;

		if( i != 0 && ( flags & PM_WORLD_ONLY ))
			break;

#if XASH_PSP
		if( PM_PhysEntOutOfReach( &sweep, ents, i, trace_total.fraction ))
			continue;
#endif

		// run custom user filter
		if( pmFilter != NULL )
		{
			if( pmFilter( pe ))
				continue;
		}
		else if( ignore_pe != -1 )
		{
			if( i == ignore_pe )
				continue;
		}

		if( pe->model != NULL && pe->solid == SOLID_NOT && pe->skin != CONTENTS_NONE )
			continue;

		if(( flags & PM_GLASS_IGNORE ) && pe->rendermode != kRenderNormal )
			continue;

		if(( flags & PM_CUSTOM_IGNORE ) && pe->solid == SOLID_CUSTOM )
			continue;

		hullcount = 1;

		if( pe->solid == SOLID_CUSTOM )
		{
			VectorCopy( host.player_mins[pmove->usehull], mins );
			VectorCopy( host.player_maxs[pmove->usehull], maxs );
			VectorClear( offset );
		}
		else if( pe->model )
		{
			hull = PM_HullForBsp( pe, pmove, offset );
		}
		else
		{
			if( pe->studiomodel )
			{
				if( FBitSet( flags, PM_STUDIO_IGNORE ))
					continue;

				if( PM_AllowHitBoxTrace( pe->studiomodel, pmove->usehull ) && !FBitSet( flags, PM_STUDIO_BOX ))
				{
					hull = PM_HullForStudio( pe, pmove, &hullcount );
					VectorClear( offset );
				}
				else
				{
					VectorSubtract( pe->mins, host.player_maxs[pmove->usehull], mins );
					VectorSubtract( pe->maxs, host.player_mins[pmove->usehull], maxs );

					hull = PM_HullForBox( mins, maxs );
					VectorCopy( pe->origin, offset );
				}
			}
			else
			{
				VectorSubtract( pe->mins, host.player_maxs[pmove->usehull], mins );
				VectorSubtract( pe->maxs, host.player_mins[pmove->usehull], maxs );

				hull = PM_HullForBox( mins, maxs );
				VectorCopy( pe->origin, offset );
			}

		}

		if( pe->solid == SOLID_BSP && !VectorIsNull( pe->angles ))
			rotated = true;
		else rotated = false;

		if( FBitSet( host.features, ENGINE_PHYSICS_PUSHER_EXT ))
		{
			if(( check_angles( pe->angles[0] ) || check_angles( pe->angles[2] )) && pmove->usehull != 2 )
				transform_bbox = true;
			else transform_bbox = false;
		}
		else transform_bbox = false;

		if( rotated )
		{
			if( transform_bbox )
				Matrix4x4_CreateFromEntity( matrix, pe->angles, pe->origin, 1.0f );
			else Matrix4x4_CreateFromEntity( matrix, pe->angles, offset, 1.0f );

			Matrix4x4_VectorITransform( matrix, start, start_l );
			Matrix4x4_VectorITransform( matrix, end, end_l );

			if( transform_bbox )
			{
				World_TransformAABB( matrix, host.player_mins[pmove->usehull], host.player_maxs[pmove->usehull], mins, maxs );
				VectorSubtract( hull->clip_mins, mins, offset );	// calc new local offset

				for( int j = 0; j < 3; j++ )
				{
					if( start_l[j] >= 0.0f )
						start_l[j] -= offset[j];
					else start_l[j] += offset[j];
					if( end_l[j] >= 0.0f )
						end_l[j] -= offset[j];
					else end_l[j] += offset[j];
				}
			}
		}
		else
		{
			VectorSubtract( start, offset, start_l );
			VectorSubtract( end, offset, end_l );
		}

		pmtrace_t trace_bbox;
		PM_InitPMTrace( &trace_bbox, end );

		if( hullcount < 1 )
		{
			// g-cont. probably this never happens
			trace_bbox.allsolid = false;
		}
		else if( pe->solid == SOLID_CUSTOM )
		{
			// run custom sweep callback
			if( pmove->server || Host_IsLocalClient( ))
				SV_ClipPMoveToEntity( pe, start, mins, maxs, end, &trace_bbox );
#if !XASH_DEDICATED
			else CL_ClipPMoveToEntity( pe, start, mins, maxs, end, &trace_bbox );
#endif
		}
		else if( hullcount == 1 )
		{
			PM_RecursiveHullCheck( hull, hull->firstclipnode, 0, 1, start_l, end_l, &trace_bbox );
		}
		else
		{
			int last_hitgroup = 0;

			for( int j = 0; j < hullcount; j++ )
			{
				pmtrace_t trace_hitbox;
				PM_InitPMTrace( &trace_hitbox, end );

				PM_RecursiveHullCheck( &hull[j], hull[j].firstclipnode, 0, 1, start_l, end_l, &trace_hitbox );

				if( j == 0 || trace_hitbox.allsolid || trace_hitbox.startsolid || trace_hitbox.fraction < trace_bbox.fraction )
				{
					if( trace_bbox.startsolid )
					{
						trace_bbox = trace_hitbox;
						trace_bbox.startsolid = true;
					}
					else trace_bbox = trace_hitbox;

					last_hitgroup = j;
				}
			}

			trace_bbox.hitgroup = Mod_HitgroupForStudioHull( last_hitgroup );
		}

		if( trace_bbox.allsolid )
			trace_bbox.startsolid = true;

		if( trace_bbox.startsolid )
			trace_bbox.fraction = 0.0f;

		if( !trace_bbox.startsolid )
		{
			VectorLerp( start, trace_bbox.fraction, end, trace_bbox.endpos );

			if( rotated )
			{
				vec3_t temp = Vec3( trace_bbox.plane.normal );
				Matrix4x4_TransformPositivePlane( matrix, temp, trace_bbox.plane.dist, trace_bbox.plane.normal, &trace_bbox.plane.dist );
			}
			else
			{
				trace_bbox.plane.dist = DotProduct( trace_bbox.endpos, trace_bbox.plane.normal );
			}
		}

		if( trace_bbox.fraction < trace_total.fraction )
		{
			trace_total = trace_bbox;
			trace_total.ent = i;
		}
	}

	return trace_total;
}

#if XASH_PSP
static int PM_TestPlayerPoint( playermove_t *pmove, vec3_t pos, pfnIgnore pmFilter );

int PM_TestPlayerPosition( playermove_t *pmove, vec3_t pos, pmtrace_t *ptrace, pfnIgnore pmFilter )
{
	// the trace only tells what the player is stuck in: pm_shared reads it only when
	// the test hits something, and it costs as much as the test, so trace only then
	const int hit = PM_TestPlayerPoint( pmove, pos, pmFilter );

	if( ptrace )
	{
		if( hit != -1 )
		{
			*ptrace = PM_PlayerTraceExt( pmove, pmove->origin, pmove->origin, 0, pmove->numphysent, pmove->physents, -1, pmFilter );
		}
		else
		{
			// what the trace returns when nothing is solid there
			memset( ptrace, 0, sizeof( *ptrace ));
			VectorCopy( pmove->origin, ptrace->endpos );
			ptrace->fraction = 1.0f;
			ptrace->ent = -1;
		}
	}
	return hit;
}

static int PM_TestPlayerPoint( playermove_t *pmove, vec3_t pos, pfnIgnore pmFilter )
{
	pm_sweep_t sweep;
	PM_SweepInit( &sweep, pmove, pmove->physents, pos, pos );

#else
int PM_TestPlayerPosition( playermove_t *pmove, vec3_t pos, pmtrace_t *ptrace, pfnIgnore pmFilter )
{
	pmtrace_t trace = PM_PlayerTraceExt( pmove, pmove->origin, pmove->origin, 0, pmove->numphysent, pmove->physents, -1, pmFilter );
	if( ptrace ) *ptrace = trace;
#endif

	for( int i = 0; i < pmove->numphysent; i++ )
	{
		physent_t *pe = &pmove->physents[i];
		vec3_t pos_l, offset;
		vec3_t mins, maxs;
		hull_t *hull = NULL;
		int hullcount;

#if XASH_PSP
		if( PM_PhysEntOutOfReach( &sweep, pmove->physents, i, 1.0f ))
			continue;
#endif

		// run custom user filter
		if( pmFilter != NULL )
		{
			if( pmFilter( pe ))
				continue;
		}

		if( pe->model != NULL && pe->solid == SOLID_NOT && pe->skin != CONTENTS_NONE )
			continue;

		hullcount = 1;

		if( pe->solid == SOLID_CUSTOM )
		{
			VectorCopy( host.player_mins[pmove->usehull], mins );
			VectorCopy( host.player_maxs[pmove->usehull], maxs );
			VectorClear( offset );
		}
		else if( pe->model )
		{
			hull = PM_HullForBsp( pe, pmove, offset );
		}
		else if( PM_AllowHitBoxTrace( pe->studiomodel, pmove->usehull ))
		{
			hull = PM_HullForStudio( pe, pmove, &hullcount );
			VectorClear( offset );
		}
		else
		{
			VectorSubtract( pe->mins, host.player_maxs[pmove->usehull], mins );
			VectorSubtract( pe->maxs, host.player_mins[pmove->usehull], maxs );

			hull = PM_HullForBox( mins, maxs );
			VectorCopy( pe->origin, offset );
		}

		// CM_TransformedPointContents :-)
		if( pe->solid == SOLID_BSP && !VectorIsNull( pe->angles ))
		{
			qboolean	transform_bbox = false;
			matrix4x4	matrix;

			if( FBitSet( host.features, ENGINE_PHYSICS_PUSHER_EXT ))
			{
				if(( check_angles( pe->angles[0] ) || check_angles( pe->angles[2] )) && pmove->usehull != 2 )
					transform_bbox = true;
			}

			if( transform_bbox )
				Matrix4x4_CreateFromEntity( matrix, pe->angles, pe->origin, 1.0f );
			else Matrix4x4_CreateFromEntity( matrix, pe->angles, offset, 1.0f );

			Matrix4x4_VectorITransform( matrix, pos, pos_l );

			if( transform_bbox )
			{
				World_TransformAABB( matrix, host.player_mins[pmove->usehull], host.player_maxs[pmove->usehull], mins, maxs );
				VectorSubtract( hull->clip_mins, mins, offset );	// calc new local offset

				for( int j = 0; j < 3; j++ )
				{
					if( pos_l[j] >= 0.0f )
						pos_l[j] -= offset[j];
					else pos_l[j] += offset[j];
				}
			}
		}
		else
		{
			// offset the test point appropriately for this hull.
			VectorSubtract( pos, offset, pos_l );
		}

		if( pe->solid == SOLID_CUSTOM )
		{
			pmtrace_t	trace;

			PM_InitPMTrace( &trace, pos );

			// run custom sweep callback
			if( pmove->server || Host_IsLocalClient( ))
				SV_ClipPMoveToEntity( pe, pos, mins, maxs, pos, &trace );
#if !XASH_DEDICATED
			else CL_ClipPMoveToEntity( pe, pos, mins, maxs, pos, &trace );
#endif

			// if we inside the custom hull
			if( trace.allsolid )
				return i;
		}
		else if( hullcount == 1 )
		{
			if( PM_HullPointContents( hull, hull->firstclipnode, pos_l ) == CONTENTS_SOLID )
				return i;
		}
		else
		{
			for( int j = 0; j < hullcount; j++ )
			{
				if( PM_HullPointContents( &hull[j], hull[j].firstclipnode, pos_l ) == CONTENTS_SOLID )
					return i;
			}
		}
	}

	return -1; // didn't hit anything
}

/*
=============
PM_TruePointContents

=============
*/
int PM_TruePointContents( playermove_t *pmove, const vec3_t p )
{
	hull_t	*hull = &pmove->physents[0].model->hulls[0];

	if( hull )
	{
		return PM_HullPointContents( hull, hull->firstclipnode, p );
	}
	else
	{
		return CONTENTS_EMPTY;
	}
}

/*
=============
PM_PointContents

=============
*/
int PM_PointContents( playermove_t *pmove, const vec3_t p )
{
	// sanity check
	if( !p || !pmove->physents[0].model )
		return CONTENTS_NONE;

	// get base contents from world
	int contents = PM_HullPointContents( &pmove->physents[0].model->hulls[0], 0, p );

#if XASH_PSP
	const qboolean cached = PM_ReachCached( pmove, pmove->physents );
	const int count = cached ? pm_reach.numcontents : pmove->numphysent;

	for( int k = cached ? 0 : 1; k < count; k++ )
	{
		const int i = cached ? pm_reach.contents[k] : k;
#else
	for( int i = 1; i < pmove->numphysent; i++ )
	{
#endif
		physent_t *pe = &pmove->physents[i];

		if( pe->solid != SOLID_NOT ) // disabled ?
			continue;

		// only brushes can have special contents
		if( !pe->model ) continue;

		// check water brushes accuracy
		hull_t *hull = &pe->model->hulls[0];
		vec3_t test;

		if( FBitSet( pe->model->flags, MODEL_HAS_ORIGIN ) && !VectorIsNull( pe->angles ))
		{
			matrix4x4 matrix;

			Matrix4x4_CreateFromEntity( matrix, pe->angles, pe->origin, 1.0f );
			Matrix4x4_VectorITransform( matrix, p, test );
		}
		else
		{
			// offset the test point appropriately for this hull.
			VectorSubtract( p, pe->origin, test );
		}

		// test hull for intersection with this model
		if( PM_HullPointContents( hull, hull->firstclipnode, test ) == CONTENTS_EMPTY )
			continue;

		// compare contents ranking
		if( RankForContents( pe->skin ) > RankForContents( contents ))
			contents = pe->skin; // new content has more priority
	}

	return contents;
}

/*
=============
PM_TraceModel

=============
*/
float PM_TraceModel( playermove_t *pmove, physent_t *pe, float *start, float *end, trace_t *trace )
{
	PM_InitTrace( trace, end );

	int old_usehull = pmove->usehull;
	pmove->usehull = 2;

	vec3_t offset;
	hull_t *hull = PM_HullForBsp( pe, pmove, offset );

	pmove->usehull = old_usehull;

	qboolean rotated;
	if( pe->solid == SOLID_BSP && !VectorIsNull( pe->angles ))
		rotated = true;
	else rotated = false;

	vec3_t start_l, end_l;
	matrix4x4 matrix;

	if( rotated )
	{
		Matrix4x4_CreateFromEntity( matrix, pe->angles, offset, 1.0f );
		Matrix4x4_VectorITransform( matrix, start, start_l );
		Matrix4x4_VectorITransform( matrix, end, end_l );
	}
	else
	{
		VectorSubtract( start, offset, start_l );
		VectorSubtract( end, offset, end_l );
	}

	PM_RecursiveHullCheck( hull, hull->firstclipnode, 0, 1, start_l, end_l, (pmtrace_t *)trace );
	trace->ent = NULL;

	if( rotated )
	{
		vec3_t temp = Vec3( trace->plane.normal );
		Matrix4x4_TransformPositivePlane( matrix, temp, trace->plane.dist, trace->plane.normal, &trace->plane.dist );
	}

	VectorLerp( start, trace->fraction, end, trace->endpos );

	return trace->fraction;
}

pmtrace_t *PM_TraceLine( playermove_t *pmove, float *start, float *end, int flags, int usehull, int ignore_pe )
{
	static pmtrace_t tr;
	int old_usehull = pmove->usehull;
	pmove->usehull = usehull;

	switch( flags )
	{
	case PM_TRACELINE_PHYSENTSONLY:
		tr = PM_PlayerTraceExt( pmove, start, end, 0, pmove->numphysent, pmove->physents, ignore_pe, NULL );
		break;
	case PM_TRACELINE_ANYVISIBLE:
		tr = PM_PlayerTraceExt( pmove, start, end, 0, pmove->numvisent, pmove->visents, ignore_pe, NULL );
		break;
	}

	pmove->usehull = old_usehull;

	return &tr;
}

pmtrace_t *PM_TraceLineEx( playermove_t *pmove, float *start, float *end, int flags, int usehull, pfnIgnore pmFilter )
{
	static pmtrace_t tr;
	int old_usehull = pmove->usehull;
	pmove->usehull = usehull;

	switch( flags )
	{
	case PM_TRACELINE_PHYSENTSONLY:
		tr = PM_PlayerTraceExt( pmove, start, end, 0, pmove->numphysent, pmove->physents, -1, pmFilter );
		break;
	case PM_TRACELINE_ANYVISIBLE:
		tr = PM_PlayerTraceExt( pmove, start, end, 0, pmove->numvisent, pmove->visents, -1, pmFilter );
		break;
	}

	pmove->usehull = old_usehull;

	return &tr;
}

struct msurface_s *PM_TraceSurfacePmove( playermove_t *pmove, int ground, float *vstart, float *vend )
{
	if( ground < 0 || ground >= pmove->numphysent )
		return NULL; // bad ground

	return PM_TraceSurface( &pmove->physents[ground], vstart, vend );
}

const char *PM_TraceTexture( playermove_t *pmove, int ground, float *vstart, float *vend )
{
	if( ground < 0 || ground >= pmove->numphysent )
		return NULL; // bad ground

#if XASH_PSP
	// pm_shared asks for the texture under the player on every move to pick the
	// footstep sounds (~20 us a surface trace): keep the answer while the player
	// stays within a few units on the same ground
	static struct
	{
		const playermove_t *pmove;
		const model_t *model;
		vec3_t	start, end;
		msurface_t *surf;
	} last;
	const model_t *groundmodel = pmove->physents[ground].model;
	msurface_t *surf;

	if( last.pmove == pmove && last.model == groundmodel && groundmodel
		&& fabsf( last.start[0] - vstart[0] ) < 4.0f && fabsf( last.start[1] - vstart[1] ) < 4.0f && fabsf( last.start[2] - vstart[2] ) < 4.0f
		&& fabsf( last.end[2] - vend[2] ) < 4.0f )
	{
		surf = last.surf;
	}
	else
	{
		surf = PM_TraceSurface( &pmove->physents[ground], vstart, vend );
		last.pmove = pmove;
		last.model = groundmodel;
		VectorCopy( vstart, last.start );
		VectorCopy( vend, last.end );
		last.surf = surf;
	}
#else
	msurface_t *surf = PM_TraceSurface( &pmove->physents[ground], vstart, vend );
#endif

	if( !surf || !surf->texinfo || !surf->texinfo->texture )
		return NULL;

	return surf->texinfo->texture->name;
}

int PM_PointContentsPmove( playermove_t *pmove, const float *p, int *truecontents )
{
	int truecont, cont;
	truecont = cont = PM_PointContents( pmove, p );
	if( truecontents ) *truecontents = truecont;

	if( cont <= CONTENTS_CURRENT_0 && cont >= CONTENTS_CURRENT_DOWN )
		cont = CONTENTS_WATER;
	return cont;
}

void PM_StuckTouch( playermove_t *pmove, int hitent, pmtrace_t *tr )
{
	for( int i = 0; i < pmove->numtouch; i++ )
	{
		if( pmove->touchindex[i].ent == hitent )
			return;
	}

	if( pmove->numtouch >= MAX_PHYSENTS )
		return;

	VectorCopy( pmove->velocity, tr->deltavelocity );
	tr->ent = hitent;

	pmove->touchindex[pmove->numtouch++] = *tr;
}
