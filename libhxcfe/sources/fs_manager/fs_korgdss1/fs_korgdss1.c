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
// File : fs_korgdss1.c
// Contains: Korg DSS-1 file system
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// Korg DSS-1 sampler disks (reverse engineered from DSS-1 disks images) :
//
// 3"1/2 DSDD, 80 cylinders, 2 heads, 5 x 1024 bytes MFM sectors (ID 1 to 5)
// per track. 800 sectors, numbered in the cylinder / head / sector order.
//
//  - Sector 0 (C0 H0 S1) : allocation map. One byte per track
//    (cylinder * 2 + head) : bits 0-4 -> sectors 1-5 (1 : used), bits 5-7
//    always set.
//  - Sectors 1-4 (C0 H0 S2-S5) : directory, 64 bytes entries.
//  - Sectors 5-8 (C0 H1 S1-S4) : reserved (sectors 5-7 : empty directory
//    entries on all the known disks, sector 8 : names list).
//  - Sectors 9-799 : files data (791 KB).
//
// Directory entry (64 bytes) :
//
//  0x00     : 0x00 : used entry, 0xE5 : free / deleted entry
//  0x01     : extent number (0, 1, 2...)
//  0x02     : checksum : 8 bits sum of the 8 name characters
//  0x03-0x0A: name (8 characters, space padded)
//  0x0B-0x0D: type (3 characters : WTB, SPG, LST, SAV, PCM...)
//  0x0E     : sectors count : last extent : number of sectors of the extent,
//             other extents : 25 (24 sectors + 1)
//  0x0F     : 0
//  0x10-0x3F: 24 sectors pointers : sector ID (1-5) | 0x80 if head 1,
//             cylinder. 0x0000 : unused pointer.
//
// The files sizes are multiples of 1024 bytes. Flat file system (no sub
// directory). The whole disk is read at mount time, the modified sectors are
// written back after each operation.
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

#include "fs_korgdss1.h"

#define DSS_MAX_HANDLES         128

#define DSS_ENTRY_SIZE          64
#define DSS_PTR_PER_ENTRY       24
#define DSS_DIR_FIRST_SECTOR    1
#define DSS_DIR_READ_SECTORS    7      // Sectors 1-7 read (sectors 5-7 : empty on the known disks)
#define DSS_DIR_WRITE_SECTORS   4      // Sectors 1-4 used for the new entries (64 entries)
#define DSS_MAX_FILE_SIZE       ( DSS_DATA_SECTORS * DSS_SECTOR_SIZE )

typedef struct dssfs_ctx_
{
	HXCFE_SECTORACCESS * ss;

	uint8_t * vol;                 // Disk image (DSS_NB_SECTORS sectors)
	uint8_t * dirty;               // Modified sectors
}dssfs_ctx;

typedef struct dssfs_file_
{
	char name[8 + 1];
	char type[3 + 1];
	int32_t write_mode;

	uint8_t * buffer;
	int32_t size;
	int32_t buffer_size;
	int32_t pos;
}dssfs_file;

typedef struct dssfs_dir_
{
	int32_t index;
}dssfs_dir;

///////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////

static dssfs_ctx * get_ctx(HXCFE_FSMNG * fsmng)
{
	if(!fsmng)
		return NULL;

	return (dssfs_ctx *)fsmng->internal;
}

static uint8_t * entry_ptr(dssfs_ctx * ctx, int index)
{
	return &ctx->vol[ ( DSS_DIR_FIRST_SECTOR * DSS_SECTOR_SIZE ) + ( index * DSS_ENTRY_SIZE ) ];
}

static void entry_dirty(dssfs_ctx * ctx, int index)
{
	ctx->dirty[ DSS_DIR_FIRST_SECTOR + ( ( index * DSS_ENTRY_SIZE ) / DSS_SECTOR_SIZE ) ] = 1;
}

static uint8_t name_checksum(const uint8_t * name)
{
	int i;
	uint8_t sum;

	sum = 0;
	for(i=0;i<8;i++)
		sum = (uint8_t)( sum + name[i] );

	return sum;
}

// Sector pointer -> sector index (-1 if invalid or in the system area).
static int32_t ptr_to_sector(const uint8_t * p)
{
	int32_t sect,head,cyl,idx;

	sect = p[0] & 0x7F;
	head = ( p[0] & 0x80 ) ? 1 : 0;
	cyl = p[1];

	if( sect < 1 || sect > DSS_SECTORS || cyl >= DSS_CYLINDERS )
		return -1;

	idx = ( ( ( cyl * DSS_HEADS ) + head ) * DSS_SECTORS ) + ( sect - 1 );

	if( idx < DSS_SYSTEM_SECTORS )
		return -1;

	return idx;
}

static void sector_to_ptr(int32_t idx, uint8_t * p)
{
	int32_t track;

	track = idx / DSS_SECTORS;

	p[0] = (uint8_t)( ( ( idx % DSS_SECTORS ) + 1 ) | ( ( track & 1 ) ? 0x80 : 0x00 ) );
	p[1] = (uint8_t)( track / DSS_HEADS );
}

static int sector_used(dssfs_ctx * ctx, int32_t idx)
{
	return ( ctx->vol[ idx / DSS_SECTORS ] >> ( idx % DSS_SECTORS ) ) & 1;
}

static void set_sector(dssfs_ctx * ctx, int32_t idx, int used)
{
	if(used)
		ctx->vol[ idx / DSS_SECTORS ] |= (uint8_t)( 1 << ( idx % DSS_SECTORS ) );
	else
		ctx->vol[ idx / DSS_SECTORS ] &= (uint8_t)~( 1 << ( idx % DSS_SECTORS ) );

	ctx->dirty[0] = 1;
}

static int32_t count_free_sectors(dssfs_ctx * ctx)
{
	int32_t i,n;

	n = 0;
	for(i=DSS_SYSTEM_SECTORS;i<DSS_NB_SECTORS;i++)
	{
		if( !sector_used(ctx, i) )
			n++;
	}

	return n;
}

static int entry_used(const uint8_t * e)
{
	return ( e[0] == 0x00 );
}

// Host name of an entry : "NAME.TYP" (spaces removed). '/' and '\' are replaced by '_'.
static void entry_hostname(const uint8_t * e, char * hostname)
{
	int i,j,len;

	j = 0;

	len = 8;
	while( len && e[3 + len - 1] == ' ' )
		len--;

	for(i=0;i<len;i++)
		hostname[j++] = e[3 + i];

	len = 3;
	while( len && e[11 + len - 1] == ' ' )
		len--;

	if( len )
	{
		hostname[j++] = '.';

		for(i=0;i<len;i++)
			hostname[j++] = e[11 + i];
	}

	hostname[j] = 0;

	for(i=0;i<j;i++)
	{
		if( hostname[i] == '/' || hostname[i] == '\\' || (unsigned char)hostname[i] < 0x20 )
			hostname[i] = '_';
	}
}

// Host name -> DSS name (8 characters) and type (3 characters), space padded.
static int dss_name(const char * hostname, char * name, char * type)
{
	const char * dot;
	int i,len;

	memset(name, ' ', 8);
	name[8] = 0;
	memset(type, ' ', 3);
	type[3] = 0;

	dot = strrchr(hostname, '.');
	if( dot == hostname )
		dot = NULL;

	len = dot ? (int)( dot - hostname ) : (int)strlen(hostname);
	if( !len )
		return 0;

	for(i=0;i<len && i<8;i++)
		name[i] = hostname[i];

	if(dot)
	{
		for(i=0;i<3 && dot[1 + i];i++)
			type[i] = dot[1 + i];
	}

	for(i=0;i<8;i++)
	{
		if( (unsigned char)name[i] < 0x20 || (unsigned char)name[i] > 0x7E )
			name[i] = '_';
	}

	for(i=0;i<3;i++)
	{
		if( (unsigned char)type[i] < 0x20 || (unsigned char)type[i] > 0x7E )
			type[i] = '_';
	}

	return 1;
}

// Skip the path separators ("/NAME.TYP" -> "NAME.TYP"). NULL : sub directory path.
static const char * root_name(const char * path)
{
	while( *path == '/' || *path == '\\' )
		path++;

	if( strchr(path, '/') || strchr(path, '\\') )
		return NULL;

	return path;
}

// First entry (extent 0) of a file, by host name. -1 : not found.
static int find_file(dssfs_ctx * ctx, const char * hostname)
{
	int i;
	uint8_t * e;
	char tmp[16];

	for(i=0;i<DSS_DIR_READ_SECTORS * ( DSS_SECTOR_SIZE / DSS_ENTRY_SIZE );i++)
	{
		e = entry_ptr(ctx, i);

		if( entry_used(e) && e[1] == 0 )
		{
			entry_hostname(e, tmp);
			if( !strcmp(tmp, hostname) )
				return i;
		}
	}

	return -1;
}

static int same_file(const uint8_t * e1, const uint8_t * e2)
{
	return !memcmp(&e1[3], &e2[3], 11);
}

// Sectors list of a file (extents order). Returns the number of sectors, -1 on error.
static int32_t file_sectors(dssfs_ctx * ctx, int first, int32_t * sectors, int32_t max)
{
	int i,ext,found,k;
	int32_t n,s;
	uint8_t * e;
	uint8_t * f;

	f = entry_ptr(ctx, first);
	n = 0;
	ext = 0;

	do
	{
		found = 0;

		for(i=0;i<DSS_DIR_READ_SECTORS * ( DSS_SECTOR_SIZE / DSS_ENTRY_SIZE );i++)
		{
			e = entry_ptr(ctx, i);

			if( entry_used(e) && e[1] == ext && same_file(e, f) )
			{
				for(k=0;k<DSS_PTR_PER_ENTRY;k++)
				{
					if( !e[16 + (k*2)] && !e[16 + (k*2) + 1] )
						break;

					s = ptr_to_sector(&e[16 + (k*2)]);
					if( s < 0 || n >= max )
						return -1;

					if(sectors)
						sectors[n] = s;

					n++;
				}

				found = 1;
				break;
			}
		}

		ext++;
	}while( found && ext < 256 );

	return n;
}

static int32_t entry_file_size(dssfs_ctx * ctx, int first)
{
	int32_t n;

	n = file_sectors(ctx, first, NULL, DSS_DATA_SECTORS);
	if( n < 0 )
		return 0;

	return n * DSS_SECTOR_SIZE;
}

///////////////////////////////////////////////////////////////////////////////
// Sectors access
///////////////////////////////////////////////////////////////////////////////

static int access_sector(dssfs_ctx * ctx, int32_t idx, int write)
{
	int32_t fdcstatus,ret,track;

	if( idx < 0 || idx >= DSS_NB_SECTORS )
		return 0;

	track = idx / DSS_SECTORS;

	fdcstatus = FDC_ACCESS_ERROR;

	if(write)
		ret = hxcfe_writeSectorData(ctx->ss, track / DSS_HEADS, track % DSS_HEADS, ( idx % DSS_SECTORS ) + 1, 1, DSS_SECTOR_SIZE, ISOIBM_MFM_ENCODING, &ctx->vol[idx * DSS_SECTOR_SIZE], &fdcstatus);
	else
		ret = hxcfe_readSectorData(ctx->ss, track / DSS_HEADS, track % DSS_HEADS, ( idx % DSS_SECTORS ) + 1, 1, DSS_SECTOR_SIZE, ISOIBM_MFM_ENCODING, &ctx->vol[idx * DSS_SECTOR_SIZE], &fdcstatus);

	return ( ret == 1 && fdcstatus == FDC_NOERROR );
}

static int commit(dssfs_ctx * ctx)
{
	int32_t i;
	int ok;

	ok = 1;

	for(i=0;i<DSS_NB_SECTORS;i++)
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

static void rollback(dssfs_ctx * ctx)
{
	int32_t i;

	for(i=0;i<DSS_NB_SECTORS;i++)
	{
		if( ctx->dirty[i] )
		{
			if( !access_sector(ctx, i, 0) )
				memset(&ctx->vol[i * DSS_SECTOR_SIZE], 0, DSS_SECTOR_SIZE);

			ctx->dirty[i] = 0;
		}
	}
}

///////////////////////////////////////////////////////////////////////////////
// Files
///////////////////////////////////////////////////////////////////////////////

// Free the sectors and the entries of a file.
static void free_file(dssfs_ctx * ctx, int first)
{
	int i,k;
	int32_t s;
	uint8_t * e;
	uint8_t f[DSS_ENTRY_SIZE];

	memcpy(f, entry_ptr(ctx, first), DSS_ENTRY_SIZE);

	for(i=0;i<DSS_DIR_READ_SECTORS * ( DSS_SECTOR_SIZE / DSS_ENTRY_SIZE );i++)
	{
		e = entry_ptr(ctx, i);

		if( entry_used(e) && same_file(e, f) )
		{
			for(k=0;k<DSS_PTR_PER_ENTRY;k++)
			{
				s = ptr_to_sector(&e[16 + (k*2)]);
				if( s >= 0 )
					set_sector(ctx, s, 0);
			}

			e[0] = 0xE5;
			entry_dirty(ctx, i);
		}
	}
}

static int store_file(HXCFE_FSMNG * fsmng, dssfs_ctx * ctx, dssfs_file * file)
{
	int32_t nbsect,nbentries,i,j,k,s,ext,n;
	int32_t * sectors;
	int * entries;
	int first,max_entries;
	uint8_t * e;
	char hostname[16];
	uint8_t tmp[DSS_ENTRY_SIZE];

	memset(tmp, 0, sizeof(tmp));
	memcpy(&tmp[3], file->name, 8);
	memcpy(&tmp[11], file->type, 3);
	entry_hostname(tmp, hostname);

	// Replace an existing file.
	first = find_file(ctx, hostname);
	if( first >= 0 )
		free_file(ctx, first);

	nbsect = ( file->size + ( DSS_SECTOR_SIZE - 1 ) ) / DSS_SECTOR_SIZE;
	nbentries = ( nbsect + ( DSS_PTR_PER_ENTRY - 1 ) ) / DSS_PTR_PER_ENTRY;
	if( !nbentries )
		nbentries = 1;

	if( nbsect > count_free_sectors(ctx) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"KORGDSS1FS : %s : No more space on the disk !",hostname);
		rollback(ctx);
		return 0;
	}

	sectors = malloc( ( nbsect + 1 ) * sizeof(int32_t) );
	entries = malloc( nbentries * sizeof(int) );
	if( !sectors || !entries )
	{
		free(sectors);
		free(entries);
		rollback(ctx);
		return 0;
	}

	// Free directory entries (sectors 1-4).
	max_entries = DSS_DIR_WRITE_SECTORS * ( DSS_SECTOR_SIZE / DSS_ENTRY_SIZE );
	j = 0;
	for(i=0;i<max_entries && j<nbentries;i++)
	{
		if( !entry_used(entry_ptr(ctx, i)) )
			entries[j++] = i;
	}

	if( j < nbentries )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"KORGDSS1FS : %s : Directory full !",hostname);
		free(sectors);
		free(entries);
		rollback(ctx);
		return 0;
	}

	// Sectors allocation (disk order).
	j = 0;
	for(s=DSS_SYSTEM_SECTORS;s<DSS_NB_SECTORS && j<nbsect;s++)
	{
		if( !sector_used(ctx, s) )
		{
			sectors[j++] = s;
			set_sector(ctx, s, 1);
		}
	}

	// Data
	for(j=0;j<nbsect;j++)
	{
		n = file->size - ( j * DSS_SECTOR_SIZE );
		if( n > DSS_SECTOR_SIZE )
			n = DSS_SECTOR_SIZE;

		memset(&ctx->vol[sectors[j] * DSS_SECTOR_SIZE], 0x00, DSS_SECTOR_SIZE);
		memcpy(&ctx->vol[sectors[j] * DSS_SECTOR_SIZE], &file->buffer[j * DSS_SECTOR_SIZE], n);
		ctx->dirty[sectors[j]] = 1;
	}

	// Directory entries
	k = 0;
	for(ext=0;ext<nbentries;ext++)
	{
		e = entry_ptr(ctx, entries[ext]);
		memset(e, 0, DSS_ENTRY_SIZE);

		e[0] = 0x00;
		e[1] = (uint8_t)ext;
		memcpy(&e[3], file->name, 8);
		memcpy(&e[11], file->type, 3);
		e[2] = name_checksum(&e[3]);

		n = nbsect - ( ext * DSS_PTR_PER_ENTRY );
		if( n > DSS_PTR_PER_ENTRY )
			n = DSS_PTR_PER_ENTRY;

		e[14] = (uint8_t)( ( ext == nbentries - 1 ) ? n : n + 1 );
		e[15] = 0x00;

		for(i=0;i<n;i++)
			sector_to_ptr(sectors[k++], &e[16 + (i*2)]);

		entry_dirty(ctx, entries[ext]);
	}

	free(sectors);
	free(entries);

	if( !commit(ctx) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"KORGDSS1FS : %s : Write error !",hostname);
		return 0;
	}

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Format
///////////////////////////////////////////////////////////////////////////////

int korgdss1fs_format(uint8_t * image)
{
	int i;

	if(!image)
		return 0;

	// Empty sectors
	memset(image, 0xE5, DSS_NB_SECTORS * DSS_SECTOR_SIZE);

	// Allocation map
	memset(image, 0x00, DSS_SECTOR_SIZE);
	for(i=0;i<DSS_CYLINDERS * DSS_HEADS;i++)
		image[i] = 0xE0;

	for(i=0;i<DSS_SYSTEM_SECTORS;i++)
		image[ i / DSS_SECTORS ] |= (uint8_t)( 1 << ( i % DSS_SECTORS ) );

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// File system manager interface
///////////////////////////////////////////////////////////////////////////////

void init_korgdss1(HXCFE_FSMNG * fsmng)
{
}

int32_t korgdss1_umountImage(HXCFE_FSMNG * fsmng);
int32_t korgdss1_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle);
int32_t korgdss1_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle);

static void free_ctx(dssfs_ctx * ctx)
{
	if(ctx)
	{
		if(ctx->ss)
			hxcfe_deinitSectorAccess(ctx->ss);

		free(ctx->vol);
		free(ctx->dirty);
		free(ctx);
	}
}

// Disk structures check.
static int check_volume(HXCFE_FSMNG * fsmng, dssfs_ctx * ctx)
{
	int i,k,nb_files,errors;
	int32_t s;
	uint8_t * e;
	uint8_t * used;

	// Allocation map : bits 5-7 set, system area used.
	for(i=0;i<DSS_CYLINDERS * DSS_HEADS;i++)
	{
		if( ( ctx->vol[i] & 0xE0 ) != 0xE0 )
			return 0;
	}

	for(i=0;i<DSS_SYSTEM_SECTORS;i++)
	{
		if( !sector_used(ctx, i) )
			return 0;
	}

	used = calloc(1, DSS_NB_SECTORS);
	if(!used)
		return 0;

	nb_files = 0;
	errors = 0;

	for(i=0;i<DSS_DIR_READ_SECTORS * ( DSS_SECTOR_SIZE / DSS_ENTRY_SIZE );i++)
	{
		e = entry_ptr(ctx, i);

		if( e[0] == 0xE5 )
			continue;

		if( e[0] != 0x00 )
		{
			errors++;
			continue;
		}

		for(k=3;k<14;k++)
		{
			if( e[k] < 0x20 || e[k] > 0x7E )
				break;
		}

		if( k != 14 || e[2] != name_checksum(&e[3]) || e[15] )
		{
			errors++;
			continue;
		}

		for(k=0;k<DSS_PTR_PER_ENTRY;k++)
		{
			if( !e[16 + (k*2)] && !e[16 + (k*2) + 1] )
				continue;

			s = ptr_to_sector(&e[16 + (k*2)]);
			if( s < 0 || used[s] || !sector_used(ctx, s) )
				errors++;
			else
				used[s] = 1;
		}

		if( !e[1] )
			nb_files++;
	}

	free(used);

	fsmng->hxcfe->hxc_printf(MSG_DEBUG,"KORGDSS1FS : %d file(s), %d error(s)",nb_files,errors);

	return ( errors == 0 );
}

int32_t korgdss1_mountImage(HXCFE_FSMNG * fsmng, HXCFE_FLOPPY *floppy)
{
	dssfs_ctx * ctx;
	int32_t i,errors;
	HXCFE_SECTCFG * sc;

	if(!floppy || !fsmng)
		return HXCFE_BADPARAMETER;

	if(fsmng->internal)
		korgdss1_umountImage(fsmng);

	if( floppy->floppyNumberOfTrack < DSS_CYLINDERS || floppy->floppyNumberOfSide < DSS_HEADS )
		return HXCFE_INTERNALERROR;

	ctx = calloc(1, sizeof(dssfs_ctx));
	if(!ctx)
		return HXCFE_INTERNALERROR;

	ctx->ss = hxcfe_initSectorAccess(fsmng->hxcfe, floppy);
	if(!ctx->ss)
	{
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	// Track 0 : 5 x 1024 bytes MFM sectors, IDs 1 to 5.
	for(i=0;i<DSS_SECTORS;i++)
	{
		sc = hxcfe_searchSector(ctx->ss, 0, 0, i + 1, ISOIBM_MFM_ENCODING);
		if( !sc )
			goto not_dss;

		if( hxcfe_getSectorConfigSectorSize(fsmng->hxcfe, sc) != DSS_SECTOR_SIZE )
		{
			hxcfe_freeSectorConfig(ctx->ss, sc);
			goto not_dss;
		}

		hxcfe_freeSectorConfig(ctx->ss, sc);
	}

	// No sector 6 (Akai, Ensoniq...) or 0 (Mirage, DPX-1...).
	sc = hxcfe_searchSector(ctx->ss, 0, 0, 6, ISOIBM_MFM_ENCODING);
	if( sc )
	{
		hxcfe_freeSectorConfig(ctx->ss, sc);
		goto not_dss;
	}

	sc = hxcfe_searchSector(ctx->ss, 0, 0, 0, ISOIBM_MFM_ENCODING);
	if( sc )
	{
		hxcfe_freeSectorConfig(ctx->ss, sc);
		goto not_dss;
	}

	ctx->vol = malloc(DSS_NB_SECTORS * DSS_SECTOR_SIZE);
	ctx->dirty = calloc(1, DSS_NB_SECTORS);
	if( !ctx->vol || !ctx->dirty )
		goto not_dss;

	// System area
	for(i=0;i<DSS_SYSTEM_SECTORS;i++)
	{
		if( !access_sector(ctx, i, 0) )
			goto not_dss;
	}

	if( !check_volume(fsmng, ctx) )
		goto not_dss;

	// Data area
	errors = 0;
	for(i=DSS_SYSTEM_SECTORS;i<DSS_NB_SECTORS;i++)
	{
		if( !access_sector(ctx, i, 0) )
		{
			memset(&ctx->vol[i * DSS_SECTOR_SIZE], 0x00, DSS_SECTOR_SIZE);
			errors++;
		}
	}

	if( errors )
		fsmng->hxcfe->hxc_printf(MSG_WARNING,"KORGDSS1FS : %d unreadable sector(s) !",errors);

	// The handle tables are shared with the other file systems managers
	// (and may have been filled by a previous mount attempt) : reset them.
	memset(fsmng->handletable,0,sizeof(fsmng->handletable));
	memset(fsmng->dirhandletable,0,sizeof(fsmng->dirhandletable));

	fsmng->fp = floppy;
	fsmng->trackperdisk = DSS_CYLINDERS;
	fsmng->sidepertrack = DSS_HEADS;
	fsmng->sectorpertrack = DSS_SECTORS;
	fsmng->sectorsize = DSS_SECTOR_SIZE;
	fsmng->internal = ctx;

	fsmng->hxcfe->hxc_printf(MSG_INFO_1,"KORGDSS1FS : Korg DSS-1 disk mounted (%d KB free)",count_free_sectors(ctx));

	return HXCFE_NOERROR;

not_dss:
	fsmng->hxcfe->hxc_printf(MSG_DEBUG,"KORGDSS1FS : No Korg DSS-1 file system found");
	free_ctx(ctx);

	return HXCFE_INTERNALERROR;
}

int32_t korgdss1_umountImage(HXCFE_FSMNG * fsmng)
{
	dssfs_ctx * ctx;
	int i;

	ctx = get_ctx(fsmng);
	if(ctx)
	{
		// Flush and close all the remaining handles.
		for(i=0;i<DSS_MAX_HANDLES;i++)
		{
			if(fsmng->handletable[i])
				korgdss1_closeFile(fsmng, i + 1);

			if(fsmng->dirhandletable[i])
				korgdss1_closeDir(fsmng, i + 1);
		}

		free_ctx(ctx);
		fsmng->internal = 0;
	}

	return HXCFE_NOERROR;
}

int32_t korgdss1_getFreeSpace(HXCFE_FSMNG * fsmng)
{
	dssfs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return count_free_sectors(ctx) * DSS_SECTOR_SIZE;
}

int32_t korgdss1_getTotalSpace(HXCFE_FSMNG * fsmng)
{
	dssfs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return DSS_DATA_SECTORS * DSS_SECTOR_SIZE;
}

int32_t korgdss1_openDir(HXCFE_FSMNG * fsmng, char * path)
{
	dssfs_ctx * ctx;
	dssfs_dir * dir;
	const char * name;
	int32_t i;

	ctx = get_ctx(fsmng);
	if( !ctx || !path )
		return HXCFE_ACCESSERROR;

	// Root directory only.
	name = root_name(path);
	if( !name || strlen(name) )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < DSS_MAX_HANDLES && fsmng->dirhandletable[i] )
	{
		i++;
	}

	if( i == DSS_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = calloc(1, sizeof(dssfs_dir));
	if(!dir)
		return HXCFE_ACCESSERROR;

	fsmng->dirhandletable[i] = dir;

	return i + 1;
}

int32_t korgdss1_readDir(HXCFE_FSMNG * fsmng,int32_t dirhandle,HXCFE_FSENTRY * dirent)
{
	dssfs_ctx * ctx;
	dssfs_dir * dir;
	uint8_t * e;

	ctx = get_ctx(fsmng);

	if( !ctx || !dirent || dirhandle <= 0 || dirhandle > DSS_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = (dssfs_dir *)fsmng->dirhandletable[dirhandle-1];
	if(!dir)
		return HXCFE_ACCESSERROR;

	while( dir->index < DSS_DIR_READ_SECTORS * ( DSS_SECTOR_SIZE / DSS_ENTRY_SIZE ) )
	{
		e = entry_ptr(ctx, dir->index);
		dir->index++;

		if( !entry_used(e) || e[1] )
			continue;

		memset(dirent, 0, sizeof(HXCFE_FSENTRY));
		entry_hostname(e, dirent->entryname);
		dirent->isdir = 0;
		dirent->size = entry_file_size(ctx, dir->index - 1);
		dirent->flags = 0;

		return HXCFE_VALIDFILE;
	}

	return HXCFE_NOERROR;
}

int32_t korgdss1_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle)
{
	dssfs_dir * dir;

	if( dirhandle > 0 && dirhandle <= DSS_MAX_HANDLES )
	{
		dir = (dssfs_dir *)fsmng->dirhandletable[dirhandle-1];
		if(dir)
		{
			free(dir);
			fsmng->dirhandletable[dirhandle-1] = 0;
			return HXCFE_NOERROR;
		}
	}

	return HXCFE_ACCESSERROR;
}

static dssfs_file * get_file(HXCFE_FSMNG * fsmng, int32_t filehandle)
{
	if( !fsmng || filehandle <= 0 || filehandle > DSS_MAX_HANDLES )
		return NULL;

	return (dssfs_file *)fsmng->handletable[filehandle-1];
}

static int32_t alloc_file_handle(HXCFE_FSMNG * fsmng, char * filename, int write_mode)
{
	dssfs_ctx * ctx;
	dssfs_file * file;
	const char * name;
	int32_t i,j,first,n;
	int32_t * sectors;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	name = root_name(filename);
	if( !name || !strlen(name) )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < DSS_MAX_HANDLES && fsmng->handletable[i] )
	{
		i++;
	}

	if( i == DSS_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	file = calloc(1, sizeof(dssfs_file));
	if(!file)
		return HXCFE_ACCESSERROR;

	file->write_mode = write_mode;

	if(!write_mode)
	{
		first = find_file(ctx, name);
		if( first < 0 )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}

		sectors = malloc(DSS_DATA_SECTORS * sizeof(int32_t));
		if(!sectors)
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}

		n = file_sectors(ctx, first, sectors, DSS_DATA_SECTORS);
		if( n < 0 )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"KORGDSS1FS : %s : bad sectors list !",name);
			free(sectors);
			free(file);
			return HXCFE_ACCESSERROR;
		}

		file->buffer = malloc( n * DSS_SECTOR_SIZE + 1 );
		if(!file->buffer)
		{
			free(sectors);
			free(file);
			return HXCFE_ACCESSERROR;
		}

		for(j=0;j<n;j++)
			memcpy(&file->buffer[j * DSS_SECTOR_SIZE], &ctx->vol[sectors[j] * DSS_SECTOR_SIZE], DSS_SECTOR_SIZE);

		free(sectors);

		file->size = n * DSS_SECTOR_SIZE;
		file->buffer_size = file->size;
	}
	else
	{
		if( !dss_name(name, file->name, file->type) )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}

	fsmng->handletable[i] = file;

	return i + 1;
}

int32_t korgdss1_openFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 0);
}

int32_t korgdss1_createFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 1);
}

int32_t korgdss1_writeFile(HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	dssfs_ctx * ctx;
	dssfs_file * file;
	int32_t new_size;
	uint8_t * new_buffer;

	ctx = get_ctx(fsmng);
	file = get_file(fsmng, filehandle);

	if( !ctx || !file || !file->write_mode || !buffer || size < 0 )
		return HXCFE_ACCESSERROR;

	if( file->pos >= DSS_MAX_FILE_SIZE )
		return 0;

	if( file->pos + size > DSS_MAX_FILE_SIZE )
		size = DSS_MAX_FILE_SIZE - file->pos;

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

int32_t korgdss1_readFile( HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	dssfs_file * file;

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

int32_t korgdss1_deleteFile(HXCFE_FSMNG * fsmng, char * filename)
{
	dssfs_ctx * ctx;
	const char * name;
	int first;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	name = root_name(filename);
	if( !name )
		return HXCFE_ACCESSERROR;

	first = find_file(ctx, name);
	if( first < 0 )
		return HXCFE_ACCESSERROR;

	free_file(ctx, first);

	if( !commit(ctx) )
		return HXCFE_ACCESSERROR;

	return HXCFE_NOERROR;
}

int32_t korgdss1_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	dssfs_ctx * ctx;
	dssfs_file * file;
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

int32_t korgdss1_createDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	// Flat file system.
	return HXCFE_ACCESSERROR;
}

int32_t korgdss1_removeDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	return HXCFE_ACCESSERROR;
}

int32_t korgdss1_ftell( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	dssfs_file * file;

	file = get_file(fsmng, filehandle);
	if(!file)
		return HXCFE_ACCESSERROR;

	return file->pos;
}

int32_t korgdss1_fseek( HXCFE_FSMNG * fsmng,int32_t filehandle,int32_t offset,int32_t origin)
{
	dssfs_file * file;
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

int korgdss1_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue)
{
	static const char fs_plug_id[] = "FS_KORGDSS1";
	static const char fs_plug_desc[] = "Korg DSS-1 file system";

	fs_plugins_ptr fs_plug_funcs=
	{
		.fsmng_init              = (fn_fsmng_init)            init_korgdss1,

		.fsmng_mountImage        = (fn_fsmng_mountImage)      korgdss1_mountImage,
		.fsmng_umountImage       = (fn_fsmng_umountImage)     korgdss1_umountImage,

		.fsmng_getFreeSpace      = (fn_fsmng_getFreeSpace)    korgdss1_getFreeSpace,
		.fsmng_getTotalSpace     = (fn_fsmng_getTotalSpace)   korgdss1_getTotalSpace,
		.fsmng_deleteFile        = (fn_fsmng_deleteFile)      korgdss1_deleteFile,

		.fsmng_openFile          = (fn_fsmng_openFile)        korgdss1_openFile,
		.fsmng_closeFile         = (fn_fsmng_closeFile)       korgdss1_closeFile,

		.fsmng_createFile        = (fn_fsmng_createFile)      korgdss1_createFile,
		.fsmng_writeFile         = (fn_fsmng_writeFile)       korgdss1_writeFile,
		.fsmng_readFile          = (fn_fsmng_readFile)        korgdss1_readFile,
		.fsmng_ftell             = (fn_fsmng_ftell)           korgdss1_ftell,
		.fsmng_fseek             = (fn_fsmng_fseek)           korgdss1_fseek,
		.fsmng_createDir         = (fn_fsmng_createDir)       korgdss1_createDir,
		.fsmng_removeDir         = (fn_fsmng_removeDir)       korgdss1_removeDir,
		.fsmng_openDir           = (fn_fsmng_openDir)         korgdss1_openDir,
		.fsmng_readDir           = (fn_fsmng_readDir)         korgdss1_readDir,
		.fsmng_closeDir          = (fn_fsmng_closeDir)        korgdss1_closeDir,

		.fsmng_getplugininfos    = (fn_fsmng_getplugininfos)  korgdss1_libGetPluginInfo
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
