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
// File : fs_irmx86.c
// Contains: Intel iRMX 86 named volume file system manager
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// iRMX 86 named file volumes ("Structure of iRMX 86 Named File Volumes",
// Intel 143308-001). All the values are little endian.
//
// Physical layout : the volume is the concatenation of the physical sectors
// in the cylinder / head / sector order. The cylinder 0 head 0 track can use
// a different format (8" : 26 x 128 bytes FM sectors, the other tracks
// 26 x 256 bytes MFM sectors. 5"1/4 : 16 x 128 bytes FM sectors, the other
// tracks 8 x 512 bytes MFM sectors).
//
//  - Bytes 384-511 : iRMX volume label (name, file driver (4), volume
//                    granularity (block size), volume size, number of fnodes,
//                    fnode file byte offset, fnode size, root directory fnode).
//  - Bytes 768-895 : ISO volume label ("VOL1", 'N' : named volume).
//  - Bytes 0-3327  : bootstrap loader and labels.
//
// Fnode file : one fnode per file (flags, type, owner, times (seconds since
// 1978-01-01), total size, total blocks, 8 block pointers (number of blocks,
// 24 bits first block), allocated size, accessors, parent directory fnode).
//
//  - fnode 0 : fnode file, 1 : free space map (1 bit per block, 1 : free),
//    2 : free fnodes map (1 bit per fnode, 1 : free), 3 : space accounting,
//    4 : bad blocks, 5 : R?VOLUMELABEL (iRMX 86 R6.0) or root directory.
//  - Short files : the 8 block pointers describe the data blocks runs.
//  - Long files  : the block pointers point to indirect blocks of 4 bytes
//    entries (number of blocks, 24 bits first block).
//  - Directories : 16 bytes entries (fnode, 14 characters name), fnode 0 :
//    free entry.
//
// File system manager mapping : the data files and directories are shown, the
// system files (R?SPACEMAP, R?FNODEMAP...) are hidden. The whole volume is
// read at mount time, the modified sectors are written back after each
// operation.
//
///////////////////////////////////////////////////////////////////////////////////

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "sector_search.h"
#include "fdc_ctrl.h"
#include "fs_manager/fs_manager.h"
#include "libhxcfe.h"
#include "fs_manager/fs_manager_access.h"

#include "floppy_loader.h"
#include "floppy_utils.h"

#include "fs_irmx86.h"

#define IRMX_MAX_HANDLES        128

#define IRMX_LABEL_OFS          384
#define IRMX_ISO_LABEL_OFS      768
#define IRMX_BOOT_AREA_SIZE     3328

// iRMX volume label fields
#define LBL_NAME                0
#define LBL_FLAGS               10
#define LBL_DRIVER              11
#define LBL_GRAN                12
#define LBL_SIZE                14
#define LBL_MAX_FNODE           18
#define LBL_FNODE_START         20
#define LBL_FNODE_SIZE          24
#define LBL_ROOT                26
#define LBL_DEV_GRAN            28
#define LBL_INTERLEAVE          30
#define LBL_VERSION             36
#define LBL_DEVICE_INFO         48

// Fnode fields
#define FN_FLAGS                0
#define FN_TYPE                 2
#define FN_GRAN                 3
#define FN_OWNER                4
#define FN_CR_TIME              6
#define FN_ACCESS_TIME          10
#define FN_MOD_TIME             14
#define FN_TOTAL_SIZE           18
#define FN_TOTAL_BLKS           22
#define FN_PTR                  26
#define FN_THIS_SIZE            66
#define FN_ID_COUNT             74
#define FN_ACCESSOR             76
#define FN_PARENT               85
#define FN_MIN_SIZE             87

#define FN_NB_PTR               8

#define FL_ALLOCATED            0x0001
#define FL_LONG                 0x0002
#define FL_PRIMARY              0x0004
#define FL_MODIFIED             0x0020
#define FL_DELETE               0x0040

#define FT_FNODE                0
#define FT_VOLMAP               1
#define FT_FNODEMAP             2
#define FT_ACCOUNT              3
#define FT_BADBLOCK             4
#define FT_DIR                  6
#define FT_DATA                 8
#define FT_VOLLABEL             9

#define FNODE_FNODEFILE         0
#define FNODE_SPACEMAP          1
#define FNODE_FNODEMAP          2
#define FNODE_ACCOUNT           3
#define FNODE_BADBLOCK          4
#define FNODE_VOLLABEL          5

#define DIR_ENTRY_SIZE          16
#define DIR_NAME_LEN            14

#define WORLD_ID                0xFFFF

// 1978-01-01 00:00:00 (iRMX time origin) - 1970-01-01 00:00:00
#define IRMX_EPOCH              252460800

#define IRMX_MAX_FILE_SIZE      ( 16 * 1024 * 1024 )

typedef struct irmx_ext_
{
	uint32_t block;
	uint32_t nb;
}irmx_ext;

typedef struct irmxfs_ctx_
{
	HXCFE_SECTORACCESS * ss;

	// Physical layout
	int32_t sides;
	int32_t t0_nbsec;
	int32_t t0_secsize;
	int32_t t0_enc;
	int32_t t0_firstid;
	int32_t nbsec;
	int32_t secsize;
	int32_t enc;
	int32_t firstid;
	int32_t t0_size;

	// Volume label
	int32_t gran;
	uint32_t vsize;
	int32_t max_fnode;
	uint32_t fnode_start;
	int32_t fnode_size;
	int32_t root;
	int32_t nb_blocks;

	uint8_t * vol;                 // Volume image
	uint8_t * dirty;               // Modified sectors
	int32_t nb_sectors;

	uint8_t * spacemap;            // Free space map (1 : free)
	int32_t spacemap_size;
	uint8_t * fnodemap;            // Free fnodes map (1 : free)
	int32_t fnodemap_size;
}irmxfs_ctx;

typedef struct irmxfs_file_
{
	int32_t dir_fnode;             // Parent directory
	char name[DIR_NAME_LEN + 1];
	int32_t write_mode;

	uint8_t * buffer;
	int32_t size;
	int32_t buffer_size;
	int32_t pos;
}irmxfs_file;

typedef struct irmxfs_dir_
{
	int32_t fnode;
	uint8_t * data;
	int32_t size;
	int32_t index;
}irmxfs_dir;

///////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////

static irmxfs_ctx * get_ctx(HXCFE_FSMNG * fsmng)
{
	if(!fsmng)
		return NULL;

	return (irmxfs_ctx *)fsmng->internal;
}

static uint32_t get16(const uint8_t * p)
{
	return p[0] | ( p[1] << 8 );
}

static void set16(uint8_t * p, uint32_t v)
{
	p[0] = (uint8_t)( v & 0xFF );
	p[1] = (uint8_t)( ( v >> 8 ) & 0xFF );
}

static uint32_t get24(const uint8_t * p)
{
	return p[0] | ( p[1] << 8 ) | ( p[2] << 16 );
}

static void set24(uint8_t * p, uint32_t v)
{
	p[0] = (uint8_t)( v & 0xFF );
	p[1] = (uint8_t)( ( v >> 8 ) & 0xFF );
	p[2] = (uint8_t)( ( v >> 16 ) & 0xFF );
}

static uint32_t get32(const uint8_t * p)
{
	return p[0] | ( p[1] << 8 ) | ( p[2] << 16 ) | ( (uint32_t)p[3] << 24 );
}

static void set32(uint8_t * p, uint32_t v)
{
	p[0] = (uint8_t)( v & 0xFF );
	p[1] = (uint8_t)( ( v >> 8 ) & 0xFF );
	p[2] = (uint8_t)( ( v >> 16 ) & 0xFF );
	p[3] = (uint8_t)( ( v >> 24 ) & 0xFF );
}

static char to_upper(char c)
{
	if( c >= 'a' && c <= 'z' )
		return c - 'a' + 'A';

	return c;
}

static uint32_t irmx_time(void)
{
	time_t t;

	t = time(NULL);
	if( t < IRMX_EPOCH )
		return 0;

	return (uint32_t)( t - IRMX_EPOCH );
}

// Host name of a directory entry name.
static void entry_hostname(const uint8_t * e, char * name)
{
	int i;
	uint8_t c;

	for(i=0;i<DIR_NAME_LEN;i++)
	{
		c = e[2 + i];
		if(!c)
			break;

		if( c < 0x20 || c > 0x7E || c == '/' || c == '\\' )
			c = '_';

		name[i] = (char)c;
	}

	name[i] = 0;
}

// iRMX name of a host name (14 characters max).
static void irmx_name(const char * hostname, int len, char * name)
{
	int i;
	unsigned char c;

	memset(name, 0, DIR_NAME_LEN + 1);

	for(i=0;i<len && i<DIR_NAME_LEN;i++)
	{
		c = (unsigned char)hostname[i];
		if( c < 0x21 || c > 0x7E || c == '/' || c == '\\' )
			c = '_';

		name[i] = (char)c;
	}
}

///////////////////////////////////////////////////////////////////////////////
// Physical sectors access
///////////////////////////////////////////////////////////////////////////////

static int32_t sector_offset(irmxfs_ctx * ctx, int32_t idx)
{
	if( idx < ctx->t0_nbsec )
		return idx * ctx->t0_secsize;

	return ctx->t0_size + ( ( idx - ctx->t0_nbsec ) * ctx->secsize );
}

static int32_t offset_sector(irmxfs_ctx * ctx, uint32_t offset)
{
	if( offset < (uint32_t)ctx->t0_size )
		return offset / ctx->t0_secsize;

	return ctx->t0_nbsec + ( ( offset - ctx->t0_size ) / ctx->secsize );
}

static int access_sector(irmxfs_ctx * ctx, int32_t idx, int write)
{
	int32_t fdcstatus,ret,track,side,id,size,enc,k,ti;

	if( idx < 0 || idx >= ctx->nb_sectors )
		return 0;

	if( idx < ctx->t0_nbsec )
	{
		track = 0;
		side = 0;
		id = ctx->t0_firstid + idx;
		size = ctx->t0_secsize;
		enc = ctx->t0_enc;
	}
	else
	{
		k = idx - ctx->t0_nbsec;
		ti = ( k / ctx->nbsec ) + 1;
		track = ti / ctx->sides;
		side = ti % ctx->sides;
		id = ctx->firstid + ( k % ctx->nbsec );
		size = ctx->secsize;
		enc = ctx->enc;
	}

	fdcstatus = FDC_ACCESS_ERROR;

	if(write)
		ret = hxcfe_writeSectorData(ctx->ss, track, side, id, 1, size, enc, &ctx->vol[sector_offset(ctx, idx)], &fdcstatus);
	else
		ret = hxcfe_readSectorData(ctx->ss, track, side, id, 1, size, enc, &ctx->vol[sector_offset(ctx, idx)], &fdcstatus);

	return ( ret == 1 && fdcstatus == FDC_NOERROR );
}

static void mark_dirty(irmxfs_ctx * ctx, uint32_t offset, uint32_t len)
{
	int32_t first,last,i;

	if( !len || offset >= ctx->vsize )
		return;

	if( offset + len > ctx->vsize )
		len = ctx->vsize - offset;

	first = offset_sector(ctx, offset);
	last = offset_sector(ctx, offset + len - 1);

	for(i=first;i<=last && i<ctx->nb_sectors;i++)
		ctx->dirty[i] = 1;
}

///////////////////////////////////////////////////////////////////////////////
// Fnodes and files
///////////////////////////////////////////////////////////////////////////////

static uint8_t * fnode_ptr(irmxfs_ctx * ctx, int32_t n)
{
	return &ctx->vol[ctx->fnode_start + ( n * ctx->fnode_size )];
}

static void fnode_dirty(irmxfs_ctx * ctx, int32_t n)
{
	mark_dirty(ctx, ctx->fnode_start + ( n * ctx->fnode_size ), ctx->fnode_size);
}

static int fnode_valid(irmxfs_ctx * ctx, int32_t n)
{
	uint8_t * fn;

	if( n <= 0 || n >= ctx->max_fnode )
		return 0;

	fn = fnode_ptr(ctx, n);

	if( !( get16(&fn[FN_FLAGS]) & FL_ALLOCATED ) || ( get16(&fn[FN_FLAGS]) & FL_DELETE ) )
		return 0;

	return 1;
}

static int fnode_type(irmxfs_ctx * ctx, int32_t n)
{
	return fnode_ptr(ctx, n)[FN_TYPE];
}

static int add_ext(irmx_ext ** ext, int * n_ext, int * max_ext, uint32_t block, uint32_t nb)
{
	irmx_ext * new_ext;

	if( *n_ext && (*ext)[*n_ext - 1].block + (*ext)[*n_ext - 1].nb == block )
	{
		(*ext)[*n_ext - 1].nb += nb;
		return 1;
	}

	if( *n_ext >= *max_ext )
	{
		new_ext = realloc(*ext, ( *max_ext + 32 ) * sizeof(irmx_ext));
		if(!new_ext)
			return 0;

		*ext = new_ext;
		*max_ext += 32;
	}

	(*ext)[*n_ext].block = block;
	(*ext)[*n_ext].nb = nb;
	(*n_ext)++;

	return 1;
}

// Data blocks runs of a file (and its indirect blocks). Returns 0 on error.
static int get_extents(irmxfs_ctx * ctx, uint8_t * fn, irmx_ext ** ext, int * n_ext, uint32_t * ind, int * n_ind)
{
	int i,k,max_ext,entries;
	uint32_t nb,block,covered,n,b;
	uint8_t * p;

	*ext = NULL;
	*n_ext = 0;
	max_ext = 0;

	if(n_ind)
		*n_ind = 0;

	for(i=0;i<FN_NB_PTR;i++)
	{
		nb = get16(&fn[FN_PTR + ( i * 5 )]);
		block = get24(&fn[FN_PTR + ( i * 5 ) + 2]);

		if(!nb)
			continue;

		if( get16(&fn[FN_FLAGS]) & FL_LONG )
		{
			if( block >= (uint32_t)ctx->nb_blocks )
				goto error;

			if(ind)
				ind[*n_ind] = block;

			if(n_ind)
				(*n_ind)++;

			p = &ctx->vol[block * ctx->gran];
			entries = ctx->gran / 4;
			covered = 0;
			k = 0;

			while( covered < nb )
			{
				if( k >= entries )
					goto error;

				n = p[k * 4];
				b = get24(&p[(k * 4) + 1]);

				if( !n || b + n > (uint32_t)ctx->nb_blocks )
					goto error;

				if( !add_ext(ext, n_ext, &max_ext, b, n) )
					goto error;

				covered += n;
				k++;
			}
		}
		else
		{
			if( block + nb > (uint32_t)ctx->nb_blocks )
				goto error;

			if( !add_ext(ext, n_ext, &max_ext, block, nb) )
				goto error;
		}
	}

	return 1;

error:
	free(*ext);
	*ext = NULL;
	*n_ext = 0;

	return 0;
}

static uint32_t extents_blocks(irmx_ext * ext, int n_ext)
{
	uint32_t nb;
	int i;

	nb = 0;
	for(i=0;i<n_ext;i++)
		nb += ext[i].nb;

	return nb;
}

// Volume offset of a file byte (-1 : outside the file blocks).
static int32_t file_offset(irmxfs_ctx * ctx, irmx_ext * ext, int n_ext, uint32_t pos)
{
	int i;
	uint32_t blk;

	blk = pos / ctx->gran;

	for(i=0;i<n_ext;i++)
	{
		if( blk < ext[i].nb )
			return ( ( ext[i].block + blk ) * ctx->gran ) + ( pos % ctx->gran );

		blk -= ext[i].nb;
	}

	return -1;
}

// File size (total size, limited to the allocated blocks). -1 on error.
static int32_t file_size(irmxfs_ctx * ctx, uint8_t * fn)
{
	irmx_ext * ext;
	int n_ext;
	uint32_t size,capacity;

	if( !get_extents(ctx, fn, &ext, &n_ext, NULL, NULL) )
		return -1;

	capacity = extents_blocks(ext, n_ext) * ctx->gran;

	free(ext);

	size = get32(&fn[FN_TOTAL_SIZE]);
	if( size > capacity )
		size = capacity;

	return (int32_t)size;
}

// Read a whole file (size bytes, total size if size < 0).
static uint8_t * read_file(irmxfs_ctx * ctx, int32_t n, int32_t size, int32_t * out_size)
{
	irmx_ext * ext;
	int n_ext,i;
	uint8_t * fn;
	uint8_t * buf;
	uint32_t capacity,pos,len;

	fn = fnode_ptr(ctx, n);

	if( !get_extents(ctx, fn, &ext, &n_ext, NULL, NULL) )
		return NULL;

	capacity = extents_blocks(ext, n_ext) * ctx->gran;

	if( size < 0 )
	{
		size = get32(&fn[FN_TOTAL_SIZE]);
		if( (uint32_t)size > capacity )
			size = capacity;
	}
	else
	{
		if( (uint32_t)size > capacity )
		{
			free(ext);
			return NULL;
		}
	}

	buf = calloc(1, size + 1);
	if(!buf)
	{
		free(ext);
		return NULL;
	}

	pos = 0;
	for(i=0;i<n_ext && pos < (uint32_t)size;i++)
	{
		len = ext[i].nb * ctx->gran;
		if( pos + len > (uint32_t)size )
			len = size - pos;

		memcpy(&buf[pos], &ctx->vol[ext[i].block * ctx->gran], len);
		pos += len;
	}

	free(ext);

	*out_size = size;

	return buf;
}

// Write data in the allocated blocks of a file.
static int write_file_data(irmxfs_ctx * ctx, int32_t n, uint32_t pos, uint8_t * data, uint32_t size)
{
	irmx_ext * ext;
	int n_ext;
	int32_t off;
	uint32_t len;

	if( !get_extents(ctx, fnode_ptr(ctx, n), &ext, &n_ext, NULL, NULL) )
		return 0;

	while( size )
	{
		off = file_offset(ctx, ext, n_ext, pos);
		if( off < 0 )
		{
			free(ext);
			return 0;
		}

		len = ctx->gran - ( pos % ctx->gran );
		if( len > size )
			len = size;

		memcpy(&ctx->vol[off], data, len);
		mark_dirty(ctx, off, len);

		data += len;
		pos += len;
		size -= len;
	}

	free(ext);

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Free space / free fnodes maps
///////////////////////////////////////////////////////////////////////////////

static int load_maps(irmxfs_ctx * ctx)
{
	int32_t size;

	free(ctx->spacemap);
	free(ctx->fnodemap);

	ctx->spacemap = read_file(ctx, FNODE_SPACEMAP, ctx->spacemap_size, &size);
	ctx->fnodemap = read_file(ctx, FNODE_FNODEMAP, ctx->fnodemap_size, &size);

	if( !ctx->spacemap || !ctx->fnodemap )
		return 0;

	return 1;
}

static int store_maps(irmxfs_ctx * ctx)
{
	if( !write_file_data(ctx, FNODE_SPACEMAP, 0, ctx->spacemap, ctx->spacemap_size) ||
		!write_file_data(ctx, FNODE_FNODEMAP, 0, ctx->fnodemap, ctx->fnodemap_size) )
		return 0;

	return 1;
}

static int block_free(irmxfs_ctx * ctx, uint32_t b)
{
	return ( ctx->spacemap[b >> 3] >> ( b & 7 ) ) & 1;
}

static void set_block(irmxfs_ctx * ctx, uint32_t b, int free)
{
	if( b >= (uint32_t)ctx->nb_blocks )
		return;

	if(free)
		ctx->spacemap[b >> 3] |= (uint8_t)( 1 << ( b & 7 ) );
	else
		ctx->spacemap[b >> 3] &= (uint8_t)~( 1 << ( b & 7 ) );
}

static int32_t count_free_blocks(irmxfs_ctx * ctx)
{
	int32_t i,cnt;

	cnt = 0;
	for(i=0;i<ctx->nb_blocks;i++)
	{
		if( block_free(ctx, i) )
			cnt++;
	}

	return cnt;
}

// Allocate nb blocks (one run if possible). Returns 0 if not enough space.
static int alloc_blocks(irmxfs_ctx * ctx, uint32_t nb, irmx_ext ** ext, int * n_ext, int * max_ext)
{
	uint32_t b,start,len,i;

	if( !nb )
		return 1;

	if( (uint32_t)count_free_blocks(ctx) < nb )
		return 0;

	// First fit contiguous run
	start = 0;
	len = 0;
	for(b=0;b<(uint32_t)ctx->nb_blocks;b++)
	{
		if( block_free(ctx, b) )
		{
			if(!len)
				start = b;

			len++;
			if( len == nb )
			{
				for(i=start;i<start+nb;i++)
					set_block(ctx, i, 0);

				return add_ext(ext, n_ext, max_ext, start, nb);
			}
		}
		else
		{
			len = 0;
		}
	}

	// Fragmented allocation
	for(b=0;b<(uint32_t)ctx->nb_blocks && nb;b++)
	{
		if( block_free(ctx, b) )
		{
			set_block(ctx, b, 0);
			if( !add_ext(ext, n_ext, max_ext, b, 1) )
				return 0;

			nb--;
		}
	}

	return !nb;
}

static int32_t alloc_one_block(irmxfs_ctx * ctx)
{
	int32_t b;

	for(b=0;b<ctx->nb_blocks;b++)
	{
		if( block_free(ctx, b) )
		{
			set_block(ctx, b, 0);
			return b;
		}
	}

	return -1;
}

static int32_t alloc_fnode(irmxfs_ctx * ctx)
{
	int32_t i;

	for(i=1;i<ctx->max_fnode;i++)
	{
		if( ( ( ctx->fnodemap[i >> 3] >> ( i & 7 ) ) & 1 ) && !( get16(&fnode_ptr(ctx, i)[FN_FLAGS]) & FL_ALLOCATED ) )
		{
			ctx->fnodemap[i >> 3] &= (uint8_t)~( 1 << ( i & 7 ) );
			return i;
		}
	}

	return -1;
}

///////////////////////////////////////////////////////////////////////////////
// Transactions : the modified sectors are written back on commit, reloaded
// from the disk on error.
///////////////////////////////////////////////////////////////////////////////

static int commit(irmxfs_ctx * ctx)
{
	int32_t i;
	int ok;

	ok = store_maps(ctx);

	for(i=0;i<ctx->nb_sectors;i++)
	{
		if( ctx->dirty[i] )
		{
			if( !access_sector(ctx, i, 1) )
				ok = 0;

			ctx->dirty[i] = 0;
		}
	}

	return ok;
}

static void rollback(irmxfs_ctx * ctx)
{
	int32_t i;

	for(i=0;i<ctx->nb_sectors;i++)
	{
		if( ctx->dirty[i] )
		{
			if( !access_sector(ctx, i, 0) )
				memset(&ctx->vol[sector_offset(ctx, i)], 0, sector_offset(ctx, i + 1) - sector_offset(ctx, i));

			ctx->dirty[i] = 0;
		}
	}

	load_maps(ctx);
}

///////////////////////////////////////////////////////////////////////////////
// File blocks allocation
///////////////////////////////////////////////////////////////////////////////

// Free the indirect blocks of a long file.
static void free_indirect_blocks(irmxfs_ctx * ctx, uint8_t * fn)
{
	int i;

	if( !( get16(&fn[FN_FLAGS]) & FL_LONG ) )
		return;

	for(i=0;i<FN_NB_PTR;i++)
	{
		if( get16(&fn[FN_PTR + ( i * 5 )]) )
			set_block(ctx, get24(&fn[FN_PTR + ( i * 5 ) + 2]), 1);
	}
}

// Set the block pointers of a file (short or long file) from the data blocks
// runs. The previous indirect blocks must have been freed.
static int set_layout(irmxfs_ctx * ctx, int32_t n, irmx_ext * ext, int n_ext)
{
	uint8_t * fn;
	uint8_t * p;
	irmx_ext * entries;
	irmx_ext * new_entries;
	int32_t ind_blk[FN_NB_PTR];
	int n_entries,max_entries,n_ind,per_ind,i,j,k;
	uint32_t nb,block,cnt;

	fn = fnode_ptr(ctx, n);

	memset(&fn[FN_PTR], 0, FN_NB_PTR * 5);

	nb = extents_blocks(ext, n_ext);

	if( n_ext <= FN_NB_PTR )
	{
		for(i=0;i<n_ext;i++)
		{
			if( ext[i].nb > 0xFFFF )
				break;

			set16(&fn[FN_PTR + ( i * 5 )], ext[i].nb);
			set24(&fn[FN_PTR + ( i * 5 ) + 2], ext[i].block);
		}

		if( i == n_ext )
		{
			set16(&fn[FN_FLAGS], get16(&fn[FN_FLAGS]) & ~FL_LONG);
			set32(&fn[FN_TOTAL_BLKS], nb);
			set32(&fn[FN_THIS_SIZE], nb * ctx->gran);
			fnode_dirty(ctx, n);
			return 1;
		}

		memset(&fn[FN_PTR], 0, FN_NB_PTR * 5);
	}

	// Long file : indirect blocks entries (255 blocks max per entry)
	entries = NULL;
	n_entries = 0;
	max_entries = 0;

	for(i=0;i<n_ext;i++)
	{
		block = ext[i].block;
		cnt = ext[i].nb;
		while(cnt)
		{
			k = ( cnt > 255 ) ? 255 : cnt;

			if( n_entries >= max_entries )
			{
				new_entries = realloc(entries, ( max_entries + 64 ) * sizeof(irmx_ext));
				if(!new_entries)
				{
					free(entries);
					return 0;
				}

				entries = new_entries;
				max_entries += 64;
			}

			entries[n_entries].block = block;
			entries[n_entries].nb = k;
			n_entries++;

			block += k;
			cnt -= k;
		}
	}

	per_ind = ctx->gran / 4;

	if( ( n_entries + per_ind - 1 ) / per_ind > FN_NB_PTR )
	{
		free(entries);
		return 0;
	}

	n_ind = ( n_entries + per_ind - 1 ) / per_ind;

	for(i=0;i<n_ind;i++)
	{
		ind_blk[i] = alloc_one_block(ctx);
		if( ind_blk[i] < 0 )
		{
			free(entries);
			return 0;
		}
	}

	for(i=0;i<n_ind;i++)
	{
		p = &ctx->vol[ind_blk[i] * ctx->gran];
		memset(p, 0, ctx->gran);

		cnt = 0;
		for(j=0;j<per_ind && ( i * per_ind ) + j < n_entries;j++)
		{
			k = ( i * per_ind ) + j;
			p[j * 4] = (uint8_t)entries[k].nb;
			set24(&p[(j * 4) + 1], entries[k].block);
			cnt += entries[k].nb;
		}

		mark_dirty(ctx, ind_blk[i] * ctx->gran, ctx->gran);

		set16(&fn[FN_PTR + ( i * 5 )], cnt);
		set24(&fn[FN_PTR + ( i * 5 ) + 2], ind_blk[i]);
	}

	set16(&fn[FN_FLAGS], get16(&fn[FN_FLAGS]) | FL_LONG);
	set32(&fn[FN_TOTAL_BLKS], nb + n_ind);
	set32(&fn[FN_THIS_SIZE], nb * ctx->gran);
	fnode_dirty(ctx, n);

	free(entries);

	return 1;
}

// Free all the blocks of a file and its fnode.
static int free_file(irmxfs_ctx * ctx, int32_t n)
{
	irmx_ext * ext;
	int n_ext,i;
	uint32_t b;
	uint8_t * fn;

	fn = fnode_ptr(ctx, n);

	if( !get_extents(ctx, fn, &ext, &n_ext, NULL, NULL) )
		return 0;

	for(i=0;i<n_ext;i++)
	{
		for(b=ext[i].block;b<ext[i].block+ext[i].nb;b++)
			set_block(ctx, b, 1);
	}

	free(ext);

	free_indirect_blocks(ctx, fn);

	memset(fn, 0, ctx->fnode_size);
	fnode_dirty(ctx, n);

	ctx->fnodemap[n >> 3] |= (uint8_t)( 1 << ( n & 7 ) );

	return 1;
}

static void init_fnode(irmxfs_ctx * ctx, int32_t n, int type, int32_t parent)
{
	uint8_t * fn;
	uint32_t t;

	fn = fnode_ptr(ctx, n);
	memset(fn, 0, ctx->fnode_size);

	t = irmx_time();

	set16(&fn[FN_FLAGS], FL_ALLOCATED | FL_PRIMARY | FL_MODIFIED);
	fn[FN_TYPE] = (uint8_t)type;
	fn[FN_GRAN] = 1;
	set16(&fn[FN_OWNER], WORLD_ID);
	set32(&fn[FN_CR_TIME], t);
	set32(&fn[FN_ACCESS_TIME], t);
	set32(&fn[FN_MOD_TIME], t);
	set16(&fn[FN_ID_COUNT], 1);
	fn[FN_ACCESSOR] = 0x0F;
	set16(&fn[FN_ACCESSOR + 1], WORLD_ID);
	set16(&fn[FN_PARENT], parent);

	fnode_dirty(ctx, n);
}

static void touch_fnode(irmxfs_ctx * ctx, int32_t n)
{
	uint8_t * fn;
	uint32_t t;

	fn = fnode_ptr(ctx, n);
	t = irmx_time();

	set32(&fn[FN_ACCESS_TIME], t);
	set32(&fn[FN_MOD_TIME], t);
	set16(&fn[FN_FLAGS], get16(&fn[FN_FLAGS]) | FL_MODIFIED);

	fnode_dirty(ctx, n);
}

///////////////////////////////////////////////////////////////////////////////
// Directories
///////////////////////////////////////////////////////////////////////////////

static int entry_visible(irmxfs_ctx * ctx, const uint8_t * e)
{
	int32_t n;

	n = get16(e);

	if( !fnode_valid(ctx, n) )
		return 0;

	return ( fnode_type(ctx, n) == FT_DIR || fnode_type(ctx, n) == FT_DATA );
}

// Find a directory entry. Returns the entry index or -1.
static int find_entry(irmxfs_ctx * ctx, uint8_t * dir, int32_t dir_size, const char * name, int len, int visible_only)
{
	char entname[DIR_NAME_LEN + 1];
	int i,pass,k;

	for(pass=0;pass<2;pass++)
	{
		for(i=0;i<dir_size / DIR_ENTRY_SIZE;i++)
		{
			if( !get16(&dir[i * DIR_ENTRY_SIZE]) )
				continue;

			if( visible_only && !entry_visible(ctx, &dir[i * DIR_ENTRY_SIZE]) )
				continue;

			entry_hostname(&dir[i * DIR_ENTRY_SIZE], entname);

			if( (int)strlen(entname) != len )
				continue;

			// First pass : exact name, second pass : case insensitive.
			for(k=0;k<len;k++)
			{
				if( pass ? ( to_upper(entname[k]) != to_upper(name[k]) ) : ( entname[k] != name[k] ) )
					break;
			}

			if( k == len )
				return i;
		}
	}

	return -1;
}

static uint8_t * read_dir(irmxfs_ctx * ctx, int32_t n, int32_t * size)
{
	if( !fnode_valid(ctx, n) || fnode_type(ctx, n) != FT_DIR )
		return NULL;

	return read_file(ctx, n, -1, size);
}

// Resolve a path : parent directory fnode and last path element (file), or
// directory fnode (want_dir).
static int resolve_path(irmxfs_ctx * ctx, const char * path, int want_dir, int32_t * dir_fnode, const char ** last, int * last_len)
{
	uint8_t * dir;
	const char * p;
	const char * next;
	int len,index;
	int32_t n,size,parent;

	n = ctx->root;

	p = path;
	while( *p == '/' || *p == '\\' )
		p++;

	while( *p )
	{
		next = p;
		while( *next && *next != '/' && *next != '\\' )
			next++;

		len = (int)( next - p );

		while( *next == '/' || *next == '\\' )
			next++;

		if( !*next && !want_dir )
		{
			// Last element : file name
			*dir_fnode = n;
			if(last)
				*last = p;
			if(last_len)
				*last_len = len;
			return 1;
		}

		dir = read_dir(ctx, n, &size);
		if( !dir )
			return 0;

		index = find_entry(ctx, dir, size, p, len, 1);
		if( index < 0 )
		{
			free(dir);
			return 0;
		}

		parent = n;
		n = get16(&dir[index * DIR_ENTRY_SIZE]);

		free(dir);

		if( fnode_type(ctx, n) != FT_DIR || n == parent || (int32_t)get16(&fnode_ptr(ctx, n)[FN_PARENT]) != parent )
			return 0;

		p = next;
	}

	if( !want_dir )
		return 0;

	*dir_fnode = n;
	if(last)
		*last = NULL;

	return 1;
}

// Add an entry to a directory (free entry or new entry at the end).
static int add_entry(irmxfs_ctx * ctx, int32_t dir_n, const char * name, int32_t n)
{
	uint8_t * dir;
	uint8_t * fn;
	uint8_t entry[DIR_ENTRY_SIZE];
	irmx_ext * ext;
	int n_ext,max_ext,i;
	int32_t size,pos;
	uint32_t capacity;

	dir = read_dir(ctx, dir_n, &size);
	if( !dir )
		return 0;

	memset(entry, 0, sizeof(entry));
	set16(entry, n);
	memcpy(&entry[2], name, strlen(name) > DIR_NAME_LEN ? DIR_NAME_LEN : strlen(name));

	pos = -1;
	for(i=0;i<size / DIR_ENTRY_SIZE;i++)
	{
		if( !get16(&dir[i * DIR_ENTRY_SIZE]) )
		{
			pos = i * DIR_ENTRY_SIZE;
			break;
		}
	}

	free(dir);

	fn = fnode_ptr(ctx, dir_n);

	if( pos < 0 )
	{
		pos = size - ( size % DIR_ENTRY_SIZE );

		if( !get_extents(ctx, fn, &ext, &n_ext, NULL, NULL) )
			return 0;

		capacity = extents_blocks(ext, n_ext) * ctx->gran;

		if( (uint32_t)pos + DIR_ENTRY_SIZE > capacity )
		{
			// One more block
			max_ext = n_ext;
			free_indirect_blocks(ctx, fn);

			if( !alloc_blocks(ctx, 1, &ext, &n_ext, &max_ext) || !set_layout(ctx, dir_n, ext, n_ext) )
			{
				free(ext);
				return 0;
			}

			memset(&ctx->vol[ext[n_ext - 1].block * ctx->gran + ( ext[n_ext - 1].nb - 1 ) * ctx->gran], 0, ctx->gran);
			mark_dirty(ctx, ext[n_ext - 1].block * ctx->gran + ( ext[n_ext - 1].nb - 1 ) * ctx->gran, ctx->gran);
		}

		free(ext);

		set32(&fn[FN_TOTAL_SIZE], pos + DIR_ENTRY_SIZE);
	}

	if( !write_file_data(ctx, dir_n, pos, entry, DIR_ENTRY_SIZE) )
		return 0;

	touch_fnode(ctx, dir_n);

	return 1;
}

// Remove a directory entry (the name is kept, the fnode is set to 0).
static int remove_entry(irmxfs_ctx * ctx, int32_t dir_n, int index)
{
	uint8_t zero[2];

	zero[0] = 0;
	zero[1] = 0;

	if( !write_file_data(ctx, dir_n, index * DIR_ENTRY_SIZE, zero, 2) )
		return 0;

	touch_fnode(ctx, dir_n);

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// File storage
///////////////////////////////////////////////////////////////////////////////

static int store_file(HXCFE_FSMNG * fsmng, irmxfs_ctx * ctx, irmxfs_file * file)
{
	uint8_t * dir;
	irmx_ext * ext;
	int n_ext,max_ext,index,i;
	int32_t size,n;
	uint32_t nb,pos,len;
	uint8_t * fn;

	dir = read_dir(ctx, file->dir_fnode, &size);
	if( !dir )
		return 0;

	// Replace an existing file
	index = find_entry(ctx, dir, size, file->name, strlen(file->name), 0);
	if( index >= 0 )
	{
		n = get16(&dir[index * DIR_ENTRY_SIZE]);
		if( !entry_visible(ctx, &dir[index * DIR_ENTRY_SIZE]) || fnode_type(ctx, n) != FT_DATA )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : %s : not a data file !",file->name);
			free(dir);
			return 0;
		}

		if( !free_file(ctx, n) || !remove_entry(ctx, file->dir_fnode, index) )
		{
			free(dir);
			rollback(ctx);
			return 0;
		}
	}

	free(dir);

	n = alloc_fnode(ctx);
	if( n < 0 )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : No free fnode !");
		rollback(ctx);
		return 0;
	}

	init_fnode(ctx, n, FT_DATA, file->dir_fnode);

	nb = ( file->size + ctx->gran - 1 ) / ctx->gran;

	ext = NULL;
	n_ext = 0;
	max_ext = 0;

	if( !alloc_blocks(ctx, nb, &ext, &n_ext, &max_ext) || !set_layout(ctx, n, ext, n_ext) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : Not enough space on the disk !");
		free(ext);
		rollback(ctx);
		return 0;
	}

	// File data
	pos = 0;
	for(i=0;i<n_ext;i++)
	{
		len = ext[i].nb * ctx->gran;

		memset(&ctx->vol[ext[i].block * ctx->gran], 0, len);

		if( pos < (uint32_t)file->size )
			memcpy(&ctx->vol[ext[i].block * ctx->gran], &file->buffer[pos], ( pos + len > (uint32_t)file->size ) ? file->size - pos : len);

		mark_dirty(ctx, ext[i].block * ctx->gran, len);

		pos += len;
	}

	free(ext);

	fn = fnode_ptr(ctx, n);
	set32(&fn[FN_TOTAL_SIZE], file->size);
	fnode_dirty(ctx, n);

	if( !add_entry(ctx, file->dir_fnode, file->name, n) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : Can't add the directory entry !");
		rollback(ctx);
		return 0;
	}

	if( !commit(ctx) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : Write error !");
		return 0;
	}

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Volume format (used by the loader)
///////////////////////////////////////////////////////////////////////////////

int32_t irmx86fs_volume_size(const irmx86_geometry * geo)
{
	return ( geo->t0_sectors * geo->t0_sector_size ) +
		( ( ( geo->cylinders * geo->sides ) - 1 ) * geo->sectors * geo->sector_size );
}

static void format_fnode(uint8_t * fn, int flags, int type, int owner, int acc, int acc_id, uint32_t t, int32_t parent)
{
	set16(&fn[FN_FLAGS], flags);
	fn[FN_TYPE] = (uint8_t)type;
	fn[FN_GRAN] = 1;
	set16(&fn[FN_OWNER], owner);
	set32(&fn[FN_CR_TIME], t);
	set32(&fn[FN_ACCESS_TIME], t);
	set32(&fn[FN_MOD_TIME], t);
	set16(&fn[FN_ID_COUNT], 1);
	fn[FN_ACCESSOR] = (uint8_t)acc;
	set16(&fn[FN_ACCESSOR + 1], acc_id);
	set16(&fn[FN_PARENT], parent);
}

static void format_file(uint8_t * fn, int gran, uint32_t first, uint32_t nb, uint32_t size)
{
	set32(&fn[FN_TOTAL_SIZE], size);
	set32(&fn[FN_TOTAL_BLKS], nb);
	set32(&fn[FN_THIS_SIZE], nb * gran);

	if(nb)
	{
		set16(&fn[FN_PTR], nb);
		set24(&fn[FN_PTR + 2], first);
	}
}

// iRMX 86 R6.0 style volume : R?VOLUMELABEL (fnode 5) at the start of the
// volume, fnode file, maps and root directory (fnode 6) in the middle.
int irmx86fs_format(uint8_t * image, const irmx86_geometry * geo, const char * label)
{
	int32_t vsize,gran,nb_blocks,nb_fnodes,fnode_size,root;
	int32_t lbl_blocks,fnode_blocks,map_size,map_blocks,fmap_size,fmap_blocks,sys_blocks,start;
	int32_t fnode_file,spacemap,fnodemap,badmap,rootdir,i;
	uint8_t * lbl;
	uint8_t * iso;
	uint8_t * fn;
	uint8_t * p;
	uint32_t t;
	char tmp[8];
	static const char * sysnames[]={ "R?SPACEMAP", "R?FNODEMAP", "R?BADBLOCKMAP", "R?VOLUMELABEL" };
	static const int sysfnodes[]={ FNODE_SPACEMAP, FNODE_FNODEMAP, FNODE_BADBLOCK, FNODE_VOLLABEL };

	vsize = irmx86fs_volume_size(geo);
	gran = geo->gran;
	nb_blocks = vsize / gran;
	nb_fnodes = geo->nb_fnodes;
	fnode_size = 90;
	root = 6;

	lbl_blocks = ( IRMX_BOOT_AREA_SIZE + gran - 1 ) / gran;
	fnode_blocks = ( ( nb_fnodes * fnode_size ) + gran - 1 ) / gran;
	map_size = ( nb_blocks + 7 ) / 8;
	map_blocks = ( map_size + gran - 1 ) / gran;
	fmap_size = ( nb_fnodes + 7 ) / 8;
	fmap_blocks = ( fmap_size + gran - 1 ) / gran;

	sys_blocks = fnode_blocks + map_blocks + fmap_blocks + map_blocks + 1;

	if( nb_fnodes <= root || fnode_blocks > 0xFFFF || lbl_blocks + sys_blocks > nb_blocks )
		return 0;

	// System files in the middle of the volume
	start = ( nb_blocks - sys_blocks ) / 2;
	if( start < lbl_blocks )
		start = lbl_blocks;

	fnode_file = start;
	spacemap = fnode_file + fnode_blocks;
	fnodemap = spacemap + map_blocks;
	badmap = fnodemap + fmap_blocks;
	rootdir = badmap + map_blocks;

	memset(image, 0, vsize);

	t = irmx_time();

	// iRMX volume label
	lbl = &image[IRMX_LABEL_OFS];
	for(i=0;i<10 && label && label[i];i++)
		lbl[LBL_NAME + i] = (uint8_t)label[i];

	lbl[LBL_FLAGS] = geo->label_flags;
	lbl[LBL_DRIVER] = 4;
	set16(&lbl[LBL_GRAN], gran);
	set32(&lbl[LBL_SIZE], vsize);
	set16(&lbl[LBL_MAX_FNODE], nb_fnodes);
	set32(&lbl[LBL_FNODE_START], fnode_file * gran);
	set16(&lbl[LBL_FNODE_SIZE], fnode_size);
	set16(&lbl[LBL_ROOT], root);
	set16(&lbl[LBL_DEV_GRAN], geo->sector_size);
	set16(&lbl[LBL_INTERLEAVE], geo->interleave);
	memcpy(&lbl[LBL_VERSION], geo->version, strlen(geo->version) > 12 ? 12 : strlen(geo->version));
	memcpy(&lbl[LBL_DEVICE_INFO], geo->device_info, sizeof(geo->device_info));

	// ISO volume label
	iso = &image[IRMX_ISO_LABEL_OFS];
	memset(iso, ' ', 128);
	memcpy(iso, "VOL1", 4);
	iso[10] = 'N';
	iso[71] = ( geo->sides == 2 ) ? '2' : '1';
	snprintf(tmp, sizeof(tmp), "%02d", geo->interleave % 100);
	iso[76] = tmp[0];
	iso[77] = tmp[1];
	iso[79] = '1';

	// Fnodes
	fn = &image[fnode_file * gran];

	format_fnode(&fn[FNODE_FNODEFILE * fnode_size], FL_ALLOCATED | FL_PRIMARY, FT_FNODE, WORLD_ID, 0x00, WORLD_ID, t, root);
	format_file(&fn[FNODE_FNODEFILE * fnode_size], gran, fnode_file, fnode_blocks, nb_fnodes * fnode_size);

	format_fnode(&fn[FNODE_SPACEMAP * fnode_size], FL_ALLOCATED | FL_PRIMARY, FT_VOLMAP, WORLD_ID, 0x02, WORLD_ID, t, root);
	format_file(&fn[FNODE_SPACEMAP * fnode_size], gran, spacemap, map_blocks, map_size);

	format_fnode(&fn[FNODE_FNODEMAP * fnode_size], FL_ALLOCATED | FL_PRIMARY, FT_FNODEMAP, WORLD_ID, 0x02, WORLD_ID, t, root);
	format_file(&fn[FNODE_FNODEMAP * fnode_size], gran, fnodemap, fmap_blocks, fmap_size);

	format_fnode(&fn[FNODE_ACCOUNT * fnode_size], FL_ALLOCATED | FL_PRIMARY, FT_ACCOUNT, 0, 0x00, 0, t, root);

	format_fnode(&fn[FNODE_BADBLOCK * fnode_size], FL_ALLOCATED | FL_PRIMARY, FT_BADBLOCK, WORLD_ID, 0x02, WORLD_ID, t, root);
	format_file(&fn[FNODE_BADBLOCK * fnode_size], gran, badmap, map_blocks, map_size);

	format_fnode(&fn[FNODE_VOLLABEL * fnode_size], FL_ALLOCATED | FL_PRIMARY, FT_VOLLABEL, WORLD_ID, 0x02, WORLD_ID, t, root);
	format_file(&fn[FNODE_VOLLABEL * fnode_size], gran, 0, lbl_blocks, IRMX_BOOT_AREA_SIZE);

	format_fnode(&fn[root * fnode_size], FL_ALLOCATED | FL_PRIMARY | FL_MODIFIED, FT_DIR, WORLD_ID, 0x0F, WORLD_ID, t, root);
	format_file(&fn[root * fnode_size], gran, rootdir, 1, 4 * DIR_ENTRY_SIZE);

	// Free space map (1 : free block)
	p = &image[spacemap * gran];
	for(i=0;i<nb_blocks;i++)
	{
		if( i >= lbl_blocks && ( i < fnode_file || i >= rootdir + 1 ) )
			p[i >> 3] |= (uint8_t)( 1 << ( i & 7 ) );
	}

	// Free fnodes map (1 : free fnode)
	p = &image[fnodemap * gran];
	for(i=root+1;i<nb_fnodes;i++)
		p[i >> 3] |= (uint8_t)( 1 << ( i & 7 ) );

	// Root directory : system files entries
	p = &image[rootdir * gran];
	for(i=0;i<4;i++)
	{
		set16(&p[i * DIR_ENTRY_SIZE], sysfnodes[i]);
		memcpy(&p[(i * DIR_ENTRY_SIZE) + 2], sysnames[i], strlen(sysnames[i]));
	}

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// File system manager interface
///////////////////////////////////////////////////////////////////////////////

void init_irmx86(HXCFE_FSMNG * fsmng)
{
}

int32_t irmx86_umountImage(HXCFE_FSMNG * fsmng);
int32_t irmx86_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle);
int32_t irmx86_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle);

// Sectors of a track : count, size (all the same) and first ID (contiguous IDs).
static int track_geometry(HXCFE * hxcfe, HXCFE_SECTORACCESS * ss, int32_t track, int32_t side, int32_t encoding, int32_t * nbsec, int32_t * secsize, int32_t * firstid)
{
	HXCFE_SECTCFG ** sca;
	uint8_t ids[256];
	int32_t nb,i,id,size,minid,maxid,cnt,ok;

	nb = 0;
	sca = hxcfe_getAllTrackSectors(ss, track, side, encoding, &nb);
	if(!sca)
		return 0;

	memset(ids, 0, sizeof(ids));
	ok = 1;
	size = -1;
	minid = 256;
	maxid = -1;
	cnt = 0;

	for(i=0;i<nb;i++)
	{
		id = hxcfe_getSectorConfigSectorID(hxcfe, sca[i]) & 0xFF;

		if( size < 0 )
			size = hxcfe_getSectorConfigSectorSize(hxcfe, sca[i]);
		else if( size != hxcfe_getSectorConfigSectorSize(hxcfe, sca[i]) )
			ok = 0;

		if( !ids[id] )
		{
			ids[id] = 1;
			cnt++;
		}

		if( id < minid )
			minid = id;

		if( id > maxid )
			maxid = id;

		hxcfe_freeSectorConfig(ss, sca[i]);
	}

	free(sca);

	if( !ok || !cnt || cnt != ( maxid - minid ) + 1 || size < 128 || size > 4096 )
		return 0;

	*nbsec = cnt;
	*secsize = size;
	*firstid = minid;

	return 1;
}

static void free_ctx(irmxfs_ctx * ctx)
{
	if(ctx)
	{
		if(ctx->ss)
			hxcfe_deinitSectorAccess(ctx->ss);

		free(ctx->vol);
		free(ctx->dirty);
		free(ctx->spacemap);
		free(ctx->fnodemap);
		free(ctx);
	}
}

int32_t irmx86_mountImage(HXCFE_FSMNG * fsmng, HXCFE_FLOPPY *floppy)
{
	irmxfs_ctx * ctx;
	uint8_t * lbl;
	uint8_t * fn;
	int32_t i,n,s,id,capacity,errors,tracks;

	if(!floppy || !fsmng)
		return HXCFE_BADPARAMETER;

	if(fsmng->internal)
		irmx86_umountImage(fsmng);

	ctx = calloc(1, sizeof(irmxfs_ctx));
	if(!ctx)
		return HXCFE_INTERNALERROR;

	ctx->ss = hxcfe_initSectorAccess(fsmng->hxcfe, floppy);
	if(!ctx->ss)
	{
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	hxcfe_setSectorAccessFlags(ctx->ss, SECTORACCESS_IGNORE_SIDE_ID);

	tracks = floppy->floppyNumberOfTrack;

	// Track 0 side 0 : FM or MFM sectors
	ctx->t0_enc = ISOIBM_FM_ENCODING;
	if( !track_geometry(fsmng->hxcfe, ctx->ss, 0, 0, ctx->t0_enc, &ctx->t0_nbsec, &ctx->t0_secsize, &ctx->t0_firstid) )
	{
		ctx->t0_enc = ISOIBM_MFM_ENCODING;
		if( !track_geometry(fsmng->hxcfe, ctx->ss, 0, 0, ctx->t0_enc, &ctx->t0_nbsec, &ctx->t0_secsize, &ctx->t0_firstid) )
			goto not_irmx;
	}

	// Other tracks : MFM or FM sectors
	ctx->sides = 1;
	if( tracks > 1 )
	{
		ctx->enc = ISOIBM_MFM_ENCODING;
		if( !track_geometry(fsmng->hxcfe, ctx->ss, 1, 0, ctx->enc, &ctx->nbsec, &ctx->secsize, &ctx->firstid) )
		{
			ctx->enc = ISOIBM_FM_ENCODING;
			if( !track_geometry(fsmng->hxcfe, ctx->ss, 1, 0, ctx->enc, &ctx->nbsec, &ctx->secsize, &ctx->firstid) )
				goto not_irmx;
		}

		if( floppy->floppyNumberOfSide >= 2 &&
			track_geometry(fsmng->hxcfe, ctx->ss, 1, 1, ctx->enc, &n, &s, &id) &&
			n == ctx->nbsec && s == ctx->secsize && id == ctx->firstid )
		{
			ctx->sides = 2;
		}
	}
	else
	{
		ctx->enc = ctx->t0_enc;
		ctx->nbsec = ctx->t0_nbsec;
		ctx->secsize = ctx->t0_secsize;
		ctx->firstid = ctx->t0_firstid;
	}

	ctx->t0_size = ctx->t0_nbsec * ctx->t0_secsize;

	capacity = ctx->t0_size + ( ( ( tracks * ctx->sides ) - 1 ) * ctx->nbsec * ctx->secsize );
	if( capacity < 1024 )
		goto not_irmx;

	ctx->vsize = capacity;
	ctx->nb_sectors = ctx->t0_nbsec + ( ( ( tracks * ctx->sides ) - 1 ) * ctx->nbsec );

	ctx->vol = calloc(1, capacity);
	ctx->dirty = calloc(1, ctx->nb_sectors);
	if( !ctx->vol || !ctx->dirty )
		goto not_irmx;

	// Volume labels
	for(i=0;i<=offset_sector(ctx, 1023);i++)
	{
		if( !access_sector(ctx, i, 0) )
			goto not_irmx;
	}

	lbl = &ctx->vol[IRMX_LABEL_OFS];

	ctx->gran = get16(&lbl[LBL_GRAN]);
	ctx->vsize = get32(&lbl[LBL_SIZE]);
	ctx->max_fnode = get16(&lbl[LBL_MAX_FNODE]);
	ctx->fnode_start = get32(&lbl[LBL_FNODE_START]);
	ctx->fnode_size = get16(&lbl[LBL_FNODE_SIZE]);
	ctx->root = get16(&lbl[LBL_ROOT]);

	if( memcmp(&ctx->vol[IRMX_ISO_LABEL_OFS], "VOL1", 4) || ctx->vol[IRMX_ISO_LABEL_OFS + 10] != 'N' ||
		lbl[LBL_DRIVER] != 4 ||
		ctx->gran < 128 || ctx->gran > 16384 || ( ctx->gran & ( ctx->gran - 1 ) ) ||
		ctx->vsize < 4096 || ctx->vsize > (uint32_t)capacity ||
		ctx->fnode_size < FN_MIN_SIZE || ctx->max_fnode <= FNODE_BADBLOCK ||
		ctx->root <= FNODE_BADBLOCK || ctx->root >= ctx->max_fnode ||
		ctx->fnode_start % ctx->gran ||
		ctx->fnode_start + ( (uint32_t)ctx->max_fnode * ctx->fnode_size ) > ctx->vsize )
	{
		goto not_irmx;
	}

	ctx->nb_blocks = ctx->vsize / ctx->gran;
	ctx->nb_sectors = offset_sector(ctx, ctx->vsize - 1) + 1;

	// Whole volume
	errors = 0;
	for(i=offset_sector(ctx, 1023) + 1;i<ctx->nb_sectors;i++)
	{
		if( !access_sector(ctx, i, 0) )
			errors++;
	}

	if(errors)
		fsmng->hxcfe->hxc_printf(MSG_WARNING,"IRMX86FS : %d sector(s) read error(s) !",errors);

	// System files
	fn = fnode_ptr(ctx, FNODE_FNODEFILE);
	if( !( get16(&fn[FN_FLAGS]) & FL_ALLOCATED ) || fn[FN_TYPE] != FT_FNODE ||
		!fnode_valid(ctx, FNODE_SPACEMAP) || fnode_type(ctx, FNODE_SPACEMAP) != FT_VOLMAP ||
		!fnode_valid(ctx, FNODE_FNODEMAP) || fnode_type(ctx, FNODE_FNODEMAP) != FT_FNODEMAP ||
		!fnode_valid(ctx, ctx->root) || fnode_type(ctx, ctx->root) != FT_DIR )
	{
		goto not_irmx;
	}

	ctx->spacemap_size = ( ctx->nb_blocks + 7 ) / 8;
	ctx->fnodemap_size = ( ctx->max_fnode + 7 ) / 8;

	if( !load_maps(ctx) )
		goto not_irmx;

	// The handle tables are shared with the other file systems managers
	// (and may have been filled by a previous mount attempt) : reset them.
	memset(fsmng->handletable,0,sizeof(fsmng->handletable));
	memset(fsmng->dirhandletable,0,sizeof(fsmng->dirhandletable));

	fsmng->fp = floppy;
	fsmng->trackperdisk = tracks;
	fsmng->sidepertrack = ctx->sides;
	fsmng->sectorpertrack = ctx->nbsec;
	fsmng->sectorsize = ctx->secsize;
	fsmng->internal = ctx;

	fsmng->hxcfe->hxc_printf(MSG_INFO_1,"IRMX86FS : iRMX 86 volume \"%.10s\" mounted (%d blocks of %d bytes, %d free, %d fnodes)",
		(char*)&lbl[LBL_NAME],ctx->nb_blocks,ctx->gran,count_free_blocks(ctx),ctx->max_fnode);

	return HXCFE_NOERROR;

not_irmx:
	fsmng->hxcfe->hxc_printf(MSG_DEBUG,"IRMX86FS : No iRMX 86 file system found");
	free_ctx(ctx);

	return HXCFE_INTERNALERROR;
}

int32_t irmx86_umountImage(HXCFE_FSMNG * fsmng)
{
	irmxfs_ctx * ctx;
	int i;

	ctx = get_ctx(fsmng);
	if(ctx)
	{
		// Flush and close all the remaining handles.
		for(i=0;i<IRMX_MAX_HANDLES;i++)
		{
			if(fsmng->handletable[i])
				irmx86_closeFile(fsmng, i + 1);

			if(fsmng->dirhandletable[i])
				irmx86_closeDir(fsmng, i + 1);
		}

		free_ctx(ctx);
		fsmng->internal = 0;
	}

	return HXCFE_NOERROR;
}

int32_t irmx86_getFreeSpace(HXCFE_FSMNG * fsmng)
{
	irmxfs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return count_free_blocks(ctx) * ctx->gran;
}

int32_t irmx86_getTotalSpace(HXCFE_FSMNG * fsmng)
{
	irmxfs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return ctx->nb_blocks * ctx->gran;
}

int32_t irmx86_openDir(HXCFE_FSMNG * fsmng, char * path)
{
	irmxfs_ctx * ctx;
	irmxfs_dir * dir;
	int32_t i,n;

	ctx = get_ctx(fsmng);
	if( !ctx || !path )
		return HXCFE_ACCESSERROR;

	if( !resolve_path(ctx, path, 1, &n, NULL, NULL) )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < IRMX_MAX_HANDLES && fsmng->dirhandletable[i] )
	{
		i++;
	}

	if( i == IRMX_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = calloc(1, sizeof(irmxfs_dir));
	if(!dir)
		return HXCFE_ACCESSERROR;

	dir->fnode = n;
	dir->data = read_dir(ctx, n, &dir->size);
	if( !dir->data )
	{
		free(dir);
		return HXCFE_ACCESSERROR;
	}

	fsmng->dirhandletable[i] = dir;

	return i + 1;
}

int32_t irmx86_readDir(HXCFE_FSMNG * fsmng,int32_t dirhandle,HXCFE_FSENTRY * dirent)
{
	irmxfs_ctx * ctx;
	irmxfs_dir * dir;
	uint8_t * e;
	uint8_t * fn;

	ctx = get_ctx(fsmng);

	if( !ctx || !dirent || dirhandle <= 0 || dirhandle > IRMX_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = (irmxfs_dir *)fsmng->dirhandletable[dirhandle-1];
	if(!dir)
		return HXCFE_ACCESSERROR;

	while( dir->index < dir->size / DIR_ENTRY_SIZE )
	{
		e = &dir->data[dir->index * DIR_ENTRY_SIZE];
		dir->index++;

		if( !entry_visible(ctx, e) )
			continue;

		fn = fnode_ptr(ctx, get16(e));

		// Sub directory : must be a child of this directory (no loop).
		if( fn[FN_TYPE] == FT_DIR && ( get16(e) == dir->fnode || (int32_t)get16(&fn[FN_PARENT]) != dir->fnode ) )
			continue;

		memset(dirent, 0, sizeof(HXCFE_FSENTRY));
		entry_hostname(e, dirent->entryname);

		if( fn[FN_TYPE] == FT_DIR )
		{
			dirent->isdir = 1;
			dirent->size = 0;
		}
		else
		{
			dirent->isdir = 0;
			dirent->size = file_size(ctx, fn);
		}

		dirent->flags = 0;

		return HXCFE_VALIDFILE;
	}

	return HXCFE_NOERROR;
}

int32_t irmx86_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle)
{
	irmxfs_dir * dir;

	if( dirhandle > 0 && dirhandle <= IRMX_MAX_HANDLES )
	{
		dir = (irmxfs_dir *)fsmng->dirhandletable[dirhandle-1];
		if(dir)
		{
			free(dir->data);
			free(dir);
			fsmng->dirhandletable[dirhandle-1] = 0;
			return HXCFE_NOERROR;
		}
	}

	return HXCFE_ACCESSERROR;
}

static irmxfs_file * get_file(HXCFE_FSMNG * fsmng, int32_t filehandle)
{
	if( !fsmng || filehandle <= 0 || filehandle > IRMX_MAX_HANDLES )
		return NULL;

	return (irmxfs_file *)fsmng->handletable[filehandle-1];
}

static int32_t alloc_file_handle(HXCFE_FSMNG * fsmng, char * filename, int write_mode)
{
	irmxfs_ctx * ctx;
	irmxfs_file * file;
	uint8_t * dir;
	const char * last;
	int32_t i,index,n,size;
	int len;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	if( !resolve_path(ctx, filename, 0, &n, &last, &len) || !last || !len )
		return HXCFE_ACCESSERROR;

	dir = read_dir(ctx, n, &size);
	if( !dir )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < IRMX_MAX_HANDLES && fsmng->handletable[i] )
	{
		i++;
	}

	if( i == IRMX_MAX_HANDLES )
	{
		free(dir);
		return HXCFE_ACCESSERROR;
	}

	file = calloc(1, sizeof(irmxfs_file));
	if(!file)
	{
		free(dir);
		return HXCFE_ACCESSERROR;
	}

	file->dir_fnode = n;
	file->write_mode = write_mode;

	if(!write_mode)
	{
		index = find_entry(ctx, dir, size, last, len, 1);
		if( index < 0 || fnode_type(ctx, get16(&dir[index * DIR_ENTRY_SIZE])) != FT_DATA )
		{
			free(dir);
			free(file);
			return HXCFE_ACCESSERROR;
		}

		file->buffer = read_file(ctx, get16(&dir[index * DIR_ENTRY_SIZE]), -1, &file->size);
		if( !file->buffer )
		{
			free(dir);
			free(file);
			return HXCFE_ACCESSERROR;
		}

		file->buffer_size = file->size;
	}
	else
	{
		irmx_name(last, len, file->name);

		// A directory with this name ?
		index = find_entry(ctx, dir, size, file->name, strlen(file->name), 0);
		if( index >= 0 && ( !entry_visible(ctx, &dir[index * DIR_ENTRY_SIZE]) || fnode_type(ctx, get16(&dir[index * DIR_ENTRY_SIZE])) != FT_DATA ) )
		{
			free(dir);
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}

	free(dir);

	fsmng->handletable[i] = file;

	return i + 1;
}

int32_t irmx86_openFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 0);
}

int32_t irmx86_createFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 1);
}

int32_t irmx86_writeFile(HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	irmxfs_ctx * ctx;
	irmxfs_file * file;
	int32_t max_size,new_size;
	uint8_t * new_buffer;

	ctx = get_ctx(fsmng);
	file = get_file(fsmng, filehandle);

	if( !ctx || !file || !file->write_mode || !buffer || size < 0 )
		return HXCFE_ACCESSERROR;

	max_size = ctx->nb_blocks * ctx->gran;
	if( max_size > IRMX_MAX_FILE_SIZE )
		max_size = IRMX_MAX_FILE_SIZE;

	if( file->pos >= max_size )
		return 0;

	if( file->pos + size > max_size )
		size = max_size - file->pos;

	new_size = file->pos + size;

	if( new_size > file->buffer_size )
	{
		new_buffer = realloc(file->buffer, new_size);
		if(!new_buffer)
			return HXCFE_ACCESSERROR;

		memset(&new_buffer[file->buffer_size], 0, new_size - file->buffer_size);

		file->buffer = new_buffer;
		file->buffer_size = new_size;
	}

	if(size)
		memcpy(&file->buffer[file->pos], buffer, size);

	file->pos += size;
	if( file->pos > file->size )
		file->size = file->pos;

	return size;
}

int32_t irmx86_readFile( HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	irmxfs_file * file;

	file = get_file(fsmng, filehandle);

	if( !file || !buffer || size < 0 )
		return HXCFE_ACCESSERROR;

	if( file->pos >= file->size )
		return 0;

	if( file->pos + size > file->size )
		size = file->size - file->pos;

	memcpy(buffer, &file->buffer[file->pos], size);

	file->pos += size;

	return size;
}

// Remove a file or an empty directory.
static int32_t remove_object(HXCFE_FSMNG * fsmng, char * path, int type)
{
	irmxfs_ctx * ctx;
	uint8_t * dir;
	uint8_t * subdir;
	const char * last;
	int32_t dir_n,n,size,subsize,i;
	int index,len;

	ctx = get_ctx(fsmng);
	if( !ctx || !path )
		return HXCFE_ACCESSERROR;

	if( !resolve_path(ctx, path, 0, &dir_n, &last, &len) || !last )
		return HXCFE_ACCESSERROR;

	dir = read_dir(ctx, dir_n, &size);
	if( !dir )
		return HXCFE_ACCESSERROR;

	index = find_entry(ctx, dir, size, last, len, 1);
	if( index < 0 )
	{
		free(dir);
		return HXCFE_ACCESSERROR;
	}

	n = get16(&dir[index * DIR_ENTRY_SIZE]);

	free(dir);

	if( fnode_type(ctx, n) != type || n == ctx->root )
		return HXCFE_ACCESSERROR;

	if( type == FT_DIR )
	{
		subdir = read_dir(ctx, n, &subsize);
		if( !subdir )
			return HXCFE_ACCESSERROR;

		for(i=0;i<subsize / DIR_ENTRY_SIZE;i++)
		{
			if( get16(&subdir[i * DIR_ENTRY_SIZE]) )
			{
				free(subdir);
				fsmng->hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : Directory not empty !");
				return HXCFE_ACCESSERROR;
			}
		}

		free(subdir);
	}

	if( !free_file(ctx, n) || !remove_entry(ctx, dir_n, index) )
	{
		rollback(ctx);
		return HXCFE_ACCESSERROR;
	}

	if( !commit(ctx) )
		return HXCFE_ACCESSERROR;

	return HXCFE_NOERROR;
}

int32_t irmx86_deleteFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return remove_object(fsmng, filename, FT_DATA);
}

int32_t irmx86_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	irmxfs_ctx * ctx;
	irmxfs_file * file;
	int32_t ret;

	ctx = get_ctx(fsmng);
	file = get_file(fsmng, filehandle);

	if( !file )
		return HXCFE_ACCESSERROR;

	ret = HXCFE_NOERROR;

	if( file->write_mode )
	{
		if( !ctx || !store_file(fsmng, ctx, file) )
			ret = HXCFE_ACCESSERROR;
	}

	free(file->buffer);
	free(file);

	fsmng->handletable[filehandle-1] = 0;

	return ret;
}

int32_t irmx86_createDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	irmxfs_ctx * ctx;
	uint8_t * dir;
	const char * last;
	char name[DIR_NAME_LEN + 1];
	int32_t dir_n,n,size;
	int len;

	ctx = get_ctx(fsmng);
	if( !ctx || !foldername )
		return HXCFE_ACCESSERROR;

	if( !resolve_path(ctx, foldername, 0, &dir_n, &last, &len) || !last || len < 1 )
		return HXCFE_ACCESSERROR;

	dir = read_dir(ctx, dir_n, &size);
	if( !dir )
		return HXCFE_ACCESSERROR;

	irmx_name(last, len, name);

	if( find_entry(ctx, dir, size, name, strlen(name), 0) >= 0 )
	{
		free(dir);
		return HXCFE_ACCESSERROR;
	}

	free(dir);

	n = alloc_fnode(ctx);
	if( n < 0 )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : No free fnode !");
		rollback(ctx);
		return HXCFE_ACCESSERROR;
	}

	// Empty directory : no block
	init_fnode(ctx, n, FT_DIR, dir_n);

	if( !add_entry(ctx, dir_n, name, n) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : Can't add the directory entry !");
		rollback(ctx);
		return HXCFE_ACCESSERROR;
	}

	if( !commit(ctx) )
		return HXCFE_ACCESSERROR;

	return HXCFE_NOERROR;
}

int32_t irmx86_removeDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	char * path;
	int32_t ret;

	if( !foldername )
		return HXCFE_ACCESSERROR;

	path = strdup(foldername);
	if( !path )
		return HXCFE_ACCESSERROR;

	while( strlen(path) && ( path[strlen(path) - 1] == '/' || path[strlen(path) - 1] == '\\' ) )
		path[strlen(path) - 1] = 0;

	ret = remove_object(fsmng, path, FT_DIR);

	free(path);

	return ret;
}

int32_t irmx86_ftell( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	irmxfs_file * file;

	file = get_file(fsmng, filehandle);
	if(!file)
		return HXCFE_ACCESSERROR;

	return file->pos;
}

int32_t irmx86_fseek( HXCFE_FSMNG * fsmng,int32_t filehandle,int32_t offset,int32_t origin)
{
	irmxfs_file * file;
	int32_t newpos;

	file = get_file(fsmng, filehandle);
	if(!file)
		return HXCFE_ACCESSERROR;

	switch(origin)
	{
		case SEEK_SET:
			newpos = offset;
		break;
		case SEEK_CUR:
			newpos = file->pos + offset;
		break;
		case SEEK_END:
			newpos = file->size + offset;
		break;
		default:
			return HXCFE_ACCESSERROR;
	}

	if( newpos < 0 )
		return HXCFE_ACCESSERROR;

	if( !file->write_mode && newpos > file->size )
		newpos = file->size;

	file->pos = newpos;

	return HXCFE_NOERROR;
}

int irmx86_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue)
{
	static const char fs_plug_id[] = "FS_IRMX86";
	static const char fs_plug_desc[] = "Intel iRMX 86 named volume";

	fs_plugins_ptr fs_plug_funcs=
	{
		.fsmng_init              = (fn_fsmng_init)            init_irmx86,

		.fsmng_mountImage        = (fn_fsmng_mountImage)      irmx86_mountImage,
		.fsmng_umountImage       = (fn_fsmng_umountImage)     irmx86_umountImage,

		.fsmng_getFreeSpace      = (fn_fsmng_getFreeSpace)    irmx86_getFreeSpace,
		.fsmng_getTotalSpace     = (fn_fsmng_getTotalSpace)   irmx86_getTotalSpace,
		.fsmng_deleteFile        = (fn_fsmng_deleteFile)      irmx86_deleteFile,

		.fsmng_openFile          = (fn_fsmng_openFile)        irmx86_openFile,
		.fsmng_closeFile         = (fn_fsmng_closeFile)       irmx86_closeFile,

		.fsmng_createFile        = (fn_fsmng_createFile)      irmx86_createFile,
		.fsmng_writeFile         = (fn_fsmng_writeFile)       irmx86_writeFile,
		.fsmng_readFile          = (fn_fsmng_readFile)        irmx86_readFile,
		.fsmng_ftell             = (fn_fsmng_ftell)           irmx86_ftell,
		.fsmng_fseek             = (fn_fsmng_fseek)           irmx86_fseek,
		.fsmng_createDir         = (fn_fsmng_createDir)       irmx86_createDir,
		.fsmng_removeDir         = (fn_fsmng_removeDir)       irmx86_removeDir,
		.fsmng_openDir           = (fn_fsmng_openDir)         irmx86_openDir,
		.fsmng_readDir           = (fn_fsmng_readDir)         irmx86_readDir,
		.fsmng_closeDir          = (fn_fsmng_closeDir)        irmx86_closeDir,

		.fsmng_getplugininfos    = (fn_fsmng_getplugininfos)  irmx86_libGetPluginInfo
	};

	return libGetFSPluginInfo(
			fsmng_ctx,
			infotype,
			returnvalue,
			fs_plug_id,
			fs_plug_desc,
			&fs_plug_funcs
			);
}
