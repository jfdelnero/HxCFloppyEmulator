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
// File : fs_apple_dos.c
// Contains: Apple II DOS 3.3 File system manager functions
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// Apple II DOS 3.3 disks : 5"1/4, 35 (or 40) tracks, 16 x 256 bytes sectors
// (GCR 6&2). The DOS logical sectors are mapped to the physical sectors through
// the DOS 3.3 skew.
//
//  - Track 17 sector 0 : VTOC (Volume Table Of Contents) :
//      +$01/$02 : first catalog sector track / sector
//      +$03     : DOS release
//      +$06     : volume number
//      +$27     : maximum number of track/sector pairs per T/S list (122)
//      +$30     : last allocated track, +$31 : allocation direction
//      +$34     : tracks per disk, +$35 : sectors per track, +$36 : bytes per sector
//      +$38     : free sectors bitmaps : 4 bytes per track (sectors F-8, 7-0, 1 : free)
//  - Catalog sectors (track 17, sectors 15 to 1) : +$01/$02 : next catalog
//    sector, 7 entries of 35 bytes from +$0B :
//      +$00     : first T/S list track ($00 : never used, $FF : deleted)
//      +$01     : first T/S list sector
//      +$02     : file type (bit 7 : locked) : $00 T (text), $01 I (Integer
//                 BASIC), $02 A (Applesoft), $04 B (binary), $08 S, $10 R,
//                 $20 a, $40 b
//      +$03     : file name (30 characters, high bit set, space padded)
//      +$21     : sectors count (T/S lists included)
//  - T/S list sectors : +$01/$02 : next T/S list, +$05 : sector offset of the
//    first data sector, +$0C : 122 track/sector pairs ($00/$00 : no sector).
//
// File system manager mapping :
//
//  - The files contents are the files data without the DOS header (the "#"
//    type suffix carries the address) :
//      T : bytes up to the first $00,
//      I / A : program (the 2 bytes length header removed),
//      B : binary data (the 4 bytes address / length header removed),
//      others : all the data sectors.
//  - New files : the type can be given with a "#TTAAAA" name suffix (ProDOS
//    file type / auxiliary type, CiderPress convention) : $04 : T, $FA : I,
//    $FC : A, $06 : B (load address : AAAA), $F2 / $F3 : S, $FE : R, $F4 : a,
//    $F5 : b. Else the type comes from the name extension (TXT : T, BAS : A,
//    INT : I, others : B at $2000). A replaced file keeps its type and address.
//  - DOS 3.3 names : 1 to 30 characters (no ','), starting with a letter,
//    converted to upper case. Control characters are shown as '_'.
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

#include "loaders/apple2_do_loader/apple2_do_loader.h"

#include "fs_apple_dos.h"

#define DOS33_MAX_HANDLES       128

#define DOS33_VTOC_TRACK        17
#define DOS33_MAX_TRACKS        50
#define DOS33_SECTORS           16
#define DOS33_TSPAIRS           122

#define DOS33_ENTRY_SIZE        35
#define DOS33_ENTRIES           7
#define DOS33_FIRST_ENTRY       0x0B
#define DOS33_NAME_LEN          30

#define DE_TRACK                0x00
#define DE_SECTOR               0x01
#define DE_TYPE                 0x02
#define DE_NAME                 0x03
#define DE_LENGTH               0x21

#define DOS33_TYPE_T            0x00
#define DOS33_TYPE_I            0x01
#define DOS33_TYPE_A            0x02
#define DOS33_TYPE_B            0x04
#define DOS33_TYPE_S            0x08
#define DOS33_TYPE_R            0x10
#define DOS33_TYPE_A2           0x20
#define DOS33_TYPE_B2           0x40
#define DOS33_LOCKED            0x80

#define DOS33_MAX_FILE_SIZE     ( DOS33_MAX_TRACKS * DOS33_SECTORS * DOS33_SECTOR_SIZE )

typedef struct dos33fs_ctx_
{
	HXCFE_SECTORACCESS * ss;
	int32_t tracks;               // Tracks of the volume
	uint8_t vtoc[DOS33_SECTOR_SIZE];
}dos33fs_ctx;

typedef struct dos33fs_file_
{
	char name[DOS33_NAME_LEN + 1];
	int32_t type;
	int32_t address;
	int32_t write_mode;

	uint8_t * buffer;
	int32_t size;
	int32_t buffer_size;
	int32_t pos;
}dos33fs_file;

typedef struct dos33fs_dir_
{
	int32_t track;
	int32_t sector;
	int32_t index;
	int32_t count;
}dos33fs_dir;

///////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////

static dos33fs_ctx * get_ctx(HXCFE_FSMNG * fsmng)
{
	if(!fsmng)
		return NULL;

	return (dos33fs_ctx *)fsmng->internal;
}

static char to_upper(char c)
{
	if( c >= 'a' && c <= 'z' )
		return c - 'a' + 'A';

	return c;
}

static int hexval(char c)
{
	if( c >= '0' && c <= '9' )
		return c - '0';

	c = to_upper(c);
	if( c >= 'A' && c <= 'F' )
		return c - 'A' + 10;

	return -1;
}

///////////////////////////////////////////////////////////////////////////////
// Sector access
///////////////////////////////////////////////////////////////////////////////

static int access_sector(dos33fs_ctx * ctx, int32_t track, int32_t sector, uint8_t * buffer, int write)
{
	int32_t fdcstatus,ret;

	if( track < 0 || track >= ctx->tracks || sector < 0 || sector >= DOS33_SECTORS )
		return 0;

	fdcstatus = FDC_ACCESS_ERROR;

	if(write)
		ret = hxcfe_writeSectorData(ctx->ss, track, 0, LogicalToPhysicalSectorMap_Dos33[sector], 1, DOS33_SECTOR_SIZE, APPLEII_GCR2_ENCODING, buffer, &fdcstatus);
	else
		ret = hxcfe_readSectorData(ctx->ss, track, 0, LogicalToPhysicalSectorMap_Dos33[sector], 1, DOS33_SECTOR_SIZE, APPLEII_GCR2_ENCODING, buffer, &fdcstatus);

	return ( ret == 1 && fdcstatus == FDC_NOERROR );
}

static int read_sector(dos33fs_ctx * ctx, int32_t track, int32_t sector, uint8_t * buffer)
{
	return access_sector(ctx, track, sector, buffer, 0);
}

static int write_sector(dos33fs_ctx * ctx, int32_t track, int32_t sector, uint8_t * buffer)
{
	return access_sector(ctx, track, sector, buffer, 1);
}

static int write_vtoc(dos33fs_ctx * ctx)
{
	return write_sector(ctx, DOS33_VTOC_TRACK, 0, ctx->vtoc);
}

///////////////////////////////////////////////////////////////////////////////
// VTOC free sectors bitmap
///////////////////////////////////////////////////////////////////////////////

static int sector_is_free(dos33fs_ctx * ctx, int32_t track, int32_t sector)
{
	uint8_t * map;

	map = &ctx->vtoc[0x38 + ( track * 4 )];

	if( sector >= 8 )
		return ( map[0] >> ( sector - 8 ) ) & 1;

	return ( map[1] >> sector ) & 1;
}

static void set_sector_free(dos33fs_ctx * ctx, int32_t track, int32_t sector, int is_free)
{
	uint8_t * map;
	uint8_t mask;

	if( track < 0 || track >= ctx->tracks || sector < 0 || sector >= DOS33_SECTORS )
		return;

	map = &ctx->vtoc[0x38 + ( track * 4 )];

	if( sector >= 8 )
	{
		mask = (uint8_t)( 1 << ( sector - 8 ) );
		map = &map[0];
	}
	else
	{
		mask = (uint8_t)( 1 << sector );
		map = &map[1];
	}

	if(is_free)
		*map |= mask;
	else
		*map &= (uint8_t)~mask;
}

static int32_t count_free_sectors(dos33fs_ctx * ctx)
{
	int32_t t,s,cnt;

	cnt = 0;
	for(t=0;t<ctx->tracks;t++)
	{
		for(s=0;s<DOS33_SECTORS;s++)
		{
			if( sector_is_free(ctx, t, s) )
				cnt++;
		}
	}

	return cnt;
}

// Allocate a free sector : tracks from the catalog track outward (as DOS),
// sectors from 15 to 0.
static int alloc_sector(dos33fs_ctx * ctx, int32_t * track, int32_t * sector)
{
	int32_t i,t,s;

	for(i=1;i<ctx->tracks * 2;i++)
	{
		if( i & 1 )
			t = DOS33_VTOC_TRACK + ( ( i + 1 ) / 2 );
		else
			t = DOS33_VTOC_TRACK - ( i / 2 );

		if( t < 0 || t >= ctx->tracks )
			continue;

		for(s=DOS33_SECTORS-1;s>=0;s--)
		{
			if( sector_is_free(ctx, t, s) )
			{
				set_sector_free(ctx, t, s, 0);

				ctx->vtoc[0x30] = (uint8_t)t;
				ctx->vtoc[0x31] = ( t > DOS33_VTOC_TRACK ) ? 0x01 : 0xFF;

				*track = t;
				*sector = s;
				return 1;
			}
		}
	}

	return 0;
}

///////////////////////////////////////////////////////////////////////////////
// Disk check / format
///////////////////////////////////////////////////////////////////////////////

// VTOC check.
int dos33fs_check_vtoc(uint8_t * vtoc, int32_t disk_tracks)
{
	if( vtoc[0x27] != DOS33_TSPAIRS || vtoc[0x35] != DOS33_SECTORS )
		return 0;

	if( vtoc[0x36] != 0x00 || vtoc[0x37] != 0x01 )
		return 0;

	if( !vtoc[0x34] || vtoc[0x34] > DOS33_MAX_TRACKS || ( disk_tracks && vtoc[0x34] > disk_tracks ) )
		return 0;

	if( !vtoc[0x01] || vtoc[0x01] >= vtoc[0x34] || vtoc[0x02] >= DOS33_SECTORS )
		return 0;

	return 1;
}

// 6502 boot sector (physical sector 0 loaded at $0800 by the Disk II boot firmware) :
// prints "NOT A BOOTABLE DOS 3.3 DISK" and stops.
static const uint8_t boot_code[] =
{
	0x01,                   // $0800 : 1 sector to load
	0xA2, 0x00,             // $0801 : LDX #$00
	0xBD, 0x11, 0x08,       // $0803 : LDA $0811,X
	0xF0, 0x06,             // $0806 : BEQ $080E
	0x20, 0xED, 0xFD,       // $0808 : JSR $FDED (COUT)
	0xE8,                   // $080B : INX
	0xD0, 0xF5,             // $080C : BNE $0803
	0x4C, 0x0E, 0x08        // $080E : JMP $080E
};

static const char boot_msg[] = "\rNOT A BOOTABLE DOS 3.3 DISK\r";

// Format a blank DOS 3.3 disk (image : DOS 3.3 logical sector order, tracks * 16 sectors).
// The tracks 0 to 2 (DOS image) are reserved, the track 0 sector 0 gets a boot sector.
int dos33fs_format(uint8_t * image, int32_t tracks, int32_t volume)
{
	uint8_t * vtoc;
	uint8_t * cat;
	int32_t t,s,i;

	if( !image || tracks <= DOS33_VTOC_TRACK || tracks > DOS33_MAX_TRACKS )
		return 0;

	memset(image, 0, tracks * DOS33_SECTORS * DOS33_SECTOR_SIZE);

	// Boot sector
	memcpy(image, boot_code, sizeof(boot_code));
	for(i=0;i<(int)strlen(boot_msg);i++)
		image[sizeof(boot_code) + i] = (uint8_t)( boot_msg[i] | 0x80 );

	vtoc = &image[DOS33_VTOC_TRACK * DOS33_SECTORS * DOS33_SECTOR_SIZE];

	vtoc[0x01] = DOS33_VTOC_TRACK;
	vtoc[0x02] = DOS33_SECTORS - 1;
	vtoc[0x03] = 0x03;
	vtoc[0x06] = (uint8_t)volume;
	vtoc[0x27] = DOS33_TSPAIRS;
	vtoc[0x30] = DOS33_VTOC_TRACK;
	vtoc[0x31] = 0x01;
	vtoc[0x34] = (uint8_t)tracks;
	vtoc[0x35] = DOS33_SECTORS;
	vtoc[0x36] = 0x00;
	vtoc[0x37] = 0x01;

	for(t=0;t<tracks;t++)
	{
		if( t < 3 || t == DOS33_VTOC_TRACK )
			continue;

		vtoc[0x38 + ( t * 4 )] = 0xFF;
		vtoc[0x38 + ( t * 4 ) + 1] = 0xFF;
	}

	// Catalog : track 17, sectors 15 to 1
	for(s=DOS33_SECTORS-1;s>=1;s--)
	{
		cat = &image[( ( DOS33_VTOC_TRACK * DOS33_SECTORS ) + s ) * DOS33_SECTOR_SIZE];
		if( s > 1 )
		{
			cat[0x01] = DOS33_VTOC_TRACK;
			cat[0x02] = (uint8_t)( s - 1 );
		}
	}

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Names
///////////////////////////////////////////////////////////////////////////////

// Catalog entry name -> host name
static void format_name(uint8_t * entry, char * outname)
{
	int i,len;
	char c;

	len = DOS33_NAME_LEN;
	while( len && ( entry[DE_NAME + len - 1] & 0x7F ) == ' ' )
		len--;

	for(i=0;i<len;i++)
	{
		c = (char)( entry[DE_NAME + i] & 0x7F );
		if( (unsigned char)c < 0x20 || c == 0x7F || c == '/' || c == '\\' )
			c = '_';

		outname[i] = c;
	}

	outname[len] = 0;
}

static int entry_match(uint8_t * entry, const char * name)
{
	char entryname[DOS33_NAME_LEN + 1];
	int i;

	format_name(entry, entryname);

	if( strlen(entryname) != strlen(name) )
		return 0;

	for(i=0;entryname[i];i++)
	{
		if( to_upper(entryname[i]) != to_upper(name[i]) )
			return 0;
	}

	return 1;
}

// Path -> file name (the DOS 3.3 disks have no directory).
static const char * resolve_path(const char * path)
{
	while( *path == '/' || *path == '\\' )
		path++;

	if( strchr(path, '/') || strchr(path, '\\') )
		return NULL;

	return path;
}

///////////////////////////////////////////////////////////////////////////////
// Catalog
///////////////////////////////////////////////////////////////////////////////

static int used_entry(uint8_t * entry)
{
	return ( entry[DE_TRACK] != 0x00 && entry[DE_TRACK] != 0xFF );
}

// Next catalog entry (used or not). Returns 1 if an entry is available
// (dir->track / dir->sector / dir->index - 1 : entry position).
static int cat_next(dos33fs_ctx * ctx, dos33fs_dir * dir, uint8_t * sector, uint8_t ** entry)
{
	while( dir->track )
	{
		if( dir->count > ctx->tracks * DOS33_SECTORS )
			return 0;

		if( !read_sector(ctx, dir->track, dir->sector, sector) )
			return -1;

		if( dir->index < DOS33_ENTRIES )
		{
			*entry = &sector[DOS33_FIRST_ENTRY + ( dir->index * DOS33_ENTRY_SIZE )];
			dir->index++;
			return 1;
		}

		dir->track = sector[0x01];
		dir->sector = sector[0x02];
		dir->index = 0;
		dir->count++;
	}

	return 0;
}

// Find a file (name != NULL) or a free entry (name == NULL).
// Returns 1 if found (position + sector content), 0 if not found, -1 on error.
static int find_entry(dos33fs_ctx * ctx, const char * name, int32_t * etrack, int32_t * esector, int32_t * eindex, uint8_t * sector)
{
	dos33fs_dir dir;
	uint8_t * entry;
	int ret;

	memset(&dir, 0, sizeof(dir));
	dir.track = ctx->vtoc[0x01];
	dir.sector = ctx->vtoc[0x02];

	for(;;)
	{
		ret = cat_next(ctx, &dir, sector, &entry);
		if( ret <= 0 )
			return ret;

		if(name)
		{
			if( !used_entry(entry) || !entry_match(entry, name) )
				continue;
		}
		else
		{
			if( used_entry(entry) )
				continue;
		}

		*etrack = dir.track;
		*esector = dir.sector;
		*eindex = dir.index - 1;
		return 1;
	}
}

///////////////////////////////////////////////////////////////////////////////
// Files
///////////////////////////////////////////////////////////////////////////////

// Read all the data sectors of a file. Returns the data size (-1 on error).
static int32_t read_raw(dos33fs_ctx * ctx, uint8_t * entry, uint8_t ** data)
{
	uint8_t ts[DOS33_SECTOR_SIZE];
	uint8_t * buf;
	int32_t t,s,i,offset,idx,size,count,dt,ds;

	*data = NULL;

	buf = calloc(1, DOS33_MAX_FILE_SIZE);
	if(!buf)
		return -1;

	size = 0;
	count = 0;
	t = entry[DE_TRACK];
	s = entry[DE_SECTOR];

	while( t && count < ctx->tracks * DOS33_SECTORS )
	{
		if( !read_sector(ctx, t, s, ts) )
		{
			free(buf);
			return -1;
		}

		offset = ts[0x05] | ( ts[0x06] << 8 );

		for(i=0;i<DOS33_TSPAIRS;i++)
		{
			dt = ts[0x0C + ( i * 2 )];
			ds = ts[0x0D + ( i * 2 )];

			if( !dt && !ds )
				continue;   // Sparse / unused

			idx = offset + i;
			if( idx >= DOS33_MAX_TRACKS * DOS33_SECTORS )
				continue;

			if( !read_sector(ctx, dt, ds, &buf[idx * DOS33_SECTOR_SIZE]) )
			{
				free(buf);
				return -1;
			}

			if( ( idx + 1 ) * DOS33_SECTOR_SIZE > size )
				size = ( idx + 1 ) * DOS33_SECTOR_SIZE;
		}

		t = ts[0x01];
		s = ts[0x02];
		count++;
	}

	*data = buf;

	return size;
}

// File contents (DOS header removed) : start offset / size in the raw data.
static void file_contents(int32_t type, uint8_t * raw, int32_t rawsize, int32_t * start, int32_t * size, int32_t * address)
{
	int32_t i,len;

	*start = 0;
	*size = rawsize;
	*address = 0;

	switch( type & 0x7F )
	{
		case DOS33_TYPE_T:
			for(i=0;i<rawsize && raw[i];i++);
			*size = i;
		break;

		case DOS33_TYPE_I:
		case DOS33_TYPE_A:
			if( rawsize < 2 )
			{
				*size = 0;
				break;
			}

			len = raw[0] | ( raw[1] << 8 );
			*start = 2;
			*size = ( len > rawsize - 2 ) ? rawsize - 2 : len;
			*address = ( ( type & 0x7F ) == DOS33_TYPE_A ) ? 0x0801 : 0x0000;
		break;

		case DOS33_TYPE_B:
			if( rawsize < 4 )
			{
				*size = 0;
				break;
			}

			*address = raw[0] | ( raw[1] << 8 );
			len = raw[2] | ( raw[3] << 8 );
			*start = 4;
			*size = ( len > rawsize - 4 ) ? rawsize - 4 : len;
		break;
	}
}

static int32_t file_size(dos33fs_ctx * ctx, uint8_t * entry)
{
	uint8_t * raw;
	int32_t rawsize,start,size,address;

	rawsize = read_raw(ctx, entry, &raw);
	if( rawsize < 0 )
		return -1;

	file_contents(entry[DE_TYPE], raw, rawsize, &start, &size, &address);

	free(raw);

	return size;
}

static int load_file(HXCFE_FSMNG * fsmng, dos33fs_ctx * ctx, uint8_t * entry, dos33fs_file * file)
{
	uint8_t * raw;
	int32_t rawsize,start,size,address;

	rawsize = read_raw(ctx, entry, &raw);
	if( rawsize < 0 )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"DOS33FS : File read error !");
		return 0;
	}

	file_contents(entry[DE_TYPE], raw, rawsize, &start, &size, &address);

	file->size = size;
	file->buffer_size = size;
	file->buffer = NULL;

	if(size)
	{
		file->buffer = malloc(size);
		if(!file->buffer)
		{
			free(raw);
			return 0;
		}

		memcpy(file->buffer, &raw[start], size);
	}

	free(raw);

	return 1;
}

// Free the sectors of a file (data + T/S lists).
static void free_file_sectors(dos33fs_ctx * ctx, uint8_t * entry)
{
	uint8_t ts[DOS33_SECTOR_SIZE];
	int32_t t,s,i,count,dt,ds;

	count = 0;
	t = entry[DE_TRACK];
	s = entry[DE_SECTOR];

	while( t && t < ctx->tracks && s < DOS33_SECTORS && count < ctx->tracks * DOS33_SECTORS )
	{
		if( !read_sector(ctx, t, s, ts) )
			break;

		for(i=0;i<DOS33_TSPAIRS;i++)
		{
			dt = ts[0x0C + ( i * 2 )];
			ds = ts[0x0D + ( i * 2 )];

			if( dt || ds )
				set_sector_free(ctx, dt, ds, 1);
		}

		set_sector_free(ctx, t, s, 1);

		t = ts[0x01];
		s = ts[0x02];
		count++;
	}
}

// Delete a file : sectors freed, entry marked deleted ($FF, first track
// saved in the last name character as DOS does).
static int delete_entry(dos33fs_ctx * ctx, int32_t etrack, int32_t esector, int32_t eindex, uint8_t * sector)
{
	uint8_t * entry;

	entry = &sector[DOS33_FIRST_ENTRY + ( eindex * DOS33_ENTRY_SIZE )];

	free_file_sectors(ctx, entry);

	entry[DE_NAME + DOS33_NAME_LEN - 1] = entry[DE_TRACK];
	entry[DE_TRACK] = 0xFF;

	if( !write_vtoc(ctx) )
		return 0;

	return write_sector(ctx, etrack, esector, sector);
}

// Write a new file : data sectors, T/S lists, VTOC and catalog entry.
static int store_file(HXCFE_FSMNG * fsmng, dos33fs_ctx * ctx, dos33fs_file * file)
{
	uint8_t sector[DOS33_SECTOR_SIZE];
	uint8_t ts[DOS33_SECTOR_SIZE];
	uint8_t * raw;
	uint8_t * entry;
	int32_t rawsize,hdr,nb_data,nb_ts,i,k,t,s,etrack,esector,eindex,chunk;
	int32_t ts_track,ts_sector,first_ts_track,first_ts_sector,prev_ts_track,prev_ts_sector;

	// Raw data : DOS header + contents
	hdr = 0;
	switch(file->type)
	{
		case DOS33_TYPE_I:
		case DOS33_TYPE_A:
			hdr = 2;
		break;
		case DOS33_TYPE_B:
			hdr = 4;
		break;
	}

	if( hdr && file->size > 0xFFFF )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"DOS33FS : File too big for its type (%d bytes) !",file->size);
		return 0;
	}

	rawsize = hdr + file->size;

	raw = calloc(1, rawsize + 1);
	if(!raw)
		return 0;

	if( hdr == 2 )
	{
		raw[0] = (uint8_t)( file->size & 0xFF );
		raw[1] = (uint8_t)( ( file->size >> 8 ) & 0xFF );
	}

	if( hdr == 4 )
	{
		raw[0] = (uint8_t)( file->address & 0xFF );
		raw[1] = (uint8_t)( ( file->address >> 8 ) & 0xFF );
		raw[2] = (uint8_t)( file->size & 0xFF );
		raw[3] = (uint8_t)( ( file->size >> 8 ) & 0xFF );
	}

	if( file->size )
		memcpy(&raw[hdr], file->buffer, file->size);

	// A DOS file has at least one data sector.
	nb_data = ( rawsize + ( DOS33_SECTOR_SIZE - 1 ) ) / DOS33_SECTOR_SIZE;
	if( !nb_data )
		nb_data = 1;

	nb_ts = ( nb_data + ( DOS33_TSPAIRS - 1 ) ) / DOS33_TSPAIRS;

	if( nb_data + nb_ts > count_free_sectors(ctx) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"DOS33FS : Not enough space to store the file !");
		free(raw);
		return 0;
	}

	if( find_entry(ctx, NULL, &etrack, &esector, &eindex, sector) != 1 )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"DOS33FS : Catalog full !");
		free(raw);
		return 0;
	}

	first_ts_track = 0;
	first_ts_sector = 0;
	prev_ts_track = 0;
	prev_ts_sector = 0;
	ts_track = 0;
	ts_sector = 0;

	for(k=0;k<nb_ts;k++)
	{
		if( !alloc_sector(ctx, &ts_track, &ts_sector) )
			goto write_error;

		if( !k )
		{
			first_ts_track = ts_track;
			first_ts_sector = ts_sector;
		}
		else
		{
			// Link the previous T/S list
			if( !read_sector(ctx, prev_ts_track, prev_ts_sector, ts) )
				goto write_error;

			ts[0x01] = (uint8_t)ts_track;
			ts[0x02] = (uint8_t)ts_sector;

			if( !write_sector(ctx, prev_ts_track, prev_ts_sector, ts) )
				goto write_error;
		}

		memset(ts, 0, sizeof(ts));
		ts[0x05] = (uint8_t)( ( k * DOS33_TSPAIRS ) & 0xFF );
		ts[0x06] = (uint8_t)( ( ( k * DOS33_TSPAIRS ) >> 8 ) & 0xFF );

		for(i=0;i<DOS33_TSPAIRS && ( k * DOS33_TSPAIRS ) + i < nb_data;i++)
		{
			if( !alloc_sector(ctx, &t, &s) )
				goto write_error;

			memset(sector, 0, sizeof(sector));
			chunk = rawsize - ( ( ( k * DOS33_TSPAIRS ) + i ) * DOS33_SECTOR_SIZE );
			if( chunk > DOS33_SECTOR_SIZE )
				chunk = DOS33_SECTOR_SIZE;

			if( chunk > 0 )
				memcpy(sector, &raw[( ( k * DOS33_TSPAIRS ) + i ) * DOS33_SECTOR_SIZE], chunk);

			if( !write_sector(ctx, t, s, sector) )
				goto write_error;

			ts[0x0C + ( i * 2 )] = (uint8_t)t;
			ts[0x0D + ( i * 2 )] = (uint8_t)s;
		}

		if( !write_sector(ctx, ts_track, ts_sector, ts) )
			goto write_error;

		prev_ts_track = ts_track;
		prev_ts_sector = ts_sector;
	}

	free(raw);
	raw = NULL;

	if( !write_vtoc(ctx) )
		goto write_error;

	// Catalog entry
	if( find_entry(ctx, NULL, &etrack, &esector, &eindex, sector) != 1 )
		goto write_error;

	entry = &sector[DOS33_FIRST_ENTRY + ( eindex * DOS33_ENTRY_SIZE )];
	memset(entry, 0, DOS33_ENTRY_SIZE);
	entry[DE_TRACK] = (uint8_t)first_ts_track;
	entry[DE_SECTOR] = (uint8_t)first_ts_sector;
	entry[DE_TYPE] = (uint8_t)file->type;

	for(i=0;i<DOS33_NAME_LEN;i++)
	{
		if( i < (int32_t)strlen(file->name) )
			entry[DE_NAME + i] = (uint8_t)( file->name[i] | 0x80 );
		else
			entry[DE_NAME + i] = 0xA0;
	}

	entry[DE_LENGTH] = (uint8_t)( ( nb_data + nb_ts ) & 0xFF );
	entry[DE_LENGTH + 1] = (uint8_t)( ( ( nb_data + nb_ts ) >> 8 ) & 0xFF );

	return write_sector(ctx, etrack, esector, sector);

write_error:
	fsmng->hxcfe->hxc_printf(MSG_ERROR,"DOS33FS : Write error !");
	free(raw);
	read_sector(ctx, DOS33_VTOC_TRACK, 0, ctx->vtoc);
	return 0;
}

// New file name : upper case, "#TTAAAA" type suffix, type from the extension.
static int parse_new_name(const char * fname, dos33fs_file * file, int * type_set)
{
	const char * hash;
	const char * dot;
	int i,len,v,k,ptype,aux;

	*type_set = 0;
	len = (int)strlen(fname);

	ptype = -1;
	aux = 0;

	hash = strrchr(fname, '#');
	if( hash && strlen(hash) == 7 )
	{
		v = 0;
		for(k=1;k<7;k++)
		{
			if( hexval(hash[k]) < 0 )
				break;

			v = ( v << 4 ) | hexval(hash[k]);
		}

		if( k == 7 )
		{
			ptype = ( v >> 16 ) & 0xFF;
			aux = v & 0xFFFF;
			len = (int)( hash - fname );
		}
	}

	if( len < 1 || len > DOS33_NAME_LEN )
		return 0;

	for(i=0;i<len;i++)
	{
		file->name[i] = to_upper(fname[i]);
		if( (unsigned char)file->name[i] < 0x20 || (unsigned char)file->name[i] > 0x7E || file->name[i] == ',' )
			return 0;
	}

	file->name[len] = 0;

	if( !( file->name[0] >= 'A' && file->name[0] <= 'Z' ) )
		return 0;

	file->type = DOS33_TYPE_B;
	file->address = 0x2000;

	if( ptype >= 0 )
	{
		*type_set = 1;
		file->address = aux;

		switch(ptype)
		{
			case 0x04: file->type = DOS33_TYPE_T;  break;
			case 0xFA: file->type = DOS33_TYPE_I;  break;
			case 0xFC: file->type = DOS33_TYPE_A;  break;
			case 0xF2:
			case 0xF3: file->type = DOS33_TYPE_S;  break;
			case 0xFE: file->type = DOS33_TYPE_R;  break;
			case 0xF4: file->type = DOS33_TYPE_A2; break;
			case 0xF5: file->type = DOS33_TYPE_B2; break;
			default:   file->type = DOS33_TYPE_B;  break;
		}

		return 1;
	}

	dot = strrchr(file->name, '.');
	if(dot)
	{
		if( !strcmp(dot, ".TXT") || !strcmp(dot, ".TEXT") )
			file->type = DOS33_TYPE_T;
		else if( !strcmp(dot, ".BAS") )
			file->type = DOS33_TYPE_A;
		else if( !strcmp(dot, ".INT") )
			file->type = DOS33_TYPE_I;
	}

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// File system manager interface
///////////////////////////////////////////////////////////////////////////////

void init_dos33(HXCFE_FSMNG * fsmng)
{
}

int32_t dos33_umountImage(HXCFE_FSMNG * fsmng);
int32_t dos33_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle);
int32_t dos33_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle);

int32_t dos33_mountImage(HXCFE_FSMNG * fsmng, HXCFE_FLOPPY *floppy)
{
	dos33fs_ctx * ctx;
	uint8_t sector[DOS33_SECTOR_SIZE];
	HXCFE_SECTCFG ** sca;
	int32_t nb,i,t,s,count;

	if(!floppy || !fsmng)
		return HXCFE_BADPARAMETER;

	if(fsmng->internal)
		dos33_umountImage(fsmng);

	ctx = calloc(1, sizeof(dos33fs_ctx));
	if(!ctx)
		return HXCFE_INTERNALERROR;

	ctx->ss = hxcfe_initSectorAccess(fsmng->hxcfe, floppy);
	if(!ctx->ss)
	{
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	hxcfe_setSectorAccessFlags(ctx->ss, SECTORACCESS_IGNORE_SIDE_ID);

	ctx->tracks = floppy->floppyNumberOfTrack;
	if( ctx->tracks > DOS33_MAX_TRACKS )
		ctx->tracks = DOS33_MAX_TRACKS;

	// 16 sectors GCR 6&2 track ? (no error message for the other disks)
	nb = 0;
	if( ctx->tracks > DOS33_VTOC_TRACK )
	{
		sca = hxcfe_getAllTrackSectors(ctx->ss, DOS33_VTOC_TRACK, 0, APPLEII_GCR2_ENCODING, &nb);
		if(sca)
		{
			for(i=0;i<nb;i++)
				hxcfe_freeSectorConfig(ctx->ss, sca[i]);

			free(sca);
		}
	}

	if( !nb || !read_sector(ctx, DOS33_VTOC_TRACK, 0, ctx->vtoc) || !dos33fs_check_vtoc(ctx->vtoc, ctx->tracks) )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"DOS33FS : No DOS 3.3 VTOC found");
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	ctx->tracks = ctx->vtoc[0x34];

	// Catalog chain check : readable sectors, valid links.
	t = ctx->vtoc[0x01];
	s = ctx->vtoc[0x02];
	count = 0;
	while( t && count <= ctx->tracks * DOS33_SECTORS )
	{
		if( t >= ctx->tracks || s >= DOS33_SECTORS || !read_sector(ctx, t, s, sector) )
			break;

		t = sector[0x01];
		s = sector[0x02];
		count++;
	}

	if( t || !count )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"DOS33FS : Bad catalog chain");
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	// The handle tables are shared with the other file systems managers
	// (and may have been filled by a previous mount attempt) : reset them.
	memset(fsmng->handletable,0,sizeof(fsmng->handletable));
	memset(fsmng->dirhandletable,0,sizeof(fsmng->dirhandletable));

	fsmng->fp = floppy;
	fsmng->trackperdisk = ctx->tracks;
	fsmng->sidepertrack = 1;
	fsmng->sectorpertrack = DOS33_SECTORS;
	fsmng->sectorsize = DOS33_SECTOR_SIZE;
	fsmng->internal = ctx;

	fsmng->hxcfe->hxc_printf(MSG_INFO_1,"DOS33FS : DOS 3.3 disk mounted (volume %d, %d tracks, %d free sectors)",ctx->vtoc[0x06],ctx->tracks,count_free_sectors(ctx));

	return HXCFE_NOERROR;
}

int32_t dos33_umountImage(HXCFE_FSMNG * fsmng)
{
	dos33fs_ctx * ctx;
	int i;

	ctx = get_ctx(fsmng);
	if(ctx)
	{
		// Flush and close all the remaining handles.
		for(i=0;i<DOS33_MAX_HANDLES;i++)
		{
			if(fsmng->handletable[i])
				dos33_closeFile(fsmng, i + 1);

			if(fsmng->dirhandletable[i])
				dos33_closeDir(fsmng, i + 1);
		}

		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		fsmng->internal = 0;
	}

	return HXCFE_NOERROR;
}

int32_t dos33_getFreeSpace(HXCFE_FSMNG * fsmng)
{
	dos33fs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return count_free_sectors(ctx) * DOS33_SECTOR_SIZE;
}

int32_t dos33_getTotalSpace(HXCFE_FSMNG * fsmng)
{
	dos33fs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return ctx->tracks * DOS33_SECTORS * DOS33_SECTOR_SIZE;
}

int32_t dos33_openDir(HXCFE_FSMNG * fsmng, char * path)
{
	dos33fs_ctx * ctx;
	dos33fs_dir * dir;
	const char * rest;
	int32_t i;

	ctx = get_ctx(fsmng);
	if( !ctx || !path )
		return HXCFE_ACCESSERROR;

	// Root only
	rest = resolve_path(path);
	if( !rest || *rest )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < DOS33_MAX_HANDLES && fsmng->dirhandletable[i] )
	{
		i++;
	}

	if( i == DOS33_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = calloc(1, sizeof(dos33fs_dir));
	if(!dir)
		return HXCFE_ACCESSERROR;

	dir->track = ctx->vtoc[0x01];
	dir->sector = ctx->vtoc[0x02];
	dir->index = 0;

	fsmng->dirhandletable[i] = dir;

	return i + 1;
}

int32_t dos33_readDir(HXCFE_FSMNG * fsmng,int32_t dirhandle,HXCFE_FSENTRY * dirent)
{
	dos33fs_ctx * ctx;
	dos33fs_dir * dir;
	uint8_t sector[DOS33_SECTOR_SIZE];
	uint8_t * entry;
	int32_t size;
	int ret;

	ctx = get_ctx(fsmng);

	if( !ctx || !dirent || dirhandle <= 0 || dirhandle > DOS33_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = (dos33fs_dir *)fsmng->dirhandletable[dirhandle-1];
	if(!dir)
		return HXCFE_ACCESSERROR;

	for(;;)
	{
		ret = cat_next(ctx, dir, sector, &entry);
		if( ret < 0 )
			return HXCFE_ACCESSERROR;

		if( !ret )
			return HXCFE_NOERROR;

		if( !used_entry(entry) )
			continue;

		size = file_size(ctx, entry);

		memset(dirent, 0, sizeof(HXCFE_FSENTRY));
		format_name(entry, dirent->entryname);
		dirent->size = size < 0 ? 0 : size;
		dirent->isdir = 0;
		dirent->flags = 0;

		return HXCFE_VALIDFILE;
	}
}

int32_t dos33_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle)
{
	if( dirhandle > 0 && dirhandle <= DOS33_MAX_HANDLES )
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

static dos33fs_file * get_file(HXCFE_FSMNG * fsmng, int32_t filehandle)
{
	if( !fsmng || filehandle <= 0 || filehandle > DOS33_MAX_HANDLES )
		return NULL;

	return (dos33fs_file *)fsmng->handletable[filehandle-1];
}

static int32_t alloc_file_handle(HXCFE_FSMNG * fsmng, char * filename, int write_mode)
{
	dos33fs_ctx * ctx;
	dos33fs_file * file;
	const char * fname;
	uint8_t sector[DOS33_SECTOR_SIZE];
	uint8_t * entry;
	uint8_t * raw;
	int32_t i,etrack,esector,eindex,ret,rawsize,start,size,address;
	int type_set;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < DOS33_MAX_HANDLES && fsmng->handletable[i] )
	{
		i++;
	}

	if( i == DOS33_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	fname = resolve_path(filename);
	if( !fname || !*fname )
		return HXCFE_ACCESSERROR;

	file = calloc(1, sizeof(dos33fs_file));
	if(!file)
		return HXCFE_ACCESSERROR;

	file->write_mode = write_mode;

	if(!write_mode)
	{
		ret = find_entry(ctx, fname, &etrack, &esector, &eindex, sector);
		if( ret != 1 || !load_file(fsmng, ctx, &sector[DOS33_FIRST_ENTRY + ( eindex * DOS33_ENTRY_SIZE )], file) )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}
	else
	{
		if( !parse_new_name(fname, file, &type_set) )
		{
			fsmng->hxcfe->hxc_printf(MSG_DEBUG,"DOS33FS : Invalid file name : %s",filename);
			free(file);
			return HXCFE_ACCESSERROR;
		}

		ret = find_entry(ctx, file->name, &etrack, &esector, &eindex, sector);
		if( ret < 0 )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}

		if( ret == 1 )
		{
			entry = &sector[DOS33_FIRST_ENTRY + ( eindex * DOS33_ENTRY_SIZE )];

			// Replace an existing file : keep its type (and binary address).
			if( !type_set )
			{
				file->type = entry[DE_TYPE] & 0x7F;

				rawsize = read_raw(ctx, entry, &raw);
				if( rawsize >= 0 )
				{
					file_contents(entry[DE_TYPE], raw, rawsize, &start, &size, &address);
					if( file->type == DOS33_TYPE_B )
						file->address = address;
					free(raw);
				}
			}

			if( !delete_entry(ctx, etrack, esector, eindex, sector) )
			{
				free(file);
				return HXCFE_ACCESSERROR;
			}
		}

		// A catalog entry must be available.
		if( find_entry(ctx, NULL, &etrack, &esector, &eindex, sector) != 1 )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"DOS33FS : Catalog full !");
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}

	fsmng->handletable[i] = file;

	return i + 1;
}

int32_t dos33_openFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 0);
}

int32_t dos33_createFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 1);
}

int32_t dos33_writeFile(HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	dos33fs_ctx * ctx;
	dos33fs_file * file;
	int32_t max_size,new_size;
	uint8_t * new_buffer;

	ctx = get_ctx(fsmng);
	file = get_file(fsmng, filehandle);

	if( !ctx || !file || !file->write_mode || !buffer || size < 0 )
		return HXCFE_ACCESSERROR;

	max_size = count_free_sectors(ctx) * DOS33_SECTOR_SIZE;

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

int32_t dos33_readFile( HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	dos33fs_file * file;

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

int32_t dos33_deleteFile(HXCFE_FSMNG * fsmng, char * filename)
{
	dos33fs_ctx * ctx;
	const char * fname;
	uint8_t sector[DOS33_SECTOR_SIZE];
	int32_t etrack,esector,eindex;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	fname = resolve_path(filename);
	if( !fname || !*fname )
		return HXCFE_ACCESSERROR;

	if( find_entry(ctx, fname, &etrack, &esector, &eindex, sector) != 1 )
		return HXCFE_ACCESSERROR;

	if( !delete_entry(ctx, etrack, esector, eindex, sector) )
		return HXCFE_ACCESSERROR;

	return HXCFE_NOERROR;
}

int32_t dos33_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	dos33fs_ctx * ctx;
	dos33fs_file * file;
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

int32_t dos33_createDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	return HXCFE_ACCESSERROR;
}

int32_t dos33_removeDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	return HXCFE_ACCESSERROR;
}

int32_t dos33_ftell( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	dos33fs_file * file;

	file = get_file(fsmng, filehandle);
	if(!file)
		return HXCFE_ACCESSERROR;

	return file->pos;
}

int32_t dos33_fseek( HXCFE_FSMNG * fsmng,int32_t filehandle,int32_t offset,int32_t origin)
{
	dos33fs_file * file;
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

int dos33_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue)
{
	static const char fs_plug_id[] = "FS_APPLE_DOS33";
	static const char fs_plug_desc[] = "Apple II DOS 3.3";

	fs_plugins_ptr fs_plug_funcs=
	{
		.fsmng_init              = (fn_fsmng_init)            init_dos33,

		.fsmng_mountImage        = (fn_fsmng_mountImage)      dos33_mountImage,
		.fsmng_umountImage       = (fn_fsmng_umountImage)     dos33_umountImage,

		.fsmng_getFreeSpace      = (fn_fsmng_getFreeSpace)    dos33_getFreeSpace,
		.fsmng_getTotalSpace     = (fn_fsmng_getTotalSpace)   dos33_getTotalSpace,
		.fsmng_deleteFile        = (fn_fsmng_deleteFile)      dos33_deleteFile,

		.fsmng_openFile          = (fn_fsmng_openFile)        dos33_openFile,
		.fsmng_closeFile         = (fn_fsmng_closeFile)       dos33_closeFile,

		.fsmng_createFile        = (fn_fsmng_createFile)      dos33_createFile,
		.fsmng_writeFile         = (fn_fsmng_writeFile)       dos33_writeFile,
		.fsmng_readFile          = (fn_fsmng_readFile)        dos33_readFile,
		.fsmng_ftell             = (fn_fsmng_ftell)           dos33_ftell,
		.fsmng_fseek             = (fn_fsmng_fseek)           dos33_fseek,
		.fsmng_createDir         = (fn_fsmng_createDir)       dos33_createDir,
		.fsmng_removeDir         = (fn_fsmng_removeDir)       dos33_removeDir,
		.fsmng_openDir           = (fn_fsmng_openDir)         dos33_openDir,
		.fsmng_readDir           = (fn_fsmng_readDir)         dos33_readDir,
		.fsmng_closeDir          = (fn_fsmng_closeDir)        dos33_closeDir,

		.fsmng_getplugininfos    = (fn_fsmng_getplugininfos)  dos33_libGetPluginInfo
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
