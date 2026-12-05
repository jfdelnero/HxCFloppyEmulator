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
// File : fs_ensoniq.c
// Contains: Ensoniq EPS / EPS-16+ / ASR / VFX-SD / SD-1 / TS floppy file system
//           manager
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// Ensoniq floppy disks : 80 tracks, 2 sides, 512 bytes MFM sectors (IDs 0 to
// n-1) : 10 sectors per track (DD, 800KB, 1600 blocks) or 20 sectors per track
// (HD, 1.6MB, 3200 blocks). One 512 bytes block per sector, blocks numbered in
// the track / side / sector order. All the values are big endian.
//
//  - Block 0     : unused (0x6D 0xB6 pattern).
//  - Block 1     : device ID block (geometry, disk label, "ID" signature).
//  - Block 2     : operating system block (free blocks count, OS version,
//                  disk family : 0 EPS/EPS-16+/ASR, 1 VFX-SD/SD-1, 2 TS,
//                  "OS" signature).
//  - Blocks 3-4  : main directory (39 entries of 26 bytes, "DR" signature).
//  - Blocks 5... : File Allocation Table (170 entries of 3 bytes per block,
//                  "FB" signature) : 0 free, 1 end of file, 2 bad block, else
//                  the next block of the file.
//  - VFX-SD / SD-1 (4) and TS (2) disks : fixed sub directories after the FAT.
//
// Directory entry : type dependent info, file type, name (12 characters),
// size (blocks), number of contiguous blocks, first block (32 bits), file
// number / multi file index, byte count (24 bits). Sub directories : type 2
// (2 blocks), the first entry of an EPS sub directory (type 8) points to the
// parent directory. Files are read through the contiguous blocks, then the FAT.
//
// File system manager mapping :
//
//  - The files are exchanged as Giebler ".efe" files : 512 bytes header
//    ("\r\nEps File:" banner, name, type name, "\r\n" 0x1A, then the file
//    type, size, contiguous blocks and first block) followed by the raw file
//    blocks. The type dependent info (0x33), the file number (0x3C) and the
//    byte count (0x3D) are also stored in the header (VFX-SD / SD-1 files).
//  - The files are shown as "NAME.efe" ("NAME~N.efe" if several entries of a
//    directory have the same name). The name and the type of a new file come
//    from its .efe header.
//  - EPS disks : sub directories can be created / removed. VFX-SD / SD-1 / TS
//    disks : fixed sub directories, the files are stored in the sub directories.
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

#include "fs_ensoniq.h"

#define ENS_MAX_HANDLES         128

#define ENS_ID_BLOCK            1
#define ENS_OS_BLOCK            2
#define ENS_ROOT_BLOCK          3
#define ENS_FAT_BLOCK           5
#define ENS_FAT_PER_BLOCK       170

#define ENS_DIR_ENTRIES         39
#define ENS_ENTRY_SIZE          26
#define ENS_DIR_SIZE            ( 2 * ENS_BLOCK_SIZE )

#define ENS_E_INFO              0
#define ENS_E_TYPE              1
#define ENS_E_NAME              2
#define ENS_E_SIZE              14
#define ENS_E_CONTIG            16
#define ENS_E_START             18
#define ENS_E_NUMBER            22
#define ENS_E_BYTES             23

#define ENS_TYPE_FREE           0x00
#define ENS_TYPE_DIR            0x02
#define ENS_TYPE_PARENT         0x08

#define ENS_FAT_FREE            0
#define ENS_FAT_EOF             1
#define ENS_FAT_BAD             2

// EFE header
#define EFE_HEADER_SIZE         512
#define EFE_NAME                0x12
#define EFE_TYPENAME            0x1E
#define EFE_TYPE                0x32
#define EFE_INFO                0x33
#define EFE_SIZE                0x34
#define EFE_CONTIG              0x36
#define EFE_START               0x38
#define EFE_NUMBER              0x3C
#define EFE_BYTES               0x3D

typedef struct ensfs_ctx_
{
	HXCFE_SECTORACCESS * ss;
	int32_t sectors_per_track;     // 10 or 20
	int32_t nb_blocks;
	int32_t nb_fat_blocks;
	int32_t family;                // ENS_FAMILY_xxx
	uint8_t os_block[ENS_BLOCK_SIZE];
	uint8_t * fat;                 // FAT blocks
}ensfs_ctx;

typedef struct ensfs_file_
{
	int32_t dir_block;             // Parent directory
	int32_t write_mode;

	uint8_t * buffer;              // EFE file
	int32_t size;
	int32_t buffer_size;
	int32_t pos;
}ensfs_file;

typedef struct ensfs_dir_
{
	int32_t block;
	int32_t index;
	uint8_t data[ENS_DIR_SIZE];
}ensfs_dir;

///////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////

static ensfs_ctx * get_ctx(HXCFE_FSMNG * fsmng)
{
	if(!fsmng)
		return NULL;

	return (ensfs_ctx *)fsmng->internal;
}

static char to_upper(char c)
{
	if( c >= 'a' && c <= 'z' )
		return c - 'a' + 'A';

	return c;
}

static uint32_t get16(uint8_t * p)
{
	return ( p[0] << 8 ) | p[1];
}

static void set16(uint8_t * p, uint32_t v)
{
	p[0] = (uint8_t)( ( v >> 8 ) & 0xFF );
	p[1] = (uint8_t)( v & 0xFF );
}

static uint32_t get24(uint8_t * p)
{
	return ( p[0] << 16 ) | ( p[1] << 8 ) | p[2];
}

static void set24(uint8_t * p, uint32_t v)
{
	p[0] = (uint8_t)( ( v >> 16 ) & 0xFF );
	p[1] = (uint8_t)( ( v >> 8 ) & 0xFF );
	p[2] = (uint8_t)( v & 0xFF );
}

static uint32_t get32(uint8_t * p)
{
	return ( (uint32_t)p[0] << 24 ) | ( p[1] << 16 ) | ( p[2] << 8 ) | p[3];
}

static void set32(uint8_t * p, uint32_t v)
{
	p[0] = (uint8_t)( ( v >> 24 ) & 0xFF );
	p[1] = (uint8_t)( ( v >> 16 ) & 0xFF );
	p[2] = (uint8_t)( ( v >> 8 ) & 0xFF );
	p[3] = (uint8_t)( v & 0xFF );
}

// Case insensitive compare of a string and len characters. Returns 1 if equal.
static int name_equal(const char * a, const char * b, int len)
{
	int i;

	if( (int)strlen(a) != len )
		return 0;

	for(i=0;i<len;i++)
	{
		if( to_upper(a[i]) != to_upper(b[i]) )
			return 0;
	}

	return 1;
}

int32_t ensfs_fat_blocks(int32_t nb_blocks)
{
	return ( nb_blocks + ( ENS_FAT_PER_BLOCK - 1 ) ) / ENS_FAT_PER_BLOCK;
}

// System blocks : blocks 0-4, FAT, fixed sub directories.
static int32_t system_blocks(int32_t nb_blocks, int32_t family)
{
	int32_t n;

	n = ENS_FAT_BLOCK + ensfs_fat_blocks(nb_blocks);

	if( family == ENS_FAMILY_VFX )
		n += 4 * 2;

	if( family == ENS_FAMILY_TS )
		n += 2 * 2;

	return n;
}

static const char * type_name(int type)
{
	static const char * names[]=
	{
		"Unused",  "EPS-OS",  "Sub-Dir", "Instr",   "EPS-Bnk", "EPS-Seq", "EPS-Sng", "EPS-Sys",
		"Parent",  "EPS-Mac", "SD1-1Pr", "SD1-6Pr", "SD1-30P", "SD1-60P", "SD1-1Ps", "SD1-10P",
		"SD1-20P", "SD1-1Sq", "SD1-30S", "SD1-60S", "SD1-Sys", "SD1-Set", "SD1-SOS", "E16-Bnk",
		"E16-Eff", "E16-Seq", "E16-Sng", "E16-OS"
	};

	if( type >= 0 && type < (int)(sizeof(names)/sizeof(char*)) )
		return names[type];

	return "Unknown";
}

///////////////////////////////////////////////////////////////////////////////
// Blocks access
///////////////////////////////////////////////////////////////////////////////

static int access_block(ensfs_ctx * ctx, int32_t block, uint8_t * buffer, int write)
{
	int32_t fdcstatus,ret,track,side,sector;

	if( block < 0 || block >= ctx->nb_blocks )
		return 0;

	track = block / ( ctx->sectors_per_track * 2 );
	side = ( block / ctx->sectors_per_track ) & 1;
	sector = block % ctx->sectors_per_track;

	fdcstatus = FDC_ACCESS_ERROR;

	if(write)
		ret = hxcfe_writeSectorData(ctx->ss, track, side, sector, 1, ENS_BLOCK_SIZE, ISOIBM_MFM_ENCODING, buffer, &fdcstatus);
	else
		ret = hxcfe_readSectorData(ctx->ss, track, side, sector, 1, ENS_BLOCK_SIZE, ISOIBM_MFM_ENCODING, buffer, &fdcstatus);

	return ( ret == 1 && fdcstatus == FDC_NOERROR );
}

static uint32_t fat_get(ensfs_ctx * ctx, int32_t block)
{
	return get24(&ctx->fat[ ( ( block / ENS_FAT_PER_BLOCK ) * ENS_BLOCK_SIZE ) + ( ( block % ENS_FAT_PER_BLOCK ) * 3 ) ]);
}

static void fat_set(ensfs_ctx * ctx, int32_t block, uint32_t val)
{
	set24(&ctx->fat[ ( ( block / ENS_FAT_PER_BLOCK ) * ENS_BLOCK_SIZE ) + ( ( block % ENS_FAT_PER_BLOCK ) * 3 ) ], val);
}

static int32_t count_free_blocks(ensfs_ctx * ctx)
{
	int32_t i,cnt;

	cnt = 0;
	for(i=0;i<ctx->nb_blocks;i++)
	{
		if( fat_get(ctx, i) == ENS_FAT_FREE )
			cnt++;
	}

	return cnt;
}

static int reload_sysarea(ensfs_ctx * ctx)
{
	int32_t i;

	if( !access_block(ctx, ENS_OS_BLOCK, ctx->os_block, 0) )
		return 0;

	for(i=0;i<ctx->nb_fat_blocks;i++)
	{
		if( !access_block(ctx, ENS_FAT_BLOCK + i, &ctx->fat[i * ENS_BLOCK_SIZE], 0) )
			return 0;
	}

	return 1;
}

// Write the FAT and the OS block (free blocks count).
static int write_sysarea(ensfs_ctx * ctx)
{
	int32_t i;

	set32(&ctx->os_block[0], count_free_blocks(ctx));

	if( !access_block(ctx, ENS_OS_BLOCK, ctx->os_block, 1) )
		return 0;

	for(i=0;i<ctx->nb_fat_blocks;i++)
	{
		if( !access_block(ctx, ENS_FAT_BLOCK + i, &ctx->fat[i * ENS_BLOCK_SIZE], 1) )
			return 0;
	}

	return 1;
}

static int read_dir(ensfs_ctx * ctx, int32_t block, uint8_t * data)
{
	if( !access_block(ctx, block, data, 0) || !access_block(ctx, block + 1, &data[ENS_BLOCK_SIZE], 0) )
		return 0;

	return 1;
}

static int write_dir(ensfs_ctx * ctx, int32_t block, uint8_t * data)
{
	if( !access_block(ctx, block, data, 1) || !access_block(ctx, block + 1, &data[ENS_BLOCK_SIZE], 1) )
		return 0;

	return 1;
}

static int entry_visible(uint8_t * e)
{
	return e[ENS_E_TYPE] != ENS_TYPE_FREE && e[ENS_E_TYPE] != ENS_TYPE_PARENT;
}

// Next block of a file : contiguous blocks first, then the FAT.
static int32_t next_block(ensfs_ctx * ctx, int32_t block, int32_t index, int32_t contig)
{
	if( index < contig - 1 )
		return block + 1;

	return (int32_t)fat_get(ctx, block);
}

///////////////////////////////////////////////////////////////////////////////
// Disk check / format
///////////////////////////////////////////////////////////////////////////////

// Check the system blocks (ID block, OS block, FAT). Returns 1 if valid.
static int check_system(uint8_t * id_block, uint8_t * os_block, uint8_t * fat, int32_t nb_blocks)
{
	int32_t i,nb_fat;
	uint32_t v;

	if( id_block[38] != 'I' || id_block[39] != 'D' )
		return 0;

	if( os_block[28] != 'O' || os_block[29] != 'S' )
		return 0;

	nb_fat = ensfs_fat_blocks(nb_blocks);

	for(i=0;i<nb_fat;i++)
	{
		if( fat[(i * ENS_BLOCK_SIZE) + 510] != 'F' || fat[(i * ENS_BLOCK_SIZE) + 511] != 'B' )
			return 0;
	}

	for(i=0;i<nb_blocks;i++)
	{
		v = get24(&fat[ ( ( i / ENS_FAT_PER_BLOCK ) * ENS_BLOCK_SIZE ) + ( ( i % ENS_FAT_PER_BLOCK ) * 3 ) ]);
		if( v >= (uint32_t)nb_blocks )
			return 0;
	}

	// The system blocks are allocated.
	for(i=0;i<ENS_FAT_BLOCK + nb_fat;i++)
	{
		if( get24(&fat[i * 3]) == ENS_FAT_FREE )
			return 0;
	}

	return 1;
}

static void fill_pattern(uint8_t * block, const uint8_t * pattern, int len)
{
	int i;

	for(i=0;i<ENS_BLOCK_SIZE;i++)
		block[i] = pattern[i % len];
}

// Format a blank Ensoniq disk (image : nb_blocks blocks of 512 bytes).
// label : disk label (7 characters, NULL or empty : no label).
int ensfs_format(uint8_t * image, int32_t nb_blocks, int32_t family, const char * label)
{
	uint8_t id_pattern[40];
	uint8_t os_pattern[30];
	uint8_t * b;
	uint8_t * e;
	int32_t i,j,nb_fat,sys,nb_subdirs,spt;
	char name[16];

	if( !image || ( nb_blocks != 1600 && nb_blocks != 3200 ) )
		return 0;

	if( family < ENS_FAMILY_EPS || family > ENS_FAMILY_TS )
		return 0;

	if( family == ENS_FAMILY_VFX && nb_blocks != 1600 )
		return 0;

	spt = nb_blocks / 160;
	nb_fat = ensfs_fat_blocks(nb_blocks);
	sys = system_blocks(nb_blocks, family);

	// Unused blocks
	for(i=0;i<nb_blocks;i++)
	{
		for(j=0;j<ENS_BLOCK_SIZE;j+=2)
		{
			image[(i * ENS_BLOCK_SIZE) + j] = 0x6D;
			image[(i * ENS_BLOCK_SIZE) + j + 1] = 0xB6;
		}
	}

	// Device ID block
	memset(id_pattern, 0, sizeof(id_pattern));
	id_pattern[1] = 0x80;
	id_pattern[2] = 0x01;
	set16(&id_pattern[4], spt);
	set16(&id_pattern[6], 2);
	set16(&id_pattern[8], 80);
	set32(&id_pattern[10], ENS_BLOCK_SIZE);
	set32(&id_pattern[14], nb_blocks);
	id_pattern[18] = 0x1E;
	id_pattern[19] = 0x02;
	id_pattern[38] = 'I';
	id_pattern[39] = 'D';

	if( label && *label )
	{
		id_pattern[30] = 0xFF;
		memset(&id_pattern[31], ' ', 7);
		for(i=0;i<7 && label[i];i++)
			id_pattern[31 + i] = (uint8_t)label[i];
	}

	fill_pattern(&image[ENS_ID_BLOCK * ENS_BLOCK_SIZE], id_pattern, sizeof(id_pattern));

	// Operating system block
	memset(os_pattern, 0, sizeof(os_pattern));
	set16(&os_pattern[8], family);
	os_pattern[28] = 'O';
	os_pattern[29] = 'S';

	fill_pattern(&image[ENS_OS_BLOCK * ENS_BLOCK_SIZE], os_pattern, sizeof(os_pattern));

	set32(&image[ENS_OS_BLOCK * ENS_BLOCK_SIZE], nb_blocks - sys);

	// Main directory
	memset(&image[ENS_ROOT_BLOCK * ENS_BLOCK_SIZE], 0, ENS_DIR_SIZE);
	image[(ENS_ROOT_BLOCK * ENS_BLOCK_SIZE) + ENS_DIR_SIZE - 2] = 'D';
	image[(ENS_ROOT_BLOCK * ENS_BLOCK_SIZE) + ENS_DIR_SIZE - 1] = 'R';

	// FAT
	for(i=0;i<nb_fat;i++)
	{
		b = &image[(ENS_FAT_BLOCK + i) * ENS_BLOCK_SIZE];
		memset(b, 0, ENS_BLOCK_SIZE);
		b[510] = 'F';
		b[511] = 'B';
	}

	for(i=0;i<sys;i++)
	{
		b = &image[ ( ENS_FAT_BLOCK + ( i / ENS_FAT_PER_BLOCK ) ) * ENS_BLOCK_SIZE ];
		set24(&b[(i % ENS_FAT_PER_BLOCK) * 3], ENS_FAT_EOF);
	}

	// VFX-SD / SD-1 / TS fixed sub directories
	nb_subdirs = 0;
	if( family == ENS_FAMILY_VFX )
		nb_subdirs = 4;
	if( family == ENS_FAMILY_TS )
		nb_subdirs = 2;

	for(i=0;i<nb_subdirs;i++)
	{
		j = ENS_FAT_BLOCK + nb_fat + ( i * 2 );

		b = &image[j * ENS_BLOCK_SIZE];
		memset(b, 0, ENS_DIR_SIZE);
		b[ENS_DIR_SIZE - 2] = 'D';
		b[ENS_DIR_SIZE - 1] = 'R';

		e = &image[(ENS_ROOT_BLOCK * ENS_BLOCK_SIZE) + ( ( i + 1 ) * ENS_ENTRY_SIZE )];
		e[ENS_E_TYPE] = ENS_TYPE_DIR;
		snprintf(name, sizeof(name), "sub direct %d", i + 1);
		memcpy(&e[ENS_E_NAME], name, 12);
		set16(&e[ENS_E_SIZE], 2);
		set16(&e[ENS_E_CONTIG], 2);
		set32(&e[ENS_E_START], j);
	}

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Names
///////////////////////////////////////////////////////////////////////////////

// Entry -> base host name (no extension)
static void entry_basename(uint8_t * e, char * name)
{
	int i,len;
	char c;

	for(i=0;i<12;i++)
	{
		c = (char)e[ENS_E_NAME + i];

		if( !c )
			break;

		if( (unsigned char)c < 0x20 || (unsigned char)c > 0x7E || strchr("/\\:*?\"<>|", c) )
			c = '#';

		name[i] = c;
	}

	len = i;
	while( len && name[len - 1] == ' ' )
		len--;

	if( !len )
		name[len++] = '_';

	name[len] = 0;
}

// Directory entry -> host name ("NAME.efe", "NAME~N.efe" if the name is
// already used by a previous entry of the directory, "NAME" for a directory).
static void entry_hostname(uint8_t * dir, int index, char * hostname)
{
	char name[16],name2[16];
	uint8_t * e;
	int i,dup;

	e = &dir[index * ENS_ENTRY_SIZE];

	entry_basename(e, name);

	dup = 0;
	for(i=0;i<index;i++)
	{
		if( !entry_visible(&dir[i * ENS_ENTRY_SIZE]) )
			continue;

		entry_basename(&dir[i * ENS_ENTRY_SIZE], name2);
		if( name_equal(name, name2, (int)strlen(name2)) )
			dup = 1;
	}

	if( dup )
		sprintf(hostname, "%s~%d", name, index);
	else
		strcpy(hostname, name);

	if( e[ENS_E_TYPE] != ENS_TYPE_DIR )
		strcat(hostname, ".efe");
}

// Find a host name in a directory. Returns the entry index or -1.
static int find_hostname(uint8_t * dir, const char * hostname, int len)
{
	char name[32];
	int i;

	for(i=0;i<ENS_DIR_ENTRIES;i++)
	{
		if( !entry_visible(&dir[i * ENS_ENTRY_SIZE]) )
			continue;

		entry_hostname(dir, i, name);

		if( name_equal(name, hostname, len) )
			return i;
	}

	return -1;
}

// Resolve a path. *dir_block : directory containing the last element,
// *last : last path element (NULL if the path is a directory).
// If want_dir is set, the whole path must be a directory (*dir_block = this directory).
static int resolve_path(ensfs_ctx * ctx, const char * path, int want_dir, int32_t * dir_block, const char ** last, int * last_len)
{
	uint8_t dir[ENS_DIR_SIZE];
	const char * p;
	const char * next;
	int len,index;
	int32_t block;

	block = ENS_ROOT_BLOCK;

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
			*dir_block = block;
			if(last)
				*last = p;
			if(last_len)
				*last_len = len;
			return 1;
		}

		if( !read_dir(ctx, block, dir) )
			return 0;

		index = find_hostname(dir, p, len);
		if( index < 0 || dir[(index * ENS_ENTRY_SIZE) + ENS_E_TYPE] != ENS_TYPE_DIR )
			return 0;

		block = (int32_t)get32(&dir[(index * ENS_ENTRY_SIZE) + ENS_E_START]);
		if( block < ENS_FAT_BLOCK || block + 1 >= ctx->nb_blocks )
			return 0;

		p = next;
	}

	if( !want_dir )
		return 0;

	*dir_block = block;
	if(last)
		*last = NULL;

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Files
///////////////////////////////////////////////////////////////////////////////

// Read a file and build the EFE file (header + blocks).
static int load_file(HXCFE_FSMNG * fsmng, ensfs_ctx * ctx, uint8_t * e, ensfs_file * file)
{
	int32_t size,contig,b,i;
	uint8_t * h;
	const char * tname;

	size = get16(&e[ENS_E_SIZE]);
	contig = get16(&e[ENS_E_CONTIG]);

	file->size = EFE_HEADER_SIZE + ( size * ENS_BLOCK_SIZE );
	file->buffer_size = file->size;
	file->buffer = calloc(1, file->size);
	if(!file->buffer)
		return 0;

	// EFE header
	h = file->buffer;
	memset(h, 0, EFE_HEADER_SIZE);
	memcpy(h, "\r\nEps File:     ", 16);
	memset(&h[0x10], ' ', 0x2F - 0x10);
	for(i=0;i<12;i++)
		h[EFE_NAME + i] = e[ENS_E_NAME + i] ? e[ENS_E_NAME + i] : ' ';

	tname = type_name(e[ENS_E_TYPE]);
	memcpy(&h[EFE_TYPENAME], tname, strlen(tname));
	h[0x2F] = '\r';
	h[0x30] = '\n';
	h[0x31] = 0x1A;
	h[EFE_TYPE] = e[ENS_E_TYPE];
	h[EFE_INFO] = e[ENS_E_INFO];
	set16(&h[EFE_SIZE], size);
	set16(&h[EFE_CONTIG], contig);
	set16(&h[EFE_START], get32(&e[ENS_E_START]) & 0xFFFF);
	h[EFE_NUMBER] = e[ENS_E_NUMBER];
	memcpy(&h[EFE_BYTES], &e[ENS_E_BYTES], 3);

	// File blocks
	b = (int32_t)get32(&e[ENS_E_START]);
	for(i=0;i<size;i++)
	{
		if( b < ENS_FAT_BLOCK || b >= ctx->nb_blocks || !access_block(ctx, b, &file->buffer[EFE_HEADER_SIZE + ( i * ENS_BLOCK_SIZE )], 0) )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : File read error (block %d) !",b);
			free(file->buffer);
			file->buffer = NULL;
			return 0;
		}

		b = next_block(ctx, b, i, contig);
	}

	return 1;
}

// Free the blocks of an entry.
static void free_blocks(ensfs_ctx * ctx, uint8_t * e)
{
	int32_t size,contig,b,i,next;

	size = get16(&e[ENS_E_SIZE]);
	contig = get16(&e[ENS_E_CONTIG]);
	b = (int32_t)get32(&e[ENS_E_START]);

	for(i=0;i<size;i++)
	{
		if( b < ENS_FAT_BLOCK || b >= ctx->nb_blocks )
			break;

		next = next_block(ctx, b, i, contig);

		if( fat_get(ctx, b) == ENS_FAT_FREE )
			break;

		fat_set(ctx, b, ENS_FAT_FREE);

		b = next;
	}
}

// Allocate nb blocks : contiguous if possible, else the first free blocks.
// Returns the first block (-1 : no space), *contig : contiguous blocks.
static int32_t alloc_blocks(ensfs_ctx * ctx, int32_t nb, int32_t * contig, int32_t * list)
{
	int32_t i,b,run,start;

	if( nb <= 0 || nb > count_free_blocks(ctx) )
		return -1;

	// Contiguous free blocks ?
	run = 0;
	start = 0;
	for(b=0;b<ctx->nb_blocks;b++)
	{
		if( fat_get(ctx, b) == ENS_FAT_FREE )
		{
			if(!run)
				start = b;

			run++;
			if( run == nb )
				break;
		}
		else
		{
			run = 0;
		}
	}

	if( run == nb )
	{
		for(i=0;i<nb;i++)
			list[i] = start + i;

		*contig = nb;
	}
	else
	{
		i = 0;
		for(b=0;b<ctx->nb_blocks && i<nb;b++)
		{
			if( fat_get(ctx, b) == ENS_FAT_FREE )
				list[i++] = b;
		}

		*contig = 1;
		while( *contig < nb && list[*contig] == list[*contig - 1] + 1 )
			(*contig)++;
	}

	// FAT chain
	for(i=0;i<nb;i++)
		fat_set(ctx, list[i], ( i == nb - 1 ) ? ENS_FAT_EOF : (uint32_t)list[i + 1]);

	return list[0];
}

// Free directory entry index (-1 : directory full).
static int32_t find_free_entry(ensfs_ctx * ctx, uint8_t * dir, int32_t dir_block)
{
	int32_t i;

	// EPS : the first entry is reserved (parent directory).
	for(i=( ctx->family == ENS_FAMILY_EPS ) ? 1 : 0;i<ENS_DIR_ENTRIES;i++)
	{
		if( dir[(i * ENS_ENTRY_SIZE) + ENS_E_TYPE] == ENS_TYPE_FREE )
			return i;
	}

	return -1;
}

// VFX-SD / SD-1 : the file number must be unique for each file type.
static int number_used(ensfs_ctx * ctx, int type, int number, uint8_t * cur_dir, int32_t cur_block)
{
	uint8_t root[ENS_DIR_SIZE];
	uint8_t dir[ENS_DIR_SIZE];
	uint8_t * d;
	uint8_t * e;
	int32_t i,j,block;

	if( !read_dir(ctx, ENS_ROOT_BLOCK, root) )
		return 0;

	for(i=0;i<ENS_DIR_ENTRIES;i++)
	{
		e = &root[i * ENS_ENTRY_SIZE];
		if( e[ENS_E_TYPE] != ENS_TYPE_DIR )
			continue;

		block = (int32_t)get32(&e[ENS_E_START]);

		if( block == cur_block )
			d = cur_dir;
		else
		{
			if( !read_dir(ctx, block, dir) )
				continue;
			d = dir;
		}

		for(j=0;j<ENS_DIR_ENTRIES;j++)
		{
			if( d[(j * ENS_ENTRY_SIZE) + ENS_E_TYPE] == type && d[(j * ENS_ENTRY_SIZE) + ENS_E_NUMBER] == number )
				return 1;
		}
	}

	return 0;
}

// Store an EFE file in a directory.
static int store_file(HXCFE_FSMNG * fsmng, ensfs_ctx * ctx, ensfs_file * file)
{
	uint8_t dir[ENS_DIR_SIZE];
	uint8_t name[12];
	uint8_t * h;
	uint8_t * e;
	uint8_t * data;
	int32_t * list;
	int32_t datasize,nb,i,index,first,contig,type,number,bytes;

	h = file->buffer;

	if( file->size < EFE_HEADER_SIZE || memcmp(h, "\r\nEps File:", 11) || h[0x31] != 0x1A )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Not an Ensoniq EFE file !");
		return 0;
	}

	type = h[EFE_TYPE];
	if( type == ENS_TYPE_FREE || type == ENS_TYPE_DIR || type == ENS_TYPE_PARENT )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Invalid EFE file type (%d) !",type);
		return 0;
	}

	if( ctx->family != ENS_FAMILY_EPS && file->dir_block == ENS_ROOT_BLOCK )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : VFX-SD/SD-1/TS disk : the files must be stored in the sub directories !");
		return 0;
	}

	data = &h[EFE_HEADER_SIZE];
	datasize = file->size - EFE_HEADER_SIZE;
	nb = ( datasize + ( ENS_BLOCK_SIZE - 1 ) ) / ENS_BLOCK_SIZE;
	if( !nb )
		nb = 1;

	// Disk name : 12 characters (VFX-SD / SD-1 / TS : 11 characters + 0x00).
	for(i=0;i<12;i++)
		name[i] = h[EFE_NAME + i] ? h[EFE_NAME + i] : ' ';

	if( ctx->family != ENS_FAMILY_EPS && name[11] == ' ' )
		name[11] = 0x00;

	if( !read_dir(ctx, file->dir_block, dir) )
		return 0;

	// Replace a file with the same name and type.
	for(i=0;i<ENS_DIR_ENTRIES;i++)
	{
		e = &dir[i * ENS_ENTRY_SIZE];
		if( e[ENS_E_TYPE] == type && !memcmp(&e[ENS_E_NAME], name, 12) )
		{
			free_blocks(ctx, e);
			memset(e, 0, ENS_ENTRY_SIZE);
		}
	}

	index = find_free_entry(ctx, dir, file->dir_block);
	if( index < 0 )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Directory full !");
		goto error;
	}

	if( nb > 0xFFFF || nb > count_free_blocks(ctx) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Not enough space to store the file !");
		goto error;
	}

	list = malloc(nb * sizeof(int32_t));
	if(!list)
		goto error;

	first = alloc_blocks(ctx, nb, &contig, list);
	if( first < 0 )
	{
		free(list);
		goto error;
	}

	for(i=0;i<nb;i++)
	{
		uint8_t block[ENS_BLOCK_SIZE];

		memset(block, 0, sizeof(block));
		if( datasize - ( i * ENS_BLOCK_SIZE ) > 0 )
			memcpy(block, &data[i * ENS_BLOCK_SIZE], ( datasize - ( i * ENS_BLOCK_SIZE ) ) > ENS_BLOCK_SIZE ? ENS_BLOCK_SIZE : ( datasize - ( i * ENS_BLOCK_SIZE ) ));

		if( !access_block(ctx, list[i], block, 1) )
		{
			free(list);
			goto write_error;
		}
	}

	free(list);

	// VFX-SD / SD-1 file number
	number = h[EFE_NUMBER];
	if( ctx->family == ENS_FAMILY_VFX && type >= 0x0A && type <= 0x16 && number_used(ctx, type, number, dir, file->dir_block) )
	{
		for(number=0;number<256 && number_used(ctx, type, number, dir, file->dir_block);number++);

		fsmng->hxcfe->hxc_printf(MSG_WARNING,"ENSONIQFS : File number already used, file number %d used.",number);
	}

	bytes = get24(&h[EFE_BYTES]);
	if( !bytes && ctx->family != ENS_FAMILY_EPS )
		bytes = datasize;

	e = &dir[index * ENS_ENTRY_SIZE];
	memset(e, 0, ENS_ENTRY_SIZE);
	e[ENS_E_INFO] = h[EFE_INFO];
	e[ENS_E_TYPE] = (uint8_t)type;
	memcpy(&e[ENS_E_NAME], name, 12);
	set16(&e[ENS_E_SIZE], nb);
	set16(&e[ENS_E_CONTIG], contig);
	set32(&e[ENS_E_START], first);
	e[ENS_E_NUMBER] = (uint8_t)number;
	set24(&e[ENS_E_BYTES], bytes & 0xFFFFFF);

	if( !write_dir(ctx, file->dir_block, dir) || !write_sysarea(ctx) )
		goto write_error;

	return 1;

write_error:
	fsmng->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Write error !");
error:
	reload_sysarea(ctx);
	return 0;
}

///////////////////////////////////////////////////////////////////////////////
// File system manager interface
///////////////////////////////////////////////////////////////////////////////

void init_ensoniq(HXCFE_FSMNG * fsmng)
{
}

int32_t ensoniq_umountImage(HXCFE_FSMNG * fsmng);
int32_t ensoniq_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle);
int32_t ensoniq_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle);

int32_t ensoniq_mountImage(HXCFE_FSMNG * fsmng, HXCFE_FLOPPY *floppy)
{
	ensfs_ctx * ctx;
	HXCFE_SECTCFG ** sca;
	uint8_t id_block[ENS_BLOCK_SIZE];
	uint8_t dir[ENS_DIR_SIZE];
	int32_t nb,i,id,ok,ids;

	if(!floppy || !fsmng)
		return HXCFE_BADPARAMETER;

	if(fsmng->internal)
		ensoniq_umountImage(fsmng);

	if( floppy->floppyNumberOfTrack < 80 || floppy->floppyNumberOfSide != 2 )
		return HXCFE_INTERNALERROR;

	ctx = calloc(1, sizeof(ensfs_ctx));
	if(!ctx)
		return HXCFE_INTERNALERROR;

	ctx->ss = hxcfe_initSectorAccess(fsmng->hxcfe, floppy);
	if(!ctx->ss)
	{
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	hxcfe_setSectorAccessFlags(ctx->ss, SECTORACCESS_IGNORE_SIDE_ID);

	// 10 or 20 x 512 bytes MFM sectors (IDs 0 to n-1) on the track 0
	// (no error message for the other disks)
	nb = 0;
	ok = 1;
	ids = 0;
	sca = hxcfe_getAllTrackSectors(ctx->ss, 0, 0, ISOIBM_MFM_ENCODING, &nb);
	if(sca)
	{
		for(i=0;i<nb;i++)
		{
			id = hxcfe_getSectorConfigSectorID(fsmng->hxcfe, sca[i]);

			if( hxcfe_getSectorConfigSectorSize(fsmng->hxcfe, sca[i]) != ENS_BLOCK_SIZE || id < 0 || id >= nb || id >= 32 )
				ok = 0;
			else
				ids |= ( 1 << id );

			hxcfe_freeSectorConfig(ctx->ss, sca[i]);
		}

		free(sca);
	}

	if( !ok || ( nb != 10 && nb != 20 ) || ids != ( ( 1 << nb ) - 1 ) )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"ENSONIQFS : Not an Ensoniq disk geometry");
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	ctx->sectors_per_track = nb;
	ctx->nb_blocks = 80 * 2 * nb;
	ctx->nb_fat_blocks = ensfs_fat_blocks(ctx->nb_blocks);

	ctx->fat = calloc(ctx->nb_fat_blocks, ENS_BLOCK_SIZE);
	if( !ctx->fat )
	{
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	ok = 0;
	if( access_block(ctx, ENS_ID_BLOCK, id_block, 0) && reload_sysarea(ctx) && read_dir(ctx, ENS_ROOT_BLOCK, dir) )
	{
		if( check_system(id_block, ctx->os_block, ctx->fat, ctx->nb_blocks) &&
			dir[ENS_DIR_SIZE - 2] == 'D' && dir[ENS_DIR_SIZE - 1] == 'R' )
			ok = 1;
	}

	if( !ok )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"ENSONIQFS : No Ensoniq file system found");
		free(ctx->fat);
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	switch( get16(&ctx->os_block[8]) )
	{
		case 0:
			ctx->family = ENS_FAMILY_EPS;
		break;
		case 1:
			ctx->family = ENS_FAMILY_VFX;
		break;
		default:
			ctx->family = ENS_FAMILY_TS;
		break;
	}

	// The handle tables are shared with the other file systems managers
	// (and may have been filled by a previous mount attempt) : reset them.
	memset(fsmng->handletable,0,sizeof(fsmng->handletable));
	memset(fsmng->dirhandletable,0,sizeof(fsmng->dirhandletable));

	fsmng->fp = floppy;
	fsmng->trackperdisk = 80;
	fsmng->sidepertrack = 2;
	fsmng->sectorpertrack = ctx->sectors_per_track;
	fsmng->sectorsize = ENS_BLOCK_SIZE;
	fsmng->internal = ctx;

	fsmng->hxcfe->hxc_printf(MSG_INFO_1,"ENSONIQFS : Ensoniq %s disk mounted (%d blocks, %d free)",
		ctx->family == ENS_FAMILY_EPS ? "EPS/EPS-16+/ASR" : ( ctx->family == ENS_FAMILY_VFX ? "VFX-SD/SD-1" : "TS" ),
		ctx->nb_blocks,count_free_blocks(ctx));

	return HXCFE_NOERROR;
}

int32_t ensoniq_umountImage(HXCFE_FSMNG * fsmng)
{
	ensfs_ctx * ctx;
	int i;

	ctx = get_ctx(fsmng);
	if(ctx)
	{
		// Flush and close all the remaining handles.
		for(i=0;i<ENS_MAX_HANDLES;i++)
		{
			if(fsmng->handletable[i])
				ensoniq_closeFile(fsmng, i + 1);

			if(fsmng->dirhandletable[i])
				ensoniq_closeDir(fsmng, i + 1);
		}

		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx->fat);
		free(ctx);
		fsmng->internal = 0;
	}

	return HXCFE_NOERROR;
}

int32_t ensoniq_getFreeSpace(HXCFE_FSMNG * fsmng)
{
	ensfs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return count_free_blocks(ctx) * ENS_BLOCK_SIZE;
}

int32_t ensoniq_getTotalSpace(HXCFE_FSMNG * fsmng)
{
	ensfs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return ( ctx->nb_blocks - system_blocks(ctx->nb_blocks, ctx->family) ) * ENS_BLOCK_SIZE;
}

int32_t ensoniq_openDir(HXCFE_FSMNG * fsmng, char * path)
{
	ensfs_ctx * ctx;
	ensfs_dir * dir;
	int32_t i,block;

	ctx = get_ctx(fsmng);
	if( !ctx || !path )
		return HXCFE_ACCESSERROR;

	if( !resolve_path(ctx, path, 1, &block, NULL, NULL) )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < ENS_MAX_HANDLES && fsmng->dirhandletable[i] )
	{
		i++;
	}

	if( i == ENS_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = calloc(1, sizeof(ensfs_dir));
	if(!dir)
		return HXCFE_ACCESSERROR;

	dir->block = block;
	if( !read_dir(ctx, block, dir->data) )
	{
		free(dir);
		return HXCFE_ACCESSERROR;
	}

	fsmng->dirhandletable[i] = dir;

	return i + 1;
}

int32_t ensoniq_readDir(HXCFE_FSMNG * fsmng,int32_t dirhandle,HXCFE_FSENTRY * dirent)
{
	ensfs_ctx * ctx;
	ensfs_dir * dir;
	uint8_t * e;

	ctx = get_ctx(fsmng);

	if( !ctx || !dirent || dirhandle <= 0 || dirhandle > ENS_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = (ensfs_dir *)fsmng->dirhandletable[dirhandle-1];
	if(!dir)
		return HXCFE_ACCESSERROR;

	while( dir->index < ENS_DIR_ENTRIES )
	{
		e = &dir->data[dir->index * ENS_ENTRY_SIZE];
		dir->index++;

		if( !entry_visible(e) )
			continue;

		memset(dirent, 0, sizeof(HXCFE_FSENTRY));
		entry_hostname(dir->data, dir->index - 1, dirent->entryname);

		if( e[ENS_E_TYPE] == ENS_TYPE_DIR )
		{
			dirent->isdir = 1;
			dirent->size = 0;
		}
		else
		{
			dirent->isdir = 0;
			dirent->size = EFE_HEADER_SIZE + ( get16(&e[ENS_E_SIZE]) * ENS_BLOCK_SIZE );
		}

		dirent->flags = 0;

		return HXCFE_VALIDFILE;
	}

	return HXCFE_NOERROR;
}

int32_t ensoniq_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle)
{
	if( dirhandle > 0 && dirhandle <= ENS_MAX_HANDLES )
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

static ensfs_file * get_file(HXCFE_FSMNG * fsmng, int32_t filehandle)
{
	if( !fsmng || filehandle <= 0 || filehandle > ENS_MAX_HANDLES )
		return NULL;

	return (ensfs_file *)fsmng->handletable[filehandle-1];
}

static int32_t alloc_file_handle(HXCFE_FSMNG * fsmng, char * filename, int write_mode)
{
	ensfs_ctx * ctx;
	ensfs_file * file;
	uint8_t dir[ENS_DIR_SIZE];
	const char * last;
	int32_t i,index,block;
	int len;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	if( !resolve_path(ctx, filename, 0, &block, &last, &len) || !last || !len )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < ENS_MAX_HANDLES && fsmng->handletable[i] )
	{
		i++;
	}

	if( i == ENS_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	file = calloc(1, sizeof(ensfs_file));
	if(!file)
		return HXCFE_ACCESSERROR;

	file->dir_block = block;
	file->write_mode = write_mode;

	if(!write_mode)
	{
		if( !read_dir(ctx, block, dir) )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}

		index = find_hostname(dir, last, len);
		if( index < 0 || dir[(index * ENS_ENTRY_SIZE) + ENS_E_TYPE] == ENS_TYPE_DIR ||
			!load_file(fsmng, ctx, &dir[index * ENS_ENTRY_SIZE], file) )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}

	fsmng->handletable[i] = file;

	return i + 1;
}

int32_t ensoniq_openFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 0);
}

int32_t ensoniq_createFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 1);
}

int32_t ensoniq_writeFile(HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	ensfs_ctx * ctx;
	ensfs_file * file;
	int32_t max_size,new_size;
	uint8_t * new_buffer;

	ctx = get_ctx(fsmng);
	file = get_file(fsmng, filehandle);

	if( !ctx || !file || !file->write_mode || !buffer || size < 0 )
		return HXCFE_ACCESSERROR;

	max_size = EFE_HEADER_SIZE + ( ctx->nb_blocks * ENS_BLOCK_SIZE );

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

int32_t ensoniq_readFile( HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	ensfs_file * file;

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

int32_t ensoniq_deleteFile(HXCFE_FSMNG * fsmng, char * filename)
{
	ensfs_ctx * ctx;
	uint8_t dir[ENS_DIR_SIZE];
	const char * last;
	int32_t block,index;
	int len;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	if( !resolve_path(ctx, filename, 0, &block, &last, &len) || !last || !read_dir(ctx, block, dir) )
		return HXCFE_ACCESSERROR;

	index = find_hostname(dir, last, len);
	if( index < 0 || dir[(index * ENS_ENTRY_SIZE) + ENS_E_TYPE] == ENS_TYPE_DIR )
		return HXCFE_ACCESSERROR;

	free_blocks(ctx, &dir[index * ENS_ENTRY_SIZE]);
	memset(&dir[index * ENS_ENTRY_SIZE], 0, ENS_ENTRY_SIZE);

	if( !write_dir(ctx, block, dir) || !write_sysarea(ctx) )
	{
		reload_sysarea(ctx);
		return HXCFE_ACCESSERROR;
	}

	return HXCFE_NOERROR;
}

int32_t ensoniq_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	ensfs_ctx * ctx;
	ensfs_file * file;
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

// EPS disks only : new sub directory.
int32_t ensoniq_createDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	ensfs_ctx * ctx;
	uint8_t dir[ENS_DIR_SIZE];
	uint8_t newdir[ENS_DIR_SIZE];
	uint8_t parent_name[12];
	const char * last;
	const char * p;
	uint8_t * e;
	int32_t block,index,first,contig,list[2],i;
	int len;
	char c;

	ctx = get_ctx(fsmng);
	if( !ctx || !foldername )
		return HXCFE_ACCESSERROR;

	if( ctx->family != ENS_FAMILY_EPS )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : VFX-SD/SD-1/TS disk : fixed sub directories !");
		return HXCFE_ACCESSERROR;
	}

	if( !resolve_path(ctx, foldername, 0, &block, &last, &len) || !last || len < 1 || !read_dir(ctx, block, dir) )
		return HXCFE_ACCESSERROR;

	if( find_hostname(dir, last, len) >= 0 )
		return HXCFE_ACCESSERROR;

	index = find_free_entry(ctx, dir, block);
	if( index < 0 )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Directory full !");
		return HXCFE_ACCESSERROR;
	}

	first = alloc_blocks(ctx, 2, &contig, list);
	if( first < 0 || contig != 2 )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Not enough space to create the directory !");
		reload_sysarea(ctx);
		return HXCFE_ACCESSERROR;
	}

	// Parent directory name (path element before the new directory name)
	memset(parent_name, ' ', 12);
	if( block != ENS_ROOT_BLOCK )
	{
		p = last;
		while( p > foldername && ( p[-1] == '/' || p[-1] == '\\' ) )
			p--;

		i = 0;
		while( p > foldername && p[-1] != '/' && p[-1] != '\\' )
		{
			p--;
			i++;
		}

		for(c=0;c<i && c<12;c++)
			parent_name[(int)c] = (uint8_t)to_upper(p[(int)c]);
	}

	// New directory : parent pointer + empty entries
	memset(newdir, 0, sizeof(newdir));
	newdir[ENS_DIR_SIZE - 2] = 'D';
	newdir[ENS_DIR_SIZE - 1] = 'R';

	e = &newdir[0];
	e[ENS_E_TYPE] = ENS_TYPE_PARENT;
	memcpy(&e[ENS_E_NAME], parent_name, 12);
	set16(&e[ENS_E_SIZE], 2);
	set16(&e[ENS_E_CONTIG], 2);
	set32(&e[ENS_E_START], block);

	// Entry in the parent directory
	e = &dir[index * ENS_ENTRY_SIZE];
	memset(e, 0, ENS_ENTRY_SIZE);
	e[ENS_E_TYPE] = ENS_TYPE_DIR;
	memset(&e[ENS_E_NAME], ' ', 12);
	for(i=0;i<len && i<12;i++)
	{
		c = to_upper(last[i]);
		if( (unsigned char)c < 0x20 || (unsigned char)c > 0x7E )
			c = '-';
		e[ENS_E_NAME + i] = (uint8_t)c;
	}
	set16(&e[ENS_E_SIZE], 2);
	set16(&e[ENS_E_CONTIG], 2);
	set32(&e[ENS_E_START], first);

	if( !write_dir(ctx, first, newdir) || !write_dir(ctx, block, dir) || !write_sysarea(ctx) )
	{
		reload_sysarea(ctx);
		return HXCFE_ACCESSERROR;
	}

	return HXCFE_NOERROR;
}

// EPS disks only : remove an empty sub directory.
int32_t ensoniq_removeDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	ensfs_ctx * ctx;
	uint8_t dir[ENS_DIR_SIZE];
	uint8_t subdir[ENS_DIR_SIZE];
	const char * last;
	uint8_t * e;
	int32_t block,index,i;
	int len;

	ctx = get_ctx(fsmng);
	if( !ctx || !foldername )
		return HXCFE_ACCESSERROR;

	if( ctx->family != ENS_FAMILY_EPS )
		return HXCFE_ACCESSERROR;

	while( strlen(foldername) && ( foldername[strlen(foldername) - 1] == '/' || foldername[strlen(foldername) - 1] == '\\' ) )
		foldername[strlen(foldername) - 1] = 0;

	if( !resolve_path(ctx, foldername, 0, &block, &last, &len) || !last || !read_dir(ctx, block, dir) )
		return HXCFE_ACCESSERROR;

	index = find_hostname(dir, last, len);
	if( index < 0 || dir[(index * ENS_ENTRY_SIZE) + ENS_E_TYPE] != ENS_TYPE_DIR )
		return HXCFE_ACCESSERROR;

	e = &dir[index * ENS_ENTRY_SIZE];

	if( !read_dir(ctx, (int32_t)get32(&e[ENS_E_START]), subdir) )
		return HXCFE_ACCESSERROR;

	for(i=0;i<ENS_DIR_ENTRIES;i++)
	{
		if( entry_visible(&subdir[i * ENS_ENTRY_SIZE]) )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Directory not empty !");
			return HXCFE_ACCESSERROR;
		}
	}

	free_blocks(ctx, e);
	memset(e, 0, ENS_ENTRY_SIZE);

	if( !write_dir(ctx, block, dir) || !write_sysarea(ctx) )
	{
		reload_sysarea(ctx);
		return HXCFE_ACCESSERROR;
	}

	return HXCFE_NOERROR;
}

int32_t ensoniq_ftell( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	ensfs_file * file;

	file = get_file(fsmng, filehandle);
	if(!file)
		return HXCFE_ACCESSERROR;

	return file->pos;
}

int32_t ensoniq_fseek( HXCFE_FSMNG * fsmng,int32_t filehandle,int32_t offset,int32_t origin)
{
	ensfs_file * file;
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

int ensoniq_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue)
{
	static const char fs_plug_id[] = "FS_ENSONIQ";
	static const char fs_plug_desc[] = "Ensoniq EPS/EPS-16+/ASR/VFX-SD/SD-1/TS";

	fs_plugins_ptr fs_plug_funcs=
	{
		.fsmng_init              = (fn_fsmng_init)            init_ensoniq,

		.fsmng_mountImage        = (fn_fsmng_mountImage)      ensoniq_mountImage,
		.fsmng_umountImage       = (fn_fsmng_umountImage)     ensoniq_umountImage,

		.fsmng_getFreeSpace      = (fn_fsmng_getFreeSpace)    ensoniq_getFreeSpace,
		.fsmng_getTotalSpace     = (fn_fsmng_getTotalSpace)   ensoniq_getTotalSpace,
		.fsmng_deleteFile        = (fn_fsmng_deleteFile)      ensoniq_deleteFile,

		.fsmng_openFile          = (fn_fsmng_openFile)        ensoniq_openFile,
		.fsmng_closeFile         = (fn_fsmng_closeFile)       ensoniq_closeFile,

		.fsmng_createFile        = (fn_fsmng_createFile)      ensoniq_createFile,
		.fsmng_writeFile         = (fn_fsmng_writeFile)       ensoniq_writeFile,
		.fsmng_readFile          = (fn_fsmng_readFile)        ensoniq_readFile,
		.fsmng_ftell             = (fn_fsmng_ftell)           ensoniq_ftell,
		.fsmng_fseek             = (fn_fsmng_fseek)           ensoniq_fseek,
		.fsmng_createDir         = (fn_fsmng_createDir)       ensoniq_createDir,
		.fsmng_removeDir         = (fn_fsmng_removeDir)       ensoniq_removeDir,
		.fsmng_openDir           = (fn_fsmng_openDir)         ensoniq_openDir,
		.fsmng_readDir           = (fn_fsmng_readDir)         ensoniq_readDir,
		.fsmng_closeDir          = (fn_fsmng_closeDir)        ensoniq_closeDir,

		.fsmng_getplugininfos    = (fn_fsmng_getplugininfos)  ensoniq_libGetPluginInfo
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
