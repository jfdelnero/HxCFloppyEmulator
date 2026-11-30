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
// File : fs_apple_prodos.c
// Contains: Apple II ProDOS File system manager functions
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// ProDOS volumes on Apple II disks :
//
//  - 5"1/4 disks : 16 x 256 bytes sectors (GCR 6&2) per track, 8 blocks of
//    512 bytes per track. Block n : track n/8, ProDOS logical sectors
//    (n%8)*2 and (n%8)*2+1 (physical sectors through the ProDOS skew).
//  - 3"1/2 disks (400KB / 800KB) : 512 bytes sectors, 12 to 8 sectors per
//    track. Blocks in the track / side / sector order.
//
// Volume layout :
//
//  - Blocks 0-1 : boot loader.
//  - Block 2    : volume directory key block (blocks 2-5 : volume directory).
//    Directory blocks : previous block (2 bytes), next block (2 bytes),
//    13 entries of 39 bytes. The first entry of a directory key block is the
//    directory header.
//  - Volume bitmap (1 bit per block, 1 : free, MSB first).
//
// Files : seedling (1 data block), sapling (index block + up to 256 data
// blocks), tree (master index block + index blocks) and extended files (GS/OS
// forked files : the data fork is read). The block pointers are stored
// low bytes first (bytes 0-255) then high bytes (bytes 256-511). A null pointer
// is a sparse (zero filled) block.
//
// File system manager mapping :
//
//  - The sub directories are shown as folders (create / remove supported).
//  - The files contents are the data forks (exact EOF size).
//  - New files : the ProDOS file type and auxiliary type can be given with a
//    "#TTAAAA" name suffix (hexadecimal, CiderPress convention), e.g.
//    "PRODOS#FF2000". Else the type comes from the name extension (TXT/TEXT :
//    TXT, BAS : BAS ($0801), SYSTEM : SYS ($2000), BIN : BIN ($2000), S16 : S16,
//    others : BIN). A replaced file keeps its type.
//  - ProDOS names : 1 to 15 characters, letters, digits and '.', starting with a
//    letter. The names are converted to upper case.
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

#include "loaders/apple2_do_loader/apple2_do_loader.h"

#include "fs_apple_prodos.h"

#define PRODOS_MAX_HANDLES        128

#define PRODOS_DISK_525           0
#define PRODOS_DISK_35            1

#define PRODOS_VOLDIR_BLOCK       2
#define PRODOS_ENTRY_LEN          0x27
#define PRODOS_ENTRIES_PER_BLOCK  13
#define PRODOS_MAX_FILE_SIZE      0xFFFFFF

// Entry fields offsets
#define E_STORAGE                 0x00
#define E_NAME                    0x01
#define E_TYPE                    0x10
#define E_KEY                     0x11
#define E_BLOCKS                  0x13
#define E_EOF                     0x15
#define E_CREATION                0x18
#define E_VERSION                 0x1C
#define E_MINVERSION              0x1D
#define E_ACCESS                  0x1E
#define E_AUX                     0x1F
#define E_LASTMOD                 0x21
#define E_HEADER                  0x25

// Directory header fields offsets
#define H_RESERVED                0x10
#define H_ENTRYLEN                0x1F
#define H_ENTRIESPERBLOCK         0x20
#define H_FILECOUNT               0x21
#define H_BITMAP                  0x23   // Volume header
#define H_TOTALBLOCKS             0x25   // Volume header
#define H_PARENT                  0x23   // Sub directory header
#define H_PARENTENTRY             0x25   // Sub directory header
#define H_PARENTENTRYLEN          0x26   // Sub directory header

#define ST_DELETED                0x0
#define ST_SEEDLING               0x1
#define ST_SAPLING                0x2
#define ST_TREE                   0x3
#define ST_EXTENDED               0x5
#define ST_SUBDIR                 0xD
#define ST_SUBDIR_HEADER          0xE
#define ST_VOLUME_HEADER          0xF

#define PRODOS_ACCESS_DEFAULT     0xE3   // Destroy, rename, backup, write, read
#define PRODOS_ACCESS_VOLUME      0xC3

typedef struct prodosfs_ctx_
{
	HXCFE_SECTORACCESS * ss;

	int32_t disk_type;
	int32_t sides;
	int32_t tracks;
	int32_t disk_blocks;          // Blocks available on the disk

	int32_t total_blocks;         // Volume size
	int32_t bitmap_block;
	int32_t bitmap_blocks;
	uint8_t * bitmap;

	int32_t first_block[256];     // 3"1/2 : first block of each track/side (track*2 + side)
}prodosfs_ctx;

typedef struct prodosfs_file_
{
	int32_t dirkey;               // Key block of the directory containing the file
	char name[16];
	int32_t type;
	int32_t aux;
	int32_t type_set;             // Type given by the name suffix
	int32_t write_mode;

	uint8_t * buffer;
	int32_t size;
	int32_t buffer_size;
	int32_t pos;
}prodosfs_file;

typedef struct prodosfs_dir_
{
	int32_t key;
	int32_t block;
	int32_t index;
	int32_t count;                // Blocks read (loop protection)
	int32_t loaded;               // Block in buf (0 : none)
	uint8_t buf[PRODOS_BLOCK_SIZE];
}prodosfs_dir;

///////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////

static prodosfs_ctx * get_ctx(HXCFE_FSMNG * fsmng)
{
	if(!fsmng)
		return NULL;

	return (prodosfs_ctx *)fsmng->internal;
}

static char to_upper(char c)
{
	if( c >= 'a' && c <= 'z' )
		return c - 'a' + 'A';

	return c;
}

static uint16_t get16(uint8_t * buf)
{
	return (uint16_t)( buf[0] | ( buf[1] << 8 ) );
}

static void set16(uint8_t * buf, uint32_t val)
{
	buf[0] = (uint8_t)( val & 0xFF );
	buf[1] = (uint8_t)( ( val >> 8 ) & 0xFF );
}

static uint32_t get24(uint8_t * buf)
{
	return (uint32_t)( buf[0] | ( buf[1] << 8 ) | ( buf[2] << 16 ) );
}

static void set24(uint8_t * buf, uint32_t val)
{
	buf[0] = (uint8_t)( val & 0xFF );
	buf[1] = (uint8_t)( ( val >> 8 ) & 0xFF );
	buf[2] = (uint8_t)( ( val >> 16 ) & 0xFF );
}

// ProDOS date / time (4 bytes) : current local time.
static void set_date(uint8_t * buf)
{
	time_t t;
	struct tm * tm_ptr;
	uint32_t date,hm;

	t = time(NULL);
	tm_ptr = localtime(&t);

	date = 0;
	hm = 0;

	if(tm_ptr)
	{
		date = ( ( tm_ptr->tm_year % 100 ) << 9 ) | ( ( tm_ptr->tm_mon + 1 ) << 5 ) | tm_ptr->tm_mday;
		hm = ( tm_ptr->tm_hour << 8 ) | tm_ptr->tm_min;
	}

	set16(&buf[0], date);
	set16(&buf[2], hm);
}

// Valid ProDOS name (upper case)
static int valid_name(const char * name, int len)
{
	int i;

	if( len < 1 || len > 15 )
		return 0;

	if( !( name[0] >= 'A' && name[0] <= 'Z' ) )
		return 0;

	for(i=1;i<len;i++)
	{
		if( !( ( name[i] >= 'A' && name[i] <= 'Z' ) || ( name[i] >= '0' && name[i] <= '9' ) || name[i] == '.' ) )
			return 0;
	}

	return 1;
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

// Entry name -> host name (invalid characters replaced)
static void format_name(uint8_t * entry, char * outname)
{
	int i,len;
	char c;

	len = entry[E_STORAGE] & 0xF;

	for(i=0;i<len;i++)
	{
		c = (char)( entry[E_NAME + i] & 0x7F );
		if( (unsigned char)c < 0x20 || c == 0x7F || c == '/' || c == '\\' )
			c = '_';

		outname[i] = c;
	}

	outname[len] = 0;
}

static int entry_match(uint8_t * entry, const char * name)
{
	int i,len;

	len = entry[E_STORAGE] & 0xF;

	if( (int)strlen(name) != len )
		return 0;

	for(i=0;i<len;i++)
	{
		if( to_upper((char)entry[E_NAME + i]) != to_upper(name[i]) )
			return 0;
	}

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Blocks access
///////////////////////////////////////////////////////////////////////////////

static int block_to_sector(prodosfs_ctx * ctx, int32_t block, int32_t * track, int32_t * side, int32_t * sector)
{
	int t,s;

	if( block < 0 || block >= ctx->disk_blocks )
		return 0;

	for(t=0;t<ctx->tracks;t++)
	{
		for(s=0;s<ctx->sides;s++)
		{
			if( block >= ctx->first_block[(t<<1) | s] && block < ctx->first_block[(t<<1) | s] + apple2_35_sectors_per_track(t) )
			{
				*track = t;
				*side = s;
				*sector = block - ctx->first_block[(t<<1) | s];
				return 1;
			}
		}
	}

	return 0;
}

static int access_block(prodosfs_ctx * ctx, int32_t block, uint8_t * buffer, int write)
{
	int32_t fdcstatus,ret,i,track,side,sector;

	if( block < 0 || block >= ctx->disk_blocks )
		return 0;

	if( ctx->disk_type == PRODOS_DISK_525 )
	{
		for(i=0;i<2;i++)
		{
			fdcstatus = FDC_ACCESS_ERROR;
			sector = LogicalToPhysicalSectorMap_ProDos[((block & 7) * 2) + i];

			if(write)
				ret = hxcfe_writeSectorData(ctx->ss, block >> 3, 0, sector, 1, 256, APPLEII_GCR2_ENCODING, &buffer[i*256], &fdcstatus);
			else
				ret = hxcfe_readSectorData(ctx->ss, block >> 3, 0, sector, 1, 256, APPLEII_GCR2_ENCODING, &buffer[i*256], &fdcstatus);

			if( ret != 1 || fdcstatus != FDC_NOERROR )
				return 0;
		}

		return 1;
	}

	if( !block_to_sector(ctx, block, &track, &side, &sector) )
		return 0;

	fdcstatus = FDC_ACCESS_ERROR;

	if(write)
		ret = hxcfe_writeSectorData(ctx->ss, track, side, sector, 1, 512, APPLEMAC_GCR_ENCODING, buffer, &fdcstatus);
	else
		ret = hxcfe_readSectorData(ctx->ss, track, side, sector, 1, 512, APPLEMAC_GCR_ENCODING, buffer, &fdcstatus);

	return ( ret == 1 && fdcstatus == FDC_NOERROR );
}

// Number of sectors of an encoding on a track (disk type detection, no error message).
static int count_track_sectors(prodosfs_ctx * ctx, int32_t track, int32_t side, int32_t type)
{
	HXCFE_SECTCFG ** sca;
	int32_t nb,i;

	nb = 0;
	sca = hxcfe_getAllTrackSectors(ctx->ss, track, side, type, &nb);
	if(sca)
	{
		for(i=0;i<nb;i++)
			hxcfe_freeSectorConfig(ctx->ss, sca[i]);

		free(sca);
	}

	return nb;
}

static int read_block(prodosfs_ctx * ctx, int32_t block, uint8_t * buffer)
{
	return access_block(ctx, block, buffer, 0);
}

static int write_block(prodosfs_ctx * ctx, int32_t block, uint8_t * buffer)
{
	return access_block(ctx, block, buffer, 1);
}

///////////////////////////////////////////////////////////////////////////////
// Volume bitmap
///////////////////////////////////////////////////////////////////////////////

static int block_is_free(prodosfs_ctx * ctx, int32_t block)
{
	if( block < 0 || block >= ctx->total_blocks )
		return 0;

	return ( ctx->bitmap[block >> 3] >> ( 7 - ( block & 7 ) ) ) & 1;
}

static void set_block_free(prodosfs_ctx * ctx, int32_t block, int is_free)
{
	if( block < 0 || block >= ctx->total_blocks )
		return;

	if(is_free)
		ctx->bitmap[block >> 3] |= (uint8_t)( 0x80 >> ( block & 7 ) );
	else
		ctx->bitmap[block >> 3] &= (uint8_t)~( 0x80 >> ( block & 7 ) );
}

static int32_t count_free_blocks(prodosfs_ctx * ctx)
{
	int32_t i,cnt;

	cnt = 0;
	for(i=0;i<ctx->total_blocks;i++)
	{
		if( block_is_free(ctx, i) )
			cnt++;
	}

	return cnt;
}

static int32_t alloc_block(prodosfs_ctx * ctx)
{
	int32_t i;

	for(i=0;i<ctx->total_blocks;i++)
	{
		if( block_is_free(ctx, i) )
		{
			set_block_free(ctx, i, 0);
			return i;
		}
	}

	return -1;
}

static int write_bitmap(prodosfs_ctx * ctx)
{
	int32_t i;

	for(i=0;i<ctx->bitmap_blocks;i++)
	{
		if( !write_block(ctx, ctx->bitmap_block + i, &ctx->bitmap[i * PRODOS_BLOCK_SIZE]) )
			return 0;
	}

	return 1;
}

static int reload_bitmap(prodosfs_ctx * ctx)
{
	int32_t i;

	for(i=0;i<ctx->bitmap_blocks;i++)
	{
		if( !read_block(ctx, ctx->bitmap_block + i, &ctx->bitmap[i * PRODOS_BLOCK_SIZE]) )
			return 0;
	}

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Volume check / format
///////////////////////////////////////////////////////////////////////////////

// Volume directory key block check.
int prodosfs_check_volume(uint8_t * block, int32_t disk_blocks)
{
	uint8_t * h;
	int32_t total,bitmap;

	h = &block[4];

	if( get16(&block[0]) != 0 )
		return 0;

	if( ( h[E_STORAGE] >> 4 ) != ST_VOLUME_HEADER || !( h[E_STORAGE] & 0xF ) )
		return 0;

	if( h[H_ENTRYLEN] != PRODOS_ENTRY_LEN || h[H_ENTRIESPERBLOCK] != PRODOS_ENTRIES_PER_BLOCK )
		return 0;

	total = get16(&h[H_TOTALBLOCKS]);
	bitmap = get16(&h[H_BITMAP]);

	if( total < 7 || ( disk_blocks && total > disk_blocks ) )
		return 0;

	if( bitmap < 3 || bitmap + ( ( total + 4095 ) / 4096 ) > total )
		return 0;

	return 1;
}

// 6502 boot block (loaded at $0800 by the Disk II / SmartPort boot firmware) :
// prints "UNABLE TO BOOT : NOT A BOOTABLE PRODOS DISK" and stops.
static const uint8_t boot_code[] =
{
	0x01,                   // $0800 : 1 sector to load (Disk II boot)
	0xA2, 0x00,             // $0801 : LDX #$00
	0xBD, 0x11, 0x08,       // $0803 : LDA $0811,X
	0xF0, 0x06,             // $0806 : BEQ $080E
	0x20, 0xED, 0xFD,       // $0808 : JSR $FDED (COUT)
	0xE8,                   // $080B : INX
	0xD0, 0xF5,             // $080C : BNE $0803
	0x4C, 0x0E, 0x08        // $080E : JMP $080E
};

static const char boot_msg[] = "\rNOT A BOOTABLE PRODOS DISK\r";

// Format a blank ProDOS volume (image : blocks in the ProDOS order).
int prodosfs_format(uint8_t * image, int32_t total_blocks, const char * volname)
{
	uint8_t * blk;
	uint8_t * h;
	int32_t i,bitmap_blocks,first_free;
	int len;
	char name[16];

	if( !image || total_blocks < 16 || total_blocks > 65535 )
		return 0;

	memset(image, 0, total_blocks * PRODOS_BLOCK_SIZE);

	// Boot block
	memcpy(image, boot_code, sizeof(boot_code));
	for(i=0;i<(int)strlen(boot_msg);i++)
		image[sizeof(boot_code) + i] = (uint8_t)( boot_msg[i] | 0x80 );

	// Volume name
	memset(name, 0, sizeof(name));
	len = 0;
	for(i=0; volname && volname[i] && len < 15; i++)
	{
		name[len] = to_upper(volname[i]);
		if( ( name[len] >= 'A' && name[len] <= 'Z' ) || ( len && ( ( name[len] >= '0' && name[len] <= '9' ) || name[len] == '.' ) ) )
			len++;
	}

	if( !len )
	{
		strcpy(name, "BLANK");
		len = 5;
	}

	// Volume directory : blocks 2 to 5
	for(i=0;i<4;i++)
	{
		blk = &image[( PRODOS_VOLDIR_BLOCK + i ) * PRODOS_BLOCK_SIZE];
		set16(&blk[0], i ? PRODOS_VOLDIR_BLOCK + i - 1 : 0);
		set16(&blk[2], i < 3 ? PRODOS_VOLDIR_BLOCK + i + 1 : 0);
	}

	bitmap_blocks = ( total_blocks + 4095 ) / 4096;

	h = &image[PRODOS_VOLDIR_BLOCK * PRODOS_BLOCK_SIZE + 4];
	h[E_STORAGE] = (uint8_t)( ( ST_VOLUME_HEADER << 4 ) | len );
	memcpy(&h[E_NAME], name, len);
	set_date(&h[E_CREATION]);
	h[E_VERSION] = 0x00;
	h[E_MINVERSION] = 0x00;
	h[E_ACCESS] = PRODOS_ACCESS_VOLUME;
	h[H_ENTRYLEN] = PRODOS_ENTRY_LEN;
	h[H_ENTRIESPERBLOCK] = PRODOS_ENTRIES_PER_BLOCK;
	set16(&h[H_FILECOUNT], 0);
	set16(&h[H_BITMAP], 6);
	set16(&h[H_TOTALBLOCKS], total_blocks);

	// Volume bitmap : blocks 0 to 5 and the bitmap blocks used.
	first_free = 6 + bitmap_blocks;
	blk = &image[6 * PRODOS_BLOCK_SIZE];
	for(i=first_free;i<total_blocks;i++)
		blk[i >> 3] |= (uint8_t)( 0x80 >> ( i & 7 ) );

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Directories
///////////////////////////////////////////////////////////////////////////////

// Valid file / directory entry ?
static int valid_entry(uint8_t * entry)
{
	int st,i,len;
	char c;

	st = entry[E_STORAGE] >> 4;
	len = entry[E_STORAGE] & 0xF;

	if( st != ST_SEEDLING && st != ST_SAPLING && st != ST_TREE && st != ST_EXTENDED && st != ST_SUBDIR )
		return 0;

	if( !len )
		return 0;

	for(i=0;i<len;i++)
	{
		c = (char)entry[E_NAME + i];
		if( (unsigned char)c < 0x20 || (unsigned char)c > 0x7E )
			return 0;
	}

	return 1;
}

// Next directory entry (used or not). Returns 1 if an entry is available
// (dir->block / dir->index - 1 : entry position).
static int dir_next(prodosfs_ctx * ctx, prodosfs_dir * dir, uint8_t ** entry)
{
	while( dir->block )
	{
		if( dir->count > ctx->total_blocks || dir->block >= ctx->total_blocks )
			return 0;

		if( dir->loaded != dir->block )
		{
			if( !read_block(ctx, dir->block, dir->buf) )
				return -1;

			dir->loaded = dir->block;
		}

		if( dir->block == dir->key && !dir->index )
			dir->index = 1;  // Directory header

		if( dir->index < PRODOS_ENTRIES_PER_BLOCK )
		{
			*entry = &dir->buf[4 + ( dir->index * PRODOS_ENTRY_LEN )];
			dir->index++;
			return 1;
		}

		dir->block = get16(&dir->buf[2]);
		dir->index = 0;
		dir->count++;
	}

	return 0;
}

// Find an entry by name (name != NULL) or a free entry (name == NULL) in a directory.
// Returns 1 if found (eblock / eindex / block content), 0 if not found, -1 on error.
// last_block : last block of the directory chain.
static int find_entry(prodosfs_ctx * ctx, int32_t dirkey, const char * name, int32_t * eblock, int32_t * eindex, uint8_t * block, int32_t * last_block)
{
	prodosfs_dir * dir;
	uint8_t * entry;
	int ret;

	dir = calloc(1, sizeof(prodosfs_dir));
	if(!dir)
		return -1;

	dir->key = dirkey;
	dir->block = dirkey;

	if(last_block)
		*last_block = dirkey;

	for(;;)
	{
		if( last_block && dir->block )
			*last_block = dir->block;

		ret = dir_next(ctx, dir, &entry);
		if( ret <= 0 )
		{
			free(dir);
			return ret;
		}

		if(name)
		{
			if( !valid_entry(entry) || !entry_match(entry, name) )
				continue;
		}
		else
		{
			if( ( entry[E_STORAGE] >> 4 ) != ST_DELETED )
				continue;
		}

		// dir_next moved after the entry
		*eblock = dir->block;
		*eindex = dir->index - 1;
		memcpy(block, dir->buf, PRODOS_BLOCK_SIZE);
		free(dir);
		return 1;
	}
}

// Update the file count in a directory header.
static int update_file_count(prodosfs_ctx * ctx, int32_t dirkey, int delta)
{
	uint8_t block[PRODOS_BLOCK_SIZE];
	int32_t cnt;

	if( !read_block(ctx, dirkey, block) )
		return 0;

	cnt = get16(&block[4 + H_FILECOUNT]) + delta;
	if( cnt < 0 )
		cnt = 0;

	set16(&block[4 + H_FILECOUNT], cnt);

	return write_block(ctx, dirkey, block);
}

// Find the entry of a sub directory in its parent directory (from the sub directory header).
static int find_subdir_entry(prodosfs_ctx * ctx, int32_t dirkey, int32_t * eblock, int32_t * eindex)
{
	uint8_t block[PRODOS_BLOCK_SIZE];
	uint8_t * h;

	if( !read_block(ctx, dirkey, block) )
		return 0;

	h = &block[4];
	if( ( h[E_STORAGE] >> 4 ) != ST_SUBDIR_HEADER )
		return 0;

	*eblock = get16(&h[H_PARENT]);
	*eindex = h[H_PARENTENTRY] - 1;

	if( *eindex < 0 || *eindex >= PRODOS_ENTRIES_PER_BLOCK )
		return 0;

	return 1;
}

// Get a free entry in a directory. A sub directory is extended if needed.
static int get_free_entry(prodosfs_ctx * ctx, int32_t dirkey, int32_t * eblock, int32_t * eindex)
{
	uint8_t block[PRODOS_BLOCK_SIZE];
	uint8_t newblock[PRODOS_BLOCK_SIZE];
	uint8_t * entry;
	int32_t last,nb,pblock,pindex;
	int ret;

	ret = find_entry(ctx, dirkey, NULL, eblock, eindex, block, &last);
	if( ret < 0 )
		return 0;

	if( ret == 1 )
		return 1;

	// No free entry : the volume directory can't grow.
	if( dirkey == PRODOS_VOLDIR_BLOCK )
		return 0;

	if( !find_subdir_entry(ctx, dirkey, &pblock, &pindex) )
		return 0;

	nb = alloc_block(ctx);
	if( nb < 0 )
		return 0;

	memset(newblock, 0, sizeof(newblock));
	set16(&newblock[0], last);
	set16(&newblock[2], 0);

	if( !write_block(ctx, nb, newblock) )
		return 0;

	if( !read_block(ctx, last, block) )
		return 0;

	set16(&block[2], nb);

	if( !write_block(ctx, last, block) || !write_bitmap(ctx) )
		return 0;

	// Parent entry : one more block
	if( !read_block(ctx, pblock, block) )
		return 0;

	entry = &block[4 + ( pindex * PRODOS_ENTRY_LEN )];
	set16(&entry[E_BLOCKS], get16(&entry[E_BLOCKS]) + 1);
	set24(&entry[E_EOF], get24(&entry[E_EOF]) + PRODOS_BLOCK_SIZE);

	if( !write_block(ctx, pblock, block) )
		return 0;

	*eblock = nb;
	*eindex = 0;

	return 1;
}

// Path -> key block of the parent directory + last element name.
// last may be empty (path of a directory).
static int resolve_path(prodosfs_ctx * ctx, const char * path, int32_t * dirkey, char * last)
{
	char element[64];
	uint8_t block[PRODOS_BLOCK_SIZE];
	uint8_t * entry;
	int32_t eblock,eindex,key;
	int i;

	key = PRODOS_VOLDIR_BLOCK;
	last[0] = 0;

	for(;;)
	{
		while( *path == '/' || *path == '\\' )
			path++;

		if( !*path )
			break;

		i = 0;
		while( *path && *path != '/' && *path != '\\' )
		{
			if( i < (int)sizeof(element) - 1 )
				element[i++] = *path;
			path++;
		}
		element[i] = 0;

		while( *path == '/' || *path == '\\' )
			path++;

		if( !*path )
		{
			// Last element
			strcpy(last, element);
			break;
		}

		if( find_entry(ctx, key, element, &eblock, &eindex, block, NULL) != 1 )
			return 0;

		entry = &block[4 + ( eindex * PRODOS_ENTRY_LEN )];
		if( ( entry[E_STORAGE] >> 4 ) != ST_SUBDIR )
			return 0;

		key = get16(&entry[E_KEY]);
	}

	*dirkey = key;

	return 1;
}

// Path -> directory key block.
static int resolve_dir(prodosfs_ctx * ctx, const char * path, int32_t * dirkey)
{
	char last[64];
	uint8_t block[PRODOS_BLOCK_SIZE];
	uint8_t * entry;
	int32_t key,eblock,eindex;

	if( !resolve_path(ctx, path, &key, last) )
		return 0;

	if( last[0] )
	{
		if( find_entry(ctx, key, last, &eblock, &eindex, block, NULL) != 1 )
			return 0;

		entry = &block[4 + ( eindex * PRODOS_ENTRY_LEN )];
		if( ( entry[E_STORAGE] >> 4 ) != ST_SUBDIR )
			return 0;

		key = get16(&entry[E_KEY]);
	}

	*dirkey = key;

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Files
///////////////////////////////////////////////////////////////////////////////

// Read a data block (null pointer : zero filled sparse block).
static int read_data_block(prodosfs_ctx * ctx, int32_t block, uint8_t * buffer)
{
	if( !block )
	{
		memset(buffer, 0, PRODOS_BLOCK_SIZE);
		return 1;
	}

	if( block >= ctx->total_blocks )
		return 0;

	return read_block(ctx, block, buffer);
}

static int copy_block(uint8_t * dst, int32_t dst_size, int32_t offset, uint8_t * src)
{
	int32_t chunk;

	if( offset >= dst_size )
		return 0;

	chunk = dst_size - offset;
	if( chunk > PRODOS_BLOCK_SIZE )
		chunk = PRODOS_BLOCK_SIZE;

	memcpy(&dst[offset], src, chunk);

	return chunk;
}

// Read a fork (seedling / sapling / tree) into buffer (eof bytes).
static int read_fork(prodosfs_ctx * ctx, int32_t storage, int32_t key, uint8_t * buffer, int32_t eof)
{
	uint8_t data[PRODOS_BLOCK_SIZE];
	uint8_t index[PRODOS_BLOCK_SIZE];
	uint8_t master[PRODOS_BLOCK_SIZE];
	int32_t i,j,offset,ptr;

	if( !eof )
		return 1;

	switch(storage)
	{
		case ST_SEEDLING:
			if( !read_data_block(ctx, key, data) )
				return 0;

			copy_block(buffer, eof, 0, data);
			return 1;

		case ST_SAPLING:
			if( !read_data_block(ctx, key, index) )
				return 0;

			offset = 0;
			for(i=0;i<256 && offset < eof;i++)
			{
				if( !read_data_block(ctx, index[i] | ( index[256 + i] << 8 ), data) )
					return 0;

				offset += copy_block(buffer, eof, offset, data);
			}
			return 1;

		case ST_TREE:
			if( !read_data_block(ctx, key, master) )
				return 0;

			offset = 0;
			for(j=0;j<128 && offset < eof;j++)
			{
				ptr = master[j] | ( master[256 + j] << 8 );
				if( !read_data_block(ctx, ptr, index) )
					return 0;

				for(i=0;i<256 && offset < eof;i++)
				{
					if( !read_data_block(ctx, index[i] | ( index[256 + i] << 8 ), data) )
						return 0;

					offset += copy_block(buffer, eof, offset, data);
				}
			}
			return 1;
	}

	return 0;
}

// Data fork : storage type, key block and EOF of a file entry.
static int get_data_fork(prodosfs_ctx * ctx, uint8_t * entry, int32_t * storage, int32_t * key, int32_t * eof)
{
	uint8_t block[PRODOS_BLOCK_SIZE];

	*storage = entry[E_STORAGE] >> 4;
	*key = get16(&entry[E_KEY]);
	*eof = get24(&entry[E_EOF]);

	if( *storage == ST_EXTENDED )
	{
		// Extended key block : data fork mini entry at offset 0.
		if( !read_data_block(ctx, *key, block) || !*key )
			return 0;

		*storage = block[0] & 0xF;
		*key = get16(&block[1]);
		*eof = get24(&block[5]);
	}

	return 1;
}

static int load_file(HXCFE_FSMNG * fsmng, prodosfs_ctx * ctx, uint8_t * entry, prodosfs_file * file)
{
	int32_t storage,key,eof;

	if( !get_data_fork(ctx, entry, &storage, &key, &eof) )
		return 0;

	file->size = eof;
	file->buffer_size = eof;
	file->buffer = NULL;

	if(!eof)
		return 1;

	file->buffer = calloc(1, eof);
	if(!file->buffer)
		return 0;

	if( !read_fork(ctx, storage, key, file->buffer, eof) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : File read error !");
		free(file->buffer);
		file->buffer = NULL;
		return 0;
	}

	return 1;
}

// Free the blocks of a fork.
static void free_fork(prodosfs_ctx * ctx, int32_t storage, int32_t key)
{
	uint8_t index[PRODOS_BLOCK_SIZE];
	uint8_t master[PRODOS_BLOCK_SIZE];
	int32_t i,j,ptr;

	if( !key || key >= ctx->total_blocks )
		return;

	switch(storage)
	{
		case ST_SAPLING:
			if( read_block(ctx, key, index) )
			{
				for(i=0;i<256;i++)
				{
					ptr = index[i] | ( index[256 + i] << 8 );
					if(ptr)
						set_block_free(ctx, ptr, 1);
				}
			}
		break;

		case ST_TREE:
			if( read_block(ctx, key, master) )
			{
				for(j=0;j<128;j++)
				{
					ptr = master[j] | ( master[256 + j] << 8 );
					if( ptr && ptr < ctx->total_blocks )
						free_fork(ctx, ST_SAPLING, ptr);
				}
			}
		break;
	}

	set_block_free(ctx, key, 1);
}

// Free the blocks of a file / directory entry.
static void free_entry_blocks(prodosfs_ctx * ctx, uint8_t * entry)
{
	uint8_t block[PRODOS_BLOCK_SIZE];
	int32_t storage,key,next,count;

	storage = entry[E_STORAGE] >> 4;
	key = get16(&entry[E_KEY]);

	switch(storage)
	{
		case ST_SEEDLING:
		case ST_SAPLING:
		case ST_TREE:
			free_fork(ctx, storage, key);
		break;

		case ST_EXTENDED:
			if( key && key < ctx->total_blocks && read_block(ctx, key, block) )
			{
				free_fork(ctx, block[0] & 0xF, get16(&block[1]));
				free_fork(ctx, block[256] & 0xF, get16(&block[257]));
			}
			set_block_free(ctx, key, 1);
		break;

		case ST_SUBDIR:
			count = 0;
			while( key && key < ctx->total_blocks && count < ctx->total_blocks )
			{
				if( !read_block(ctx, key, block) )
					break;

				next = get16(&block[2]);
				set_block_free(ctx, key, 1);
				key = next;
				count++;
			}
		break;
	}
}

// Delete a directory entry (blocks freed, entry cleared).
static int delete_entry(prodosfs_ctx * ctx, int32_t dirkey, int32_t eblock, int32_t eindex)
{
	uint8_t block[PRODOS_BLOCK_SIZE];
	uint8_t * entry;

	if( !read_block(ctx, eblock, block) )
		return 0;

	entry = &block[4 + ( eindex * PRODOS_ENTRY_LEN )];

	free_entry_blocks(ctx, entry);

	entry[E_STORAGE] = 0x00;

	if( !write_block(ctx, eblock, block) || !write_bitmap(ctx) )
		return 0;

	return update_file_count(ctx, dirkey, -1);
}

// Number of blocks used by a file of nb_data data blocks.
static int32_t file_blocks(int32_t nb_data)
{
	if( nb_data <= 1 )
		return 1;

	if( nb_data <= 256 )
		return nb_data + 1;

	return nb_data + ( ( nb_data + 255 ) / 256 ) + 1;
}

static void set_ptr(uint8_t * index, int32_t i, int32_t block)
{
	index[i] = (uint8_t)( block & 0xFF );
	index[256 + i] = (uint8_t)( ( block >> 8 ) & 0xFF );
}

// Write a new file : data blocks, index blocks, bitmap and directory entry.
static int store_file(HXCFE_FSMNG * fsmng, prodosfs_ctx * ctx, prodosfs_file * file)
{
	uint8_t data[PRODOS_BLOCK_SIZE];
	uint8_t index[PRODOS_BLOCK_SIZE];
	uint8_t master[PRODOS_BLOCK_SIZE];
	uint8_t block[PRODOS_BLOCK_SIZE];
	uint8_t * entry;
	int32_t nb_data,nb_total,i,b,key,storage,eblock,eindex,chunk,iblock;

	nb_data = ( file->size + ( PRODOS_BLOCK_SIZE - 1 ) ) / PRODOS_BLOCK_SIZE;
	if( !nb_data )
		nb_data = 1;

	nb_total = file_blocks(nb_data);

	if( file->size > PRODOS_MAX_FILE_SIZE || nb_total > count_free_blocks(ctx) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : Not enough space to store the file !");
		return 0;
	}

	if( !get_free_entry(ctx, file->dirkey, &eblock, &eindex) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : Directory full !");
		reload_bitmap(ctx);
		return 0;
	}

	if( nb_total > count_free_blocks(ctx) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : Not enough space to store the file !");
		return 0;
	}

	storage = ( nb_data == 1 ) ? ST_SEEDLING : ( ( nb_data <= 256 ) ? ST_SAPLING : ST_TREE );

	memset(master, 0, sizeof(master));
	memset(index, 0, sizeof(index));

	key = alloc_block(ctx);
	iblock = -1;

	for(i=0;i<nb_data;i++)
	{
		if( storage == ST_SEEDLING )
		{
			b = key;
		}
		else
		{
			if( storage == ST_TREE && !( i & 255 ) )
			{
				// New index block
				if( iblock >= 0 )
				{
					if( !write_block(ctx, iblock, index) )
						goto write_error;
				}

				iblock = alloc_block(ctx);
				set_ptr(master, i >> 8, iblock);
				memset(index, 0, sizeof(index));
			}

			b = alloc_block(ctx);
			set_ptr(index, i & 255, b);
		}

		if( b < 0 )
			goto write_error;

		memset(data, 0, sizeof(data));
		chunk = file->size - ( i * PRODOS_BLOCK_SIZE );
		if( chunk > PRODOS_BLOCK_SIZE )
			chunk = PRODOS_BLOCK_SIZE;

		if( chunk > 0 )
			memcpy(data, &file->buffer[i * PRODOS_BLOCK_SIZE], chunk);

		if( !write_block(ctx, b, data) )
			goto write_error;
	}

	if( storage == ST_SAPLING )
	{
		if( !write_block(ctx, key, index) )
			goto write_error;
	}

	if( storage == ST_TREE )
	{
		if( !write_block(ctx, iblock, index) || !write_block(ctx, key, master) )
			goto write_error;
	}

	if( !write_bitmap(ctx) )
		goto write_error;

	// Directory entry
	if( !read_block(ctx, eblock, block) )
		goto write_error;

	entry = &block[4 + ( eindex * PRODOS_ENTRY_LEN )];
	memset(entry, 0, PRODOS_ENTRY_LEN);

	entry[E_STORAGE] = (uint8_t)( ( storage << 4 ) | strlen(file->name) );
	memcpy(&entry[E_NAME], file->name, strlen(file->name));
	entry[E_TYPE] = (uint8_t)file->type;
	set16(&entry[E_KEY], key);
	set16(&entry[E_BLOCKS], nb_total);
	set24(&entry[E_EOF], file->size);
	set_date(&entry[E_CREATION]);
	entry[E_VERSION] = 0x00;
	entry[E_MINVERSION] = 0x00;
	entry[E_ACCESS] = PRODOS_ACCESS_DEFAULT;
	set16(&entry[E_AUX], file->aux);
	set_date(&entry[E_LASTMOD]);
	set16(&entry[E_HEADER], file->dirkey);

	if( !write_block(ctx, eblock, block) )
		goto write_error;

	return update_file_count(ctx, file->dirkey, 1);

write_error:
	fsmng->hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : Write error !");
	reload_bitmap(ctx);
	return 0;
}

// New file name : upper case, "#TTAAAA" type suffix.
static int parse_new_name(const char * fname, prodosfs_file * file)
{
	int i,len,v,k;
	const char * hash;
	char ext[16];
	const char * dot;

	hash = strrchr(fname, '#');
	len = (int)strlen(fname);

	file->type_set = 0;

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
			file->type = ( v >> 16 ) & 0xFF;
			file->aux = v & 0xFFFF;
			file->type_set = 1;
			len = (int)( hash - fname );
		}
	}

	if( len < 1 || len > 15 )
		return 0;

	for(i=0;i<len;i++)
		file->name[i] = to_upper(fname[i]);

	file->name[len] = 0;

	if( !valid_name(file->name, len) )
		return 0;

	if( !file->type_set )
	{
		file->type = 0x06;   // BIN
		file->aux = 0x0000;

		dot = strrchr(file->name, '.');
		memset(ext, 0, sizeof(ext));
		if(dot)
			strncpy(ext, dot + 1, sizeof(ext) - 1);

		if( !strcmp(ext, "TXT") || !strcmp(ext, "TEXT") )
		{
			file->type = 0x04;
		}
		else if( !strcmp(ext, "BAS") )
		{
			file->type = 0xFC;
			file->aux = 0x0801;
		}
		else if( !strcmp(ext, "SYSTEM") || !strcmp(ext, "SYS") || !strcmp(file->name, "PRODOS") )
		{
			file->type = 0xFF;
			file->aux = 0x2000;
		}
		else if( !strcmp(ext, "BIN") )
		{
			file->type = 0x06;
			file->aux = 0x2000;
		}
		else if( !strcmp(ext, "S16") )
		{
			file->type = 0xB3;
		}
	}

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// File system manager interface
///////////////////////////////////////////////////////////////////////////////

void init_prodos(HXCFE_FSMNG * fsmng)
{
}

int32_t prodos_umountImage(HXCFE_FSMNG * fsmng);
int32_t prodos_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle);
int32_t prodos_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle);

int32_t prodos_mountImage(HXCFE_FSMNG * fsmng, HXCFE_FLOPPY *floppy)
{
	prodosfs_ctx * ctx;
	uint8_t block[PRODOS_BLOCK_SIZE];
	int32_t t,s,b,i;
	uint8_t * h;
	char volname[16];

	if(!floppy || !fsmng)
		return HXCFE_BADPARAMETER;

	if(fsmng->internal)
		prodos_umountImage(fsmng);

	ctx = calloc(1, sizeof(prodosfs_ctx));
	if(!ctx)
		return HXCFE_INTERNALERROR;

	ctx->ss = hxcfe_initSectorAccess(fsmng->hxcfe, floppy);
	if(!ctx->ss)
	{
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	hxcfe_setSectorAccessFlags(ctx->ss, SECTORACCESS_IGNORE_SIDE_ID);

	// Disk type : 5"1/4 (16 x 256 bytes GCR sectors) or 3"1/2 (512 bytes GCR sectors)
	if( count_track_sectors(ctx, 0, 0, APPLEII_GCR2_ENCODING) )
	{
		ctx->disk_type = PRODOS_DISK_525;
		ctx->sides = 1;
		ctx->tracks = floppy->floppyNumberOfTrack;
		if( ctx->tracks > 50 )
			ctx->tracks = 50;
		ctx->disk_blocks = ctx->tracks * 8;
	}
	else
	{
		if( !count_track_sectors(ctx, 0, 0, APPLEMAC_GCR_ENCODING) )
		{
			fsmng->hxcfe->hxc_printf(MSG_DEBUG,"PRODOSFS : No Apple II GCR sectors found");
			hxcfe_deinitSectorAccess(ctx->ss);
			free(ctx);
			return HXCFE_INTERNALERROR;
		}

		ctx->disk_type = PRODOS_DISK_35;
		ctx->tracks = floppy->floppyNumberOfTrack;
		if( ctx->tracks > APPLE2_35_TRACKS )
			ctx->tracks = APPLE2_35_TRACKS;

		ctx->sides = 1;
		if( floppy->floppyNumberOfSide > 1 && count_track_sectors(ctx, 0, 1, APPLEMAC_GCR_ENCODING) )
			ctx->sides = 2;

		b = 0;
		for(t=0;t<ctx->tracks;t++)
		{
			for(s=0;s<ctx->sides;s++)
			{
				ctx->first_block[(t<<1) | s] = b;
				b += apple2_35_sectors_per_track(t);
			}
		}

		ctx->disk_blocks = b;
	}

	if( !read_block(ctx, PRODOS_VOLDIR_BLOCK, block) || !prodosfs_check_volume(block, ctx->disk_blocks) )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"PRODOSFS : No ProDOS volume found");
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	h = &block[4];
	ctx->total_blocks = get16(&h[H_TOTALBLOCKS]);
	ctx->bitmap_block = get16(&h[H_BITMAP]);
	ctx->bitmap_blocks = ( ctx->total_blocks + 4095 ) / 4096;

	ctx->bitmap = calloc(ctx->bitmap_blocks, PRODOS_BLOCK_SIZE);
	if( !ctx->bitmap || !reload_bitmap(ctx) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : Can't read the volume bitmap !");
		free(ctx->bitmap);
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
	fsmng->sidepertrack = ctx->sides;
	fsmng->sectorpertrack = ( ctx->disk_type == PRODOS_DISK_525 ) ? 16 : 12;
	fsmng->sectorsize = ( ctx->disk_type == PRODOS_DISK_525 ) ? 256 : 512;
	fsmng->internal = ctx;

	for(i=0;i<(h[E_STORAGE] & 0xF);i++)
		volname[i] = (char)( h[E_NAME + i] & 0x7F );
	volname[i] = 0;

	fsmng->hxcfe->hxc_printf(MSG_INFO_1,"PRODOSFS : Volume /%s mounted (%d blocks, %d free)",volname,ctx->total_blocks,count_free_blocks(ctx));

	return HXCFE_NOERROR;
}

int32_t prodos_umountImage(HXCFE_FSMNG * fsmng)
{
	prodosfs_ctx * ctx;
	int i;

	ctx = get_ctx(fsmng);
	if(ctx)
	{
		// Flush and close all the remaining handles.
		for(i=0;i<PRODOS_MAX_HANDLES;i++)
		{
			if(fsmng->handletable[i])
				prodos_closeFile(fsmng, i + 1);

			if(fsmng->dirhandletable[i])
				prodos_closeDir(fsmng, i + 1);
		}

		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx->bitmap);
		free(ctx);
		fsmng->internal = 0;
	}

	return HXCFE_NOERROR;
}

int32_t prodos_getFreeSpace(HXCFE_FSMNG * fsmng)
{
	prodosfs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return count_free_blocks(ctx) * PRODOS_BLOCK_SIZE;
}

int32_t prodos_getTotalSpace(HXCFE_FSMNG * fsmng)
{
	prodosfs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return ctx->total_blocks * PRODOS_BLOCK_SIZE;
}

int32_t prodos_openDir(HXCFE_FSMNG * fsmng, char * path)
{
	prodosfs_ctx * ctx;
	prodosfs_dir * dir;
	int32_t i,key;

	ctx = get_ctx(fsmng);
	if( !ctx || !path )
		return HXCFE_ACCESSERROR;

	if( !resolve_dir(ctx, path, &key) )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < PRODOS_MAX_HANDLES && fsmng->dirhandletable[i] )
	{
		i++;
	}

	if( i == PRODOS_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = calloc(1, sizeof(prodosfs_dir));
	if(!dir)
		return HXCFE_ACCESSERROR;

	dir->key = key;
	dir->block = key;
	dir->index = 0;

	fsmng->dirhandletable[i] = dir;

	return i + 1;
}

int32_t prodos_readDir(HXCFE_FSMNG * fsmng,int32_t dirhandle,HXCFE_FSENTRY * dirent)
{
	prodosfs_ctx * ctx;
	prodosfs_dir * dir;
	uint8_t * entry;
	int32_t storage,key,eof;
	int ret;

	ctx = get_ctx(fsmng);

	if( !ctx || !dirent || dirhandle <= 0 || dirhandle > PRODOS_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = (prodosfs_dir *)fsmng->dirhandletable[dirhandle-1];
	if(!dir)
		return HXCFE_ACCESSERROR;

	for(;;)
	{
		ret = dir_next(ctx, dir, &entry);
		if( ret < 0 )
			return HXCFE_ACCESSERROR;

		if( !ret )
			return HXCFE_NOERROR;

		if( !valid_entry(entry) )
			continue;

		memset(dirent, 0, sizeof(HXCFE_FSENTRY));
		format_name(entry, dirent->entryname);

		if( ( entry[E_STORAGE] >> 4 ) == ST_SUBDIR )
		{
			dirent->isdir = 1;
			dirent->size = 0;
		}
		else
		{
			dirent->isdir = 0;
			eof = 0;
			if( !get_data_fork(ctx, entry, &storage, &key, &eof) )
				eof = 0;

			dirent->size = eof;
		}

		dirent->flags = 0;

		return HXCFE_VALIDFILE;
	}
}

int32_t prodos_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle)
{
	if( dirhandle > 0 && dirhandle <= PRODOS_MAX_HANDLES )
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

static prodosfs_file * get_file(HXCFE_FSMNG * fsmng, int32_t filehandle)
{
	if( !fsmng || filehandle <= 0 || filehandle > PRODOS_MAX_HANDLES )
		return NULL;

	return (prodosfs_file *)fsmng->handletable[filehandle-1];
}

static int32_t alloc_file_handle(HXCFE_FSMNG * fsmng, char * filename, int write_mode)
{
	prodosfs_ctx * ctx;
	prodosfs_file * file;
	uint8_t block[PRODOS_BLOCK_SIZE];
	uint8_t * entry;
	char last[64];
	int32_t i,eblock,eindex,ret;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < PRODOS_MAX_HANDLES && fsmng->handletable[i] )
	{
		i++;
	}

	if( i == PRODOS_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	file = calloc(1, sizeof(prodosfs_file));
	if(!file)
		return HXCFE_ACCESSERROR;

	if( !resolve_path(ctx, filename, &file->dirkey, last) || !last[0] )
	{
		free(file);
		return HXCFE_ACCESSERROR;
	}

	file->write_mode = write_mode;

	if(!write_mode)
	{
		ret = find_entry(ctx, file->dirkey, last, &eblock, &eindex, block, NULL);
		entry = &block[4 + ( eindex * PRODOS_ENTRY_LEN )];

		if( ret != 1 || ( entry[E_STORAGE] >> 4 ) == ST_SUBDIR || !load_file(fsmng, ctx, entry, file) )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}
	else
	{
		if( !parse_new_name(last, file) )
		{
			fsmng->hxcfe->hxc_printf(MSG_DEBUG,"PRODOSFS : Invalid file name : %s",filename);
			free(file);
			return HXCFE_ACCESSERROR;
		}

		ret = find_entry(ctx, file->dirkey, file->name, &eblock, &eindex, block, NULL);
		if( ret < 0 )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}

		if( ret == 1 )
		{
			entry = &block[4 + ( eindex * PRODOS_ENTRY_LEN )];

			if( ( entry[E_STORAGE] >> 4 ) == ST_SUBDIR )
			{
				free(file);
				return HXCFE_ACCESSERROR;
			}

			// Replace an existing file : keep its type.
			if( !file->type_set )
			{
				file->type = entry[E_TYPE];
				file->aux = get16(&entry[E_AUX]);
			}

			if( !delete_entry(ctx, file->dirkey, eblock, eindex) )
			{
				free(file);
				return HXCFE_ACCESSERROR;
			}
		}
	}

	fsmng->handletable[i] = file;

	return i + 1;
}

int32_t prodos_openFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 0);
}

int32_t prodos_createFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 1);
}

int32_t prodos_writeFile(HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	prodosfs_ctx * ctx;
	prodosfs_file * file;
	int32_t max_size,new_size;
	uint8_t * new_buffer;

	ctx = get_ctx(fsmng);
	file = get_file(fsmng, filehandle);

	if( !ctx || !file || !file->write_mode || !buffer || size < 0 )
		return HXCFE_ACCESSERROR;

	// Data blocks available (index blocks not counted)
	max_size = count_free_blocks(ctx) * PRODOS_BLOCK_SIZE;
	if( max_size > PRODOS_MAX_FILE_SIZE )
		max_size = PRODOS_MAX_FILE_SIZE;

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

int32_t prodos_readFile( HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	prodosfs_file * file;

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

int32_t prodos_deleteFile(HXCFE_FSMNG * fsmng, char * filename)
{
	prodosfs_ctx * ctx;
	uint8_t block[PRODOS_BLOCK_SIZE];
	uint8_t * entry;
	char last[64];
	int32_t dirkey,eblock,eindex;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	if( !resolve_path(ctx, filename, &dirkey, last) || !last[0] )
		return HXCFE_ACCESSERROR;

	if( find_entry(ctx, dirkey, last, &eblock, &eindex, block, NULL) != 1 )
		return HXCFE_ACCESSERROR;

	entry = &block[4 + ( eindex * PRODOS_ENTRY_LEN )];
	if( ( entry[E_STORAGE] >> 4 ) == ST_SUBDIR )
		return HXCFE_ACCESSERROR;

	if( !delete_entry(ctx, dirkey, eblock, eindex) )
		return HXCFE_ACCESSERROR;

	return HXCFE_NOERROR;
}

int32_t prodos_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	prodosfs_ctx * ctx;
	prodosfs_file * file;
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

int32_t prodos_createDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	prodosfs_ctx * ctx;
	uint8_t block[PRODOS_BLOCK_SIZE];
	uint8_t * entry;
	uint8_t * h;
	char last[64];
	char name[16];
	int32_t dirkey,eblock,eindex,key,len,i,ret;

	ctx = get_ctx(fsmng);
	if( !ctx || !foldername )
		return HXCFE_ACCESSERROR;

	if( !resolve_path(ctx, foldername, &dirkey, last) || !last[0] )
		return HXCFE_ACCESSERROR;

	len = (int32_t)strlen(last);
	if( len > 15 )
		return HXCFE_ACCESSERROR;

	for(i=0;i<len;i++)
		name[i] = to_upper(last[i]);
	name[len] = 0;

	if( !valid_name(name, len) )
		return HXCFE_ACCESSERROR;

	ret = find_entry(ctx, dirkey, name, &eblock, &eindex, block, NULL);
	if( ret < 0 )
		return HXCFE_ACCESSERROR;

	if( ret == 1 )
	{
		// Already present
		entry = &block[4 + ( eindex * PRODOS_ENTRY_LEN )];
		if( ( entry[E_STORAGE] >> 4 ) == ST_SUBDIR )
			return HXCFE_NOERROR;

		return HXCFE_ACCESSERROR;
	}

	if( count_free_blocks(ctx) < 2 || !get_free_entry(ctx, dirkey, &eblock, &eindex) )
	{
		reload_bitmap(ctx);
		return HXCFE_ACCESSERROR;
	}

	key = alloc_block(ctx);
	if( key < 0 )
	{
		reload_bitmap(ctx);
		return HXCFE_ACCESSERROR;
	}

	// Sub directory key block
	memset(block, 0, sizeof(block));
	h = &block[4];
	h[E_STORAGE] = (uint8_t)( ( ST_SUBDIR_HEADER << 4 ) | len );
	memcpy(&h[E_NAME], name, len);
	h[H_RESERVED] = 0x75;
	set_date(&h[E_CREATION]);
	h[E_VERSION] = 0x00;
	h[E_MINVERSION] = 0x00;
	h[E_ACCESS] = PRODOS_ACCESS_DEFAULT;
	h[H_ENTRYLEN] = PRODOS_ENTRY_LEN;
	h[H_ENTRIESPERBLOCK] = PRODOS_ENTRIES_PER_BLOCK;
	set16(&h[H_FILECOUNT], 0);
	set16(&h[H_PARENT], eblock);
	h[H_PARENTENTRY] = (uint8_t)( eindex + 1 );
	h[H_PARENTENTRYLEN] = PRODOS_ENTRY_LEN;

	if( !write_block(ctx, key, block) || !write_bitmap(ctx) )
	{
		reload_bitmap(ctx);
		return HXCFE_ACCESSERROR;
	}

	// Entry in the parent directory
	if( !read_block(ctx, eblock, block) )
		return HXCFE_ACCESSERROR;

	entry = &block[4 + ( eindex * PRODOS_ENTRY_LEN )];
	memset(entry, 0, PRODOS_ENTRY_LEN);
	entry[E_STORAGE] = (uint8_t)( ( ST_SUBDIR << 4 ) | len );
	memcpy(&entry[E_NAME], name, len);
	entry[E_TYPE] = 0x0F;
	set16(&entry[E_KEY], key);
	set16(&entry[E_BLOCKS], 1);
	set24(&entry[E_EOF], PRODOS_BLOCK_SIZE);
	set_date(&entry[E_CREATION]);
	entry[E_ACCESS] = PRODOS_ACCESS_DEFAULT;
	set_date(&entry[E_LASTMOD]);
	set16(&entry[E_HEADER], dirkey);

	if( !write_block(ctx, eblock, block) )
		return HXCFE_ACCESSERROR;

	if( !update_file_count(ctx, dirkey, 1) )
		return HXCFE_ACCESSERROR;

	return HXCFE_NOERROR;
}

int32_t prodos_removeDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	prodosfs_ctx * ctx;
	uint8_t block[PRODOS_BLOCK_SIZE];
	uint8_t dirblock[PRODOS_BLOCK_SIZE];
	uint8_t * entry;
	char last[64];
	int32_t dirkey,eblock,eindex;

	ctx = get_ctx(fsmng);
	if( !ctx || !foldername )
		return HXCFE_ACCESSERROR;

	if( !resolve_path(ctx, foldername, &dirkey, last) || !last[0] )
		return HXCFE_ACCESSERROR;

	if( find_entry(ctx, dirkey, last, &eblock, &eindex, block, NULL) != 1 )
		return HXCFE_ACCESSERROR;

	entry = &block[4 + ( eindex * PRODOS_ENTRY_LEN )];
	if( ( entry[E_STORAGE] >> 4 ) != ST_SUBDIR )
		return HXCFE_ACCESSERROR;

	// Only empty directories can be removed.
	if( !read_block(ctx, get16(&entry[E_KEY]), dirblock) || get16(&dirblock[4 + H_FILECOUNT]) != 0 )
		return HXCFE_ACCESSERROR;

	if( !delete_entry(ctx, dirkey, eblock, eindex) )
		return HXCFE_ACCESSERROR;

	return HXCFE_NOERROR;
}

int32_t prodos_ftell( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	prodosfs_file * file;

	file = get_file(fsmng, filehandle);
	if(!file)
		return HXCFE_ACCESSERROR;

	return file->pos;
}

int32_t prodos_fseek( HXCFE_FSMNG * fsmng,int32_t filehandle,int32_t offset,int32_t origin)
{
	prodosfs_file * file;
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

int prodos_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue)
{
	static const char fs_plug_id[] = "FS_APPLE_PRODOS";
	static const char fs_plug_desc[] = "Apple II ProDOS";

	fs_plugins_ptr fs_plug_funcs=
	{
		.fsmng_init              = (fn_fsmng_init)            init_prodos,

		.fsmng_mountImage        = (fn_fsmng_mountImage)      prodos_mountImage,
		.fsmng_umountImage       = (fn_fsmng_umountImage)     prodos_umountImage,

		.fsmng_getFreeSpace      = (fn_fsmng_getFreeSpace)    prodos_getFreeSpace,
		.fsmng_getTotalSpace     = (fn_fsmng_getTotalSpace)   prodos_getTotalSpace,
		.fsmng_deleteFile        = (fn_fsmng_deleteFile)      prodos_deleteFile,

		.fsmng_openFile          = (fn_fsmng_openFile)        prodos_openFile,
		.fsmng_closeFile         = (fn_fsmng_closeFile)       prodos_closeFile,

		.fsmng_createFile        = (fn_fsmng_createFile)      prodos_createFile,
		.fsmng_writeFile         = (fn_fsmng_writeFile)       prodos_writeFile,
		.fsmng_readFile          = (fn_fsmng_readFile)        prodos_readFile,
		.fsmng_ftell             = (fn_fsmng_ftell)           prodos_ftell,
		.fsmng_fseek             = (fn_fsmng_fseek)           prodos_fseek,
		.fsmng_createDir         = (fn_fsmng_createDir)       prodos_createDir,
		.fsmng_removeDir         = (fn_fsmng_removeDir)       prodos_removeDir,
		.fsmng_openDir           = (fn_fsmng_openDir)         prodos_openDir,
		.fsmng_readDir           = (fn_fsmng_readDir)         prodos_readDir,
		.fsmng_closeDir          = (fn_fsmng_closeDir)        prodos_closeDir,

		.fsmng_getplugininfos    = (fn_fsmng_getplugininfos)  prodos_libGetPluginInfo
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
