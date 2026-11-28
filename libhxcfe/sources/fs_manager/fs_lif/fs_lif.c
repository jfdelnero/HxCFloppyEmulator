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
// File : fs_lif.c
// Contains: HP LIF (Logical Interchange Format) File system manager functions
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// LIF volumes use 256 bytes logical sectors, numbered linearly (cylinder, then
// side, then sector). All the multi bytes fields are big endian.
//
// The physical sectors can be 256, 512 or 1024 bytes long (e.g. HP 16500/1650
// logic analyzers disks : 5 x 1024 bytes sectors per track) : each physical
// sector then contains 2 or 4 consecutive logical sectors.
//
// The HP disk formats have spare / maintenance cylinders after the LIF volume
// (e.g. HP 9122 3"5 : 77 data cylinders, 2 spare cylinders and a maintenance
// cylinder). The volume size is taken from the LIF version 1 volume header
// geometry fields if set, else from the disk format (see liffs_volume_sectors()).
//
//  - Logical sector 0 : volume header (0x8000 LIF identifier, volume label,
//    directory start sector and length, 0x1000 System 3000 identifier...).
//  - Directory : 32 bytes entries (8 per sector) : file name (10 chars), file
//    type (0x0000 : purged file, 0xFFFF : end of the directory), start sector,
//    length in sectors, creation date (BCD), volume flag, implementation field.
//  - Files are contiguous. The directory entries are in the disk order : new
//    files are added after the last file. The space of a purged file is only
//    reclaimed if it is at the end of the disk (no packing).
//
// File names are shown as "NAME.TTTT" (TTTT : 4 hexadecimal digits LIF file
// type). The existing files are found by their name as stored (case sensitive
// match first, then case insensitive). When a file is created, a 4 hexadecimal
// digits extension gives its type. Without it (no or other extension, which is
// then dropped), the file type is 0x0001 (LIF ASCII). The new files names must
// start with a letter followed by letters, digits or '_' (case kept).
//
// The file contents are read and written as-is (number of sectors * 256 bytes).
// There is no folder : all the files are at the root.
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

#include "fs_lif.h"

#define LIF_MAX_HANDLES          128

// Volume header fields
#define LIF_HDR_ID               0x00   // 0x8000
#define LIF_HDR_LABEL            0x02   // 6 chars
#define LIF_HDR_DIR_START        0x08   // 32 bits
#define LIF_HDR_S3000_ID         0x0C   // 0x1000
#define LIF_HDR_DIR_LENGTH       0x10   // 32 bits
#define LIF_HDR_TRACKS           0x18   // 32 bits (LIF version 1)
#define LIF_HDR_SURFACES         0x1C   // 32 bits (LIF version 1)
#define LIF_HDR_SECTORS          0x20   // 32 bits (LIF version 1)

// Directory entries
#define LIF_ENTRY_SIZE           32
#define LIF_ENTRY_NAME           0x00   // 10 chars
#define LIF_ENTRY_TYPE           0x0A   // 16 bits
#define LIF_ENTRY_START          0x0C   // 32 bits
#define LIF_ENTRY_LENGTH         0x10   // 32 bits
#define LIF_ENTRY_DATE           0x14   // 6 bytes BCD (YY MM DD HH MM SS)
#define LIF_ENTRY_VOLUME         0x1A   // 0x8001 : last volume, volume 1
#define LIF_ENTRY_IMPL           0x1C   // 32 bits implementation field

#define LIF_TYPE_PURGED          0x0000
#define LIF_TYPE_END             0xFFFF
#define LIF_TYPE_DEFAULT         0x0001 // LIF ASCII

#define LIF_NAME_SIZE            10

typedef struct liffs_ctx_
{
	HXCFE_FDCCTRL * fdc;
	liffs_geo geo;

	uint8_t header[LIF_SECTOR_SIZE];

	int32_t volume_sectors;

	int32_t dir_start;
	int32_t dir_length;
	int32_t nb_entries;
	uint8_t * dir;
}liffs_ctx;

typedef struct liffs_file_
{
	char name[LIF_NAME_SIZE];
	int32_t type;
	int32_t write_mode;

	uint8_t * buffer;
	int32_t size;
	int32_t buffer_size;
	int32_t pos;
}liffs_file;

typedef struct liffs_dir_
{
	int32_t index;
}liffs_dir;

///////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////

static liffs_ctx * get_ctx(HXCFE_FSMNG * fsmng)
{
	if(!fsmng)
		return NULL;

	return (liffs_ctx *)fsmng->internal;
}

static uint32_t get_be16(uint8_t * p)
{
	return ((uint32_t)p[0] << 8) | p[1];
}

static uint32_t get_be32(uint8_t * p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void set_be16(uint8_t * p, uint32_t value)
{
	p[0] = (uint8_t)(value >> 8);
	p[1] = (uint8_t)value;
}

static void set_be32(uint8_t * p, uint32_t value)
{
	p[0] = (uint8_t)(value >> 24);
	p[1] = (uint8_t)(value >> 16);
	p[2] = (uint8_t)(value >> 8);
	p[3] = (uint8_t)value;
}

static uint8_t to_bcd(int value)
{
	return (uint8_t)(((value / 10) % 10) << 4 | (value % 10));
}

///////////////////////////////////////////////////////////////////////////////
// Geometry and logical sectors access (also used by the raw LIF image writer)
///////////////////////////////////////////////////////////////////////////////

static int phys_access(HXCFE_FDCCTRL * fdc, int32_t cylinder, int32_t head, int32_t id, int32_t size, int fm, uint8_t * buffer, int write)
{
	int32_t fdcstatus,ret;

	if( cylinder < 0 || cylinder > 255 || head < 0 || head > 1 || id < 0 || id > 255 )
		return 0;

	fdcstatus = FDC_ACCESS_ERROR;

	if(write)
		ret = hxcfe_writeSectorFDC(fdc,(uint8_t)cylinder,(uint8_t)head,(uint8_t)id,size,fm?ISOIBM_FM_ENCODING:ISOIBM_MFM_ENCODING,1,buffer,size,&fdcstatus);
	else
		ret = hxcfe_readSectorFDC(fdc,(uint8_t)cylinder,(uint8_t)head,(uint8_t)id,size,fm?ISOIBM_FM_ENCODING:ISOIBM_MFM_ENCODING,1,buffer,size,&fdcstatus);

	return ( ret == 1 && fdcstatus == FDC_NOERROR );
}

// Find the disk geometry : physical sector size (256, 512 or 1024 bytes),
// first sector id (0 or 1), sectors per track, number of sides and formatted
// cylinders, encoding.
int liffs_probe_geometry(HXCFE_FDCCTRL * fdc, HXCFE_FLOPPY * floppy, liffs_geo * geo)
{
	uint8_t buffer[LIF_MAX_PHYS_SECTOR_SIZE];
	const int32_t sizes[] = { 256, 512, 1024 };
	int fm,id,s;

	memset(geo, 0, sizeof(liffs_geo));

	if( !fdc || !floppy )
		return 0;

	geo->first_id = -1;
	for(s=0;s<3 && geo->first_id < 0;s++)
	{
		for(fm=0;fm<2 && geo->first_id < 0;fm++)
		{
			for(id=0;id<2;id++)
			{
				if( phys_access(fdc, 0, 0, id, sizes[s], fm, buffer, 0) )
				{
					geo->first_id = id;
					geo->fm = fm;
					geo->sector_size = sizes[s];
					break;
				}
			}
		}
	}

	if( geo->first_id < 0 )
		return 0;

	while( geo->sectors_per_track < 255 && phys_access(fdc, 0, 0, geo->first_id + geo->sectors_per_track, geo->sector_size, geo->fm, buffer, 0) )
		geo->sectors_per_track++;

	geo->sides = 1;
	if( floppy->floppyNumberOfSide > 1 && phys_access(fdc, 0, 1, geo->first_id, geo->sector_size, geo->fm, buffer, 0) )
		geo->sides = 2;

	geo->cylinders = 1;
	while( geo->cylinders < floppy->floppyNumberOfTrack && geo->cylinders < 256 &&
		   phys_access(fdc, geo->cylinders, 0, geo->first_id, geo->sector_size, geo->fm, buffer, 0) )
	{
		geo->cylinders++;
	}

	geo->logical_per_sector = geo->sector_size / LIF_SECTOR_SIZE;
	geo->total_sectors = geo->cylinders * geo->sides * geo->sectors_per_track * geo->logical_per_sector;

	return ( geo->sectors_per_track > 0 );
}

// Logical (256 bytes) sector access. With bigger physical sectors : read /
// modify / write of the physical sector.
int liffs_access_sector(HXCFE_FDCCTRL * fdc, liffs_geo * geo, int32_t sector, uint8_t * buffer, int write)
{
	int32_t cylinder,head,id,physical,offset;
	uint8_t physbuf[LIF_MAX_PHYS_SECTOR_SIZE];

	if( !geo->sectors_per_track || !geo->logical_per_sector || sector < 0 || sector >= geo->total_sectors )
		return 0;

	physical = sector / geo->logical_per_sector;
	offset = ( sector % geo->logical_per_sector ) * LIF_SECTOR_SIZE;

	cylinder = physical / ( geo->sides * geo->sectors_per_track );
	head = ( physical / geo->sectors_per_track ) % geo->sides;
	id = geo->first_id + ( physical % geo->sectors_per_track );

	if( geo->sector_size == LIF_SECTOR_SIZE )
		return phys_access(fdc, cylinder, head, id, geo->sector_size, geo->fm, buffer, write);

	if( !phys_access(fdc, cylinder, head, id, geo->sector_size, geo->fm, physbuf, 0) )
		return 0;

	if( !write )
	{
		memcpy(buffer, &physbuf[offset], LIF_SECTOR_SIZE);
		return 1;
	}

	memcpy(&physbuf[offset], buffer, LIF_SECTOR_SIZE);

	return phys_access(fdc, cylinder, head, id, geo->sector_size, geo->fm, physbuf, 1);
}

// LIF volume size (in sectors) : LIF version 1 header geometry, else HP disk
// formats data area (spare / maintenance cylinders excluded).
int32_t liffs_volume_sectors(liffs_geo * geo, uint8_t * header)
{
	int32_t tracks,surfaces,sectors,cylinders;

	tracks = get_be32(&header[LIF_HDR_TRACKS]);
	surfaces = get_be32(&header[LIF_HDR_SURFACES]);
	sectors = get_be32(&header[LIF_HDR_SECTORS]);

	if( tracks > 0 && surfaces > 0 && sectors > 0 && tracks <= 256 && surfaces <= 2 && sectors <= 256 &&
		tracks * surfaces * sectors <= geo->total_sectors )
	{
		return tracks * surfaces * sectors;
	}

	cylinders = geo->cylinders;

	if( geo->sides == 2 && cylinders >= 79 )
		cylinders = 77;     // 3"5 double sided (HP 9122...) : 77 data cylinders
	else if( geo->sides == 2 && cylinders == 35 )
		cylinders = 33;     // 5"25 : 33 data cylinders

	return cylinders * geo->sides * geo->sectors_per_track * geo->logical_per_sector;
}

// Volume header check
int liffs_check_header(uint8_t * header, int32_t total_sectors)
{
	int32_t i,dir_start,dir_length;

	if( get_be16(&header[LIF_HDR_ID]) != 0x8000 || get_be16(&header[LIF_HDR_S3000_ID]) != 0x1000 )
		return 0;

	for(i=0;i<6;i++)
	{
		if( header[LIF_HDR_LABEL + i] < 0x20 || header[LIF_HDR_LABEL + i] > 0x7E )
			return 0;
	}

	dir_start = get_be32(&header[LIF_HDR_DIR_START]);
	dir_length = get_be32(&header[LIF_HDR_DIR_LENGTH]);

	if( dir_start < 1 || dir_length < 1 || dir_start >= total_sectors || dir_length > total_sectors - dir_start )
		return 0;

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Directory
///////////////////////////////////////////////////////////////////////////////

static uint8_t * dir_entry(liffs_ctx * ctx, int32_t index)
{
	return &ctx->dir[index * LIF_ENTRY_SIZE];
}

static int32_t entry_type(uint8_t * entry)
{
	return get_be16(&entry[LIF_ENTRY_TYPE]);
}

static int flush_dir(HXCFE_FSMNG * fsmng, liffs_ctx * ctx)
{
	int32_t i;

	for(i=0;i<ctx->dir_length;i++)
	{
		if( !liffs_access_sector(ctx->fdc, &ctx->geo, ctx->dir_start + i, &ctx->dir[i * LIF_SECTOR_SIZE], 1) )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"LIFFS : Directory write error !");
			return 0;
		}
	}

	return 1;
}

// Number of entries before the end of directory marker.
static int32_t used_entries(liffs_ctx * ctx)
{
	int32_t i;

	for(i=0;i<ctx->nb_entries;i++)
	{
		if( entry_type(dir_entry(ctx,i)) == LIF_TYPE_END )
			break;
	}

	return i;
}

// Last live (not purged) entry index, -1 if none. next_free : first free
// sector after the last file.
static int32_t last_live_entry(liffs_ctx * ctx, int32_t * next_free)
{
	int32_t i,last,count,end;
	uint8_t * entry;

	last = -1;
	*next_free = ctx->dir_start + ctx->dir_length;

	count = used_entries(ctx);
	for(i=0;i<count;i++)
	{
		entry = dir_entry(ctx,i);
		if( entry_type(entry) == LIF_TYPE_PURGED )
			continue;

		last = i;

		end = get_be32(&entry[LIF_ENTRY_START]) + get_be32(&entry[LIF_ENTRY_LENGTH]);
		if( end > *next_free )
			*next_free = end;
	}

	return last;
}

static char to_upper(char c)
{
	if( c >= 'a' && c <= 'z' )
		return c - 'a' + 'A';

	return c;
}

// Exact name match first, then case insensitive match.
static int find_entry(liffs_ctx * ctx, char * name)
{
	int32_t i,j,count,pass;
	uint8_t * entry;

	count = used_entries(ctx);

	for(pass=0;pass<2;pass++)
	{
		for(i=0;i<count;i++)
		{
			entry = dir_entry(ctx,i);
			if( entry_type(entry) == LIF_TYPE_PURGED )
				continue;

			for(j=0;j<LIF_NAME_SIZE;j++)
			{
				if( pass ? ( to_upper((char)entry[LIF_ENTRY_NAME + j]) != to_upper(name[j]) ) : ( (char)entry[LIF_ENTRY_NAME + j] != name[j] ) )
					break;
			}

			if( j == LIF_NAME_SIZE )
				return i;
		}
	}

	return -1;
}

///////////////////////////////////////////////////////////////////////////////
// File names
///////////////////////////////////////////////////////////////////////////////

static int is_hex(char c)
{
	return ( c >= '0' && c <= '9' ) || ( c >= 'a' && c <= 'f' ) || ( c >= 'A' && c <= 'F' );
}

// "/NAME.TTTT" -> name (10 chars, space padded) + type.
// new_name : name of a file to create (strict LIF name check), else name of
// an existing file (any printable char).
static int parse_file_path(const char * path, char * name, int32_t * type, int new_name)
{
	const char * dot;
	char c;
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

	*type = LIF_TYPE_DEFAULT;

	dot = strrchr(path,'.');
	if(dot)
	{
		len = (int)strlen(dot + 1);
		if( len == 4 && is_hex(dot[1]) && is_hex(dot[2]) && is_hex(dot[3]) && is_hex(dot[4]) )
		{
			*type = (int32_t)strtol(dot + 1, NULL, 16);
			if( *type == LIF_TYPE_PURGED || *type == LIF_TYPE_END )
				return 0;
		}
	}
	else
	{
		dot = path + strlen(path);
	}

	len = (int)(dot - path);
	if( len < 1 || len > LIF_NAME_SIZE )
		return 0;

	memset(name, ' ', LIF_NAME_SIZE);

	for(i=0;i<len;i++)
	{
		c = path[i];

		if( (unsigned char)c < 0x20 || (unsigned char)c > 0x7E )
			return 0;

		if( new_name )
		{
			if( !( ( c >= 'A' && c <= 'Z' ) || ( c >= 'a' && c <= 'z' ) ) && ( !i || !( ( c >= '0' && c <= '9' ) || c == '_' ) ) )
				return 0;
		}

		name[i] = c;
	}

	return 1;
}

static void format_name(uint8_t * entry, char * outname)
{
	int i,len;

	len = LIF_NAME_SIZE;
	while( len && entry[LIF_ENTRY_NAME + len - 1] == ' ' )
		len--;

	for(i=0;i<len;i++)
	{
		outname[i] = (char)entry[LIF_ENTRY_NAME + i];
		if( (unsigned char)outname[i] < 0x20 || (unsigned char)outname[i] > 0x7E )
			outname[i] = '_';
	}

	sprintf(&outname[len], ".%.4X", (unsigned int)entry_type(entry));
}

///////////////////////////////////////////////////////////////////////////////
// File system manager interface
///////////////////////////////////////////////////////////////////////////////

void init_lif(HXCFE_FSMNG * fsmng)
{
}

int32_t lif_umountImage(HXCFE_FSMNG * fsmng);
int32_t lif_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle);
int32_t lif_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle);

int32_t lif_mountImage(HXCFE_FSMNG * fsmng, HXCFE_FLOPPY *floppy)
{
	liffs_ctx * ctx;
	int32_t i;

	if(!floppy || !fsmng)
		return HXCFE_BADPARAMETER;

	if(fsmng->internal)
		lif_umountImage(fsmng);

	fsmng->fp = floppy;
	fsmng->trackperdisk = floppy->floppyNumberOfTrack;
	fsmng->sidepertrack = floppy->floppyNumberOfSide;
	fsmng->sectorsize = LIF_SECTOR_SIZE;

	if(fsmng->fdc)
		hxcfe_deinitFDC (fsmng->fdc);

	fsmng->fdc = hxcfe_initFDC (fsmng->hxcfe);
	if(!fsmng->fdc)
		return HXCFE_INTERNALERROR;

	if(hxcfe_insertDiskFDC (fsmng->fdc,floppy) != HXCFE_NOERROR)
		goto error;

	ctx = calloc(1, sizeof(liffs_ctx));
	if(!ctx)
		goto error;

	ctx->fdc = fsmng->fdc;

	if( !liffs_probe_geometry(ctx->fdc, floppy, &ctx->geo) ||
		!liffs_access_sector(ctx->fdc, &ctx->geo, 0, ctx->header, 0) ||
		!liffs_check_header(ctx->header, liffs_volume_sectors(&ctx->geo, ctx->header)) )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"LIFFS : No LIF volume header found");
		free(ctx);
		goto error;
	}

	ctx->volume_sectors = liffs_volume_sectors(&ctx->geo, ctx->header);
	ctx->dir_start = get_be32(&ctx->header[LIF_HDR_DIR_START]);
	ctx->dir_length = get_be32(&ctx->header[LIF_HDR_DIR_LENGTH]);
	ctx->nb_entries = ctx->dir_length * ( LIF_SECTOR_SIZE / LIF_ENTRY_SIZE );

	ctx->dir = malloc(ctx->dir_length * LIF_SECTOR_SIZE);
	if(!ctx->dir)
	{
		free(ctx);
		goto error;
	}

	for(i=0;i<ctx->dir_length;i++)
	{
		if( !liffs_access_sector(ctx->fdc, &ctx->geo, ctx->dir_start + i, &ctx->dir[i * LIF_SECTOR_SIZE], 0) )
		{
			fsmng->hxcfe->hxc_printf(MSG_DEBUG,"LIFFS : Directory read error");
			free(ctx->dir);
			free(ctx);
			goto error;
		}
	}

	// The handle tables are shared with the other file systems managers
	// (and may have been filled by a previous mount attempt) : reset them.
	memset(fsmng->handletable,0,sizeof(fsmng->handletable));
	memset(fsmng->dirhandletable,0,sizeof(fsmng->dirhandletable));

	fsmng->sectorpertrack = ctx->geo.sectors_per_track;
	fsmng->internal = ctx;

	fsmng->hxcfe->hxc_printf(MSG_DEBUG,"LIFFS : LIF volume \"%.6s\" mounted (%d cylinders, %d side(s), %d sectors per track, volume : %d sectors, directory : %d sectors)",
								&ctx->header[LIF_HDR_LABEL],ctx->geo.cylinders,ctx->geo.sides,ctx->geo.sectors_per_track,ctx->volume_sectors,ctx->dir_length);

	return HXCFE_NOERROR;

error:
	hxcfe_deinitFDC (fsmng->fdc);
	fsmng->fdc = 0;

	return HXCFE_INTERNALERROR;
}

int32_t lif_umountImage(HXCFE_FSMNG * fsmng)
{
	liffs_ctx * ctx;
	int i;

	ctx = get_ctx(fsmng);
	if(ctx)
	{
		// Flush and close all the remaining handles.
		for(i=0;i<LIF_MAX_HANDLES;i++)
		{
			if(fsmng->handletable[i])
				lif_closeFile(fsmng, i + 1);

			if(fsmng->dirhandletable[i])
				lif_closeDir(fsmng, i + 1);
		}

		free(ctx->dir);
		free(ctx);
		fsmng->internal = 0;
	}

	if(fsmng->fdc)
	{
		hxcfe_deinitFDC (fsmng->fdc);
		fsmng->fdc = 0;
	}

	return HXCFE_NOERROR;
}

int32_t lif_getFreeSpace(HXCFE_FSMNG * fsmng)
{
	liffs_ctx * ctx;
	int32_t next_free;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	last_live_entry(ctx, &next_free);

	if( next_free > ctx->volume_sectors )
		return 0;

	return ( ctx->volume_sectors - next_free ) * LIF_SECTOR_SIZE;
}

int32_t lif_getTotalSpace(HXCFE_FSMNG * fsmng)
{
	liffs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return ( ctx->volume_sectors - ( ctx->dir_start + ctx->dir_length ) ) * LIF_SECTOR_SIZE;
}

int32_t lif_openDir(HXCFE_FSMNG * fsmng, char * path)
{
	liffs_dir * dir;
	int32_t i;

	if( !get_ctx(fsmng) || !path )
		return HXCFE_ACCESSERROR;

	// No folder on LIF volumes : root only.
	while( *path == '/' || *path == '\\' )
		path++;

	if( *path )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < LIF_MAX_HANDLES && fsmng->dirhandletable[i] )
	{
		i++;
	}

	if( i == LIF_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = calloc(1, sizeof(liffs_dir));
	if(!dir)
		return HXCFE_ACCESSERROR;

	fsmng->dirhandletable[i] = dir;

	return i + 1;
}

int32_t lif_readDir(HXCFE_FSMNG * fsmng,int32_t dirhandle,HXCFE_FSENTRY * dirent)
{
	liffs_ctx * ctx;
	liffs_dir * dir;
	uint8_t * entry;
	int32_t count;

	ctx = get_ctx(fsmng);

	if( !ctx || !dirent || dirhandle <= 0 || dirhandle > LIF_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = (liffs_dir *)fsmng->dirhandletable[dirhandle-1];
	if(!dir)
		return HXCFE_ACCESSERROR;

	count = used_entries(ctx);

	while( dir->index < count )
	{
		entry = dir_entry(ctx, dir->index);
		dir->index++;

		if( entry_type(entry) == LIF_TYPE_PURGED )
			continue;

		memset(dirent, 0, sizeof(HXCFE_FSENTRY));
		format_name(entry, dirent->entryname);
		dirent->size = get_be32(&entry[LIF_ENTRY_LENGTH]) * LIF_SECTOR_SIZE;
		dirent->isdir = 0;
		dirent->flags = 0;

		return HXCFE_VALIDFILE;
	}

	return HXCFE_NOERROR;
}

int32_t lif_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle)
{
	if( dirhandle > 0 && dirhandle <= LIF_MAX_HANDLES )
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

static int load_file(HXCFE_FSMNG * fsmng, liffs_ctx * ctx, uint8_t * entry, liffs_file * file)
{
	int32_t start,length,i;

	start = get_be32(&entry[LIF_ENTRY_START]);
	length = get_be32(&entry[LIF_ENTRY_LENGTH]);

	file->size = 0;
	file->buffer = NULL;

	if( !length )
		return 1;

	if( start < 0 || length < 0 || start >= ctx->volume_sectors || length > ctx->volume_sectors - start )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"LIFFS : Bad file location (start %d, %d sectors) !",start,length);
		return 0;
	}

	file->buffer = malloc(length * LIF_SECTOR_SIZE);
	if(!file->buffer)
		return 0;

	for(i=0;i<length;i++)
	{
		if( !liffs_access_sector(ctx->fdc, &ctx->geo, start + i, &file->buffer[i * LIF_SECTOR_SIZE], 0) )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"LIFFS : Read error (sector %d) !",start + i);
			free(file->buffer);
			file->buffer = NULL;
			return 0;
		}
	}

	file->size = length * LIF_SECTOR_SIZE;
	file->buffer_size = file->size;

	return 1;
}

static int32_t alloc_file_handle(HXCFE_FSMNG * fsmng, char * filename, int write_mode)
{
	liffs_ctx * ctx;
	liffs_file * file;
	int32_t i,index,next_free;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < LIF_MAX_HANDLES && fsmng->handletable[i] )
	{
		i++;
	}

	if( i == LIF_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	file = calloc(1, sizeof(liffs_file));
	if(!file)
		return HXCFE_ACCESSERROR;

	if( !parse_file_path(filename, file->name, &file->type, write_mode) )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"LIFFS : Invalid file name : %s",filename);
		free(file);
		return HXCFE_ACCESSERROR;
	}

	file->write_mode = write_mode;

	index = find_entry(ctx, file->name);

	if(!write_mode)
	{
		if( index < 0 || !load_file(fsmng, ctx, dir_entry(ctx,index), file) )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}
	else
	{
		// Replace an existing file : purge it.
		if( index >= 0 )
		{
			set_be16(&dir_entry(ctx,index)[LIF_ENTRY_TYPE], LIF_TYPE_PURGED);
			if( !flush_dir(fsmng, ctx) )
			{
				free(file);
				return HXCFE_ACCESSERROR;
			}
		}

		// A directory entry must be available.
		if( last_live_entry(ctx, &next_free) + 1 >= ctx->nb_entries )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"LIFFS : Directory full !");
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}

	fsmng->handletable[i] = file;

	return i + 1;
}

static liffs_file * get_file(HXCFE_FSMNG * fsmng, int32_t filehandle)
{
	if( !fsmng || filehandle <= 0 || filehandle > LIF_MAX_HANDLES )
		return NULL;

	return (liffs_file *)fsmng->handletable[filehandle-1];
}

int32_t lif_openFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 0);
}

int32_t lif_createFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 1);
}

// Maximum file size which can be stored now (contiguous space after the last file).
static int32_t max_write_size(liffs_ctx * ctx)
{
	int32_t next_free;

	if( last_live_entry(ctx, &next_free) + 1 >= ctx->nb_entries || next_free >= ctx->volume_sectors )
		return 0;

	return ( ctx->volume_sectors - next_free ) * LIF_SECTOR_SIZE;
}

int32_t lif_writeFile(HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	liffs_ctx * ctx;
	liffs_file * file;
	int32_t max_size,new_size;
	uint8_t * new_buffer;

	ctx = get_ctx(fsmng);
	file = get_file(fsmng, filehandle);

	if( !ctx || !file || !file->write_mode || !buffer || size < 0 )
		return HXCFE_ACCESSERROR;

	max_size = max_write_size(ctx);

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

int32_t lif_readFile( HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	liffs_file * file;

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

// Write a new file after the last file of the disk.
static int store_file(HXCFE_FSMNG * fsmng, liffs_ctx * ctx, liffs_file * file)
{
	int32_t index,next_free,nb_sectors,i,chunk;
	uint8_t sector[LIF_SECTOR_SIZE];
	uint8_t * entry;
	time_t now;
	struct tm * date;

	nb_sectors = ( file->size + ( LIF_SECTOR_SIZE - 1 ) ) / LIF_SECTOR_SIZE;

	index = last_live_entry(ctx, &next_free) + 1;

	if( index >= ctx->nb_entries )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"LIFFS : Directory full !");
		return 0;
	}

	if( next_free > ctx->volume_sectors || nb_sectors > ctx->volume_sectors - next_free )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"LIFFS : Not enough space to store the file !");
		return 0;
	}

	for(i=0;i<nb_sectors;i++)
	{
		memset(sector, 0, LIF_SECTOR_SIZE);

		chunk = file->size - ( i * LIF_SECTOR_SIZE );
		if( chunk > LIF_SECTOR_SIZE )
			chunk = LIF_SECTOR_SIZE;

		memcpy(sector, &file->buffer[i * LIF_SECTOR_SIZE], chunk);

		if( !liffs_access_sector(ctx->fdc, &ctx->geo, next_free + i, sector, 1) )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"LIFFS : Write error (sector %d) !",next_free + i);
			return 0;
		}
	}

	entry = dir_entry(ctx, index);
	memset(entry, 0, LIF_ENTRY_SIZE);

	memcpy(&entry[LIF_ENTRY_NAME], file->name, LIF_NAME_SIZE);
	set_be16(&entry[LIF_ENTRY_TYPE], file->type);
	set_be32(&entry[LIF_ENTRY_START], next_free);
	set_be32(&entry[LIF_ENTRY_LENGTH], nb_sectors);

	now = time(NULL);
	date = localtime(&now);
	if(date)
	{
		entry[LIF_ENTRY_DATE + 0] = to_bcd(date->tm_year % 100);
		entry[LIF_ENTRY_DATE + 1] = to_bcd(date->tm_mon + 1);
		entry[LIF_ENTRY_DATE + 2] = to_bcd(date->tm_mday);
		entry[LIF_ENTRY_DATE + 3] = to_bcd(date->tm_hour);
		entry[LIF_ENTRY_DATE + 4] = to_bcd(date->tm_min);
		entry[LIF_ENTRY_DATE + 5] = to_bcd(date->tm_sec);
	}

	set_be16(&entry[LIF_ENTRY_VOLUME], 0x8001);

	// New end of directory (the purged entries after the last file are dropped).
	if( index + 1 < ctx->nb_entries )
		memset(dir_entry(ctx, index + 1), 0xFF, LIF_ENTRY_SIZE);

	return flush_dir(fsmng, ctx);
}

int32_t lif_deleteFile(HXCFE_FSMNG * fsmng, char * filename)
{
	liffs_ctx * ctx;
	char name[LIF_NAME_SIZE];
	int32_t type,index;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	if( !parse_file_path(filename, name, &type, 0) )
		return HXCFE_ACCESSERROR;

	index = find_entry(ctx, name);
	if( index < 0 )
		return HXCFE_ACCESSERROR;

	set_be16(&dir_entry(ctx,index)[LIF_ENTRY_TYPE], LIF_TYPE_PURGED);

	if( !flush_dir(fsmng, ctx) )
		return HXCFE_ACCESSERROR;

	return HXCFE_NOERROR;
}

int32_t lif_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	liffs_ctx * ctx;
	liffs_file * file;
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

int32_t lif_createDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	// No folder on LIF volumes.
	return HXCFE_ACCESSERROR;
}

int32_t lif_removeDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	return HXCFE_ACCESSERROR;
}

int32_t lif_ftell( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	liffs_file * file;

	file = get_file(fsmng, filehandle);
	if(!file)
		return HXCFE_ACCESSERROR;

	return file->pos;
}

int32_t lif_fseek( HXCFE_FSMNG * fsmng,int32_t filehandle,int32_t offset,int32_t origin)
{
	liffs_file * file;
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

int lif_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue)
{
	static const char fs_plug_id[] = "FS_LIF";
	static const char fs_plug_desc[] = "HP LIF";

	fs_plugins_ptr fs_plug_funcs=
	{
		.fsmng_init              = (fn_fsmng_init)            init_lif,

		.fsmng_mountImage        = (fn_fsmng_mountImage)      lif_mountImage,
		.fsmng_umountImage       = (fn_fsmng_umountImage)     lif_umountImage,

		.fsmng_getFreeSpace      = (fn_fsmng_getFreeSpace)    lif_getFreeSpace,
		.fsmng_getTotalSpace     = (fn_fsmng_getTotalSpace)   lif_getTotalSpace,
		.fsmng_deleteFile        = (fn_fsmng_deleteFile)      lif_deleteFile,

		.fsmng_openFile          = (fn_fsmng_openFile)        lif_openFile,
		.fsmng_closeFile         = (fn_fsmng_closeFile)       lif_closeFile,

		.fsmng_createFile        = (fn_fsmng_createFile)      lif_createFile,
		.fsmng_writeFile         = (fn_fsmng_writeFile)       lif_writeFile,
		.fsmng_readFile          = (fn_fsmng_readFile)        lif_readFile,
		.fsmng_ftell             = (fn_fsmng_ftell)           lif_ftell,
		.fsmng_fseek             = (fn_fsmng_fseek)           lif_fseek,
		.fsmng_createDir         = (fn_fsmng_createDir)       lif_createDir,
		.fsmng_removeDir         = (fn_fsmng_removeDir)       lif_removeDir,
		.fsmng_openDir           = (fn_fsmng_openDir)         lif_openDir,
		.fsmng_readDir           = (fn_fsmng_readDir)         lif_readDir,
		.fsmng_closeDir          = (fn_fsmng_closeDir)        lif_closeDir,

		.fsmng_getplugininfos    = (fn_fsmng_getplugininfos)  lif_libGetPluginInfo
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
