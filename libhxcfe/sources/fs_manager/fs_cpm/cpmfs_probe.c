/*
//
// Copyright (C) 2006-2026 Jean-François DEL NERO
//
// This file is part of the HxCFloppyEmulator library
//
// HxCFloppyEmulator may be used and distributed without restriction provided
// that this copyright statement is not removed from the file and that any
// derivative work contains the original copyright notice and the associated
// disclaimer.
//
// HxCFloppyEmulator is free software; you can redistribute it
// and/or modify  it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// HxCFloppyEmulator is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
//   See the GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with HxCFloppyEmulator; if not, write to the Free Software
// Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
//
*/
///////////////////////////////////////////////////////////////////////////////////
//-------------------------------------------------------------------------------//
//-------------------------------------------------------------------------------//
//-----------H----H--X----X-----CCCCC----22222----0000-----0000------11----------//
//----------H----H----X-X-----C--------------2---0----0---0----0--1--1-----------//
//---------HHHHHH-----X------C----------22222---0----0---0----0-----1------------//
//--------H----H----X--X----C----------2-------0----0---0----0-----1-------------//
//-------H----H---X-----X---CCCCC-----222222----0000-----0000----1111------------//
//-------------------------------------------------------------------------------//
//----------------------------------------------------- http://hxc2001.free.fr --//
///////////////////////////////////////////////////////////////////////////////////
// File : cpmfs_probe.c
// Contains: CP/M disk parameters probing
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// CP/M disks have no signature and no superblock. This module finds the
// libcpmfs parameters of a disk :
//
// 1 - The physical layout (cylinders, heads, sectors per track, sector size)
//     is taken from the disk itself.
//
// 2 - Amstrad PCW / Spectrum +3 disks have a disk specification in their
//     first sector : it is used if the directory it describes is valid.
//
// 3 - Otherwise all the combinations of fill order, reserved tracks (0-6),
//     skew (none or factor 2 to n) and sector order (position or ID) are
//     tried. The directory found at each place is checked :
//      - valid entries (user, 8.3 name, EX, S1, S2, RC),
//      - for each block size : block pointers in the disk, no block used
//        twice, blocks count matching the records count (RC/EX/EXM),
//      - the directory ends at the first allocated block / first invalid
//        entry,
//     and the remaining candidates are ranked by their files contents
//     (no unwritten sectors in the files, text files ending with one 0x1A
//     in their last record) and by the directory order (entries created
//     in the blocks allocation order).
//
// A disk without any file (empty or freshly formatted) can't be probed.
//
///////////////////////////////////////////////////////////////////////////////////

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "sector_search.h"
#include "fdc_ctrl.h"
#include "libhxcfe.h"

#include "floppy_loader.h"
#include "floppy_utils.h"

#include "fs_cpm.h"
#include "cpmfs_probe.h"

#define PROBE_MAX_CYL     100
#define PROBE_MAX_BOOT    6
#define PROBE_MAX_SKEWF   32
#define PROBE_DIR_BYTES   16384
#define PROBE_EQU_SECTORS 400

#define ENT_EMPTY 0
#define ENT_USED  1
#define ENT_OTHER 2
#define ENT_BAD   3

typedef struct probe_track_
{
	int32_t count;
	HXCFE_SECTCFG ** sc;
	uint8_t * data[CPMFS_MAX_SECTORS];
	int32_t size[CPMFS_MAX_SECTORS];
	int32_t order[CPMFS_MAX_SECTORS];   // sectors index sorted by ID
}probe_track;

typedef struct probe_disk_
{
	HXCFE * hxcfe;
	HXCFE_SECTORACCESS * ss;

	int32_t nb_cyl;                      // loaded cylinders
	probe_track * tracks;                // [cylinder * 2 + head]

	// Main physical layout
	int32_t cyl;
	int32_t heads;
	int32_t count;
	int32_t size;
}probe_disk;

typedef struct probe_geo_
{
	int32_t cyl;
	int32_t heads;
	int32_t fill;
	int32_t boot;
	int32_t byid;
	int32_t skew;                        // index in the skew tables list (0 : none)
	uint32_t * inv;                      // logical sector -> physical position
	uint32_t nsec;                       // data area sectors
}probe_geo;

typedef struct probe_cand_
{
	probe_geo geo;
	int32_t bls;
	int32_t drm;
	int32_t bad;
	int32_t ord;
}probe_cand;

///////////////////////////////////////////////////////////////////////////////
// Disk image
///////////////////////////////////////////////////////////////////////////////

static void free_disk(probe_disk * d)
{
	int32_t i,j;

	if( d->tracks )
	{
		for(i=0;i<d->nb_cyl*2;i++)
		{
			if( d->tracks[i].sc )
			{
				for(j=0;j<d->tracks[i].count;j++)
					hxcfe_freeSectorConfig(d->ss, d->tracks[i].sc[j]);

				free(d->tracks[i].sc);
			}
		}
		free(d->tracks);
	}

	if( d->ss )
		hxcfe_deinitSectorAccess(d->ss);

	memset(d, 0, sizeof(probe_disk));
}

static int load_disk(probe_disk * d, HXCFE * hxcfe, HXCFE_FLOPPY * fp)
{
	const int32_t encodings[] = { ISOIBM_MFM_ENCODING, ISOIBM_FM_ENCODING, NORTHSTAR_HS_MFM_ENCODING };
	int32_t c,h,i,j,e,n,tmp;
	int32_t count_hist[CPMFS_MAX_SECTORS+1];
	int32_t size_hist[8];
	HXCFE_SECTCFG ** sca;
	probe_track * tr;

	memset(d, 0, sizeof(probe_disk));
	d->hxcfe = hxcfe;

	d->ss = hxcfe_initSectorAccess(hxcfe, fp);
	if( !d->ss )
		return 0;

	hxcfe_setSectorAccessFlags(d->ss, SECTORACCESS_IGNORE_SIDE_ID);

	d->nb_cyl = fp->floppyNumberOfTrack;
	if( d->nb_cyl > PROBE_MAX_CYL )
		d->nb_cyl = PROBE_MAX_CYL;

	d->tracks = calloc(d->nb_cyl * 2, sizeof(probe_track));
	if( !d->tracks )
		return 0;

	memset(count_hist, 0, sizeof(count_hist));
	memset(size_hist, 0, sizeof(size_hist));

	for(c=0;c<d->nb_cyl;c++)
	{
		for(h=0;h<fp->floppyNumberOfSide && h<2;h++)
		{
			tr = &d->tracks[c*2 + h];

			for(e=0;e<3;e++)
			{
				n = 0;
				sca = hxcfe_getAllTrackSectors(d->ss, c, h, encodings[e], &n);
				if( sca && n )
					break;

				free(sca);
				sca = NULL;
			}

			if( !sca )
				continue;

			if( n > CPMFS_MAX_SECTORS )
			{
				for(i=0;i<n;i++)
					hxcfe_freeSectorConfig(d->ss, sca[i]);
				free(sca);
				continue;
			}

			tr->sc = sca;
			tr->count = n;

			for(i=0;i<n;i++)
			{
				tr->data[i] = hxcfe_getSectorConfigInputData(hxcfe, sca[i]);
				tr->size[i] = hxcfe_getSectorConfigSectorSize(hxcfe, sca[i]);
				if( !tr->data[i] )
					tr->size[i] = 0;
				tr->order[i] = i;
			}

			// Sectors index sorted by ID
			for(i=1;i<n;i++)
			{
				tmp = tr->order[i];
				j = i - 1;
				while( j >= 0 && hxcfe_getSectorConfigSectorID(hxcfe, sca[tr->order[j]]) >
								 hxcfe_getSectorConfigSectorID(hxcfe, sca[tmp]) )
				{
					tr->order[j+1] = tr->order[j];
					j--;
				}
				tr->order[j+1] = tmp;
			}

			count_hist[n]++;
			for(i=0;i<8;i++)
			{
				if( tr->size[0] == (128<<i) )
					size_hist[i]++;
			}

			if( h )
				d->heads = 2;
		}
	}

	if( !d->heads )
		d->heads = 1;

	// Main layout : most common sectors count and size.
	tmp = 0;
	for(i=1;i<=CPMFS_MAX_SECTORS;i++)
	{
		if( count_hist[i] > tmp )
		{
			tmp = count_hist[i];
			d->count = i;
		}
	}

	tmp = 0;
	for(i=0;i<8;i++)
	{
		if( size_hist[i] > tmp )
		{
			tmp = size_hist[i];
			d->size = 128<<i;
		}
	}

	// Cylinders : up to the last head 0 track with the main layout.
	for(c=0;c<d->nb_cyl;c++)
	{
		tr = &d->tracks[c*2];
		if( tr->count == d->count && tr->size[0] == d->size )
			d->cyl = c + 1;
	}

	return ( d->count && d->size && d->cyl );
}

// Logical sector n of the data area (after the reserved tracks).
static uint8_t * geo_sector(probe_disk * d, probe_geo * g, uint32_t n)
{
	uint32_t t,k,c,h;
	int32_t idx;
	probe_track * tr;

	if( n >= g->nsec )
		return NULL;

	t = (n / d->count) + g->boot;
	k = n % d->count;

	if( g->fill )
	{
		h = t / g->cyl;
		c = t % g->cyl;
	}
	else
	{
		h = t % g->heads;
		c = t / g->heads;
	}

	if( g->inv )
		k = g->inv[k];

	if( c >= (uint32_t)d->nb_cyl || h > 1 )
		return NULL;

	tr = &d->tracks[c*2 + h];
	if( (int32_t)k >= tr->count )
		return NULL;

	idx = g->byid ? tr->order[k] : (int32_t)k;

	if( tr->size[idx] != d->size )
		return NULL;

	return tr->data[idx];
}

static void init_geo(probe_disk * d, probe_geo * g, int32_t cyl, int32_t heads, int32_t fill, int32_t boot, int32_t byid, int32_t skew, uint32_t * inv)
{
	memset(g, 0, sizeof(probe_geo));

	g->cyl = cyl;
	g->heads = heads;
	g->fill = fill;
	g->boot = boot;
	g->byid = byid;
	g->skew = skew;
	g->inv = inv;

	if( cyl * heads > boot )
		g->nsec = (cyl * heads - boot) * d->count;
}

///////////////////////////////////////////////////////////////////////////////
// Directory checks
///////////////////////////////////////////////////////////////////////////////

static int name_char_ok(uint8_t c)
{
	if( c < 0x21 || c > 0x7E )
		return 0;

	if( strchr("<>.,;:=?*[]", c) )
		return 0;

	return 1;
}

static int classify(const uint8_t * e)
{
	int i,space;
	uint8_t c;

	if( e[0] == 0xE5 )
		return ENT_EMPTY;

	if( e[0] <= 15 )
	{
		if( (e[1] & 0x7F) == ' ' )
			return ENT_BAD;

		space = 0;
		for(i=1;i<12;i++)
		{
			c = e[i] & 0x7F;

			if( c == ' ' )
			{
				if( i < 9 )
					space = 1;
				continue;
			}

			if( !name_char_ok(c) )
				return ENT_BAD;

			// No space inside the name
			if( i < 9 && space )
				return ENT_BAD;
		}

		if( e[12] > 31 || e[13] != 0 || e[14] > 63 || e[15] > 0x80 )
			return ENT_BAD;

		return ENT_USED;
	}

	// CP/M 3 disk label / time stamps
	if( e[0] == 0x20 || e[0] == 0x21 )
		return ENT_OTHER;

	return ENT_BAD;
}

static int all_e5(const uint8_t * buf, int size)
{
	int i;

	for(i=0;i<size;i++)
	{
		if( buf[i] != 0xE5 )
			return 0;
	}

	return 1;
}

// Read the directory area : returns the number of entries read.
// *valid : entries before the first invalid one. *used : used entries in them.
static int dir_scan(probe_disk * d, probe_geo * g, uint8_t * buf, int32_t * valid, int32_t * used)
{
	int32_t bytes,i,c;
	uint32_t n;
	uint8_t * s;

	bytes = 0;
	n = 0;
	while( bytes + d->size <= PROBE_DIR_BYTES )
	{
		s = geo_sector(d, g, n++);
		if( !s )
			break;

		memcpy(&buf[bytes], s, d->size);
		bytes += d->size;
	}

	*valid = 0;
	*used = 0;
	for(i=0;i<bytes/32;i++)
	{
		c = classify(&buf[i*32]);
		if( c == ENT_BAD )
			break;

		if( c == ENT_USED )
			(*used)++;

		(*valid)++;
	}

	return bytes / 32;
}

static uint32_t get_ptr(const uint8_t * e, int wide, int i)
{
	if( wide )
		return e[16 + i*2] | (e[16 + i*2 + 1] << 8);

	return e[16 + i];
}

static int nb_ptrs(int wide)
{
	return wide ? 8 : 16;
}

static int is_wide(probe_disk * d, probe_geo * g, int32_t bls)
{
	// Same rule as libcpmfs.
	return ( g->nsec * d->size > (uint32_t)(256 * bls) );
}

// Block pointers consistency for a block size.
// Returns the number of violations, -1 if the block size can't be used.
static int check_alloc(probe_disk * d, probe_geo * g, const uint8_t * ents, int32_t nb, int32_t bls, int32_t * minp)
{
	uint32_t total_blocks,p,recs,need;
	int wide,i,k,nz,viol,exm;
	uint8_t * bitmap;
	const uint8_t * e;

	*minp = -1;

	if( bls < d->size || bls % d->size )
		return -1;

	total_blocks = (g->nsec * d->size) / bls;
	if( total_blocks < 2 )
		return -1;

	wide = is_wide(d, g, bls);
	if( wide && bls == 1024 )
		return -1;

	exm = ( (bls * nb_ptrs(wide)) / 16384 ) - 1;
	if( exm < 0 )
		exm = 0;

	bitmap = calloc((total_blocks + 7) / 8, 1);
	if( !bitmap )
		return -1;

	viol = 0;
	for(i=0;i<nb;i++)
	{
		e = &ents[i*32];
		if( classify(e) != ENT_USED )
			continue;

		nz = 0;
		for(k=0;k<nb_ptrs(wide);k++)
		{
			if( get_ptr(e, wide, k) )
				nz++;
		}

		// The used pointers must be the first ones.
		for(k=0;k<nz;k++)
		{
			if( !get_ptr(e, wide, k) )
			{
				viol++;
				break;
			}
		}

		for(k=0;k<nb_ptrs(wide);k++)
		{
			p = get_ptr(e, wide, k);
			if( !p )
				continue;

			if( p >= total_blocks )
			{
				viol++;
				continue;
			}

			if( bitmap[p>>3] & (1<<(p&7)) )
				viol++;

			bitmap[p>>3] |= (1<<(p&7));

			if( *minp < 0 || (int32_t)p < *minp )
				*minp = p;
		}

		recs = (e[12] & exm) * 128 + e[15];
		need = ( recs * 128 + bls - 1 ) / bls;
		if( need != (uint32_t)nz )
			viol++;
	}

	free(bitmap);

	return viol;
}

// Directory order : used entries before the never used ones, and allocated
// blocks increasing with the entries.
static int order_score(probe_disk * d, probe_geo * g, const uint8_t * ents, int32_t nb, int32_t bls)
{
	int wide,i,k,c,seen_empty,holes,inc,have_prev;
	uint32_t first,last,prev_last,p;
	const uint8_t * e;

	wide = is_wide(d, g, bls);

	seen_empty = 0;
	holes = 0;
	inc = 0;
	have_prev = 0;
	prev_last = 0;

	for(i=0;i<nb;i++)
	{
		e = &ents[i*32];
		c = classify(e);

		if( c == ENT_EMPTY )
		{
			if( all_e5(e, 32) )
				seen_empty = 1;
			continue;
		}

		if( c != ENT_USED )
			continue;

		if( seen_empty )
			holes++;

		first = 0;
		last = 0;
		for(k=0;k<nb_ptrs(wide);k++)
		{
			p = get_ptr(e, wide, k);
			if( p )
			{
				if( !first )
					first = p;
				last = p;
			}
		}

		if( first )
		{
			if( have_prev && first > prev_last )
				inc++;

			prev_last = last;
			have_prev = 1;
		}
	}

	return inc - holes;
}

static int same_file(const uint8_t * e1, const uint8_t * e2)
{
	int i;

	if( e1[0] != e2[0] )
		return 0;

	for(i=1;i<12;i++)
	{
		if( (e1[i] & 0x7F) != (e2[i] & 0x7F) )
			return 0;
	}

	return 1;
}

static int extent_nb(const uint8_t * e)
{
	return (e[12] & 0x1F) + 32 * e[14];
}

// Files contents : number of anomalies.
static int content_score(probe_disk * d, probe_geo * g, const uint8_t * ents, int32_t nb, int32_t bls)
{
	int wide,i,j,k,n,r,b,bad,spb,missing,printable,nbrecs,tmp;
	int32_t first_eof;
	uint32_t p,size,pos;
	uint8_t * done;
	int32_t * ext;
	uint8_t * s;
	uint8_t * rec;
	const uint8_t * e;

	wide = is_wide(d, g, bls);
	spb = bls / d->size;

	done = calloc(nb, 1);
	ext = calloc(nb, sizeof(int32_t));
	if( !done || !ext )
	{
		free(done);
		free(ext);
		return 0x7FFFFFFF;
	}

	bad = 0;
	for(i=0;i<nb;i++)
	{
		if( done[i] || classify(&ents[i*32]) != ENT_USED )
			continue;

		// All the extents of this file, sorted.
		n = 0;
		for(j=i;j<nb;j++)
		{
			if( !done[j] && classify(&ents[j*32]) == ENT_USED && same_file(&ents[i*32], &ents[j*32]) )
			{
				done[j] = 1;

				k = n++;
				while( k > 0 && extent_nb(&ents[ext[k-1]*32]) > extent_nb(&ents[j*32]) )
				{
					ext[k] = ext[k-1];
					k--;
				}
				ext[k] = j;
			}
		}

		e = &ents[ext[n-1]*32];
		size = extent_nb(e) * 16384 + e[15] * 128;

		pos = 0;
		printable = 0;
		nbrecs = 0;
		first_eof = -1;

		for(j=0;j<n && pos < size;j++)
		{
			e = &ents[ext[j]*32];
			for(k=0;k<nb_ptrs(wide) && pos < size;k++)
			{
				p = get_ptr(e, wide, k);
				if( !p )
					continue;

				missing = 0;
				for(b=0;b<spb;b++)
				{
					if( !geo_sector(d, g, p * spb + b) )
						missing = 1;
				}

				if( missing )
				{
					bad += 10;
					continue;
				}

				for(b=0;b<spb && pos < size;b++)
				{
					s = geo_sector(d, g, p * spb + b);

					for(r=0;r<d->size && pos < size;r+=128)
					{
						rec = &s[r];

						if( all_e5(rec, 128) )
							bad++;

						if( !pos )
						{
							for(tmp=0;tmp<128;tmp++)
							{
								if( (rec[tmp] >= 32 && rec[tmp] < 127) || rec[tmp] == 9 || rec[tmp] == 10 || rec[tmp] == 13 )
									printable++;
							}
						}

						if( first_eof < 0 )
						{
							for(tmp=0;tmp<128;tmp++)
							{
								if( rec[tmp] == 0x1A )
								{
									first_eof = pos + tmp;
									break;
								}
							}
						}

						pos += 128;
						nbrecs++;
					}
				}
			}
		}

		// Text file : one EOF mark, in the last record.
		if( nbrecs && printable >= 120 )
		{
			if( first_eof >= 0 && first_eof < (int32_t)pos - 128 )
				bad++;

			if( first_eof < 0 && nbrecs > 1 )
				bad++;
		}
	}

	free(done);
	free(ext);

	return bad;
}

///////////////////////////////////////////////////////////////////////////////
// Amstrad PCW / Spectrum +3 disk specification
///////////////////////////////////////////////////////////////////////////////

static int probe_disk_spec(probe_disk * d, struct cpm_fs_attr * attr, int32_t * sector_order)
{
	probe_track * tr;
	probe_geo g;
	uint8_t * s;
	uint8_t * buf;
	int32_t i,side,tracks,spt,psh,boot,bsh,dirb,drm,valid,used,ok;

	tr = &d->tracks[0];
	if( !tr->count || tr->size[tr->order[0]] < 16 )
		return 0;

	s = tr->data[tr->order[0]];

	if( s[0] != 0 && s[0] != 3 )
		return 0;

	ok = 0;
	for(i=1;i<10;i++)
	{
		if( s[i] != s[0] )
			ok = 1;
	}

	if( !ok )
		return 0;

	side   = s[1] & 3;
	tracks = s[2];
	spt    = s[3];
	psh    = s[4];
	boot   = s[5];
	bsh    = s[6];
	dirb   = s[7];

	if( psh < 1 || psh > 3 || bsh < 3 || bsh > 6 || dirb < 1 || dirb > 16 ||
		!spt || !tracks || tracks > d->nb_cyl || boot > 4 || side > 2 )
		return 0;

	// Must match the physical layout
	if( spt != d->count || (128<<psh) != d->size || (side ? 2 : 1) > d->heads )
		return 0;

	drm = ( dirb * (128<<bsh) ) / 32;

	// The directory must be valid.
	buf = malloc(PROBE_DIR_BYTES);
	if( !buf )
		return 0;

	init_geo(d, &g, tracks, side ? 2 : 1, (side == 2), boot, 1, 0, NULL);
	dir_scan(d, &g, buf, &valid, &used);
	free(buf);

	if( valid < drm && valid < PROBE_DIR_BYTES / 32 )
		return 0;

	memset(attr, 0, sizeof(struct cpm_fs_attr));
	attr->cylinders       = tracks;
	attr->heads           = side ? 2 : 1;
	attr->sector_count    = spt;
	attr->sector_size     = 128<<psh;
	attr->block_size      = 128<<bsh;
	attr->max_dir_entries = drm;
	attr->boot_cylinders  = boot;
	attr->fill_order      = (side == 2) ? CPM_FILL_HCS : CPM_FILL_NORMAL;

	*sector_order = 1;

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Directory based probing
///////////////////////////////////////////////////////////////////////////////

// Skew tables (logical sector -> physical position) for a skew factor.
// Classic CP/M rule (next free position, modulo the track) ...
static void skew_mod(uint32_t * inv, int32_t count, int32_t f)
{
	uint8_t used[CPMFS_MAX_SECTORS];
	int32_t l,pos;

	memset(used, 0, sizeof(used));
	pos = 0;
	for(l=0;l<count;l++)
	{
		while( used[pos] )
			pos = (pos + 1) % count;

		inv[l] = pos;
		used[pos] = 1;
		pos = (pos + f) % count;
	}
}

// ... and libcpmfs rule (restarts at the first free position).
static void skew_first_free(uint32_t * inv, int32_t count, int32_t f)
{
	uint8_t used[CPMFS_MAX_SECTORS];
	int32_t l,pos;

	memset(used, 0, sizeof(used));
	pos = 0;
	for(l=0;l<count;l++)
	{
		if( pos >= count )
		{
			pos = 0;
			while( used[pos] )
				pos++;
		}

		inv[l] = pos;
		used[pos] = 1;
		pos += f;
	}
}

static int cand_cmp(const void * a, const void * b)
{
	const probe_cand * c1 = (const probe_cand *)a;
	const probe_cand * c2 = (const probe_cand *)b;

	if( c1->bad != c2->bad )
		return c1->bad < c2->bad ? -1 : 1;

	if( c1->ord != c2->ord )
		return c1->ord > c2->ord ? -1 : 1;

	// Simplest first
	if( c1->geo.fill != c2->geo.fill )
		return c1->geo.fill < c2->geo.fill ? -1 : 1;

	if( c1->geo.byid != c2->geo.byid )
		return c1->geo.byid < c2->geo.byid ? -1 : 1;

	if( c1->geo.skew != c2->geo.skew )
		return c1->geo.skew < c2->geo.skew ? -1 : 1;

	if( c1->geo.boot != c2->geo.boot )
		return c1->geo.boot < c2->geo.boot ? -1 : 1;

	return 0;
}

// Same physical sectors for the start of the data area ?
static int equivalent(probe_disk * d, probe_cand * c1, probe_cand * c2)
{
	uint32_t n;

	if( c1->bls != c2->bls || c1->drm != c2->drm )
		return 0;

	for(n=0;n<PROBE_EQU_SECTORS;n++)
	{
		if( geo_sector(d, &c1->geo, n) != geo_sector(d, &c2->geo, n) )
			return 0;
	}

	return 1;
}

int cpmfs_probe(HXCFE * hxcfe, HXCFE_FLOPPY * fp, struct cpm_fs_attr * attr, uint32_t * skew_table, int32_t * sector_order)
{
	probe_disk d;
	probe_geo g;
	probe_cand * cands;
	probe_cand * best;
	uint8_t * buf;
	uint32_t * skews;
	int32_t nb_skews,max_skews,nb_cands,max_cands;
	int32_t f,i,j,byid,fill,boot,s,valid,used,best_used,nb,bls,viol,minp,dblk,last,drm,ret;

	ret = CPMFS_PROBE_NOTFOUND;
	cands = NULL;
	skews = NULL;
	buf = NULL;

	if( !load_disk(&d, hxcfe, fp) )
	{
		free_disk(&d);
		return CPMFS_PROBE_NOTFOUND;
	}

	if( probe_disk_spec(&d, attr, sector_order) )
	{
		free_disk(&d);
		return CPMFS_PROBE_DISKSPEC;
	}

	buf = malloc(PROBE_DIR_BYTES);

	// Skew tables : [0] none, then the unique ones.
	max_skews = 1 + 2 * PROBE_MAX_SKEWF;
	skews = calloc(max_skews * d.count, sizeof(uint32_t));
	if( !buf || !skews )
		goto done;

	nb_skews = 1;
	for(f=2;f<d.count && f<=PROBE_MAX_SKEWF;f++)
	{
		for(i=0;i<2;i++)
		{
			if( i )
				skew_first_free(&skews[nb_skews * d.count], d.count, f);
			else
				skew_mod(&skews[nb_skews * d.count], d.count, f);

			// Identity / already known table ?
			for(j=0;j<d.count;j++)
			{
				if( skews[nb_skews * d.count + j] != (uint32_t)j )
					break;
			}

			if( j == d.count )
				continue;

			for(j=1;j<nb_skews;j++)
			{
				if( !memcmp(&skews[j * d.count], &skews[nb_skews * d.count], d.count * sizeof(uint32_t)) )
					break;
			}

			if( j == nb_skews )
				nb_skews++;
		}
	}

	// Pass 1 : places where the directory has the most used entries.
	best_used = 0;
	for(byid=0;byid<2;byid++)
	{
		for(fill=0;fill<d.heads;fill++)
		{
			for(boot=0;boot<=PROBE_MAX_BOOT;boot++)
			{
				for(s=0;s<nb_skews;s++)
				{
					init_geo(&d, &g, d.cyl, d.heads, fill, boot, byid, s, s ? &skews[s * d.count] : NULL);
					dir_scan(&d, &g, buf, &valid, &used);
					if( used > best_used )
						best_used = used;
				}
			}
		}
	}

	if( !best_used )
		goto done;

	// Pass 2 : block size / directory size consistency, then ranking.
	nb_cands = 0;
	max_cands = 64;
	cands = malloc(max_cands * sizeof(probe_cand));
	if( !cands )
		goto done;

	for(byid=0;byid<2;byid++)
	{
		for(fill=0;fill<d.heads;fill++)
		{
			for(boot=0;boot<=PROBE_MAX_BOOT;boot++)
			{
				for(s=0;s<nb_skews;s++)
				{
					init_geo(&d, &g, d.cyl, d.heads, fill, boot, byid, s, s ? &skews[s * d.count] : NULL);
					nb = dir_scan(&d, &g, buf, &valid, &used);
					(void)nb;
					if( used < best_used )
						continue;

					last = 0;
					for(i=0;i<valid;i++)
					{
						if( classify(&buf[i*32]) == ENT_USED )
							last = i + 1;
					}

					for(bls=1024;bls<=16384;bls*=2)
					{
						viol = check_alloc(&d, &g, buf, valid, bls, &minp);
						if( viol || minp < 0 )
							continue;

						// The directory : whole blocks, before the first
						// allocated block and the first invalid entry.
						dblk = (valid * 32) / bls;
						if( minp < dblk )
							dblk = minp;

						drm = (dblk * bls) / 32;
						if( dblk < 1 || drm < last || drm > 2048 )
							continue;

						if( nb_cands == max_cands )
						{
							probe_cand * tmp;

							tmp = realloc(cands, max_cands * 2 * sizeof(probe_cand));
							if( !tmp )
								goto done;

							cands = tmp;
							max_cands *= 2;
						}

						cands[nb_cands].geo = g;
						cands[nb_cands].bls = bls;
						cands[nb_cands].drm = drm;
						cands[nb_cands].ord = order_score(&d, &g, buf, drm < valid ? drm : valid, bls);
						cands[nb_cands].bad = content_score(&d, &g, buf, drm < valid ? drm : valid, bls);
						nb_cands++;
					}
				}
			}
		}
	}

	if( !nb_cands )
		goto done;

	qsort(cands, nb_cands, sizeof(probe_cand), cand_cmp);

	best = &cands[0];

	// Confidence : the next different candidate must score clearly worse.
	ret = CPMFS_PROBE_HIGH;
	for(i=1;i<nb_cands;i++)
	{
		if( equivalent(&d, best, &cands[i]) )
			continue;

		if( cands[i].bad <= best->bad + 2 && cands[i].ord >= best->ord - 2 )
			ret = CPMFS_PROBE_LOW;

		break;
	}

	memset(attr, 0, sizeof(struct cpm_fs_attr));
	attr->cylinders       = d.cyl;
	attr->heads           = d.heads;
	attr->sector_count    = d.count;
	attr->sector_size     = d.size;
	attr->block_size      = best->bls;
	attr->max_dir_entries = best->drm;
	attr->boot_cylinders  = best->geo.boot;
	attr->fill_order      = best->geo.fill ? CPM_FILL_HCS : CPM_FILL_NORMAL;

	if( best->geo.inv )
	{
		// libcpmfs table : logical sector number at each physical position.
		for(i=0;i<d.count;i++)
			skew_table[best->geo.inv[i]] = i + 1;

		attr->skew_table = skew_table;
	}

	*sector_order = best->geo.byid;

done:
	free(cands);
	free(skews);
	free(buf);
	free_disk(&d);

	return ret;
}
