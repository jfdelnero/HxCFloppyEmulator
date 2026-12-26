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
// File : fs_cpm.c
// Contains: CP/M File system manager functions (libcpmfs based)
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// The CP/M file system is handled by libcpmfs (thirdpartylibs/libcpmfs).
//
// CP/M disks have no signature. If CPMFS_PROBE is set, the disk parameters
// are probed (see cpmfs_probe.c). If the probing fails (empty disk...) or if
// CPMFS_PROBE is 0, they are taken from the CPMFS_* variables (init.script) :
//
//  CPMFS_PROBE                : 1 : probe the disk parameters, 0 : don't.
//  CPMFS_CYLINDERS            : Cylinders (physical, skipped ones included).
//  CPMFS_HEADS                : Heads.
//  CPMFS_SECTOR_COUNT         : Sectors per track.
//  CPMFS_SECTOR_SIZE          : Sector size (bytes).
//  CPMFS_BLOCK_SIZE           : CP/M block size (1024 to 16384 bytes).
//  CPMFS_MAX_DIR_ENTRIES      : Directory entries.
//  CPMFS_BOOT_CYLINDERS       : Reserved (system) tracks, counted in the disk
//                               fill order (libcpmfs boot_cylinders).
//  CPMFS_SKIP_FIRST_CYLINDERS : Physical cylinders (all heads) before the CP/M
//                               area, hidden to libcpmfs.
//  CPMFS_FILL_ORDER           : 0 : cylinder by cylinder (CHS),
//                               1 : side by side (HCS).
//  CPMFS_SKEW_FACTOR          : Skew factor (0 : none).
//  CPMFS_SKEW_TABLE           : Skew table ("1,6,2,7,...", logical sector
//                               number at each physical position, empty : none).
//                               CPMFS_SKEW_FACTOR and CPMFS_SKEW_TABLE are
//                               mutually exclusive.
//  CPMFS_SECTOR_ORDER         : 0 : sectors addressed by their position on the
//                               track (from the index), as in libcpmfs,
//                               1 : sectors addressed by their ID order
//                               (the skew table then applies on this order).
//
// The sides IDs are ignored.
//
// CP/M user areas 1 to 15 are shown as "USERx" folders, the user 0 files are
// at the root. The file sizes are multiples of 128 bytes (CP/M records). The
// files are read up to their directory size (libcpmfs can return more data
// for some multi extents files).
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

#include "thirdpartylibs/libcpmfs/include/libcpmfs.h"

#include "fs_cpm.h"
#include "cpmfs_probe.h"

#define CPM_MAX_HANDLES     128
#define CPM_MAX_USER        15

typedef struct cpm_dir_file_
{
	char name[16];
	int32_t user;
	uint32_t size;
}cpm_dir_file;

typedef struct cpmfs_ctx_
{
	HXCFE * hxcfe;
	HXCFE_SECTORACCESS * ss;
	HXCFE_FLOPPY * floppy;

	struct cpm_fs_attr attr;
	uint32_t skew_table[CPMFS_MAX_SECTORS];
	int32_t skip_cylinders;
	int32_t sector_order;

	struct cpm_fs * fs;

	// Track cache : sectors in physical order
	int32_t cache_cyl;
	int32_t cache_head;
	int32_t cache_encoding;
	int32_t cache_count;
	HXCFE_SECTCFG ** cache;

	// Directory snapshot
	cpm_dir_file * files;
	int32_t nb_files;
}cpmfs_ctx;

typedef struct cpmfs_file_
{
	char name[16];
	int32_t user;
	int32_t write_mode;

	uint8_t * buffer;
	int32_t size;
	int32_t buffer_size;
	int32_t pos;
}cpmfs_file;

typedef struct cpmfs_dir_
{
	int32_t user;
	int32_t is_root;
	int32_t index;
	int32_t user_index;
}cpmfs_dir;

///////////////////////////////////////////////////////////////////////////////
// Configuration
///////////////////////////////////////////////////////////////////////////////

// Read the CPMFS_* variables. Returns 0 if the configuration is invalid.
// attr->cylinders : CP/M cylinders (skipped cylinders excluded).
int cpmfs_get_config(HXCFE * hxcfe, struct cpm_fs_attr * attr, uint32_t * skew_table, int32_t * skip_cylinders)
{
	char * str;
	char * end;
	uint32_t i;
	long value;

	memset(attr, 0, sizeof(struct cpm_fs_attr));

	attr->cylinders       = hxcfe_getEnvVarValue(hxcfe, "CPMFS_CYLINDERS");
	attr->heads           = hxcfe_getEnvVarValue(hxcfe, "CPMFS_HEADS");
	attr->sector_count    = hxcfe_getEnvVarValue(hxcfe, "CPMFS_SECTOR_COUNT");
	attr->sector_size     = hxcfe_getEnvVarValue(hxcfe, "CPMFS_SECTOR_SIZE");
	attr->block_size      = hxcfe_getEnvVarValue(hxcfe, "CPMFS_BLOCK_SIZE");
	attr->max_dir_entries = hxcfe_getEnvVarValue(hxcfe, "CPMFS_MAX_DIR_ENTRIES");
	attr->boot_cylinders  = hxcfe_getEnvVarValue(hxcfe, "CPMFS_BOOT_CYLINDERS");
	attr->fill_order      = hxcfe_getEnvVarValue(hxcfe, "CPMFS_FILL_ORDER");
	attr->skew_factor     = hxcfe_getEnvVarValue(hxcfe, "CPMFS_SKEW_FACTOR");
	*skip_cylinders       = hxcfe_getEnvVarValue(hxcfe, "CPMFS_SKIP_FIRST_CYLINDERS");

	if( !attr->cylinders || attr->cylinders > 255 || !attr->heads || attr->heads > 2 ||
		!attr->sector_count || attr->sector_count > CPMFS_MAX_SECTORS ||
		!attr->sector_size || attr->sector_size > 8192 || !attr->block_size || !attr->max_dir_entries ||
		*skip_cylinders < 0 || (uint32_t)*skip_cylinders >= attr->cylinders || attr->fill_order > CPM_FILL_HCS )
	{
		hxcfe->hxc_printf(MSG_DEBUG,"CPMFS : Invalid CPMFS_* configuration");
		return 0;
	}

	// libcpmfs only sees the cylinders after the skipped ones.
	attr->cylinders -= *skip_cylinders;

	str = hxcfe_getEnvVar(hxcfe, "CPMFS_SKEW_TABLE", NULL);
	if( str && strlen(str) )
	{
		if( attr->skew_factor )
		{
			hxcfe->hxc_printf(MSG_ERROR,"CPMFS : CPMFS_SKEW_FACTOR and CPMFS_SKEW_TABLE can't be both set !");
			return 0;
		}

		for(i=0;i<attr->sector_count;i++)
		{
			while( *str == ' ' || *str == ',' )
				str++;

			value = strtol(str, &end, 0);
			if( end == str || value < 1 || value > (long)attr->sector_count )
			{
				hxcfe->hxc_printf(MSG_ERROR,"CPMFS : Bad CPMFS_SKEW_TABLE (%d values from 1 to %d expected) !",attr->sector_count,attr->sector_count);
				return 0;
			}

			skew_table[i] = (uint32_t)value;
			str = end;
		}

		attr->skew_table = skew_table;
	}

	return 1;
}

///////////////////////////////////////////////////////////////////////////////
// Sector access callbacks (libcpmfs)
///////////////////////////////////////////////////////////////////////////////

static void free_track_cache(cpmfs_ctx * ctx)
{
	int32_t i;

	if( ctx->cache )
	{
		for(i=0;i<ctx->cache_count;i++)
			hxcfe_freeSectorConfig(ctx->ss, ctx->cache[i]);

		free(ctx->cache);
	}

	ctx->cache = NULL;
	ctx->cache_count = 0;
	ctx->cache_cyl = -1;
	ctx->cache_head = -1;
}

// Sort the cached track sectors by ID.
static void sort_track_by_id(cpmfs_ctx * ctx)
{
	int32_t i,j;
	HXCFE_SECTCFG * tmp;

	for(i=1;i<ctx->cache_count;i++)
	{
		tmp = ctx->cache[i];
		j = i - 1;
		while( j >= 0 && hxcfe_getSectorConfigSectorID(ctx->hxcfe, ctx->cache[j]) > hxcfe_getSectorConfigSectorID(ctx->hxcfe, tmp) )
		{
			ctx->cache[j+1] = ctx->cache[j];
			j--;
		}
		ctx->cache[j+1] = tmp;
	}
}

// Sectors of a track, in their physical order (or ID order).
static int load_track(cpmfs_ctx * ctx, int32_t cylinder, int32_t head)
{
	const int32_t encodings[] = { ISOIBM_MFM_ENCODING, ISOIBM_FM_ENCODING, NORTHSTAR_HS_MFM_ENCODING };
	int32_t i,count;
	HXCFE_SECTCFG ** sca;

	if( ctx->cache && ctx->cache_cyl == cylinder && ctx->cache_head == head )
		return 1;

	free_track_cache(ctx);

	if( cylinder >= ctx->floppy->floppyNumberOfTrack || head >= ctx->floppy->floppyNumberOfSide )
		return 0;

	for(i=0;i<3;i++)
	{
		count = 0;
		sca = hxcfe_getAllTrackSectors(ctx->ss, cylinder, head, encodings[i], &count);
		if( sca && count )
		{
			ctx->cache = sca;
			ctx->cache_count = count;
			ctx->cache_encoding = encodings[i];
			ctx->cache_cyl = cylinder;
			ctx->cache_head = head;

			if( ctx->sector_order )
				sort_track_by_id(ctx);

			return 1;
		}

		free(sca);
	}

	return 0;
}

static HXCFE_SECTCFG * get_sector(cpmfs_ctx * ctx, uint32_t cylinder, uint32_t head, uint32_t sector)
{
	if( !load_track(ctx, cylinder + ctx->skip_cylinders, head) )
		return NULL;

	if( sector >= (uint32_t)ctx->cache_count )
		return NULL;

	if( hxcfe_getSectorConfigSectorSize(ctx->hxcfe, ctx->cache[sector]) != (int32_t)ctx->attr.sector_size )
		return NULL;

	return ctx->cache[sector];
}

static int hxc_read_sector_cb(void *userdata, uint32_t cylinder, uint32_t head, uint32_t sector, uint8_t *out_sector)
{
	cpmfs_ctx * ctx;
	HXCFE_SECTCFG * sc;
	uint8_t * data;

	ctx = (cpmfs_ctx *)userdata;

	sc = get_sector(ctx, cylinder, head, sector);
	if( !sc )
		return -1;

	data = hxcfe_getSectorConfigInputData(ctx->hxcfe, sc);
	if( !data )
		return -1;

	memcpy(out_sector, data, ctx->attr.sector_size);

	return 0;
}

static int hxc_write_sector_cb(void *userdata, uint32_t cylinder, uint32_t head, uint32_t sector, uint8_t *in_sector)
{
	cpmfs_ctx * ctx;
	HXCFE_SECTCFG * sc;
	uint8_t * data;
	int32_t fdcstatus;

	ctx = (cpmfs_ctx *)userdata;

	sc = get_sector(ctx, cylinder, head, sector);
	if( !sc )
		return -1;

	fdcstatus = FDC_ACCESS_ERROR;
	hxcfe_writeSectorData(ctx->ss, cylinder + ctx->skip_cylinders, head, hxcfe_getSectorConfigSectorID(ctx->hxcfe, sc), 1,
						  ctx->attr.sector_size, ctx->cache_encoding, in_sector, &fdcstatus);

	if( fdcstatus != FDC_NOERROR )
		return -1;

	// Keep the track cache up to date.
	data = hxcfe_getSectorConfigInputData(ctx->hxcfe, sc);
	if( data )
		memcpy(data, in_sector, ctx->attr.sector_size);

	return 0;
}

///////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////

static cpmfs_ctx * get_ctx(HXCFE_FSMNG * fsmng)
{
	if(!fsmng)
		return NULL;

	return (cpmfs_ctx *)fsmng->internal;
}

static char to_upper(char c)
{
	if( c >= 'a' && c <= 'z' )
		return c - 'a' + 'A';

	return c;
}

static int same_name_nocase(const char * name1, const char * name2)
{
	while( *name1 && *name2 )
	{
		if( to_upper(*name1++) != to_upper(*name2++) )
			return 0;
	}

	return ( *name1 == *name2 );
}

// Directory snapshot (all the users).
static int refresh_dir(cpmfs_ctx * ctx)
{
	struct cpm_fs_dir * dir;
	struct cpm_fs_file * file;
	cpm_dir_file * tmp;
	int32_t max;
	size_t len;

	free(ctx->files);
	ctx->files = NULL;
	ctx->nb_files = 0;
	max = 0;

	if( cpm_fs_opendir(ctx->fs, &dir) != CPM_SUCCESS )
		return 0;

	file = NULL;
	cpm_fs_readdir(ctx->fs, dir, &file);
	while( file )
	{
		if( ctx->nb_files == max )
		{
			max += 64;
			tmp = realloc(ctx->files, max * sizeof(cpm_dir_file));
			if( !tmp )
				break;
			ctx->files = tmp;
		}

		memset(&ctx->files[ctx->nb_files], 0, sizeof(cpm_dir_file));
		len = strlen(file->d_name);
		if( len > sizeof(ctx->files[0].name) - 1 )
			len = sizeof(ctx->files[0].name) - 1;
		memcpy(ctx->files[ctx->nb_files].name, file->d_name, len);
		ctx->files[ctx->nb_files].user = file->d_user;
		ctx->files[ctx->nb_files].size = file->d_size;
		ctx->nb_files++;

		file = NULL;
		cpm_fs_readdir(ctx->fs, dir, &file);
	}

	cpm_fs_closedir(ctx->fs, dir);

	return 1;
}

// Find a file : exact name first, then case insensitive. Returns its index or -1.
static int32_t find_file(cpmfs_ctx * ctx, int32_t user, const char * name)
{
	int32_t i,pass;

	refresh_dir(ctx);

	for(pass=0;pass<2;pass++)
	{
		for(i=0;i<ctx->nb_files;i++)
		{
			if( ctx->files[i].user != user )
				continue;

			if( pass ? same_name_nocase(ctx->files[i].name, name) : !strcmp(ctx->files[i].name, name) )
				return i;
		}
	}

	return -1;
}

static int is_separator(char c)
{
	return ( c == '/' || c == '\\' );
}

// "USERx" folder name. Returns the number of chars used, 0 if not a user folder.
static int parse_user_folder(const char * path, int32_t * user)
{
	int i;
	int32_t value;

	if( strlen(path) < 5 || ( to_upper(path[0]) != 'U' ) || ( to_upper(path[1]) != 'S' ) ||
		( to_upper(path[2]) != 'E' ) || ( to_upper(path[3]) != 'R' ) )
		return 0;

	i = 4;
	value = 0;
	while( path[i] >= '0' && path[i] <= '9' && i < 6 )
	{
		value = (value * 10) + (path[i] - '0');
		i++;
	}

	if( i == 4 || value > CPM_MAX_USER || ( path[i] && !is_separator(path[i]) ) )
		return 0;

	*user = value;

	return i;
}

// "/NAME.EXT" or "/USERx/NAME.EXT" -> user + file name part.
static const char * parse_path(const char * path, int32_t * user)
{
	int len,i;

	while( *path && is_separator(*path) )
		path++;

	*user = 0;

	len = parse_user_folder(path, user);
	if( len )
	{
		path += len;
		while( *path && is_separator(*path) )
			path++;
	}

	for(i=0;path[i];i++)
	{
		if( is_separator(path[i]) )
			return NULL;
	}

	return path;
}

// New file name check (8.3, CP/M 2.2 allowed chars), upper case copy.
static int check_new_name(const char * name, char * outname)
{
	const char * dot;
	int i,len,extlen;
	char c;

	dot = strchr(name, '.');
	len = dot ? (int)(dot - name) : (int)strlen(name);
	extlen = dot ? (int)strlen(dot + 1) : 0;

	if( len < 1 || len > 8 || extlen > 3 )
		return 0;

	for(i=0;name[i];i++)
	{
		c = name[i];

		if( &name[i] == dot )
		{
			outname[i] = c;
			continue;
		}

		if( (unsigned char)c <= ' ' || (unsigned char)c >= 0x7F || strchr("<>.,;:=?*[]", c) )
			return 0;

		outname[i] = to_upper(c);
	}

	outname[i] = 0;

	return 1;
}

static int user_has_files(cpmfs_ctx * ctx, int32_t user)
{
	int32_t i;

	for(i=0;i<ctx->nb_files;i++)
	{
		if( ctx->files[i].user == user )
			return 1;
	}

	return 0;
}

///////////////////////////////////////////////////////////////////////////////
// File system manager interface
///////////////////////////////////////////////////////////////////////////////

void init_cpm(HXCFE_FSMNG * fsmng)
{
}

int32_t cpm_umountImage(HXCFE_FSMNG * fsmng);
int32_t cpm_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle);
int32_t cpm_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle);

// Probed parameters, in the init.script format.
static void print_probed_config(HXCFE * hxcfe, cpmfs_ctx * ctx, int probe)
{
	char table[CPMFS_MAX_SECTORS * 4 + 1];
	uint32_t i;
	int len,sprt_ret;

	table[0] = 0;
	len = 0;
	if( ctx->attr.skew_table )
	{
		sprt_ret = 0;
		for(i=0;i<ctx->attr.sector_count && sprt_ret >= 0;i++)
		{
			if( len < sizeof(table) )
			{
				sprt_ret += snprintf(&table[len], sizeof(table) - len, "%s%d", i ? "," : "", ctx->attr.skew_table[i]);
				len += sprt_ret;
			}
		}
	}

	hxcfe->hxc_printf(MSG_INFO_1,"CPMFS : Probed disk parameters (%s) :",
					  probe == CPMFS_PROBE_DISKSPEC ? "disk specification" : (probe == CPMFS_PROBE_HIGH ? "high confidence" : "LOW confidence"));
	hxcfe->hxc_printf(MSG_INFO_1,"CPMFS :  set CPMFS_CYLINDERS %d / set CPMFS_HEADS %d / set CPMFS_SECTOR_COUNT %d / set CPMFS_SECTOR_SIZE %d",
					  ctx->attr.cylinders, ctx->attr.heads, ctx->attr.sector_count, ctx->attr.sector_size);
	hxcfe->hxc_printf(MSG_INFO_1,"CPMFS :  set CPMFS_BLOCK_SIZE %d / set CPMFS_MAX_DIR_ENTRIES %d / set CPMFS_BOOT_CYLINDERS %d / set CPMFS_FILL_ORDER %d",
					  ctx->attr.block_size, ctx->attr.max_dir_entries, ctx->attr.boot_cylinders, ctx->attr.fill_order);
	hxcfe->hxc_printf(MSG_INFO_1,"CPMFS :  set CPMFS_SKEW_TABLE \"%s\" / set CPMFS_SECTOR_ORDER %d",
					  table, ctx->sector_order);
}

int32_t cpm_mountImage(HXCFE_FSMNG * fsmng, HXCFE_FLOPPY *floppy)
{
	cpmfs_ctx * ctx;
	enum cpm_fs_status status;
	int probe;

	if(!floppy || !fsmng)
		return HXCFE_BADPARAMETER;

	if(fsmng->internal)
		cpm_umountImage(fsmng);

	fsmng->fp = floppy;
	fsmng->trackperdisk = floppy->floppyNumberOfTrack;
	fsmng->sidepertrack = floppy->floppyNumberOfSide;

	ctx = calloc(1, sizeof(cpmfs_ctx));
	if(!ctx)
		return HXCFE_INTERNALERROR;

	ctx->hxcfe = fsmng->hxcfe;
	ctx->floppy = floppy;
	ctx->cache_cyl = -1;
	ctx->cache_head = -1;

	probe = CPMFS_PROBE_NOTFOUND;
	if( hxcfe_getEnvVarValue(fsmng->hxcfe, "CPMFS_PROBE") )
		probe = cpmfs_probe(fsmng->hxcfe, floppy, &ctx->attr, ctx->skew_table, &ctx->sector_order);

	if( probe != CPMFS_PROBE_NOTFOUND )
	{
		ctx->skip_cylinders = 0;

		print_probed_config(fsmng->hxcfe, ctx, probe);
	}
	else
	{
		if( !cpmfs_get_config(fsmng->hxcfe, &ctx->attr, ctx->skew_table, &ctx->skip_cylinders) )
		{
			free(ctx);
			return HXCFE_BADPARAMETER;
		}

		ctx->sector_order = hxcfe_getEnvVarValue(fsmng->hxcfe, "CPMFS_SECTOR_ORDER") ? 1 : 0;
	}

	ctx->ss = hxcfe_initSectorAccess(fsmng->hxcfe, floppy);
	if(!ctx->ss)
	{
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	// Many CP/M machines don't set the side ID in the sector headers.
	hxcfe_setSectorAccessFlags(ctx->ss, SECTORACCESS_IGNORE_SIDE_ID);

	status = cpm_fs_new(&ctx->attr, hxc_read_sector_cb, hxc_write_sector_cb, ctx, &ctx->fs);
	if( status != CPM_SUCCESS )
	{
		fsmng->hxcfe->hxc_printf(MSG_DEBUG,"CPMFS : No CP/M file system found (%s)",cpm_fs_status_str(status));
		free_track_cache(ctx);
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx);
		return HXCFE_INTERNALERROR;
	}

	// The handle tables are shared with the other file systems managers
	// (and may have been filled by a previous mount attempt) : reset them.
	memset(fsmng->handletable,0,sizeof(fsmng->handletable));
	memset(fsmng->dirhandletable,0,sizeof(fsmng->dirhandletable));

	fsmng->sectorpertrack = ctx->attr.sector_count;
	fsmng->sectorsize = ctx->attr.sector_size;
	fsmng->internal = ctx;

	refresh_dir(ctx);

	fsmng->hxcfe->hxc_printf(MSG_DEBUG,"CPMFS : CP/M file system mounted (%d files)",ctx->nb_files);

	return HXCFE_NOERROR;
}

int32_t cpm_umountImage(HXCFE_FSMNG * fsmng)
{
	cpmfs_ctx * ctx;
	int i;

	ctx = get_ctx(fsmng);
	if(ctx)
	{
		// Flush and close all the remaining handles.
		for(i=0;i<CPM_MAX_HANDLES;i++)
		{
			if(fsmng->handletable[i])
				cpm_closeFile(fsmng, i + 1);

			if(fsmng->dirhandletable[i])
				cpm_closeDir(fsmng, i + 1);
		}

		cpm_fs_destroy(ctx->fs);
		free_track_cache(ctx);
		hxcfe_deinitSectorAccess(ctx->ss);
		free(ctx->files);
		free(ctx);
		fsmng->internal = 0;
	}

	return HXCFE_NOERROR;
}

int32_t cpm_getFreeSpace(HXCFE_FSMNG * fsmng)
{
	cpmfs_ctx * ctx;
	size_t space;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	if( cpm_fs_get_available_space(ctx->fs, &space) != CPM_SUCCESS )
		return HXCFE_ACCESSERROR;

	return (int32_t)space;
}

int32_t cpm_getTotalSpace(HXCFE_FSMNG * fsmng)
{
	cpmfs_ctx * ctx;
	int32_t tracks;

	ctx = get_ctx(fsmng);
	if(!ctx)
		return HXCFE_ACCESSERROR;

	// Data area : tracks after the reserved ones, directory excluded.
	tracks = ( ctx->attr.cylinders * ctx->attr.heads ) - ctx->attr.boot_cylinders;

	return ( tracks * ctx->attr.sector_count * ctx->attr.sector_size ) - ( ctx->attr.max_dir_entries * 32 );
}

int32_t cpm_openDir(HXCFE_FSMNG * fsmng, char * path)
{
	cpmfs_ctx * ctx;
	cpmfs_dir * dir;
	int32_t i,user,len,is_root;

	ctx = get_ctx(fsmng);
	if( !ctx || !path )
		return HXCFE_ACCESSERROR;

	while( *path && is_separator(*path) )
		path++;

	user = 0;
	is_root = 1;

	if( *path )
	{
		len = parse_user_folder(path, &user);
		if( !len )
			return HXCFE_ACCESSERROR;

		path += len;
		while( *path && is_separator(*path) )
			path++;

		if( *path )
			return HXCFE_ACCESSERROR;

		is_root = 0;
	}

	i = 0;
	while( i < CPM_MAX_HANDLES && fsmng->dirhandletable[i] )
	{
		i++;
	}

	if( i == CPM_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = calloc(1, sizeof(cpmfs_dir));
	if(!dir)
		return HXCFE_ACCESSERROR;

	dir->user = user;
	dir->is_root = is_root;
	dir->user_index = 1;

	refresh_dir(ctx);

	fsmng->dirhandletable[i] = dir;

	return i + 1;
}

int32_t cpm_readDir(HXCFE_FSMNG * fsmng,int32_t dirhandle,HXCFE_FSENTRY * dirent)
{
	cpmfs_ctx * ctx;
	cpmfs_dir * dir;
	int32_t i;

	ctx = get_ctx(fsmng);

	if( !ctx || !dirent || dirhandle <= 0 || dirhandle > CPM_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	dir = (cpmfs_dir *)fsmng->dirhandletable[dirhandle-1];
	if(!dir)
		return HXCFE_ACCESSERROR;

	while( dir->index < ctx->nb_files )
	{
		i = dir->index++;

		if( ctx->files[i].user != dir->user )
			continue;

		memset(dirent, 0, sizeof(HXCFE_FSENTRY));
		strncpy(dirent->entryname, ctx->files[i].name, sizeof(dirent->entryname) - 1);
		dirent->size = ctx->files[i].size;
		dirent->isdir = 0;

		return HXCFE_VALIDFILE;
	}

	// Root folder : the other non empty user areas as virtual folders.
	if( dir->is_root )
	{
		while( dir->user_index <= CPM_MAX_USER )
		{
			i = dir->user_index++;

			if( user_has_files(ctx, i) )
			{
				memset(dirent, 0, sizeof(HXCFE_FSENTRY));
				snprintf(dirent->entryname, sizeof(dirent->entryname), "USER%d", (int)i);
				dirent->isdir = 1;
				return HXCFE_VALIDFILE;
			}
		}
	}

	return HXCFE_NOERROR;
}

int32_t cpm_closeDir(HXCFE_FSMNG * fsmng, int32_t dirhandle)
{
	if( dirhandle > 0 && dirhandle <= CPM_MAX_HANDLES )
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

static int load_file(HXCFE_FSMNG * fsmng, cpmfs_ctx * ctx, int32_t index, cpmfs_file * file)
{
	struct cpm_fs_file_handle * handle;
	size_t got;
	int32_t size,offset;
	enum cpm_fs_status status;

	size = ctx->files[index].size;

	file->size = 0;
	file->buffer = NULL;

	if( cpm_fs_open(ctx->fs, ctx->files[index].name, CPM_MODE_RDONLY, ctx->files[index].user, &handle) != CPM_SUCCESS )
		return 0;

	if( size )
	{
		file->buffer = malloc(size);
		if( !file->buffer )
		{
			cpm_fs_close(ctx->fs, handle);
			return 0;
		}
	}

	// Read up to the directory file size (libcpmfs may return more data).
	offset = 0;
	while( offset < size )
	{
		got = 0;
		status = cpm_fs_read(ctx->fs, handle, &file->buffer[offset], size - offset, &got);
		if( status != CPM_SUCCESS )
		{
			fsmng->hxcfe->hxc_printf(MSG_ERROR,"CPMFS : %s read error (%s) !",ctx->files[index].name,cpm_fs_status_str(status));
			cpm_fs_close(ctx->fs, handle);
			free(file->buffer);
			file->buffer = NULL;
			return 0;
		}

		if( !got )
			break;

		offset += (int32_t)got;
	}

	cpm_fs_close(ctx->fs, handle);

	file->size = offset;
	file->buffer_size = size;

	return 1;
}

static int32_t alloc_file_handle(HXCFE_FSMNG * fsmng, char * filename, int write_mode)
{
	cpmfs_ctx * ctx;
	cpmfs_file * file;
	const char * name;
	int32_t i,index;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	i = 0;
	while( i < CPM_MAX_HANDLES && fsmng->handletable[i] )
	{
		i++;
	}

	if( i == CPM_MAX_HANDLES )
		return HXCFE_ACCESSERROR;

	file = calloc(1, sizeof(cpmfs_file));
	if(!file)
		return HXCFE_ACCESSERROR;

	name = parse_path(filename, &file->user);
	if( !name || !*name || strlen(name) > 12 )
	{
		free(file);
		return HXCFE_ACCESSERROR;
	}

	file->write_mode = write_mode;

	index = find_file(ctx, file->user, name);

	if(!write_mode)
	{
		if( index < 0 || !load_file(fsmng, ctx, index, file) )
		{
			free(file);
			return HXCFE_ACCESSERROR;
		}

		strcpy(file->name, ctx->files[index].name);
	}
	else
	{
		if( !check_new_name(name, file->name) )
		{
			fsmng->hxcfe->hxc_printf(MSG_DEBUG,"CPMFS : Invalid file name : %s",filename);
			free(file);
			return HXCFE_ACCESSERROR;
		}

		// Replace an existing file.
		if( index >= 0 )
		{
			if( cpm_fs_unlink(ctx->fs, ctx->files[index].name, file->user) != CPM_SUCCESS || cpm_fs_sync(ctx->fs) != CPM_SUCCESS )
			{
				free(file);
				return HXCFE_ACCESSERROR;
			}

			refresh_dir(ctx);
		}
	}

	fsmng->handletable[i] = file;

	return i + 1;
}

static cpmfs_file * get_file(HXCFE_FSMNG * fsmng, int32_t filehandle)
{
	if( !fsmng || filehandle <= 0 || filehandle > CPM_MAX_HANDLES )
		return NULL;

	return (cpmfs_file *)fsmng->handletable[filehandle-1];
}

int32_t cpm_openFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 0);
}

int32_t cpm_createFile(HXCFE_FSMNG * fsmng, char * filename)
{
	return alloc_file_handle(fsmng, filename, 1);
}

int32_t cpm_writeFile(HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	cpmfs_ctx * ctx;
	cpmfs_file * file;
	size_t space;
	int32_t max_size,new_size;
	uint8_t * new_buffer;

	ctx = get_ctx(fsmng);
	file = get_file(fsmng, filehandle);

	if( !ctx || !file || !file->write_mode || !buffer || size < 0 )
		return HXCFE_ACCESSERROR;

	if( cpm_fs_get_available_space(ctx->fs, &space) != CPM_SUCCESS )
		return HXCFE_ACCESSERROR;

	max_size = (int32_t)space;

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

int32_t cpm_readFile( HXCFE_FSMNG * fsmng,int32_t filehandle,unsigned char * buffer,int32_t size)
{
	cpmfs_file * file;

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

static int store_file(HXCFE_FSMNG * fsmng, cpmfs_ctx * ctx, cpmfs_file * file)
{
	struct cpm_fs_file_handle * handle;
	enum cpm_fs_status status;
	size_t written;

	// Note : CPM_MODE_RDWR (libcpmfs 0.2 cpm_fs_open() rejects CPM_MODE_WRONLY).
	status = cpm_fs_open(ctx->fs, file->name, CPM_MODE_RDWR, file->user, &handle);
	if( status != CPM_SUCCESS )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"CPMFS : Can't create %s (%s) !",file->name,cpm_fs_status_str(status));
		return 0;
	}

	written = 0;
	status = CPM_SUCCESS;
	if( file->size )
		status = cpm_fs_write(ctx->fs, handle, file->buffer, file->size, &written);

	cpm_fs_close(ctx->fs, handle);

	if( status != CPM_SUCCESS || written != (size_t)file->size )
	{
		fsmng->hxcfe->hxc_printf(MSG_ERROR,"CPMFS : %s write error (%s) !",file->name,cpm_fs_status_str(status));
		cpm_fs_unlink(ctx->fs, file->name, file->user);
		cpm_fs_sync(ctx->fs);
		return 0;
	}

	if( cpm_fs_sync(ctx->fs) != CPM_SUCCESS )
		return 0;

	refresh_dir(ctx);

	return 1;
}

int32_t cpm_deleteFile(HXCFE_FSMNG * fsmng, char * filename)
{
	cpmfs_ctx * ctx;
	const char * name;
	int32_t user,index;

	ctx = get_ctx(fsmng);
	if( !ctx || !filename )
		return HXCFE_ACCESSERROR;

	name = parse_path(filename, &user);
	if( !name || !*name )
		return HXCFE_ACCESSERROR;

	index = find_file(ctx, user, name);
	if( index < 0 )
		return HXCFE_ACCESSERROR;

	if( cpm_fs_unlink(ctx->fs, ctx->files[index].name, user) != CPM_SUCCESS || cpm_fs_sync(ctx->fs) != CPM_SUCCESS )
		return HXCFE_ACCESSERROR;

	refresh_dir(ctx);

	return HXCFE_NOERROR;
}

int32_t cpm_closeFile( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	cpmfs_ctx * ctx;
	cpmfs_file * file;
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

int32_t cpm_createDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	int32_t user,len;

	// Only the user areas folders exist.
	if( !get_ctx(fsmng) || !foldername )
		return HXCFE_ACCESSERROR;

	while( *foldername && is_separator(*foldername) )
		foldername++;

	len = parse_user_folder(foldername, &user);
	if( len && user )
	{
		foldername += len;
		while( *foldername && is_separator(*foldername) )
			foldername++;

		if( !*foldername )
			return HXCFE_NOERROR;
	}

	return HXCFE_ACCESSERROR;
}

int32_t cpm_removeDir( HXCFE_FSMNG * fsmng,char * foldername)
{
	cpmfs_ctx * ctx;
	int32_t user,len;

	ctx = get_ctx(fsmng);
	if( !ctx || !foldername )
		return HXCFE_ACCESSERROR;

	while( *foldername && is_separator(*foldername) )
		foldername++;

	len = parse_user_folder(foldername, &user);
	if( len && user )
	{
		refresh_dir(ctx);
		if( !user_has_files(ctx, user) )
			return HXCFE_NOERROR;
	}

	return HXCFE_ACCESSERROR;
}

int32_t cpm_ftell( HXCFE_FSMNG * fsmng,int32_t filehandle)
{
	cpmfs_file * file;

	file = get_file(fsmng, filehandle);
	if(!file)
		return HXCFE_ACCESSERROR;

	return file->pos;
}

int32_t cpm_fseek( HXCFE_FSMNG * fsmng,int32_t filehandle,int32_t offset,int32_t origin)
{
	cpmfs_file * file;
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

int cpm_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue)
{
	static const char fs_plug_id[] = "FS_CPM";
	static const char fs_plug_desc[] = "CP/M";

	fs_plugins_ptr fs_plug_funcs=
	{
		.fsmng_init              = (fn_fsmng_init)            init_cpm,

		.fsmng_mountImage        = (fn_fsmng_mountImage)      cpm_mountImage,
		.fsmng_umountImage       = (fn_fsmng_umountImage)     cpm_umountImage,

		.fsmng_getFreeSpace      = (fn_fsmng_getFreeSpace)    cpm_getFreeSpace,
		.fsmng_getTotalSpace     = (fn_fsmng_getTotalSpace)   cpm_getTotalSpace,
		.fsmng_deleteFile        = (fn_fsmng_deleteFile)      cpm_deleteFile,

		.fsmng_openFile          = (fn_fsmng_openFile)        cpm_openFile,
		.fsmng_closeFile         = (fn_fsmng_closeFile)       cpm_closeFile,

		.fsmng_createFile        = (fn_fsmng_createFile)      cpm_createFile,
		.fsmng_writeFile         = (fn_fsmng_writeFile)       cpm_writeFile,
		.fsmng_readFile          = (fn_fsmng_readFile)        cpm_readFile,
		.fsmng_ftell             = (fn_fsmng_ftell)           cpm_ftell,
		.fsmng_fseek             = (fn_fsmng_fseek)           cpm_fseek,
		.fsmng_createDir         = (fn_fsmng_createDir)       cpm_createDir,
		.fsmng_removeDir         = (fn_fsmng_removeDir)       cpm_removeDir,
		.fsmng_openDir           = (fn_fsmng_openDir)         cpm_openDir,
		.fsmng_readDir           = (fn_fsmng_readDir)         cpm_readDir,
		.fsmng_closeDir          = (fn_fsmng_closeDir)        cpm_closeDir,

		.fsmng_getplugininfos    = (fn_fsmng_getplugininfos)  cpm_libGetPluginInfo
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
