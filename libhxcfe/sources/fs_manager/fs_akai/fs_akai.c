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
// File : fs_akai.c
// Contains: Akai S900 / S950 / S1000 samplers floppy file system manager
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// Akai samplers floppy disks : 80 tracks, 2 sides, 1024 bytes MFM sectors
// (IDs 1 to n) : 5 sectors per track (DD, 800KB) or 10 sectors per track
// (HD, 1.6MB). One 1024 bytes block per sector, blocks numbered in the
// track / side / sector order.
//
//  - Offset 0x000 : directory, 64 entries of 24 bytes.
//  - Offset 0x600 : block allocation table (FAT), 16 bits little endian per
//    block : 0x0000 free, else the next block of the file or the end of file
//    mark. Then (S1000) the volume label.
//  - The first blocks (4 for DD disks, 5 for HD disks) are the system area.
//
// S900 / S950 disks :
//  - Entry : name (10 ASCII characters, space padded), 6 bytes 0x00, type
//    ('S' sample, 'P' program, 'D' drum settings, 'O' overall settings, 'F'
//    operating system...), size (24 bits), first block (16 bits), 2 bytes 0x00.
//    Free entry : name byte 0 = 0x00.
//  - FAT : system blocks 0x0000, end of file 0x8000.
//
// S1000 disks :
//  - Entry : name (12 characters, Akai character set : 0-9, space, A-Z, '#',
//    '+', '-', '.'), 4 spaces, type ('s' sample, 'p' program...), size (24 bits),
//    first block (16 bits), OS version (16 bits). Free entry : type 0x00.
//  - FAT : system blocks 0x4000, end of file 0xC000.
//  - Volume label after the FAT : name (12 characters, Akai character set),
//    2 bytes 0x00, OS version.
//
// File system manager mapping :
//
//  - The files are shown as "NAME.T" (T : type letter, upper case). A type
//    which is not a letter is shown as 2 hexadecimal digits ("NAME.F3").
//  - The files contents are the raw Akai files.
//  - New files : type from the name extension, sample if none. Names are
//    converted to upper case.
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

#include "fs_akai.h"

#define AKAI_MAX_HANDLES        128

#define AKAI_FAT_OFFSET         0x600

#define AKAI_ENTRY_SIZE         24
#define AKAI_E_NAME             0
#define AKAI_E_TYPE             16
#define AKAI_E_SIZE             17
#define AKAI_E_START            20
#define AKAI_E_OSVER            22

#define AKAI_FAT_FREE           0x0000
#define S900_FAT_EOF            0x8000
#define S1000_FAT_SYS           0x4000
#define S1000_FAT_EOF           0xC000

static const char akai_charset[] = "0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ#+-.";

typedef struct akaifs_ctx_
{
	HXCFE_SECTORACCESS * ss;
	int32_t s1000;                 // 1 : S1000 format, 0 : S900 / S950 format
	int32_t sectors_per_track;     // 5 or 10
	int32_t nb_blocks;
	int32_t sys_blocks;
	uint8_t * sysarea;             // System area (directory + FAT + label)
}akaifs_ctx;

typedef struct akaifs_file_
{
	char name[AKAI_MAX_NAME_LEN + 1];  // Disk name (ASCII, upper case)
	int32_t type;
	int32_t write_mode;

	uint8_t * buffer;
	int32_t size;
	int32_t buffer_size;
	int32_t pos;
}akaifs_file;

typedef struct akaifs_dir_
{
	int32_t index;
}akaifs_dir;

///////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////

static akaifs_ctx * get_ctx(HXCFE_FSMNG * fsmng)
{
	if(!fsmng)
		return NULL;

	return (akaifs_ctx *)fsmng->internal;
}

static char to_upper(char c)
{
	if( c >= 'a' && c <= 'z' )
		return c - 'a' + 'A';

	return c;
}

static char to_lower(char c)
{
	if( c >= 'A' && c <= 'Z' )
		return c - 'A' + 'a';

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

// ASCII -> Akai S1000 character code (-1 : not available)
int akaifs_to_akai_char(char c)
{
	const char * p;

	c = to_upper(c);
	if( !c )
		return -1;

	p = strchr(akai_charset, c);
	if( !p )
		return -1;

	return (int)( p - akai_charset );
}

static char from_akai_char(uint8_t c)
{
	if( c < sizeof(akai_charset) - 1 )
		return akai_charset[c];

	return '_';
}

static uint32_t get16(uint8_t * p)
{
	return p[0] | ( p[1] << 8 );
}

static void set16(uint8_t * p, uint32_t v)
{
	p[0] = (uint8_t)( v & 0xFF );
	p[1] = (uint8_t)( ( v >> 8 ) & 0xFF );
}

static uint32_t get24(uint8_t * p)
{
	return p[0] | ( p[1] << 8 ) | ( p[2] << 16 );
}

static void set24(uint8_t * p, uint32_t v)
{
	p[0] = (uint8_t)( v & 0xFF );
	p[1] = (uint8_t)( ( v >> 8 ) & 0xFF );
	p[2] = (uint8_t)( ( v >> 16 ) & 0xFF );
}

// Number of system blocks : directory + FAT (+ S1000 label) rounded to blocks.
int32_t akaifs_system_blocks(int32_t nb_blocks)
{
	return ( AKAI_FAT_OFFSET + ( nb_blocks * 2 ) + 16 + ( AKAI_BLOCK_SIZE - 1 ) ) / AKAI_BLOCK_SIZE;
}

///////////////////////////////////////////////////////////////////////////////
// Blocks access
///////////////////////////////////////////////////////////////////////////////

static int access_block(akaifs_ctx * ctx, int32_t block, uint8_t * buffer, int write)
{
	int32_t fdcstatus,ret,track,side,sector;

	if( block < 0 || block >= ctx->nb_blocks )
		return 0;

	track = block / ( ctx->sectors_per_track * 2 );
	side = ( block / ctx->sectors_per_track ) & 1;
	sector = ( block % ctx->sectors_per_track ) + 1;

	fdcstatus = FDC_ACCESS_ERROR;

	if(write)
		ret = hxcfe_writeSectorData(ctx->ss, track, side, sector, 1, AKAI_BLOCK_SIZE, ISOIBM_MFM_ENCODING, buffer, &fdcstatus);
	else
		ret = hxcfe_readSectorData(ctx->ss, track, side, sector, 1, AKAI_BLOCK_SIZE, ISOIBM_MFM_ENCODING, buffer, &fdcstatus);

	return ( ret == 1 && fdcstatus == FDC_NOERROR );
}

static int write_sysarea(akaifs_ctx * ctx)
{
	int32_t i;

	for(i=0;i<ctx->sys_blocks;i++)
	{
		if( !access_block(ctx, i, &ctx->sysarea[i * AKAI_BLOCK_SIZE], 1) )
			return 0;
	}

	return 1;
}

static int reload_sysarea(akaifs_ctx * ctx)
{
	int32_t i;

	for(i=0;i<ctx->sys_blocks;i++)
	{
		if( !access_block(ctx, i, &ctx->sysarea[i * AKAI_BLOCK_SIZE], 0) )
			return 0;
	}

	return 1;
}

static uint32_t fat_get(akaifs_ctx * ctx, int32_t block)
{
	return get16(&ctx->sysarea[AKAI_FAT_OFFSET + ( block * 2 )]);
}

static void fat_set(akaifs_ctx * ctx, int32_t block, uint32_t val)
{
	set16(&ctx->sysarea[AKAI_FAT_OFFSET + ( block * 2 )], val);
}

static uint32_t eof_mark(akaifs_ctx * ctx)
{
	return ctx->s1000 ? S1000_FAT_EOF : S900_FAT_EOF;
}

static int32_t count_free_blocks(akaifs_ctx * ctx)
{
	int32_t i,cnt;

	cnt = 0;
	for(i=ctx->sys_blocks;i<ctx->nb_blocks;i++)
	{
		if( fat_get(ctx, i) == AKAI_FAT_FREE )
			cnt++;
	}

	return cnt;
}

static uint8_t * dir_entry(akaifs_ctx * ctx, int32_t index)
{
	return &ctx->sysarea[index * AKAI_ENTRY_SIZE];
}

static int entry_used(akaifs_ctx * ctx, uint8_t * entry)
{
	if( ctx->s1000 )
		return entry[AKAI_E_TYPE] != 0x00;

	return entry[AKAI_E_NAME] != 0x00;
}

///////////////////////////////////////////////////////////////////////////////
// Disk check / format
///////////////////////////////////////////////////////////////////////////////

// Check a disk system area. Returns 1 (S900/S950), 2 (S1000) or 0 (not an Akai disk).
int akaifs_check_sysarea(uint8_t * sysarea, int32_t nb_blocks)
{
	int32_t i,j,sys_blocks,s1000,start,size,b,count;
	uint32_t v,eof;
	uint8_t * e;
	char c;

	sys_blocks = akaifs_system_blocks(nb_blocks);

	// System blocks marks
	v = get16(&sysarea[AKAI_FAT_OFFSET]);
	if( v == S1000_FAT_SYS )
		s1000 = 1;
	else if( v == AKAI_FAT_FREE )
		s1000 = 0;
	else
		return 0;

	for(i=0;i<sys_blocks;i++)
	{
		if( get16(&sysarea[AKAI_FAT_OFFSET + ( i * 2 )]) != ( s1000 ? S1000_FAT_SYS : AKAI_FAT_FREE ) )
			return 0;
	}

	eof = s1000 ? S1000_FAT_EOF : S900_FAT_EOF;

	// FAT values
	for(i=sys_blocks;i<nb_blocks;i++)
	{
		v = get16(&sysarea[AKAI_FAT_OFFSET + ( i * 2 )]);
		if( v != AKAI_FAT_FREE && v != eof && ( v < (uint32_t)sys_blocks || v >= (uint32_t)nb_blocks ) )
			return 0;
	}

	// Directory entries : valid names and blocks chains.
	for(i=0;i<AKAI_MAX_FILES;i++)
	{
		e = &sysarea[i * AKAI_ENTRY_SIZE];

		if( s1000 ? !e[AKAI_E_TYPE] : !e[AKAI_E_NAME] )
			continue;

		for(j=0;j<( s1000 ? 12 : 10 );j++)
		{
			c = (char)e[AKAI_E_NAME + j];
			if( s1000 ? ( (uint8_t)c >= sizeof(akai_charset) - 1 ) : ( (uint8_t)c < 0x20 || (uint8_t)c > 0x7E ) )
				return 0;
		}

		start = get16(&e[AKAI_E_START]);
		size = get24(&e[AKAI_E_SIZE]);

		if( start < sys_blocks || start >= nb_blocks )
			return 0;

		b = start;
		count = 0;
		while( count <= nb_blocks )
		{
			count++;
			v = get16(&sysarea[AKAI_FAT_OFFSET + ( b * 2 )]);
			if( v == eof )
				break;

			if( v < (uint32_t)sys_blocks || v >= (uint32_t)nb_blocks )
				return 0;

			b = v;
		}

		if( count > nb_blocks || count * AKAI_BLOCK_SIZE < size )
			return 0;
	}

	return s1000 ? 2 : 1;
}

// Format a blank Akai disk (image : nb_blocks blocks of 1024 bytes).
// label : S1000 volume label (NULL : "NOT NAMED").
int akaifs_format(uint8_t * image, int32_t nb_blocks, int s1000, const char * label)
{
	int32_t i,j,sys_blocks,c;
	uint8_t * e;
	uint8_t * l;
	const char * name;

	if( !image || ( nb_blocks != 800 && nb_blocks != 1600 ) )
		return 0;

	memset(image, 0, nb_blocks * AKAI_BLOCK_SIZE);

	if( !s1000 )
		return 1;   // S900 / S950 : blank disk all zeros.

	sys_blocks = akaifs_system_blocks(nb_blocks);

	// Empty directory entries
	for(i=0;i<AKAI_MAX_FILES;i++)
	{
		e = &image[i * AKAI_ENTRY_SIZE];
		memset(&e[AKAI_E_NAME], 10, 12);         // Akai spaces
		memset(&e[12], ' ', 4);
		set16(&e[AKAI_E_OSVER], AKAI_S1000_DEFAULT_OSVER);
	}

	for(i=0;i<sys_blocks;i++)
		set16(&image[AKAI_FAT_OFFSET + ( i * 2 )], S1000_FAT_SYS);

	// Volume label
	l = &image[AKAI_FAT_OFFSET + ( nb_blocks * 2 )];
	name = ( label && *label ) ? label : "NOT NAMED";
	j = 0;
	for(i=0;i<12;i++)
	{
		c = 10;
		while( name[j] )
		{
			c = akaifs_to_akai_char(name[j++]);
			if( c >= 0 )
				break;
			c = 10;
		}
		l[i] = (uint8_t)c;
	}
	l[12] = 0x00;
	l[13] = 0x00;
	set16(&l[14], AKAI_S1000_DEFAULT_OSVER);

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Names
///////////////////////////////////////////////////////////////////////////////

// Entry -> disk name (ASCII, trailing spaces removed)
static void entry_name(akaifs_ctx * ctx, uint8_t * entry, char * name)
{
	int i,len;
	char c;

	len = ctx->s1000 ? 12 : 10;

	for(i=0;i<len;i++)
	{
		if( ctx->s1000 )
			c = from_akai_char(entry[AKAI_E_NAME + i]);
		else
			c = (char)entry[AKAI_E_NAME + i];

		if( (unsigned char)c < 0x20 || (unsigned char)c > 0x7E || c == '/' || c == '\\' )
			c = '_';

		name[i] = c;
	}

	while( len && name[len - 1] == ' ' )
		len--;

	name[len] = 0;
}

// Entry -> host name "NAME.T"
static void format_name(akaifs_ctx * ctx, uint8_t * entry, char * outname)
{
	uint8_t type;
	int len;

	entry_name(ctx, entry, outname);
	len = (int)strlen(outname);

	type = entry[AKAI_E_TYPE];

	if( ( type >= 'A' && type <= 'Z' ) || ( type >= 'a' && type <= 'z' ) )
		sprintf(&outname[len], ".%c", to_upper((char)type));
	else
		sprintf(&outname[len], ".%.2X", type);
}

// Host name -> disk name + type. type_found : extension present.
static int parse_name(akaifs_ctx * ctx, const char * filename, char * name, int32_t * type, int * type_found)
{
	const char * dot;
	int i,len,extlen;

	while( *filename == '/' || *filename == '\\' )
		filename++;

	if( strchr(filename, '/') || strchr(filename, '\\') )
		return 0;

	len = (int)strlen(filename);
	*type_found = 0;
	*type = ctx->s1000 ? 's' : 'S';

	dot = strrchr(filename, '.');
	if( dot )
	{
		extlen = (int)strlen(dot + 1);

		if( extlen == 1 && ( ( dot[1] >= 'A' && dot[1] <= 'Z' ) || ( dot[1] >= 'a' && dot[1] <= 'z' ) ) )
		{
			*type = ctx->s1000 ? to_lower(dot[1]) : to_upper(dot[1]);
			*type_found = 1;
			len = (int)( dot - filename );
		}
		else if( extlen == 2 && hexval(dot[1]) >= 0 && hexval(dot[2]) >= 0 )
		{
			*type = ( hexval(dot[1]) << 4 ) | hexval(dot[2]);
			*type_found = 1;
			len = (int)( dot - filename );
		}
	}

	while( len && filename[len - 1] == ' ' )
		len--;

	if( len < 1 || len > ( ctx->s1000 ? 12 : 10 ) || !*type )
		return 0;

	for(i=0;i<len;i++)
	{
		name[i] = to_upper(filename[i]);

		if( ctx->s1000 )
		{
			if( akaifs_to_akai_char(name[i]) < 0 )
				return 0;
		}
		else
		{
			if( (unsigned char)name[i] < 0x20 || (unsigned char)name[i] > 0x7E )
				return 0;
		}
	}

	name[len] = 0;

	return 1;
}

// Find a file by name (+ type if given). Returns the entry index or -1.
static int32_t find_entry(akaifs_ctx * ctx, const char * name, int32_t type, int type_found)
{
	char ename[AKAI_MAX_NAME_LEN + 1];
	uint8_t * e;
	int32_t i,j;

	for(i=0;i<AKAI_MAX_FILES;i++)
	{
		e = dir_entry(ctx, i);
		if( !entry_used(ctx, e) )
			continue;

		entry_name(ctx, e, ename);

		if( strlen(ename) != strlen(name) )
			continue;

		for(j=0;ename[j] && to_upper(ename[j]) == to_upper(name[j]);j++);
		if( ename[j] )
			continue;

		if( type_found && to_upper((char)e[AKAI_E_TYPE]) != to_upper((char)type) )
			continue;

		return i;
	}

	return -1;
}

static int32_t find_free_entry(akaifs_ctx * ctx)
{
	int32_t i;

	for(i=0;i<AKAI_MAX_FILES;i++)
	{
		if( !entry_used(ctx, dir_entry(ctx, i)) )
			return i;
	}

	return -1;
}

///////////////////////////////////////////////////////////////////////////////
// Files
///////////////////////////////////////////////////////////////////////////////

static int load_file(HXCFE_FSMNG * fsmng, akaifs_ctx * ctx, uint8_t * entry, akaifs_file * file)
{
	uint8_t block[AKAI_BLOCK_SIZE];
	int32_t size,b,offset,chunk,count;
	uint32_t next;

	size = get24(&entry[AKAI_E_SIZE]);

	file->size = size;
	file->buffer_size = size;
	file->buffer = NULL;

	if(!size)
		return 1;

	file->buffer = malloc(size);
	if(!file->buffer)
		return 0;

	b = get16(&entry[AKAI_E_START]);
	offset = 0;
	count = 0;

	while( offset < size )
	{
		if( b < ctx->sys_blocks || b >= ctx->nb_blocks || count > ctx->nb_blocks || !access_block(ctx, b, block, 0) )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"AKAIFS : File read error (block %d) !",b);
			free(file->buffer);
			file->buffer = NULL;
			return 0;
		}

		chunk = size - offset;
		if( chunk > AKAI_BLOCK_SIZE )
			chunk = AKAI_BLOCK_SIZE;

		memcpy(&file->buffer[offset], block, chunk);
		offset += chunk;
		count++;

		next = fat_get(ctx, b);
		if( next == eof_mark(ctx) )
			break;

		b = next;
	}

	if( offset < size )
	{
		fsmng->hxcfe->hxc_printf(MSG_WARNING,"AKAIFS : Short blocks chain (%d / %d bytes) !",offset,size);
		file->size = offset;
	}

	return 1;
}

// Delete a file : blocks freed, entry cleared.
static void delete_entry(akaifs_ctx * ctx, int32_t index)
{
	uint8_t * e;
	int32_t b,count;
	uint32_t next;

	e = dir_entry(ctx, index);

	b = get16(&e[AKAI_E_START]);
	count = 0;
	while( b >= ctx->sys_blocks && b < ctx->nb_blocks && count <= ctx->nb_blocks )
	{
		next = fat_get(ctx, b);
		if( next == AKAI_FAT_FREE )
			break;

		fat_set(ctx, b, AKAI_FAT_FREE);

		if( next == eof_mark(ctx) )
			break;

		b = next;
		count++;
	}

	if( ctx->s1000 )
	{
		memset(&e[AKAI_E_NAME], 10, 12);
		memset(&e[12], ' ', 4);
		e[AKAI_E_TYPE] = 0x00;
		set24(&e[AKAI_E_SIZE], 0);
		set16(&e[AKAI_E_START], 0);
	}
	else
	{
		memset(e, 0, AKAI_ENTRY_SIZE);
	}
}

static int store_file(HXCFE_FSMNG * fsmng, akaifs_ctx * ctx, akaifs_file * file)
{
	uint8_t block[AKAI_BLOCK_SIZE];
	uint8_t * e;
	int32_t nb,i,b,prev,index,chunk,first,osver;

	nb = ( file->size + ( AKAI_BLOCK_SIZE - 1 ) ) / AKAI_BLOCK_SIZE;
	if( !nb )
		nb = 1;

	if( file->size > 0xFFFFFF || nb > count_free_blocks(ctx) )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"AKAIFS : Not enough space to store the file !");
		return 0;
	}

	index = find_free_entry(ctx);
	if( index < 0 )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"AKAIFS : Directory full (%d files) !",AKAI_MAX_FILES);
		return 0;
	}

	first = -1;
	prev = -1;
	b = ctx->sys_blocks;

	for(i=0;i<nb;i++)
	{
		while( b < ctx->nb_blocks && fat_get(ctx, b) != AKAI_FAT_FREE )
			b++;

		if( b >= ctx->nb_blocks )
			goto write_error;

		memset(block, 0, sizeof(block));
		chunk = file->size - ( i * AKAI_BLOCK_SIZE );
		if( chunk > AKAI_BLOCK_SIZE )
			chunk = AKAI_BLOCK_SIZE;

		if( chunk > 0 )
			memcpy(block, &file->buffer[i * AKAI_BLOCK_SIZE], chunk);

		if( !access_block(ctx, b, block, 1) )
			goto write_error;

		if( prev >= 0 )
			fat_set(ctx, prev, b);
		else
			first = b;

		fat_set(ctx, b, eof_mark(ctx));
		prev = b;
		b++;
	}

	e = dir_entry(ctx, index);
	memset(e, 0, AKAI_ENTRY_SIZE);

	if( ctx->s1000 )
	{
		memset(&e[AKAI_E_NAME], 10, 12);
		for(i=0;i<(int32_t)strlen(file->name) && i<12;i++)
			e[AKAI_E_NAME + i] = (uint8_t)akaifs_to_akai_char(file->name[i]);

		memset(&e[12], ' ', 4);

		// OS version : from the volume label
		osver = get16(&ctx->sysarea[AKAI_FAT_OFFSET + ( ctx->nb_blocks * 2 ) + 14]);
		if( !osver )
			osver = AKAI_S1000_DEFAULT_OSVER;

		set16(&e[AKAI_E_OSVER], osver);
	}
	else
	{
		memset(&e[AKAI_E_NAME], ' ', 10);
		memcpy(&e[AKAI_E_NAME], file->name, strlen(file->name));
	}

	e[AKAI_E_TYPE] = (uint8_t)file->type;
	set24(&e[AKAI_E_SIZE], file->size);
	set16(&e[AKAI_E_START], first);

	if( !write_sysarea(ctx) )
		goto write_error;

	return 1;

write_error:
	fsmng->hxcfe->hxc_printf(MSG_ERROR,"AKAIFS : Write error !");
	reload_sysarea(ctx);
	return 0;
}

///////////////////////////////////////////////////////////////////////////////
// File system manager interface
///////////////////////////////////////////////////////////////////////////////

void init_akai(HXCFE_FSMNG * fsmng)
{
}

int32_t akai_umountImage(HXCFE_FSMNG * fsmng);
int32_t akai_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle);
int32_t akai_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle);

int32_t akai_mountImage(HXCFE_FSMNG * fsmng, HXCFE_FLOPPY *floppy)
{
	akaifs_ctx * ctx;
	HXCFE_SECTCFG ** sca;
	int32_t nb,i,size_ok,ret;

	if(!floppy || !fsmng)
		return HXCFE_BADPARAMETER;

	if(fsmng->internal)
		akai_umountImage(fsmng);

	if( floppy->floppyNumberOfTrack < 80 || floppy->floppyNumberOfSide != 2 )
		return HXCFE_INTERNALERROR;

	ctx = calloc(1, sizeof(akaifs_ctx));
	if(!ctx)
		return HXCFE_INTERNALERROR;

	ctx->ss = hxcfe_initSectorAccess(fsmng->hxcfe, floppy);
	if(!ctx->ss)
	{
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	hxcfe_setSectorAccessFlags(ctx->ss, SECTORACCESS_IGNORE_SIDE_ID);

	// 5 or 10 x 1024 bytes MFM sectors on the track 0 (no error message for the other disks)
	nb = 0;
	size_ok = 1;
	sca = hxcfe_getAllTrackSectors(ctx->ss, 0, 0, ISOIBM_MFM_ENCODING, &nb);
	if(sca)
	{
		for(i=0;i<nb;i++)
		{
			if( hxcfe_getSectorConfigSectorSize(fsmng->hxcfe, sca[i]) != AKAI_BLOCK_SIZE ||
				hxcfe_getSectorConfigSectorID(fsmng->hxcfe, sca[i]) < 1 ||
				hxcfe_getSectorConfigSectorID(fsmng->hxcfe, sca[i]) > 10 )
				size_ok = 0;

			hxcfe_freeSectorConfig(ctx->ss, sca[i]);
		}

		free(sca);
	}

	if( !size_ok || ( nb != 5 && nb != 10 ) )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"AKAIFS : Not an Akai disk geometry");
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	ctx->sectors_per_track = nb;
	ctx->nb_blocks = 80 * 2 * nb;
	ctx->sys_blocks = akaifs_system_blocks(ctx->nb_blocks);

	ctx->sysarea = calloc(ctx->sys_blocks, AKAI_BLOCK_SIZE);
	if( !ctx->sysarea )
	{
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	ret = 0;
	if( reload_sysarea(ctx) )
		ret = akaifs_check_sysarea(ctx->sysarea, ctx->nb_blocks);

	if( !ret )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"AKAIFS : No Akai file system found");
		free(ctx->sysarea);
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	ctx->s1000 = ( ret == 2 );

	// The handle tables are shared with the other file systems managers
	// (and may have been filled by a previous mount attempt) : reset them.
	memset(fsmng->handletable,0,sizeof(fsmng->handletable));
	memset(fsmng->dirhandletable,0,sizeof(fsmng->dirhandletable));

	fsmng->fp = floppy;
	fsmng->trackperdisk = 80;
	fsmng->sidepertrack = 2;
	fsmng->sectorpertrack = ctx->sectors_per_track;
	fsmng->sectorsize = AKAI_BLOCK_SIZE;
	fsmng->internal = ctx;

	fsmng->hxcfe->hxc_printf(MSG_INFO_1,"AKAIFS : Akai %s disk mounted (%d blocks, %d free)",ctx->s1000 ? "S1000" : "S900/S950",ctx->nb_blocks,count_free_blocks(ctx));

	return HXCFE_NOERROR;
}

int32_t akai_umountImage(HXCFE_FSMNG * fsmng)
{
	akaifs_ctx * ctx;
	int i;

	ctx = get_ctx(fsmng);
	if(ctx)
	{
		// Flush and close all the remaining handles.
		for(i=0;i<AKAI_MAX_HANDLES;i++)
		{
			if(fsmng->handletable[i])
				akai_closeFile(fsmng, i + 1);

			if(fsmng->dirhandletable[i])
				akai_closeDir(fsmng, i + 1);
		}

		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx->sysarea);
		free(ctx);
		fsmng->internal = 0;
	}

	return HXCFE_NOERROR;
}

int32_t akai_getFreeSpace(HXCFE_FSMNG * fsmng)
{
	akaifs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return count_free_blocks(ctx) * AKAI_BLOCK_SIZE;
}

int32_t akai_getTotalSpace(HXCFE_FSMNG * fsmng)
{
	akaifs_ctx * ctx;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	return ( ctx->nb_blocks - ctx->sys_blocks ) * AKAI_BLOCK_SIZE;
}

int32_t akai_openDir(HXCFE_FSMNG * fsmng, char * path)
{
	akaifs_ctx * ctx;
	akaifs_dir * dir;
	int32_t i;

	ctx = get_ctx(fsmng);
	if( !ctx || !path )
		return HXCFE_ACCESSERROR;

	// Root only
	while( *path == '/' || *path == '\\' )
		path++;

	if( *path )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < AKAI_MAX_HANDLES && fsmng->dirhandletable[i] )
	{
		i++;
	}

	if( i == AKAI_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = calloc(1, sizeof(akaifs_dir));
	if(!dir)
		return HXCFE_ACCESSERROR;

	fsmng->dirhandletable[i] = dir;

	return i + 1;
}

int32_t akai_readDir(HXCFE_FSMNG * fsmng,int32_t dirhandle,HXCFE_FSENTRY * dirent)
{
	akaifs_ctx * ctx;
	akaifs_dir * dir;
	uint8_t * e;

	ctx = get_ctx(fsmng);

	if( !ctx || !dirent || dirhandle <= 0 || dirhandle > AKAI_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = (akaifs_dir *)fsmng->dirhandletable[dirhandle-1];
	if(!dir)
		return HXCFE_ACCESSERROR;

	while( dir->index < AKAI_MAX_FILES )
	{
		e = dir_entry(ctx, dir->index);
		dir->index++;

		if( !entry_used(ctx, e) )
			continue;

		memset(dirent, 0, sizeof(HXCFE_FSENTRY));
		format_name(ctx, e, dirent->entryname);
		dirent->size = get24(&e[AKAI_E_SIZE]);
		dirent->isdir = 0;
		dirent->flags = 0;

		return HXCFE_VALIDFILE;
	}

	return HXCFE_NOERROR;
}

int32_t akai_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle)
{
	if( dirhandle > 0 && dirhandle <= AKAI_MAX_HANDLES )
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

static akaifs_file * get_file(HXCFE_FSMNG * fsmng, int32_t filehandle)
{
	if( !fsmng || filehandle <= 0 || filehandle > AKAI_MAX_HANDLES )
		return NULL;

	return (akaifs_file *)fsmng->handletable[filehandle-1];
}

static int32_t alloc_file_handle(HXCFE_FSMNG * fsmng, char * filename, int write_mode)
{
	akaifs_ctx * ctx;
	akaifs_file * file;
	int32_t i,index,type;
	int type_found;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < AKAI_MAX_HANDLES && fsmng->handletable[i] )
	{
		i++;
	}

	if( i == AKAI_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	file = calloc(1, sizeof(akaifs_file));
	if(!file)
		return HXCFE_ACCESSERROR;

	if( !parse_name(ctx, filename, file->name, &type, &type_found) )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"AKAIFS : Invalid file name : %s",filename);
		free(file);
		return HXCFE_ACCESSERROR;
	}

	file->type = type;
	file->write_mode = write_mode;

	index = find_entry(ctx, file->name, type, type_found);

	if(!write_mode)
	{
		if( index < 0 || !load_file(fsmng, ctx, dir_entry(ctx, index), file) )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}
	else
	{
		if( index >= 0 )
		{
			// Replace an existing file : keep its type if no extension given.
			if( !type_found )
				file->type = dir_entry(ctx, index)[AKAI_E_TYPE];

			delete_entry(ctx, index);

			if( !write_sysarea(ctx) )
			{
				reload_sysarea(ctx);
				free(file);
				return HXCFE_ACCESSERROR;
			}
		}

		if( find_free_entry(ctx) < 0 )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"AKAIFS : Directory full (%d files) !",AKAI_MAX_FILES);
			free(file);
			return HXCFE_ACCESSERROR;
		}
	}

	fsmng->handletable[i] = file;

	return i + 1;
}

int32_t akai_openFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 0);
}

int32_t akai_createFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 1);
}

int32_t akai_writeFile(HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	akaifs_ctx * ctx;
	akaifs_file * file;
	int32_t max_size,new_size;
	uint8_t * new_buffer;

	ctx = get_ctx(fsmng);
	file = get_file(fsmng, filehandle);

	if( !ctx || !file || !file->write_mode || !buffer || size < 0 )
		return HXCFE_ACCESSERROR;

	max_size = count_free_blocks(ctx) * AKAI_BLOCK_SIZE;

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

int32_t akai_readFile( HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	akaifs_file * file;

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

int32_t akai_deleteFile(HXCFE_FSMNG * fsmng, char * filename)
{
	akaifs_ctx * ctx;
	char name[AKAI_MAX_NAME_LEN + 1];
	int32_t type,index;
	int type_found;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	if( !parse_name(ctx, filename, name, &type, &type_found) )
		return HXCFE_ACCESSERROR;

	index = find_entry(ctx, name, type, type_found);
	if( index < 0 )
		return HXCFE_ACCESSERROR;

	delete_entry(ctx, index);

	if( !write_sysarea(ctx) )
	{
		reload_sysarea(ctx);
		return HXCFE_ACCESSERROR;
	}

	return HXCFE_NOERROR;
}

int32_t akai_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	akaifs_ctx * ctx;
	akaifs_file * file;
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

int32_t akai_createDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	return HXCFE_ACCESSERROR;
}

int32_t akai_removeDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	return HXCFE_ACCESSERROR;
}

int32_t akai_ftell( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	akaifs_file * file;

	file = get_file(fsmng, filehandle);
	if(!file)
		return HXCFE_ACCESSERROR;

	return file->pos;
}

int32_t akai_fseek( HXCFE_FSMNG * fsmng,int32_t filehandle,int32_t offset,int32_t origin)
{
	akaifs_file * file;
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

int akai_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue)
{
	static const char fs_plug_id[] = "FS_AKAI";
	static const char fs_plug_desc[] = "Akai S900/S950/S1000 samplers";

	fs_plugins_ptr fs_plug_funcs=
	{
		.fsmng_init              = (fn_fsmng_init)            init_akai,

		.fsmng_mountImage        = (fn_fsmng_mountImage)      akai_mountImage,
		.fsmng_umountImage       = (fn_fsmng_umountImage)     akai_umountImage,

		.fsmng_getFreeSpace      = (fn_fsmng_getFreeSpace)    akai_getFreeSpace,
		.fsmng_getTotalSpace     = (fn_fsmng_getTotalSpace)   akai_getTotalSpace,
		.fsmng_deleteFile        = (fn_fsmng_deleteFile)      akai_deleteFile,

		.fsmng_openFile          = (fn_fsmng_openFile)        akai_openFile,
		.fsmng_closeFile         = (fn_fsmng_closeFile)       akai_closeFile,

		.fsmng_createFile        = (fn_fsmng_createFile)      akai_createFile,
		.fsmng_writeFile         = (fn_fsmng_writeFile)       akai_writeFile,
		.fsmng_readFile          = (fn_fsmng_readFile)        akai_readFile,
		.fsmng_ftell             = (fn_fsmng_ftell)           akai_ftell,
		.fsmng_fseek             = (fn_fsmng_fseek)           akai_fseek,
		.fsmng_createDir         = (fn_fsmng_createDir)       akai_createDir,
		.fsmng_removeDir         = (fn_fsmng_removeDir)       akai_removeDir,
		.fsmng_openDir           = (fn_fsmng_openDir)         akai_openDir,
		.fsmng_readDir           = (fn_fsmng_readDir)         akai_readDir,
		.fsmng_closeDir          = (fn_fsmng_closeDir)        akai_closeDir,

		.fsmng_getplugininfos    = (fn_fsmng_getplugininfos)  akai_libGetPluginInfo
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
