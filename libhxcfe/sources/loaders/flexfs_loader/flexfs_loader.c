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
// File : flexfs_loader.c
// Contains: FLEX (6800/6809) file system loader
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// This loader creates a FLEX virtual disk from a host folder (*.flexfs) or
// from hxcfe_generateFloppy() (empty path : blank disk) :
//
//  - The disk is formatted by the fs_manager fs_flex module (flexfs_format()),
//    its tracks are built by the FLEX raw disk image loader.
//  - The host folder files are then copied to the disk through the file system
//    manager (fs_flex). FLEX has no folder : sub folders are skipped.
//
// Disk formats (tracks, sectors per track) :
//
//  "flex35sssd" : 35 tracks, 10 sectors (single sided, single density)
//  "flex40sssd" : 40 tracks, 10 sectors (single sided, single density)
//  "flex40dssd" : 40 tracks, 20 sectors (double sided, single density)
//  "flex40dsdd" : 40 tracks, 36 sectors (double sided, double density)
//  "flex80dsdd" : 80 tracks, 36 sectors (double sided, double density)
//
// *.flexfs folders : "flex80dsdd" format.
//
///////////////////////////////////////////////////////////////////////////////////

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/stat.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "sector_search.h"
#include "fdc_ctrl.h"
#include "fs_manager/fs_manager.h"
#include "libhxcfe.h"
#include "fs_manager/fs_manager_access.h"
#include "libhxcadaptor.h"
#include "floppy_loader.h"
#include "floppy_utils.h"

#include "fs_manager/fs_flex/fs_flex.h"
#include "loaders/flexdsk_loader/flexdsk_loader.h"

#include "plugins_id.h"

#include "flexfs_loader.h"

#define FLEXFS_MAX_FILE_SIZE    ( 16 * 1024 * 1024 )

typedef struct flexfs_format_
{
	const char * name;
	int32_t tracks;
	int32_t sectors_per_track;
}flexfs_format_t;

static const flexfs_format_t flexfs_formats[]=
{
	{ "flex80dsdd", 80, 36 },   // Default format
	{ "flex35sssd", 35, 10 },
	{ "flex40sssd", 40, 10 },
	{ "flex40dssd", 40, 20 },
	{ "flex40dsdd", 40, 36 },
	{ "flex",       80, 36 },
	{ NULL,          0,  0 }
};

int FLEXFS_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS_libIsValidDiskFile");

	if(imgfile)
	{
		if( imgfile->is_dir && hxc_checkfileext(imgfile->path,"flexfs",SYS_PATH_TYPE) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS_libIsValidDiskFile : FLEX FS folder !");
			return HXCFE_VALIDFILE;
		}

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS_libIsValidDiskFile : non FLEX FS folder !");
		return HXCFE_BADFILE;
	}

	return HXCFE_BADPARAMETER;
}

static const flexfs_format_t * get_format(void * parameters)
{
	int i;

	if(parameters)
	{
		i = 0;
		while( flexfs_formats[i].name )
		{
			if( !strcmp(flexfs_formats[i].name, (char*)parameters) )
				return &flexfs_formats[i];

			i++;
		}
	}

	return &flexfs_formats[0];
}

// Volume label from the host folder name (letters, digits, '-', '_', upper case).
static void make_label(char * imgfile, char * label)
{
	char * base;
	int i,j;
	char c;

	memset(label, 0, 12);

	if( !imgfile || !strlen(imgfile) )
	{
		strcpy(label, "HXCFE");
		return;
	}

	base = hxc_getfilenamebase(imgfile, NULL, SYS_PATH_TYPE);

	j = 0;
	for(i=0; base && base[i] && base[i] != '.' && j < 11; i++)
	{
		c = base[i];

		if( c >= 'a' && c <= 'z' )
			c = c - 'a' + 'A';

		if( ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || c == '-' || c == '_' )
			label[j++] = c;
	}

	if(!j)
		strcpy(label, "HXCFE");
}

// Copy one host file into the FLEX disk.
// Returns 0 if done or skipped, -1 if the disk is full / on access error.
static int add_file(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * hostpath, char * name)
{
	FILE * f;
	int32_t size,wsize,filehandle;
	unsigned char * buffer;
	char flexpath[64];

	if( name[0] == '.' )
	{
		hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS : Hidden file %s skipped",hostpath);
		return 0;
	}

	if( strlen(name) > 12 )
	{
		hxcfe->hxc_printf(MSG_WARNING,"FLEXFS : %s skipped (the name doesn't fit the 8.3 FLEX format)",hostpath);
		return 0;
	}

	snprintf(flexpath,sizeof(flexpath),"/%s",name);

	// FLEX names are upper case : two host files may end up with the same name.
	filehandle = hxcfe_openFile(fsmng, flexpath);
	if( filehandle > 0 )
	{
		hxcfe_closeFile(fsmng, filehandle);
		hxcfe->hxc_printf(MSG_WARNING,"FLEXFS : %s skipped (%s already present on the disk)",hostpath,flexpath);
		return 0;
	}

	f = hxc_fopen(hostpath,"rb");
	if(!f)
	{
		hxcfe->hxc_printf(MSG_ERROR,"FLEXFS : Can't open %s !",hostpath);
		return -1;
	}

	size = hxc_fgetsize(f);
	if( size < 0 || size > FLEXFS_MAX_FILE_SIZE )
	{
		hxcfe->hxc_printf(MSG_ERROR,"FLEXFS : %s is too big (%d bytes) !",hostpath,size);
		hxc_fclose(f);
		return -1;
	}

	buffer = NULL;
	if(size)
	{
		buffer = malloc(size);
		if(!buffer)
		{
			hxc_fclose(f);
			return -1;
		}

		if( fread(buffer,size,1,f) != 1 )
		{
			hxcfe->hxc_printf(MSG_ERROR,"FLEXFS : %s read error !",hostpath);
			free(buffer);
			hxc_fclose(f);
			return -1;
		}
	}

	hxc_fclose(f);

	filehandle = hxcfe_createFile(fsmng, flexpath);
	if( filehandle <= 0 )
	{
		hxcfe->hxc_printf(MSG_WARNING,"FLEXFS : %s skipped (invalid FLEX file name)",hostpath);
		free(buffer);
		return 0;
	}

	wsize = 0;
	if(size)
		wsize = hxcfe_writeFile(fsmng, filehandle, buffer, size);

	free(buffer);

	if( hxcfe_closeFile(fsmng, filehandle) != HXCFE_NOERROR || wsize != size )
	{
		hxcfe->hxc_printf(MSG_ERROR,"FLEXFS : Can't add %s (%d bytes) : No more space on the disk !",hostpath,size);
		hxcfe_deleteFile(fsmng, flexpath);
		return -1;
	}

	hxcfe->hxc_printf(MSG_INFO_1,"FLEXFS : %s added (%d bytes)",flexpath,size);

	return 0;
}

static int add_folder(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * folder)
{
	void * ffhandle;
	filefoundinfo ffi;
	char * fullpath;
	int ret,found;

	ret = 0;

	ffhandle = hxc_find_first_file(folder, "*.*", &ffi);
	if(!ffhandle)
		return 0;

	do
	{
		if( strcmp(ffi.filename,".") && strcmp(ffi.filename,"..") )
		{
			fullpath = malloc(strlen(folder) + strlen(ffi.filename) + 2);
			if(!fullpath)
			{
				ret = -1;
				break;
			}

			sprintf(fullpath,"%s/%s",folder,ffi.filename);

			if(ffi.isdirectory)
				hxcfe->hxc_printf(MSG_WARNING,"FLEXFS : Folder %s skipped (no folder on FLEX disks)",fullpath);
			else
				ret = add_file(hxcfe, fsmng, fullpath, ffi.filename);

			free(fullpath);

			if(ret < 0)
				break;
		}

		found = hxc_find_next_file(ffhandle, folder, "*.*", &ffi);
	}while(found);

	hxc_find_close(ffhandle);

	return ret;
}

int FLEXFS_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	HXCFE * hxcfe;
	HXCFE_FSMNG * fsmng;
	fs_plugins_ptr * fsfuncs;
	const flexfs_format_t * format;
	flexdsk_geo geo;
	uint8_t * image;
	int32_t size;
	char label[12];
	struct stat staterep;
	int ret;

	hxcfe = imgldr_ctx->hxcfe;

	hxcfe->hxc_printf(MSG_DEBUG,"FLEXFS_libLoad_DiskFile %s",imgfile);

	format = get_format(parameters);
	make_label(imgfile, label);

	hxcfe->hxc_printf(MSG_INFO_1,"FLEXFS : Creating a FLEX disk : %d tracks, %d sectors per track, volume \"%s\"",format->tracks,format->sectors_per_track,label);

	// Blank formatted FLEX disk
	size = format->tracks * format->sectors_per_track * FLEXDSK_SECTOR_SIZE;

	image = malloc(size);
	if(!image)
		return HXCFE_INTERNALERROR;

	// Double density disks : single density track 0 (10 sectors per side).
	flexdsk_geometry(format->sectors_per_track, &geo);

	if( !flexfs_format(image, format->tracks, format->sectors_per_track, geo.sides * geo.t0_sectors_per_side, label, 1) )
	{
		free(image);
		return HXCFE_INTERNALERROR;
	}

	ret = flexdsk_build_floppy(imgldr_ctx, floppydisk, image, size);

	free(image);

	if(ret != HXCFE_NOERROR)
		return ret;

	if( !imgfile || !strlen(imgfile) )
	{
		// No source path : blank disk.
		return HXCFE_NOERROR;
	}

	// Mount the new disk with the FLEX file system manager and add the files.
	fsmng = hxcfe_initFsManager(hxcfe);
	if(!fsmng)
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return HXCFE_INTERNALERROR;
	}

	ret = HXCFE_INTERNALERROR;

	if( hxcfe_selectFS(fsmng, FS_FLEX) == HXCFE_NOERROR )
	{
		fsfuncs = (fs_plugins_ptr *)fsmng->fn;

		if( fsfuncs->fsmng_mountImage(fsmng, floppydisk) == HXCFE_NOERROR )
		{
			memset(&staterep,0,sizeof(struct stat));
			hxc_stat(imgfile,&staterep);

			if( staterep.st_mode & S_IFDIR )
				ret = add_folder(hxcfe, fsmng, imgfile);
			else
				ret = add_file(hxcfe, fsmng, imgfile, hxc_getfilenamebase(imgfile,NULL,SYS_PATH_TYPE));

			ret = ( ret < 0 ) ? HXCFE_BADFILE : HXCFE_NOERROR;

			hxcfe->hxc_printf(MSG_INFO_1,"FLEXFS : %d bytes free on the disk",hxcfe_getFreeFsSpace(fsmng));

			hxcfe_umountImage(fsmng);
		}
		else
		{
			hxcfe->hxc_printf(MSG_ERROR,"FLEXFS : Can't mount the new FLEX disk !");
		}
	}

	hxcfe_deinitFsManager(fsmng);

	if(ret != HXCFE_NOERROR)
		hxcfe_freeFloppy(hxcfe, floppydisk);

	return ret;
}

int FLEXFS_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]=PLUGIN_FLEX_FS;
	static const char plug_desc[]="FLEX (6800/6809) FS Loader";
	static const char plug_ext[]="flexfs";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   FLEXFS_libIsValidDiskFile,
		(LOADDISKFILE)      FLEXFS_libLoad_DiskFile,
		(WRITEDISKFILE)     0,
		(GETPLUGININFOS)    FLEXFS_libGetPluginInfo
	};

	return libGetPluginInfo(
			imgldr_ctx,
			infotype,
			returnvalue,
			plug_id,
			plug_desc,
			&plug_funcs,
			plug_ext
			);
}
