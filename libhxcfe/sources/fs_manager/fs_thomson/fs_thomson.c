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
// File : fs_thomson.c
// Contains: Thomson MO5/TO7/TO8 (BASIC DOS) File system manager functions
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// Thomson DOS disks : 16 sectors per track (IDs 1 to 16), 256 bytes (MFM) or
// 128 bytes (single density, FM) sectors. Each disk face is an independent
// volume (DOS units 0/1).
//
//  - The face is divided in blocks of 8 sectors (half tracks) :
//    block n = track n/2, sectors 1-8 (n even) or 9-16 (n odd).
//  - Track 20 : directory track.
//      sector 1    : disk name (8 chars).
//      sector 2    : FAT. Byte 0 : 0x00, then one byte per block :
//                    0xFF : free, 0xFE : reserved (track 20, DOS...),
//                    0x00-0xBF : next block of the file,
//                    0xC1-0xC8 : last block of the file (low nibble : number
//                    of sectors used in this block).
//      sectors 3-16: directory, 32 bytes entries : name (8), extension (3),
//                    file type, ASCII flag, first block, number of bytes used
//                    in the last sector (16 bits big endian), comment...
//                    Name byte 0 : 0xFF : free entry, 0x00 : deleted file.
//
// If the two faces of a double sided disk contain a Thomson file system, they
// are shown as the "FACE0" and "FACE1" folders, else the files are at the root.
//
// The file contents are read and written as-is (exact size). New files get a
// file type from their extension (BAS/BAT : BASIC, BIN/MAP : binary, TXT/ASM :
// ASCII text, DAT : ASCII data, others : binary). A replaced file keeps its
// file type.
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
#include "fs_manager/fs_manager.h"
#include "libhxcfe.h"
#include "fs_manager/fs_manager_access.h"

#include "floppy_loader.h"
#include "floppy_utils.h"

#include "fs_thomson.h"

#define THOMSON_MAX_HANDLES      128

#define THOMSON_DIR_TRACK        20
#define THOMSON_NAME_SECTOR      1
#define THOMSON_FAT_SECTOR       2
#define THOMSON_FIRST_DIR_SECTOR 3
#define THOMSON_LAST_DIR_SECTOR  16
#define THOMSON_SECTORS          16
#define THOMSON_BLOCK_SECTORS    8

#define THOMSON_ENTRY_SIZE       32
#define THOMSON_ENTRY_NAME       0
#define THOMSON_ENTRY_EXT        8
#define THOMSON_ENTRY_TYPE       11
#define THOMSON_ENTRY_FLAG       12
#define THOMSON_ENTRY_BLOCK      13
#define THOMSON_ENTRY_LASTBYTES  14
#define THOMSON_ENTRY_COMMENT    16

#define THOMSON_FAT_FREE         0xFF
#define THOMSON_FAT_RESERVED     0xFE
#define THOMSON_FAT_LAST         0xC0

#define THOMSON_ENTRY_FREE       0xFF
#define THOMSON_ENTRY_DELETED    0x00

typedef struct thomson_face_
{
	int32_t side;
	int32_t sector_size;
	int32_t fm;
	int32_t tracks;
	int32_t nb_blocks;
	uint8_t fat[THOMSON_MAX_SECTOR_SIZE];
}thomson_face;

typedef struct thomsonfs_ctx_
{
	HXCFE_SECTORACCESS * ss;
	thomson_face faces[2];
	int32_t nb_faces;
}thomsonfs_ctx;

typedef struct thomsonfs_file_
{
	int32_t face;
	char name[8];
	char ext[3];
	int32_t type;
	int32_t flag;
	int32_t write_mode;

	uint8_t * buffer;
	int32_t size;
	int32_t buffer_size;
	int32_t pos;
}thomsonfs_file;

typedef struct thomsonfs_dir_
{
	int32_t is_root;    // Root of a 2 faces disk : faces folders
	int32_t face;
	int32_t sector;
	int32_t index;
}thomsonfs_dir;

typedef struct type_map_
{
	const char * ext;
	uint8_t type;
	uint8_t flag;
}type_map;

static const type_map types_map[]=
{
	{ "BAS", 0x00, 0x00 },
	{ "BAT", 0x00, 0x00 },
	{ "BIN", 0x02, 0x00 },
	{ "MAP", 0x02, 0x00 },
	{ "TXT", 0x03, 0xFF },
	{ "ASM", 0x03, 0xFF },
	{ "DAT", 0x01, 0xFF },
	{ NULL,  0x02, 0x00 }    // Default : binary
};

///////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////

static thomsonfs_ctx * get_ctx(HXCFE_FSMNG * fsmng)
{
	if(!fsmng)
		return NULL;

	return (thomsonfs_ctx *)fsmng->internal;
}

static char to_upper(char c)
{
	if( c >= 'a' && c <= 'z' )
		return c - 'a' + 'A';

	return c;
}

///////////////////////////////////////////////////////////////////////////////
// Sector access
///////////////////////////////////////////////////////////////////////////////

static int access_sector(thomsonfs_ctx * ctx, thomson_face * face, int32_t track, int32_t sector, uint8_t * buffer, int write)
{
	int32_t fdcstatus,ret;

	fdcstatus = FDC_ACCESS_ERROR;

	if(write)
		ret = hxcfe_writeSectorData(ctx->ss, track, face->side, sector, 1, face->sector_size, face->fm ? ISOIBM_FM_ENCODING : ISOIBM_MFM_ENCODING, buffer, &fdcstatus);
	else
		ret = hxcfe_readSectorData(ctx->ss, track, face->side, sector, 1, face->sector_size, face->fm ? ISOIBM_FM_ENCODING : ISOIBM_MFM_ENCODING, buffer, &fdcstatus);

	return ( ret == 1 && fdcstatus == FDC_NOERROR );
}

static int access_block_sector(thomsonfs_ctx * ctx, thomson_face * face, int32_t block, int32_t index, uint8_t * buffer, int write)
{
	return access_sector(ctx, face, block / 2, ( ( block & 1 ) * THOMSON_BLOCK_SECTORS ) + index + 1, buffer, write);
}

static int write_fat(thomsonfs_ctx * ctx, thomson_face * face)
{
	return access_sector(ctx, face, THOMSON_DIR_TRACK, THOMSON_FAT_SECTOR, face->fat, 1);
}

///////////////////////////////////////////////////////////////////////////////
// Disk format / checks
///////////////////////////////////////////////////////////////////////////////

// FAT check : byte 0 = 0x00, directory track blocks reserved, valid values only.
int thomsonfs_check_fat(uint8_t * fat, int32_t nb_blocks)
{
	int32_t i;
	uint8_t v;

	if( fat[0] != 0x00 || nb_blocks <= ( THOMSON_DIR_TRACK * 2 ) + 1 )
		return 0;

	if( fat[1 + ( THOMSON_DIR_TRACK * 2 )] != THOMSON_FAT_RESERVED || fat[2 + ( THOMSON_DIR_TRACK * 2 )] != THOMSON_FAT_RESERVED )
		return 0;

	for(i=0;i<nb_blocks;i++)
	{
		v = fat[i + 1];

		if( v == THOMSON_FAT_FREE || v == THOMSON_FAT_RESERVED )
			continue;

		if( v > THOMSON_FAT_LAST && v <= THOMSON_FAT_LAST + THOMSON_BLOCK_SECTORS )
			continue;

		if( v < nb_blocks && v != i )
			continue;

		return 0;
	}

	return 1;
}

// Format a blank Thomson DOS face (raw image, tracks * 16 sectors, logical order).
int thomsonfs_format(uint8_t * image, int32_t tracks, int32_t sector_size, const char * name)
{
	uint8_t * track20;
	int i;

	if( !image || tracks <= THOMSON_DIR_TRACK || ( sector_size != 128 && sector_size != 256 ) || tracks * 2 >= sector_size )
		return 0;

	memset(image, 0xE5, tracks * THOMSON_SECTORS * sector_size);

	track20 = &image[THOMSON_DIR_TRACK * THOMSON_SECTORS * sector_size];
	memset(track20, 0xFF, THOMSON_SECTORS * sector_size);

	// Name sector
	memset(track20, ' ', 11);
	for(i=0;i<8 && name && name[i];i++)
		track20[i] = (uint8_t)name[i];

	track20[1 + ( THOMSON_DIR_TRACK * 2 )] = THOMSON_FAT_RESERVED;
	track20[2 + ( THOMSON_DIR_TRACK * 2 )] = THOMSON_FAT_RESERVED;

	// FAT
	track20[sector_size] = 0x00;
	track20[sector_size + 1 + ( THOMSON_DIR_TRACK * 2 )] = THOMSON_FAT_RESERVED;
	track20[sector_size + 2 + ( THOMSON_DIR_TRACK * 2 )] = THOMSON_FAT_RESERVED;

	// Directory sectors (3-16) : 0xFF (free entries).

	return 1;
}

// Find a Thomson DOS file system on a face.
static int probe_face(thomsonfs_ctx * ctx, HXCFE_FLOPPY * floppy, int32_t side, thomson_face * face)
{
	uint8_t buffer[THOMSON_MAX_SECTOR_SIZE];
	const int32_t sizes[] = { 256, 128 };
	int s,fm;

	memset(face, 0, sizeof(thomson_face));
	face->side = side;

	for(s=0;s<2 && !face->sector_size;s++)
	{
		for(fm=0;fm<2;fm++)
		{
			face->sector_size = sizes[s];
			face->fm = fm;
			if( access_sector(ctx, face, THOMSON_DIR_TRACK, THOMSON_FAT_SECTOR, face->fat, 0) )
				break;

			face->sector_size = 0;
		}
	}

	if( !face->sector_size )
		return 0;

	// Formatted tracks on this face
	face->tracks = 0;
	while( face->tracks < floppy->floppyNumberOfTrack && face->tracks < 256 && access_sector(ctx, face, face->tracks, 1, buffer, 0) )
		face->tracks++;

	face->nb_blocks = face->tracks * 2;
	if( face->nb_blocks > face->sector_size - 1 )
		face->nb_blocks = face->sector_size - 1;

	return thomsonfs_check_fat(face->fat, face->nb_blocks);
}

///////////////////////////////////////////////////////////////////////////////
// Names
///////////////////////////////////////////////////////////////////////////////

// "NAME.EXT" -> name[8] / ext[3] (space padded). The name ends at the first dot.
// new_name : file to create (strict check, upper case).
static int parse_name(const char * filename, char * name, char * ext, int new_name)
{
	const char * dot;
	int i,len;
	char c;

	dot = strchr(filename, '.');
	if( !dot )
		dot = filename + strlen(filename);

	len = (int)(dot - filename);
	if( len < 1 || len > 8 || ( *dot && strlen(dot + 1) > 3 ) )
		return 0;

	memset(name, ' ', 8);
	memset(ext, ' ', 3);

	for(i=0;i<len;i++)
	{
		c = filename[i];
		if( new_name )
		{
			c = to_upper(c);
			if( !( ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || c == '-' || c == '_' ) )
				return 0;
		}
		else if( (unsigned char)c < 0x20 || (unsigned char)c > 0x7E )
			return 0;

		name[i] = c;
	}

	if( *dot )
	{
		dot++;
		for(i=0;dot[i];i++)
		{
			c = dot[i];
			if( new_name )
			{
				c = to_upper(c);
				if( !( ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || c == '-' || c == '_' ) )
					return 0;
			}
			else if( (unsigned char)c < 0x20 || (unsigned char)c > 0x7E )
				return 0;

			ext[i] = c;
		}
	}

	return 1;
}

// Path -> face + file name. Returns the file name part, NULL if invalid.
static const char * resolve_path(thomsonfs_ctx * ctx, const char * path, int32_t * face)
{
	while( *path == '/' || *path == '\\' )
		path++;

	*face = 0;

	if( ctx->nb_faces > 1 )
	{
		if( ( path[0] != 'F' && path[0] != 'f' ) || ( path[1] != 'A' && path[1] != 'a' ) ||
			( path[2] != 'C' && path[2] != 'c' ) || ( path[3] != 'E' && path[3] != 'e' ) ||
			( path[4] != '0' && path[4] != '1' ) || ( path[5] != '/' && path[5] != '\\' && path[5] != 0 ) )
			return NULL;

		*face = path[4] - '0';
		path += 5;

		while( *path == '/' || *path == '\\' )
			path++;
	}

	return path;
}

static void format_name(uint8_t * entry, char * outname)
{
	int i,j,len;

	j = 0;
	len = 8;
	while( len && entry[THOMSON_ENTRY_NAME + len - 1] == ' ' )
		len--;

	for(i=0;i<len;i++)
		outname[j++] = (char)entry[THOMSON_ENTRY_NAME + i];

	len = 3;
	while( len && entry[THOMSON_ENTRY_EXT + len - 1] == ' ' )
		len--;

	if(len)
	{
		outname[j++] = '.';
		for(i=0;i<len;i++)
			outname[j++] = (char)entry[THOMSON_ENTRY_EXT + i];
	}

	outname[j] = 0;

	for(i=0;i<j;i++)
	{
		if( (unsigned char)outname[i] < 0x20 || (unsigned char)outname[i] > 0x7E || outname[i] == '/' || outname[i] == '\\' )
			outname[i] = '_';
	}
}

static int entry_match(uint8_t * entry, char * name, char * ext)
{
	int i;

	for(i=0;i<8;i++)
	{
		if( to_upper((char)entry[THOMSON_ENTRY_NAME + i]) != to_upper(name[i]) )
			return 0;
	}

	for(i=0;i<3;i++)
	{
		if( to_upper((char)entry[THOMSON_ENTRY_EXT + i]) != to_upper(ext[i]) )
			return 0;
	}

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Directory
///////////////////////////////////////////////////////////////////////////////

// Find a file (name != NULL) or a free entry (name == NULL).
// Returns 1 if found, 0 if not found, -1 on error. dirsector : sector content.
static int find_entry(thomsonfs_ctx * ctx, thomson_face * face, char * name, char * ext, int32_t * sector, int32_t * index, uint8_t * dirsector)
{
	int32_t s,i;
	uint8_t * entry;

	for(s=THOMSON_FIRST_DIR_SECTOR;s<=THOMSON_LAST_DIR_SECTOR;s++)
	{
		if( !access_sector(ctx, face, THOMSON_DIR_TRACK, s, dirsector, 0) )
			return -1;

		for(i=0;i<face->sector_size / THOMSON_ENTRY_SIZE;i++)
		{
			entry = &dirsector[i * THOMSON_ENTRY_SIZE];

			if( name )
			{
				if( entry[0] == THOMSON_ENTRY_FREE || entry[0] == THOMSON_ENTRY_DELETED )
					continue;

				if( !entry_match(entry, name, ext) )
					continue;
			}
			else
			{
				if( entry[0] != THOMSON_ENTRY_FREE && entry[0] != THOMSON_ENTRY_DELETED )
					continue;
			}

			*sector = s;
			*index = i;
			return 1;
		}
	}

	return 0;
}

static int32_t count_blocks(thomson_face * face, uint8_t value)
{
	int32_t i,cnt;

	cnt = 0;
	for(i=0;i<face->nb_blocks;i++)
	{
		if( face->fat[i + 1] == value )
			cnt++;
	}

	return cnt;
}

static int32_t block_size(thomson_face * face)
{
	return THOMSON_BLOCK_SECTORS * face->sector_size;
}

///////////////////////////////////////////////////////////////////////////////
// File system manager interface
///////////////////////////////////////////////////////////////////////////////

void init_thomson(HXCFE_FSMNG * fsmng)
{
}

int32_t thomson_umountImage(HXCFE_FSMNG * fsmng);
int32_t thomson_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle);
int32_t thomson_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle);

int32_t thomson_mountImage(HXCFE_FSMNG * fsmng, HXCFE_FLOPPY *floppy)
{
	thomsonfs_ctx * ctx;
	thomson_face face;
	int32_t side;

	if(!floppy || !fsmng)
		return HXCFE_BADPARAMETER;

	if(fsmng->internal)
		thomson_umountImage(fsmng);

	fsmng->fp = floppy;
	fsmng->trackperdisk = floppy->floppyNumberOfTrack;
	fsmng->sidepertrack = floppy->floppyNumberOfSide;
	fsmng->sectorpertrack = THOMSON_SECTORS;

	ctx = calloc(1, sizeof(thomsonfs_ctx));
	if(!ctx)
		return HXCFE_INTERNALERROR;

	ctx->ss = hxcfe_initSectorAccess(fsmng->hxcfe, floppy);
	if(!ctx->ss)
	{
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	// The faces sides ID can be 0 on both sides (Thomson FD images).
	hxcfe_setSectorAccessFlags(ctx->ss, SECTORACCESS_IGNORE_SIDE_ID);

	for(side=0;side<floppy->floppyNumberOfSide && side<2;side++)
	{
		if( probe_face(ctx, floppy, side, &face) )
		{
			memcpy(&ctx->faces[ctx->nb_faces], &face, sizeof(thomson_face));
			ctx->nb_faces++;
		}
	}

	if( !ctx->nb_faces )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"THOMSONFS : No Thomson DOS file system found");
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	// The handle tables are shared with the other file systems managers
	// (and may have been filled by a previous mount attempt) : reset them.
	memset(fsmng->handletable,0,sizeof(fsmng->handletable));
	memset(fsmng->dirhandletable,0,sizeof(fsmng->dirhandletable));

	fsmng->sectorsize = ctx->faces[0].sector_size;
	fsmng->internal = ctx;

	fsmng->hxcfe->hxc_printf(MSG_DEBUG,"THOMSONFS : %d face(s) mounted (%d tracks, %d bytes sectors)",ctx->nb_faces,ctx->faces[0].tracks,ctx->faces[0].sector_size);

	return HXCFE_NOERROR;
}

int32_t thomson_umountImage(HXCFE_FSMNG * fsmng)
{
	thomsonfs_ctx * ctx;
	int i;

	ctx = get_ctx(fsmng);
	if(ctx)
	{
		// Flush and close all the remaining handles.
		for(i=0;i<THOMSON_MAX_HANDLES;i++)
		{
			if(fsmng->handletable[i])
				thomson_closeFile(fsmng, i + 1);

			if(fsmng->dirhandletable[i])
				thomson_closeDir(fsmng, i + 1);
		}

		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		fsmng->internal = 0;
	}

	return HXCFE_NOERROR;
}

int32_t thomson_getFreeSpace(HXCFE_FSMNG * fsmng)
{
	thomsonfs_ctx * ctx;
	int32_t i,total;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	total = 0;
	for(i=0;i<ctx->nb_faces;i++)
		total += count_blocks(&ctx->faces[i], THOMSON_FAT_FREE) * block_size(&ctx->faces[i]);

	return total;
}

int32_t thomson_getTotalSpace(HXCFE_FSMNG * fsmng)
{
	thomsonfs_ctx * ctx;
	int32_t i,total;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	total = 0;
	for(i=0;i<ctx->nb_faces;i++)
		total += ( ctx->faces[i].nb_blocks - count_blocks(&ctx->faces[i], THOMSON_FAT_RESERVED) ) * block_size(&ctx->faces[i]);

	return total;
}

int32_t thomson_openDir(HXCFE_FSMNG * fsmng, char * path)
{
	thomsonfs_ctx * ctx;
	thomsonfs_dir * dir;
	const char * rest;
	int32_t i,face,is_root;

	ctx = get_ctx(fsmng);
	if( !ctx || !path )
		return HXCFE_ACCESSERROR;

	is_root = 0;
	face = 0;

	rest = path;
	while( *rest == '/' || *rest == '\\' )
		rest++;

	if( ctx->nb_faces > 1 && !*rest )
	{
		is_root = 1;
	}
	else
	{
		rest = resolve_path(ctx, path, &face);
		if( !rest || *rest )
			return HXCFE_ACCESSERROR;
	}

	i = 0;
	while( i < THOMSON_MAX_HANDLES && fsmng->dirhandletable[i] )
	{
		i++;
	}

	if( i == THOMSON_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = calloc(1, sizeof(thomsonfs_dir));
	if(!dir)
		return HXCFE_ACCESSERROR;

	dir->is_root = is_root;
	dir->face = face;
	dir->sector = THOMSON_FIRST_DIR_SECTOR;
	dir->index = 0;

	fsmng->dirhandletable[i] = dir;

	return i + 1;
}

static int32_t file_size(thomsonfs_ctx * ctx, thomson_face * face, uint8_t * entry)
{
	int32_t block,count,size,lastbytes;
	uint8_t next;

	block = entry[THOMSON_ENTRY_BLOCK];
	lastbytes = ( entry[THOMSON_ENTRY_LASTBYTES] << 8 ) | entry[THOMSON_ENTRY_LASTBYTES + 1];
	size = 0;
	count = 0;

	while( block < face->nb_blocks && count < face->nb_blocks )
	{
		next = face->fat[block + 1];

		if( next > THOMSON_FAT_LAST && next <= THOMSON_FAT_LAST + THOMSON_BLOCK_SECTORS )
		{
			if( lastbytes > face->sector_size )
				lastbytes = face->sector_size;

			return size + ( ( next - THOMSON_FAT_LAST - 1 ) * face->sector_size ) + lastbytes;
		}

		if( next >= face->nb_blocks )
			break;

		size += block_size(face);
		block = next;
		count++;
	}

	return -1;   // Broken chain
}

int32_t thomson_readDir(HXCFE_FSMNG * fsmng,int32_t dirhandle,HXCFE_FSENTRY * dirent)
{
	thomsonfs_ctx * ctx;
	thomsonfs_dir * dir;
	thomson_face * face;
	uint8_t sector[THOMSON_MAX_SECTOR_SIZE];
	uint8_t * entry;
	int32_t size;

	ctx = get_ctx(fsmng);

	if( !ctx || !dirent || dirhandle <= 0 || dirhandle > THOMSON_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = (thomsonfs_dir *)fsmng->dirhandletable[dirhandle-1];
	if(!dir)
		return HXCFE_ACCESSERROR;

	if( dir->is_root )
	{
		// Faces folders
		if( dir->index < ctx->nb_faces )
		{
			memset(dirent, 0, sizeof(HXCFE_FSENTRY));
			snprintf(dirent->entryname, sizeof(dirent->entryname), "FACE%d", (int)dir->index);
			dirent->isdir = 1;
			dir->index++;
			return HXCFE_VALIDFILE;
		}

		return HXCFE_NOERROR;
	}

	face = &ctx->faces[dir->face];

	while( dir->sector <= THOMSON_LAST_DIR_SECTOR )
	{
		if( !access_sector(ctx, face, THOMSON_DIR_TRACK, dir->sector, sector, 0) )
			return HXCFE_ACCESSERROR;

		while( dir->index < face->sector_size / THOMSON_ENTRY_SIZE )
		{
			entry = &sector[dir->index * THOMSON_ENTRY_SIZE];
			dir->index++;

			if( entry[0] == THOMSON_ENTRY_FREE || entry[0] == THOMSON_ENTRY_DELETED )
				continue;

			size = file_size(ctx, face, entry);

			memset(dirent, 0, sizeof(HXCFE_FSENTRY));
			format_name(entry, dirent->entryname);
			dirent->size = size < 0 ? 0 : size;
			dirent->isdir = 0;
			dirent->flags = 0;

			return HXCFE_VALIDFILE;
		}

		dir->sector++;
		dir->index = 0;
	}

	return HXCFE_NOERROR;
}

int32_t thomson_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle)
{
	if( dirhandle > 0 && dirhandle <= THOMSON_MAX_HANDLES )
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

static int load_file(HXCFE_FSMNG * fsmng, thomsonfs_ctx * ctx, thomson_face * face, uint8_t * entry, thomsonfs_file * file)
{
	int32_t size,block,offset,i,nb_sectors,chunk;
	uint8_t next;
	uint8_t sector[THOMSON_MAX_SECTOR_SIZE];

	size = file_size(ctx, face, entry);
	if( size < 0 )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"THOMSONFS : Broken file blocks chain !");
		return 0;
	}

	file->size = size;
	file->buffer_size = size;
	file->buffer = NULL;

	if(!size)
		return 1;

	file->buffer = malloc(size);
	if(!file->buffer)
		return 0;

	block = entry[THOMSON_ENTRY_BLOCK];
	offset = 0;

	while( offset < size )
	{
		next = face->fat[block + 1];

		if( next > THOMSON_FAT_LAST && next <= THOMSON_FAT_LAST + THOMSON_BLOCK_SECTORS )
			nb_sectors = next - THOMSON_FAT_LAST;
		else
			nb_sectors = THOMSON_BLOCK_SECTORS;

		for(i=0;i<nb_sectors && offset < size;i++)
		{
			if( !access_block_sector(ctx, face, block, i, sector, 0) )
			{
				fsmng->hxcfe->hxc_printf(MSG_ERROR,"THOMSONFS : Read error (block %d, sector %d) !",block,i);
				free(file->buffer);
				file->buffer = NULL;
				return 0;
			}

			chunk = size - offset;
			if( chunk > face->sector_size )
				chunk = face->sector_size;

			memcpy(&file->buffer[offset], sector, chunk);
			offset += chunk;
		}

		block = next;
	}

	return 1;
}

// Delete a file : free its blocks and mark its entry as deleted.
static int delete_entry(thomsonfs_ctx * ctx, thomson_face * face, int32_t dsector, int32_t index, uint8_t * dirsector)
{
	uint8_t * entry;
	int32_t block,count;
	uint8_t next;

	entry = &dirsector[index * THOMSON_ENTRY_SIZE];

	block = entry[THOMSON_ENTRY_BLOCK];
	count = 0;
	while( block < face->nb_blocks && count < face->nb_blocks )
	{
		next = face->fat[block + 1];
		if( next == THOMSON_FAT_FREE || next == THOMSON_FAT_RESERVED )
			break;

		face->fat[block + 1] = THOMSON_FAT_FREE;

		if( next > THOMSON_FAT_LAST )
			break;

		block = next;
		count++;
	}

	entry[0] = THOMSON_ENTRY_DELETED;

	if( !write_fat(ctx, face) )
		return 0;

	return access_sector(ctx, face, THOMSON_DIR_TRACK, dsector, dirsector, 1);
}

static thomsonfs_file * get_file(HXCFE_FSMNG * fsmng, int32_t filehandle)
{
	if( !fsmng || filehandle <= 0 || filehandle > THOMSON_MAX_HANDLES )
		return NULL;

	return (thomsonfs_file *)fsmng->handletable[filehandle-1];
}

static int32_t alloc_file_handle(HXCFE_FSMNG * fsmng, char * filename, int write_mode)
{
	thomsonfs_ctx * ctx;
	thomsonfs_file * file;
	thomson_face * face;
	const char * fname;
	uint8_t dirsector[THOMSON_MAX_SECTOR_SIZE];
	uint8_t * entry;
	int32_t i,j,dsector,index,ret;
	char ext[4];

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < THOMSON_MAX_HANDLES && fsmng->handletable[i] )
	{
		i++;
	}

	if( i == THOMSON_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	file = calloc(1, sizeof(thomsonfs_file));
	if(!file)
		return HXCFE_ACCESSERROR;

	fname = resolve_path(ctx, filename, &file->face);
	if( !fname || !parse_name(fname, file->name, file->ext, write_mode) )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"THOMSONFS : Invalid file name : %s",filename);
		free(file);
		return HXCFE_ACCESSERROR;
	}

	face = &ctx->faces[file->face];
	file->write_mode = write_mode;

	ret = find_entry(ctx, face, file->name, file->ext, &dsector, &index, dirsector);
	if( ret < 0 )
	{
		free(file);
		return HXCFE_ACCESSERROR;
	}

	if(!write_mode)
	{
		if( !ret || !load_file(fsmng, ctx, face, &dirsector[index * THOMSON_ENTRY_SIZE], file) )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}
	else
	{
		// File type from the extension
		memcpy(ext, file->ext, 3);
		ext[3] = 0;
		for(j=0;types_map[j].ext && strcmp(types_map[j].ext, ext);j++);
		file->type = types_map[j].type;
		file->flag = types_map[j].flag;

		if(ret)
		{
			// Replace an existing file : keep its type.
			entry = &dirsector[index * THOMSON_ENTRY_SIZE];
			file->type = entry[THOMSON_ENTRY_TYPE];
			file->flag = entry[THOMSON_ENTRY_FLAG];

			if( !delete_entry(ctx, face, dsector, index, dirsector) )
			{
				free(file);
				return HXCFE_ACCESSERROR;
			}
		}

		// A directory entry must be available.
		if( find_entry(ctx, face, NULL, NULL, &dsector, &index, dirsector) != 1 )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"THOMSONFS : Directory full !");
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}

	fsmng->handletable[i] = file;

	return i + 1;
}

int32_t thomson_openFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 0);
}

int32_t thomson_createFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 1);
}

int32_t thomson_writeFile(HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	thomsonfs_ctx * ctx;
	thomsonfs_file * file;
	int32_t max_size,new_size;
	uint8_t * new_buffer;

	ctx = get_ctx(fsmng);
	file = get_file(fsmng, filehandle);

	if( !ctx || !file || !file->write_mode || !buffer || size < 0 )
		return HXCFE_ACCESSERROR;

	max_size = count_blocks(&ctx->faces[file->face], THOMSON_FAT_FREE) * block_size(&ctx->faces[file->face]);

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

int32_t thomson_readFile( HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	thomsonfs_file * file;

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

// Write a new file : blocks + FAT + directory entry.
static int store_file(HXCFE_FSMNG * fsmng, thomsonfs_ctx * ctx, thomsonfs_file * file)
{
	thomson_face * face;
	uint8_t sector[THOMSON_MAX_SECTOR_SIZE];
	uint8_t dirsector[THOMSON_MAX_SECTOR_SIZE];
	uint8_t blocks[256];
	uint8_t * entry;
	int32_t nb_sectors,nb_blocks,i,k,block,offset,chunk,dsector,index,sectors_in_block,lastbytes;

	face = &ctx->faces[file->face];

	// A Thomson file has at least one sector.
	nb_sectors = ( file->size + ( face->sector_size - 1 ) ) / face->sector_size;
	if( !nb_sectors )
		nb_sectors = 1;

	nb_blocks = ( nb_sectors + ( THOMSON_BLOCK_SECTORS - 1 ) ) / THOMSON_BLOCK_SECTORS;

	if( count_blocks(face, THOMSON_FAT_FREE) < nb_blocks )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"THOMSONFS : Not enough space to store the file !");
		return 0;
	}

	if( find_entry(ctx, face, NULL, NULL, &dsector, &index, dirsector) != 1 )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"THOMSONFS : Directory full !");
		return 0;
	}

	// Free blocks allocation
	k = 0;
	for(block=0;block<face->nb_blocks && k<nb_blocks;block++)
	{
		if( face->fat[block + 1] == THOMSON_FAT_FREE )
			blocks[k++] = (uint8_t)block;
	}

	// Data
	offset = 0;
	for(k=0;k<nb_blocks;k++)
	{
		sectors_in_block = THOMSON_BLOCK_SECTORS;
		if( k == nb_blocks - 1 )
			sectors_in_block = nb_sectors - ( k * THOMSON_BLOCK_SECTORS );

		for(i=0;i<sectors_in_block;i++)
		{
			memset(sector, 0x00, face->sector_size);

			chunk = file->size - offset;
			if( chunk > face->sector_size )
				chunk = face->sector_size;

			if( chunk > 0 )
				memcpy(sector, &file->buffer[offset], chunk);

			if( !access_block_sector(ctx, face, blocks[k], i, sector, 1) )
			{
				fsmng->hxcfe->hxc_printf(MSG_ERROR,"THOMSONFS : Write error (block %d) !",blocks[k]);
				return 0;
			}

			offset += face->sector_size;
		}

		if( k == nb_blocks - 1 )
			face->fat[blocks[k] + 1] = (uint8_t)( THOMSON_FAT_LAST + sectors_in_block );
		else
			face->fat[blocks[k] + 1] = blocks[k + 1];
	}

	if( !write_fat(ctx, face) )
		return 0;

	lastbytes = file->size - ( ( nb_sectors - 1 ) * face->sector_size );
	if( lastbytes < 0 )
		lastbytes = 0;

	entry = &dirsector[index * THOMSON_ENTRY_SIZE];
	memset(entry, 0x00, THOMSON_ENTRY_SIZE);
	memcpy(&entry[THOMSON_ENTRY_NAME], file->name, 8);
	memcpy(&entry[THOMSON_ENTRY_EXT], file->ext, 3);
	entry[THOMSON_ENTRY_TYPE] = (uint8_t)file->type;
	entry[THOMSON_ENTRY_FLAG] = (uint8_t)file->flag;
	entry[THOMSON_ENTRY_BLOCK] = blocks[0];
	entry[THOMSON_ENTRY_LASTBYTES] = (uint8_t)( lastbytes >> 8 );
	entry[THOMSON_ENTRY_LASTBYTES + 1] = (uint8_t)lastbytes;
	memset(&entry[THOMSON_ENTRY_COMMENT], ' ', 8);

	return access_sector(ctx, face, THOMSON_DIR_TRACK, dsector, dirsector, 1);
}

int32_t thomson_deleteFile(HXCFE_FSMNG * fsmng, char * filename)
{
	thomsonfs_ctx * ctx;
	thomson_face * face;
	const char * fname;
	uint8_t dirsector[THOMSON_MAX_SECTOR_SIZE];
	char name[8],ext[3];
	int32_t facenum,dsector,index;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	fname = resolve_path(ctx, filename, &facenum);
	if( !fname || !parse_name(fname, name, ext, 0) )
		return HXCFE_ACCESSERROR;

	face = &ctx->faces[facenum];

	if( find_entry(ctx, face, name, ext, &dsector, &index, dirsector) != 1 )
		return HXCFE_ACCESSERROR;

	if( !delete_entry(ctx, face, dsector, index, dirsector) )
		return HXCFE_ACCESSERROR;

	return HXCFE_NOERROR;
}

int32_t thomson_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	thomsonfs_ctx * ctx;
	thomsonfs_file * file;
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

int32_t thomson_createDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	thomsonfs_ctx * ctx;
	const char * rest;
	int32_t face;

	// Only the faces folders exist.
	ctx = get_ctx(fsmng);
	if( ctx && ctx->nb_faces > 1 && foldername )
	{
		rest = resolve_path(ctx, foldername, &face);
		if( rest && !*rest )
			return HXCFE_NOERROR;
	}

	return HXCFE_ACCESSERROR;
}

int32_t thomson_removeDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	return HXCFE_ACCESSERROR;
}

int32_t thomson_ftell( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	thomsonfs_file * file;

	file = get_file(fsmng, filehandle);
	if(!file)
		return HXCFE_ACCESSERROR;

	return file->pos;
}

int32_t thomson_fseek( HXCFE_FSMNG * fsmng,int32_t filehandle,int32_t offset,int32_t origin)
{
	thomsonfs_file * file;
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

int thomson_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue)
{
	static const char fs_plug_id[] = "FS_THOMSON";
	static const char fs_plug_desc[] = "Thomson MO5/TO7/TO8 DOS";

	fs_plugins_ptr fs_plug_funcs=
	{
		.fsmng_init              = (fn_fsmng_init)            init_thomson,

		.fsmng_mountImage        = (fn_fsmng_mountImage)      thomson_mountImage,
		.fsmng_umountImage       = (fn_fsmng_umountImage)     thomson_umountImage,

		.fsmng_getFreeSpace      = (fn_fsmng_getFreeSpace)    thomson_getFreeSpace,
		.fsmng_getTotalSpace     = (fn_fsmng_getTotalSpace)   thomson_getTotalSpace,
		.fsmng_deleteFile        = (fn_fsmng_deleteFile)      thomson_deleteFile,

		.fsmng_openFile          = (fn_fsmng_openFile)        thomson_openFile,
		.fsmng_closeFile         = (fn_fsmng_closeFile)       thomson_closeFile,

		.fsmng_createFile        = (fn_fsmng_createFile)      thomson_createFile,
		.fsmng_writeFile         = (fn_fsmng_writeFile)       thomson_writeFile,
		.fsmng_readFile          = (fn_fsmng_readFile)        thomson_readFile,
		.fsmng_ftell             = (fn_fsmng_ftell)           thomson_ftell,
		.fsmng_fseek             = (fn_fsmng_fseek)           thomson_fseek,
		.fsmng_createDir         = (fn_fsmng_createDir)       thomson_createDir,
		.fsmng_removeDir         = (fn_fsmng_removeDir)       thomson_removeDir,
		.fsmng_openDir           = (fn_fsmng_openDir)         thomson_openDir,
		.fsmng_readDir           = (fn_fsmng_readDir)         thomson_readDir,
		.fsmng_closeDir          = (fn_fsmng_closeDir)        thomson_closeDir,

		.fsmng_getplugininfos    = (fn_fsmng_getplugininfos)  thomson_libGetPluginInfo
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
