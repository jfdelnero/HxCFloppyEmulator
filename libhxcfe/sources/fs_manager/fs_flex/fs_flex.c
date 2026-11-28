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
// File : fs_flex.c
// Contains: FLEX (6800/6809 TSC FLEX) File system manager functions
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// FLEX disks use 256 bytes sectors addressed by (track, sector) :
//
//  - Sectors are numbered from 1. On double sided disks the side 1 sectors
//    numbering continues the side 0 one (e.g. 1-18 : side 0, 19-36 : side 1).
//  - The track 0 can be single density (FM) while the other tracks are double
//    density (MFM), and can have less sectors than the other tracks.
//  - Each sector starts with a link to the next sector of the chain (track,
//    sector), a 16 bits record number and 252 data bytes.
//  - Track 0 sector 3 : System Information Record (SIR) : volume label, free
//    sectors chain (first/last free sectors, free sectors count), disk
//    geometry (last track number, sectors per track).
//  - Track 0 sector 5 : first directory sector (directory sectors chain).
//    10 entries of 24 bytes per directory sector.
//  - The free sectors are linked in one chain : files are allocated from the
//    head of the free chain, deleted files chains are added at its end.
//
// Files are read and written as-is (252 data bytes per sector, no text
// conversion). There is no folder : all the files are at the root.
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

#include "flex.h"
#include "fs_flex.h"

#define FLEX_MAX_HANDLES        128

// Sector access hints cache
#define HINT_VALID              0x80
#define HINT_SIDE1              0x01
#define HINT_FM                 0x02
#define HINT_ALT_NUMBERING      0x04   // Side 1 sectors numbered from 1

typedef struct flexfs_ctx_
{
	int32_t nb_cylinders;
	int32_t nb_sides;

	int32_t last_track;                 // SIR : last track number
	int32_t last_sector;                // SIR : sectors per track (both sides)

	uint8_t sir[FLEX_SECTOR_SIZE];

	uint8_t hint[256][256];             // [track][sector] physical access hint
	int16_t side0_sectors[256][2];      // [track][encoding] side 0 sectors count, -1 : unknown
}flexfs_ctx;

typedef struct flexfs_file_
{
	char name[8];
	char ext[3];
	int32_t write_mode;

	uint8_t * buffer;
	int32_t size;
	int32_t buffer_size;
	int32_t pos;
}flexfs_file;

typedef struct flexfs_dir_
{
	int32_t track;
	int32_t sector;
	int32_t index;
	int32_t count;
	int32_t end;
}flexfs_dir;

// Directory entry location
typedef struct flexfs_entry_loc_
{
	int32_t track;
	int32_t sector;
	int32_t index;
}flexfs_entry_loc;

///////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////

static flexfs_ctx * get_ctx(HXCFE_FSMNG * fsmng)
{
	if(!fsmng)
		return NULL;

	return (flexfs_ctx *)fsmng->internal;
}

static int32_t get_be16(uint8_t * p)
{
	return ((int32_t)p[0] << 8) | p[1];
}

static void set_be16(uint8_t * p, int32_t value)
{
	p[0] = (uint8_t)((value >> 8) & 0xFF);
	p[1] = (uint8_t)(value & 0xFF);
}

static int32_t total_sectors(flexfs_ctx * ctx)
{
	return (ctx->last_track + 1) * ctx->last_sector;
}

static int valid_ts(flexfs_ctx * ctx, int32_t track, int32_t sector)
{
	return ( track >= 0 && track <= ctx->last_track && sector >= 1 && sector <= ctx->last_sector );
}

///////////////////////////////////////////////////////////////////////////////
// Low level sector access
///////////////////////////////////////////////////////////////////////////////

static int phys_read(HXCFE_FSMNG * fsmng, int32_t track, int32_t side, int32_t id, int fm, uint8_t * buffer)
{
	int32_t fdcstatus;

	fdcstatus = FDC_ACCESS_ERROR;

	if( hxcfe_readSectorFDC(fsmng->fdc,(uint8_t)track,(uint8_t)side,(uint8_t)id,FLEX_SECTOR_SIZE,fm?ISOIBM_FM_ENCODING:ISOIBM_MFM_ENCODING,1,buffer,FLEX_SECTOR_SIZE,&fdcstatus) == 1 && fdcstatus == FDC_NOERROR )
		return 1;

	return 0;
}

// Number of sectors on the side 0 of a track (sectors IDs 1 to n).
static int32_t side0_count(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx, int32_t track, int fm)
{
	int32_t n;
	uint8_t buffer[FLEX_SECTOR_SIZE];

	if( ctx->side0_sectors[track][fm] < 0 )
	{
		n = 0;
		while( n < 255 && phys_read(fsmng, track, 0, n + 1, fm, buffer) )
			n++;

		ctx->side0_sectors[track][fm] = (int16_t)n;
	}

	return ctx->side0_sectors[track][fm];
}

// Find (and cache) the physical location of a logical (track, sector).
static int find_sector(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx, int32_t track, int32_t sector, uint8_t * buffer)
{
	int fm,side;
	int32_t n;

	if( track < 0 || track >= ctx->nb_cylinders || track > 255 || sector < 1 || sector > 255 )
		return 0;

	if( ctx->hint[track][sector] & HINT_VALID )
		return 1;

	for(fm=0;fm<2;fm++)
	{
		for(side=0;side<ctx->nb_sides && side<2;side++)
		{
			if( phys_read(fsmng, track, side, sector, fm, buffer) )
			{
				ctx->hint[track][sector] = HINT_VALID | (side?HINT_SIDE1:0) | (fm?HINT_FM:0);
				return 1;
			}
		}
	}

	// Side 1 sectors numbered from 1 ? (only if the side 1 has a sector 1 : on
	// the other tracks the side 1 numbering continues the side 0 one)
	if( ctx->nb_sides > 1 )
	{
		for(fm=0;fm<2;fm++)
		{
			n = side0_count(fsmng, ctx, track, fm);
			if( n && sector > n && phys_read(fsmng, track, 1, 1, fm, buffer) && phys_read(fsmng, track, 1, sector - n, fm, buffer) )
			{
				ctx->hint[track][sector] = HINT_VALID | HINT_SIDE1 | HINT_ALT_NUMBERING | (fm?HINT_FM:0);
				return 1;
			}
		}
	}

	return 0;
}

static int flex_access_sector(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx, int32_t track, int32_t sector, uint8_t * buffer, int write)
{
	uint8_t tmp[FLEX_SECTOR_SIZE];
	uint8_t hint;
	int32_t id,side,fdcstatus,ret,fm;

	if( !(ctx->hint[track & 0xFF][sector & 0xFF] & HINT_VALID) || track > 255 || sector > 255 )
	{
		if( !find_sector(fsmng, ctx, track, sector, write ? tmp : buffer) )
		{
			fsmng->hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS : Track %d Sector %d not found !",track,sector);
			return 0;
		}

		if(!write)
			return 1;
	}

	hint = ctx->hint[track][sector];

	side = (hint & HINT_SIDE1) ? 1 : 0;
	fm = (hint & HINT_FM) ? 1 : 0;
	id = sector;
	if( hint & HINT_ALT_NUMBERING )
		id = sector - side0_count(fsmng, ctx, track, fm);

	fdcstatus = FDC_ACCESS_ERROR;

	if(write)
		ret = hxcfe_writeSectorFDC(fsmng->fdc,(uint8_t)track,(uint8_t)side,(uint8_t)id,FLEX_SECTOR_SIZE,fm?ISOIBM_FM_ENCODING:ISOIBM_MFM_ENCODING,1,buffer,FLEX_SECTOR_SIZE,&fdcstatus);
	else
		ret = hxcfe_readSectorFDC(fsmng->fdc,(uint8_t)track,(uint8_t)side,(uint8_t)id,FLEX_SECTOR_SIZE,fm?ISOIBM_FM_ENCODING:ISOIBM_MFM_ENCODING,1,buffer,FLEX_SECTOR_SIZE,&fdcstatus);

	if( ret == 1 && fdcstatus == FDC_NOERROR )
		return 1;

	fsmng->hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS : %s error ! Track %d Sector %d, FDC Status : 0x%.2X",write?"write":"read",track,sector,fdcstatus);

	return 0;
}

static int read_sector(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx, int32_t track, int32_t sector, uint8_t * buffer)
{
	return flex_access_sector(fsmng, ctx, track, sector, buffer, 0);
}

static int write_sector(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx, int32_t track, int32_t sector, uint8_t * buffer)
{
	return flex_access_sector(fsmng, ctx, track, sector, buffer, 1);
}

static int write_sir(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx)
{
	return write_sector(fsmng, ctx, FLEX_SIR_TRACK, FLEX_SIR_SECTOR, ctx->sir);
}

///////////////////////////////////////////////////////////////////////////////
// File names
///////////////////////////////////////////////////////////////////////////////

static int is_name_char(char c, int first)
{
	if( c >= 'A' && c <= 'Z' )
		return 1;

	if( c >= 'a' && c <= 'z' )
		return 1;

	if(first)
		return 0;

	if( ( c >= '0' && c <= '9' ) || c == '-' || c == '_' )
		return 1;

	return 0;
}

static char to_upper(char c)
{
	if( c >= 'a' && c <= 'z' )
		return c - 'a' + 'A';

	return c;
}

// "/NAME.EXT" -> name[8] / ext[3] (zero padded, upper case).
static int parse_file_path(const char * path, char * name, char * ext)
{
	const char * dot;
	int i,len;

	if(!path)
		return 0;

	while( *path == '/' || *path == '\\' )
		path++;

	for(i=0;path[i];i++)
	{
		if( path[i] == '/' || path[i] == '\\' )
			return 0;
	}

	dot = strrchr(path,'.');
	if(!dot)
		dot = path + strlen(path);

	len = (int)(dot - path);
	if( len < 1 || len > 8 )
		return 0;

	if( *dot && strlen(dot + 1) > 3 )
		return 0;

	memset(name,0,8);
	memset(ext,0,3);

	for(i=0;i<len;i++)
	{
		if( !is_name_char(path[i], i == 0) )
			return 0;

		name[i] = to_upper(path[i]);
	}

	if(*dot)
	{
		dot++;
		for(i=0;dot[i];i++)
		{
			if( !is_name_char(dot[i], i == 0) )
				return 0;

			ext[i] = to_upper(dot[i]);
		}
	}

	return 1;
}

static int entry_match(uint8_t * entry, char * name, char * ext)
{
	int i;

	for(i=0;i<8;i++)
	{
		if( to_upper((char)entry[FLEX_DIR_NAME + i]) != name[i] )
			return 0;
	}

	for(i=0;i<3;i++)
	{
		if( to_upper((char)entry[FLEX_DIR_EXT + i]) != ext[i] )
			return 0;
	}

	return 1;
}

static void format_name(uint8_t * entry, char * outname)
{
	int i,j;

	j = 0;
	for(i=0;i<8 && entry[FLEX_DIR_NAME + i];i++)
		outname[j++] = (char)(entry[FLEX_DIR_NAME + i] & 0x7F);

	if( entry[FLEX_DIR_EXT] )
	{
		outname[j++] = '.';
		for(i=0;i<3 && entry[FLEX_DIR_EXT + i];i++)
			outname[j++] = (char)(entry[FLEX_DIR_EXT + i] & 0x7F);
	}

	outname[j] = 0;
}

///////////////////////////////////////////////////////////////////////////////
// Directory
///////////////////////////////////////////////////////////////////////////////

// Walk the directory. Returns 1 when an entry matching name/ext is found
// (or the first free entry if name is NULL). sectorbuf receives the
// directory sector containing the entry. last_ts receives the last
// directory sector (track, sector).
static int find_entry(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx, char * name, char * ext, flexfs_entry_loc * loc, uint8_t * sectorbuf, int32_t * last_track, int32_t * last_sector)
{
	int32_t track,sector,next_track,next_sector,count,i;
	uint8_t * entry;
	int end;

	track = FLEX_DIR_TRACK;
	sector = FLEX_DIR_SECTOR;
	count = 0;
	end = 0;

	while( !end && count < total_sectors(ctx) )
	{
		if( !read_sector(fsmng, ctx, track, sector, sectorbuf) )
			return -1;

		for(i=0;i<FLEX_DIR_ENTRIES_PER_SECTOR;i++)
		{
			entry = &sectorbuf[FLEX_DIR_FIRST_ENTRY + (i * FLEX_DIR_ENTRY_SIZE)];

			if(!name)
			{
				// Free entry : never used or deleted.
				if( entry[FLEX_DIR_NAME] == 0x00 || (entry[FLEX_DIR_NAME] & 0x80) )
				{
					loc->track = track;
					loc->sector = sector;
					loc->index = i;
					return 1;
				}
			}
			else
			{
				// Never used entry : end of the directory.
				if( entry[FLEX_DIR_NAME] == 0x00 )
				{
					end = 1;
					break;
				}

				if( !(entry[FLEX_DIR_NAME] & 0x80) && entry_match(entry, name, ext) )
				{
					loc->track = track;
					loc->sector = sector;
					loc->index = i;
					return 1;
				}
			}
		}

		if(last_track)
			*last_track = track;
		if(last_sector)
			*last_sector = sector;

		next_track = sectorbuf[FLEX_LINK_TRACK];
		next_sector = sectorbuf[FLEX_LINK_SECTOR];

		if( !next_track && !next_sector )
			break;

		if( !valid_ts(ctx, next_track, next_sector) )
			return -1;

		track = next_track;
		sector = next_sector;
		count++;
	}

	if(last_track && end)
		*last_track = track;
	if(last_sector && end)
		*last_sector = sector;

	return 0;
}

///////////////////////////////////////////////////////////////////////////////
// Free chain management
///////////////////////////////////////////////////////////////////////////////

static int32_t free_count(flexfs_ctx * ctx)
{
	return get_be16(&ctx->sir[FLEX_SIR_FREE_COUNT]);
}

// Take n sectors from the head of the free chain, filling them with data
// (n * 252 bytes, may be NULL for an empty sector). The new chain is
// terminated. Records are numbered from first_record (0 : no numbering).
static int alloc_chain(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx, int32_t n, uint8_t * data, int32_t datasize, int32_t first_record, int32_t * start_track, int32_t * start_sector, int32_t * end_track, int32_t * end_sector)
{
	int32_t track,sector,next_track,next_sector,k,offset,chunk;

	next_track = 0;
	next_sector = 0;
	uint8_t buffer[FLEX_SECTOR_SIZE];

	if( n < 1 || free_count(ctx) < n )
		return 0;

	track = ctx->sir[FLEX_SIR_FIRST_FREE_TRACK];
	sector = ctx->sir[FLEX_SIR_FIRST_FREE_SECTOR];

	*start_track = track;
	*start_sector = sector;

	offset = 0;
	for(k=0;k<n;k++)
	{
		if( !valid_ts(ctx, track, sector) || !read_sector(fsmng, ctx, track, sector, buffer) )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"FLEXFS : Broken free sectors chain !");
			return 0;
		}

		next_track = buffer[FLEX_LINK_TRACK];
		next_sector = buffer[FLEX_LINK_SECTOR];

		memset(buffer, 0, FLEX_SECTOR_SIZE);

		if( k < n - 1 )
		{
			buffer[FLEX_LINK_TRACK] = (uint8_t)next_track;
			buffer[FLEX_LINK_SECTOR] = (uint8_t)next_sector;
		}

		if(first_record)
			set_be16(&buffer[FLEX_RECORD_NUMBER], first_record + k);

		if(data)
		{
			chunk = datasize - offset;
			if( chunk > FLEX_DATA_BYTES_PER_SECTOR )
				chunk = FLEX_DATA_BYTES_PER_SECTOR;

			if( chunk > 0 )
				memcpy(&buffer[FLEX_DATA_OFFSET], &data[offset], chunk);

			offset += FLEX_DATA_BYTES_PER_SECTOR;
		}

		if( !write_sector(fsmng, ctx, track, sector, buffer) )
			return 0;

		*end_track = track;
		*end_sector = sector;

		if( k < n - 1 )
		{
			track = next_track;
			sector = next_sector;
		}
	}

	set_be16(&ctx->sir[FLEX_SIR_FREE_COUNT], free_count(ctx) - n);

	if( free_count(ctx) )
	{
		ctx->sir[FLEX_SIR_FIRST_FREE_TRACK] = (uint8_t)next_track;
		ctx->sir[FLEX_SIR_FIRST_FREE_SECTOR] = (uint8_t)next_sector;
	}
	else
	{
		ctx->sir[FLEX_SIR_FIRST_FREE_TRACK] = 0;
		ctx->sir[FLEX_SIR_FIRST_FREE_SECTOR] = 0;
		ctx->sir[FLEX_SIR_LAST_FREE_TRACK] = 0;
		ctx->sir[FLEX_SIR_LAST_FREE_SECTOR] = 0;
	}

	return write_sir(fsmng, ctx);
}

// Add a sectors chain at the end of the free chain.
static int free_chain(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx, int32_t start_track, int32_t start_sector, int32_t end_track, int32_t end_sector, int32_t n)
{
	uint8_t buffer[FLEX_SECTOR_SIZE];
	int32_t last_track,last_sector;

	if( !valid_ts(ctx, start_track, start_sector) || !valid_ts(ctx, end_track, end_sector) || n < 1 )
		return 0;

	// The added chain must be terminated.
	if( !read_sector(fsmng, ctx, end_track, end_sector, buffer) )
		return 0;

	if( buffer[FLEX_LINK_TRACK] || buffer[FLEX_LINK_SECTOR] )
	{
		buffer[FLEX_LINK_TRACK] = 0;
		buffer[FLEX_LINK_SECTOR] = 0;
		if( !write_sector(fsmng, ctx, end_track, end_sector, buffer) )
			return 0;
	}

	last_track = ctx->sir[FLEX_SIR_LAST_FREE_TRACK];
	last_sector = ctx->sir[FLEX_SIR_LAST_FREE_SECTOR];

	if( free_count(ctx) && valid_ts(ctx, last_track, last_sector) )
	{
		if( !read_sector(fsmng, ctx, last_track, last_sector, buffer) )
			return 0;

		buffer[FLEX_LINK_TRACK] = (uint8_t)start_track;
		buffer[FLEX_LINK_SECTOR] = (uint8_t)start_sector;

		if( !write_sector(fsmng, ctx, last_track, last_sector, buffer) )
			return 0;
	}
	else
	{
		ctx->sir[FLEX_SIR_FIRST_FREE_TRACK] = (uint8_t)start_track;
		ctx->sir[FLEX_SIR_FIRST_FREE_SECTOR] = (uint8_t)start_sector;
	}

	ctx->sir[FLEX_SIR_LAST_FREE_TRACK] = (uint8_t)end_track;
	ctx->sir[FLEX_SIR_LAST_FREE_SECTOR] = (uint8_t)end_sector;

	set_be16(&ctx->sir[FLEX_SIR_FREE_COUNT], free_count(ctx) + n);

	return write_sir(fsmng, ctx);
}

///////////////////////////////////////////////////////////////////////////////
// File system manager interface
///////////////////////////////////////////////////////////////////////////////

void init_flex(HXCFE_FSMNG * fsmng)
{
}

static int check_sir(flexfs_ctx * ctx, uint8_t * sir)
{
	int32_t i,last_track,last_sector,freecnt;

	last_track = sir[FLEX_SIR_LAST_TRACK];
	last_sector = sir[FLEX_SIR_LAST_SECTOR];
	freecnt = get_be16(&sir[FLEX_SIR_FREE_COUNT]);

	if( last_track < 1 || last_sector < FLEX_DIR_SECTOR || last_track >= ctx->nb_cylinders )
		return 0;

	if( freecnt > (last_track + 1) * last_sector )
		return 0;

	// Volume label : printable chars or zeros.
	for(i=0;i<11;i++)
	{
		if( sir[FLEX_SIR_LABEL + i] && ( sir[FLEX_SIR_LABEL + i] < 0x20 || sir[FLEX_SIR_LABEL + i] > 0x7E ) )
			return 0;
	}

	ctx->last_track = last_track;
	ctx->last_sector = last_sector;

	if( freecnt )
	{
		if( !valid_ts(ctx, sir[FLEX_SIR_FIRST_FREE_TRACK], sir[FLEX_SIR_FIRST_FREE_SECTOR]) ||
			!valid_ts(ctx, sir[FLEX_SIR_LAST_FREE_TRACK], sir[FLEX_SIR_LAST_FREE_SECTOR]) )
			return 0;
	}

	return 1;
}

int32_t flex_mountImage(HXCFE_FSMNG * fsmng, HXCFE_FLOPPY *floppy)
{
	flexfs_ctx * ctx;
	uint8_t buffer[FLEX_SECTOR_SIZE];
	char label[12];
	int i;

	if(!floppy || !fsmng)
		return HXCFE_BADPARAMETER;

	if(fsmng->internal)
		flex_umountImage(fsmng);

	fsmng->fp = floppy;

	fsmng->trackperdisk = fsmng->fp->floppyNumberOfTrack;
	fsmng->sidepertrack = fsmng->fp->floppyNumberOfSide;
	fsmng->sectorsize = FLEX_SECTOR_SIZE;

	if(fsmng->fdc)
		hxcfe_deinitFDC (fsmng->fdc);

	fsmng->fdc = hxcfe_initFDC (fsmng->hxcfe);
	if(!fsmng->fdc)
		return HXCFE_INTERNALERROR;

	if(hxcfe_insertDiskFDC (fsmng->fdc,floppy) != HXCFE_NOERROR)
		goto error;

	ctx = calloc(1, sizeof(flexfs_ctx));
	if(!ctx)
		goto error;

	ctx->nb_cylinders = fsmng->trackperdisk;
	if( ctx->nb_cylinders > 256 )
		ctx->nb_cylinders = 256;
	ctx->nb_sides = fsmng->sidepertrack;
	ctx->last_track = 0;
	ctx->last_sector = 255;
	memset(ctx->side0_sectors, 0xFF, sizeof(ctx->side0_sectors));

	// FLEX sectors are numbered from 1 : a sector 0 means another numbering
	// (e.g. TRS-80 JV1 images) and an off-by-one access to the FLEX sectors
	// (the SIR backup copy in sector 4 would be taken for the SIR).
	if( phys_read(fsmng, 0, 0, 0, 0, buffer) || phys_read(fsmng, 0, 0, 0, 1, buffer) )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS : Sector 0 found on track 0 : not a FLEX disk");
		free(ctx);
		goto error;
	}

	// System Information Record
	if( !read_sector(fsmng, ctx, FLEX_SIR_TRACK, FLEX_SIR_SECTOR, ctx->sir) || !check_sir(ctx, ctx->sir) )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS : No valid FLEX System Information Record found");
		free(ctx);
		goto error;
	}

	// First directory sector
	if( !read_sector(fsmng, ctx, FLEX_DIR_TRACK, FLEX_DIR_SECTOR, buffer) ||
		( ( buffer[FLEX_LINK_TRACK] || buffer[FLEX_LINK_SECTOR] ) && !valid_ts(ctx, buffer[FLEX_LINK_TRACK], buffer[FLEX_LINK_SECTOR]) ) )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS : Bad FLEX directory");
		free(ctx);
		goto error;
	}

	// The handle tables are shared with the other file systems managers
	// (and may have been filled by a previous mount attempt) : reset them.
	memset(fsmng->handletable,0,sizeof(fsmng->handletable));
	memset(fsmng->dirhandletable,0,sizeof(fsmng->dirhandletable));

	fsmng->sectorpertrack = ctx->last_sector;
	fsmng->internal = ctx;

	for(i=0;i<11;i++)
		label[i] = (char)ctx->sir[FLEX_SIR_LABEL + i];
	label[11] = 0;

	fsmng->hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS : Volume \"%s\" #%d mounted (%d tracks, %d sectors per track, %d free sectors)",
								label,get_be16(&ctx->sir[FLEX_SIR_VOLUME_NUMBER]),ctx->last_track + 1,ctx->last_sector,free_count(ctx));

	return HXCFE_NOERROR;

error:
	hxcfe_deinitFDC (fsmng->fdc);
	fsmng->fdc = 0;

	return HXCFE_INTERNALERROR;
}

int32_t flex_umountImage(HXCFE_FSMNG * fsmng)
{
	int i;

	if(fsmng->internal)
	{
		// Flush and close all the remaining handles.
		for(i=0;i<FLEX_MAX_HANDLES;i++)
		{
			if(fsmng->handletable[i])
				flex_closeFile(fsmng, i + 1);

			if(fsmng->dirhandletable[i])
				flex_closeDir(fsmng, i + 1);
		}

		free(fsmng->internal);
		fsmng->internal = 0;
	}

	if(fsmng->fdc)
	{
		hxcfe_deinitFDC (fsmng->fdc);
		fsmng->fdc = 0;
	}

	return HXCFE_NOERROR;
}

int32_t flex_getFreeSpace(HXCFE_FSMNG * fsmng)
{
	flexfs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return free_count(ctx) * FLEX_DATA_BYTES_PER_SECTOR;
}

int32_t flex_getTotalSpace(HXCFE_FSMNG * fsmng)
{
	flexfs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	// Track 0 is reserved (boot, SIR, directory).
	return ctx->last_track * ctx->last_sector * FLEX_DATA_BYTES_PER_SECTOR;
}

int32_t flex_openDir(HXCFE_FSMNG * fsmng, char * path)
{
	flexfs_dir * dir;
	int32_t i;

	if(!get_ctx(fsmng) || !path)
		return HXCFE_ACCESSERROR;

	// No folder on FLEX disks : root only.
	while( *path == '/' || *path == '\\' )
		path++;

	if( *path )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < FLEX_MAX_HANDLES && fsmng->dirhandletable[i] )
	{
		i++;
	}

	if( i == FLEX_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = calloc(1, sizeof(flexfs_dir));
	if(!dir)
		return HXCFE_ACCESSERROR;

	dir->track = FLEX_DIR_TRACK;
	dir->sector = FLEX_DIR_SECTOR;
	dir->index = 0;

	fsmng->dirhandletable[i] = dir;

	return i + 1;
}

int32_t flex_readDir(HXCFE_FSMNG * fsmng,int32_t dirhandle,HXCFE_FSENTRY * dirent)
{
	flexfs_ctx * ctx;
	flexfs_dir * dir;
	uint8_t buffer[FLEX_SECTOR_SIZE];
	uint8_t * entry;
	int32_t next_track,next_sector;

	ctx = get_ctx(fsmng);

	if( !ctx || !dirent || dirhandle <= 0 || dirhandle > FLEX_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = (flexfs_dir *)fsmng->dirhandletable[dirhandle-1];
	if(!dir)
		return HXCFE_ACCESSERROR;

	while( !dir->end && dir->count < total_sectors(ctx) )
	{
		if( !read_sector(fsmng, ctx, dir->track, dir->sector, buffer) )
			return HXCFE_ACCESSERROR;

		while( dir->index < FLEX_DIR_ENTRIES_PER_SECTOR )
		{
			entry = &buffer[FLEX_DIR_FIRST_ENTRY + (dir->index * FLEX_DIR_ENTRY_SIZE)];
			dir->index++;

			// Never used entry : end of the directory.
			if( entry[FLEX_DIR_NAME] == 0x00 )
			{
				dir->end = 1;
				return HXCFE_NOERROR;
			}

			// Deleted entry
			if( entry[FLEX_DIR_NAME] & 0x80 )
				continue;

			memset(dirent, 0, sizeof(HXCFE_FSENTRY));
			format_name(entry, dirent->entryname);
			dirent->size = get_be16(&entry[FLEX_DIR_TOTAL_SECTORS]) * FLEX_DATA_BYTES_PER_SECTOR;
			dirent->isdir = 0;
			dirent->flags = 0;

			return HXCFE_VALIDFILE;
		}

		next_track = buffer[FLEX_LINK_TRACK];
		next_sector = buffer[FLEX_LINK_SECTOR];

		if( ( !next_track && !next_sector ) || !valid_ts(ctx, next_track, next_sector) )
		{
			dir->end = 1;
			break;
		}

		dir->track = next_track;
		dir->sector = next_sector;
		dir->index = 0;
		dir->count++;
	}

	return HXCFE_NOERROR;
}

int32_t flex_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle)
{
	if( dirhandle > 0 && dirhandle <= FLEX_MAX_HANDLES )
	{
		if(fsmng->dirhandletable[dirhandle-1])
		{
			free(fsmng->dirhandletable[dirhandle-1]);
			fsmng->dirhandletable[dirhandle-1] = 0;
			return HXCFE_NOERROR;
		}
	}

	return HXCFE_ACCESSERROR;
}

static int load_file(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx, uint8_t * entry, flexfs_file * file)
{
	int32_t nb_sectors,track,sector,k;
	uint8_t buffer[FLEX_SECTOR_SIZE];

	nb_sectors = get_be16(&entry[FLEX_DIR_TOTAL_SECTORS]);

	file->size = 0;
	file->buffer = NULL;

	if(!nb_sectors)
		return 1;

	file->buffer = malloc(nb_sectors * FLEX_DATA_BYTES_PER_SECTOR);
	if(!file->buffer)
		return 0;

	file->buffer_size = nb_sectors * FLEX_DATA_BYTES_PER_SECTOR;

	track = entry[FLEX_DIR_START_TRACK];
	sector = entry[FLEX_DIR_START_SECTOR];

	for(k=0;k<nb_sectors;k++)
	{
		if( !valid_ts(ctx, track, sector) || !read_sector(fsmng, ctx, track, sector, buffer) )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"FLEXFS : Broken file sectors chain (Track %d Sector %d) !",track,sector);
			free(file->buffer);
			file->buffer = NULL;
			return 0;
		}

		memcpy(&file->buffer[file->size], &buffer[FLEX_DATA_OFFSET], FLEX_DATA_BYTES_PER_SECTOR);
		file->size += FLEX_DATA_BYTES_PER_SECTOR;

		track = buffer[FLEX_LINK_TRACK];
		sector = buffer[FLEX_LINK_SECTOR];

		if( !track && !sector )
			break;
	}

	return 1;
}

// Delete a file : add its sectors to the free chain and mark its entry as deleted.
static int delete_file(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx, flexfs_entry_loc * loc, uint8_t * dirsector)
{
	uint8_t * entry;
	int32_t n;

	entry = &dirsector[FLEX_DIR_FIRST_ENTRY + (loc->index * FLEX_DIR_ENTRY_SIZE)];

	if( entry[FLEX_DIR_ATTRIBUTES] & (FLEX_ATTR_WRITE_PROTECT | FLEX_ATTR_DELETE_PROTECT) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"FLEXFS : The file is write/delete protected !");
		return 0;
	}

	n = get_be16(&entry[FLEX_DIR_TOTAL_SECTORS]);
	if(n)
	{
		if( !free_chain(fsmng, ctx, entry[FLEX_DIR_START_TRACK], entry[FLEX_DIR_START_SECTOR], entry[FLEX_DIR_END_TRACK], entry[FLEX_DIR_END_SECTOR], n) )
			return 0;
	}

	entry[FLEX_DIR_NAME] = 0xFF;

	return write_sector(fsmng, ctx, loc->track, loc->sector, dirsector);
}

static int32_t alloc_file_handle(HXCFE_FSMNG * fsmng, char * filename, int write_mode)
{
	flexfs_ctx * ctx;
	flexfs_file * file;
	flexfs_entry_loc loc;
	uint8_t dirsector[FLEX_SECTOR_SIZE];
	int32_t i,ret;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < FLEX_MAX_HANDLES && fsmng->handletable[i] )
	{
		i++;
	}

	if( i == FLEX_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	file = calloc(1, sizeof(flexfs_file));
	if(!file)
		return HXCFE_ACCESSERROR;

	if(!parse_file_path(filename, file->name, file->ext))
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS : Invalid file name : %s",filename);
		free(file);
		return HXCFE_ACCESSERROR;
	}

	file->write_mode = write_mode;

	ret = find_entry(fsmng, ctx, file->name, file->ext, &loc, dirsector, NULL, NULL);
	if( ret < 0 )
	{
		free(file);
		return HXCFE_ACCESSERROR;
	}

	if(!write_mode)
	{
		if( !ret || !load_file(fsmng, ctx, &dirsector[FLEX_DIR_FIRST_ENTRY + (loc.index * FLEX_DIR_ENTRY_SIZE)], file) )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}
	else
	{
		// Replace an existing file.
		if( ret && !delete_file(fsmng, ctx, &loc, dirsector) )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}

	fsmng->handletable[i] = file;

	return i + 1;
}

static flexfs_file * get_file(HXCFE_FSMNG * fsmng, int32_t filehandle)
{
	if( !fsmng || filehandle <= 0 || filehandle > FLEX_MAX_HANDLES )
		return NULL;

	return (flexfs_file *)fsmng->handletable[filehandle-1];
}

int32_t flex_openFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 0);
}

int32_t flex_createFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 1);
}

// Maximum file size which can be stored now (one sector may be needed to
// extend the directory).
static int32_t max_write_size(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx)
{
	flexfs_entry_loc loc;
	uint8_t dirsector[FLEX_SECTOR_SIZE];
	int32_t sectors;

	sectors = free_count(ctx);

	if( find_entry(fsmng, ctx, NULL, NULL, &loc, dirsector, NULL, NULL) != 1 )
		sectors--;

	if( sectors < 0 )
		sectors = 0;

	return sectors * FLEX_DATA_BYTES_PER_SECTOR;
}

int32_t flex_writeFile(HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	flexfs_ctx * ctx;
	flexfs_file * file;
	int32_t max_size,new_size;
	uint8_t * new_buffer;

	ctx = get_ctx(fsmng);
	file = get_file(fsmng, filehandle);

	if( !ctx || !file || !file->write_mode || !buffer || size < 0 )
		return HXCFE_ACCESSERROR;

	max_size = max_write_size(fsmng, ctx);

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

	memcpy(&file->buffer[file->pos], buffer, size);

	file->pos += size;
	if( file->pos > file->size )
		file->size = file->pos;

	return size;
}

int32_t flex_readFile( HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	flexfs_file * file;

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

// Write a new file : data sectors + directory entry.
static int store_file(HXCFE_FSMNG * fsmng, flexfs_ctx * ctx, flexfs_file * file)
{
	flexfs_entry_loc loc;
	uint8_t dirsector[FLEX_SECTOR_SIZE];
	uint8_t * entry;
	int32_t n,ret,last_dir_track,last_dir_sector;
	int32_t start_track,start_sector,end_track,end_sector;
	int32_t ext_start_track,ext_start_sector,ext_end_track,ext_end_sector;
	time_t now;
	struct tm * date;

	// A FLEX file has at least one sector.
	n = ( file->size + (FLEX_DATA_BYTES_PER_SECTOR - 1) ) / FLEX_DATA_BYTES_PER_SECTOR;
	if(!n)
		n = 1;

	last_dir_track = FLEX_DIR_TRACK;
	last_dir_sector = FLEX_DIR_SECTOR;

	ret = find_entry(fsmng, ctx, NULL, NULL, &loc, dirsector, &last_dir_track, &last_dir_sector);
	if( ret < 0 )
		return 0;

	if( free_count(ctx) < n + (ret ? 0 : 1) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"FLEXFS : Not enough space to store the file !");
		return 0;
	}

	if(!ret)
	{
		// Directory full : extend it with a free sector.
		if( !alloc_chain(fsmng, ctx, 1, NULL, 0, 0, &ext_start_track, &ext_start_sector, &ext_end_track, &ext_end_sector) )
			return 0;

		if( !read_sector(fsmng, ctx, last_dir_track, last_dir_sector, dirsector) )
			return 0;

		dirsector[FLEX_LINK_TRACK] = (uint8_t)ext_start_track;
		dirsector[FLEX_LINK_SECTOR] = (uint8_t)ext_start_sector;

		if( !write_sector(fsmng, ctx, last_dir_track, last_dir_sector, dirsector) )
			return 0;

		if( find_entry(fsmng, ctx, NULL, NULL, &loc, dirsector, NULL, NULL) != 1 )
			return 0;
	}

	if( !alloc_chain(fsmng, ctx, n, file->buffer, file->size, 1, &start_track, &start_sector, &end_track, &end_sector) )
		return 0;

	// The directory sector may have been modified (extension) : reload it.
	if( !read_sector(fsmng, ctx, loc.track, loc.sector, dirsector) )
		return 0;

	entry = &dirsector[FLEX_DIR_FIRST_ENTRY + (loc.index * FLEX_DIR_ENTRY_SIZE)];
	memset(entry, 0, FLEX_DIR_ENTRY_SIZE);

	memcpy(&entry[FLEX_DIR_NAME], file->name, 8);
	memcpy(&entry[FLEX_DIR_EXT], file->ext, 3);
	entry[FLEX_DIR_START_TRACK] = (uint8_t)start_track;
	entry[FLEX_DIR_START_SECTOR] = (uint8_t)start_sector;
	entry[FLEX_DIR_END_TRACK] = (uint8_t)end_track;
	entry[FLEX_DIR_END_SECTOR] = (uint8_t)end_sector;
	set_be16(&entry[FLEX_DIR_TOTAL_SECTORS], n);
	entry[FLEX_DIR_RANDOM_FLAG] = 0x00;

	now = time(NULL);
	date = localtime(&now);
	if(date)
	{
		entry[FLEX_DIR_MONTH] = (uint8_t)(date->tm_mon + 1);
		entry[FLEX_DIR_DAY] = (uint8_t)date->tm_mday;
		entry[FLEX_DIR_YEAR] = (uint8_t)(date->tm_year % 100);
	}

	return write_sector(fsmng, ctx, loc.track, loc.sector, dirsector);
}

int32_t flex_deleteFile(HXCFE_FSMNG * fsmng, char * filename)
{
	flexfs_ctx * ctx;
	flexfs_entry_loc loc;
	uint8_t dirsector[FLEX_SECTOR_SIZE];
	char name[8],ext[3];

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	if(!parse_file_path(filename, name, ext))
		return HXCFE_ACCESSERROR;

	if( find_entry(fsmng, ctx, name, ext, &loc, dirsector, NULL, NULL) != 1 )
		return HXCFE_ACCESSERROR;

	if( !delete_file(fsmng, ctx, &loc, dirsector) )
		return HXCFE_ACCESSERROR;

	return HXCFE_NOERROR;
}

int32_t flex_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	flexfs_ctx * ctx;
	flexfs_file * file;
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

int32_t flex_createDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	// No folder on FLEX disks.
	return HXCFE_ACCESSERROR;
}

int32_t flex_removeDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	return HXCFE_ACCESSERROR;
}

int32_t flex_ftell( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	flexfs_file * file;

	file = get_file(fsmng, filehandle);
	if(!file)
		return HXCFE_ACCESSERROR;

	return file->pos;
}

int32_t flex_fseek( HXCFE_FSMNG * fsmng,int32_t filehandle,int32_t offset,int32_t origin)
{
	flexfs_file * file;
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

// Format a blank FLEX disk image (FLEX NEWDISK layout) :
//  - track 0 : sectors 1-2 boot (blank), sector 3 SIR, sector 4 SIR copy,
//              sectors 5 to track0_sectors : directory sectors chain.
//              (double density disks : single density track 0 with less
//              sectors than the other tracks, the remaining track 0 sectors
//              of the image are unused).
//  - tracks 1 to the last track : free sectors chain.
// image : (tracks * sectors_per_track * 256) bytes, logical sectors order.
int flexfs_format(uint8_t * image, int32_t tracks, int32_t sectors_per_track, int32_t track0_sectors, const char * label, int32_t volume_number)
{
	int32_t track,sector,next_track,next_sector,i;
	uint8_t * sir;
	uint8_t * p;
	time_t now;
	struct tm * date;

	if( !image || tracks < 2 || tracks > 256 || sectors_per_track <= FLEX_DIR_SECTOR || sectors_per_track > 255 ||
		track0_sectors <= FLEX_DIR_SECTOR || track0_sectors > sectors_per_track )
		return 0;

	memset(image, 0, tracks * sectors_per_track * FLEX_SECTOR_SIZE);

	// Directory sectors chain
	for(sector=FLEX_DIR_SECTOR;sector<track0_sectors;sector++)
	{
		p = &image[(sector - 1) * FLEX_SECTOR_SIZE];
		p[FLEX_LINK_TRACK] = 0;
		p[FLEX_LINK_SECTOR] = (uint8_t)(sector + 1);
	}

	// Free sectors chain
	for(track=1;track<tracks;track++)
	{
		for(sector=1;sector<=sectors_per_track;sector++)
		{
			next_track = track;
			next_sector = sector + 1;
			if( next_sector > sectors_per_track )
			{
				next_track++;
				next_sector = 1;
			}

			if( next_track >= tracks )
			{
				next_track = 0;
				next_sector = 0;
			}

			p = &image[((track * sectors_per_track) + sector - 1) * FLEX_SECTOR_SIZE];
			p[FLEX_LINK_TRACK] = (uint8_t)next_track;
			p[FLEX_LINK_SECTOR] = (uint8_t)next_sector;
		}
	}

	// System Information Record
	sir = &image[(FLEX_SIR_SECTOR - 1) * FLEX_SECTOR_SIZE];

	for(i=0;i<11 && label && label[i];i++)
		sir[FLEX_SIR_LABEL + i] = (uint8_t)label[i];

	set_be16(&sir[FLEX_SIR_VOLUME_NUMBER], volume_number);
	sir[FLEX_SIR_FIRST_FREE_TRACK] = 1;
	sir[FLEX_SIR_FIRST_FREE_SECTOR] = 1;
	sir[FLEX_SIR_LAST_FREE_TRACK] = (uint8_t)(tracks - 1);
	sir[FLEX_SIR_LAST_FREE_SECTOR] = (uint8_t)sectors_per_track;
	set_be16(&sir[FLEX_SIR_FREE_COUNT], (tracks - 1) * sectors_per_track);

	now = time(NULL);
	date = localtime(&now);
	if(date)
	{
		sir[FLEX_SIR_MONTH] = (uint8_t)(date->tm_mon + 1);
		sir[FLEX_SIR_DAY] = (uint8_t)date->tm_mday;
		sir[FLEX_SIR_YEAR] = (uint8_t)(date->tm_year % 100);
	}

	sir[FLEX_SIR_LAST_TRACK] = (uint8_t)(tracks - 1);
	sir[FLEX_SIR_LAST_SECTOR] = (uint8_t)sectors_per_track;

	// SIR copy (sector 4)
	memcpy(&image[(FLEX_SIR_SECTOR) * FLEX_SECTOR_SIZE], sir, FLEX_SECTOR_SIZE);

	return 1;
}

int flex_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue)
{
	static const char fs_plug_id[] = "FS_FLEX";
	static const char fs_plug_desc[] = "FLEX (6800/6809)";

	fs_plugins_ptr fs_plug_funcs=
	{
		.fsmng_init              = (fn_fsmng_init)            init_flex,

		.fsmng_mountImage        = (fn_fsmng_mountImage)      flex_mountImage,
		.fsmng_umountImage       = (fn_fsmng_umountImage)     flex_umountImage,

		.fsmng_getFreeSpace      = (fn_fsmng_getFreeSpace)    flex_getFreeSpace,
		.fsmng_getTotalSpace     = (fn_fsmng_getTotalSpace)   flex_getTotalSpace,
		.fsmng_deleteFile        = (fn_fsmng_deleteFile)      flex_deleteFile,

		.fsmng_openFile          = (fn_fsmng_openFile)        flex_openFile,
		.fsmng_closeFile         = (fn_fsmng_closeFile)       flex_closeFile,

		.fsmng_createFile        = (fn_fsmng_createFile)      flex_createFile,
		.fsmng_writeFile         = (fn_fsmng_writeFile)       flex_writeFile,
		.fsmng_readFile          = (fn_fsmng_readFile)        flex_readFile,
		.fsmng_ftell             = (fn_fsmng_ftell)           flex_ftell,
		.fsmng_fseek             = (fn_fsmng_fseek)           flex_fseek,
		.fsmng_createDir         = (fn_fsmng_createDir)       flex_createDir,
		.fsmng_removeDir         = (fn_fsmng_removeDir)       flex_removeDir,
		.fsmng_openDir           = (fn_fsmng_openDir)         flex_openDir,
		.fsmng_readDir           = (fn_fsmng_readDir)         flex_readDir,
		.fsmng_closeDir          = (fn_fsmng_closeDir)        flex_closeDir,

		.fsmng_getplugininfos    = (fn_fsmng_getplugininfos)  flex_libGetPluginInfo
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
