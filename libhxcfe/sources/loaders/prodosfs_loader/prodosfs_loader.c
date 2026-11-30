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
// File : prodosfs_loader.c
// Contains: Apple II ProDOS file system disk generator
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// This loader creates an Apple II ProDOS virtual disk from a host folder
// (*.prodosfs) or from hxcfe_generateFloppy() (empty path : blank disk) :
//
//  - The volume is formatted by the fs_manager fs_apple_prodos module
//    (prodosfs_format()), the tracks are built by the Apple II DO/PO loader
//    (apple2_build_floppy()).
//  - The host folder files are then copied to the disk through the file system
//    manager (fs_apple_prodos). The host sub folders become ProDOS sub
//    directories.
//  - Host names are converted to ProDOS names (upper case, invalid characters
//    replaced by '.', 15 characters max). A "#TTAAAA" suffix (CiderPress
//    convention) gives the ProDOS file type and auxiliary type.
//
// Disk formats :
//
//  "prodos_140" : 5"1/4 140KB (35 tracks, 280 blocks)
//  "prodos_400" : 3"1/2 400KB (1 side, 800 blocks)
//  "prodos_800" : 3"1/2 800KB (2 sides, 1600 blocks)
//
// *.prodosfs folders : "prodos_140" format.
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

#include "fs_manager/fs_apple_prodos/fs_apple_prodos.h"
#include "loaders/apple2_do_loader/apple2_do_loader.h"

#include "plugins_id.h"

#include "prodosfs_loader.h"

#define PRODOSFS_MAX_FILE_SIZE ( 16 * 1024 * 1024 )
#define PRODOSFS_MAX_DEPTH     16

typedef struct prodosfs_format_
{
	const char * name;
	int32_t blocks;
}prodosfs_format_t;

static const prodosfs_format_t prodosfs_formats[]=
{
	{ "prodos_140",  280 },   // Default format
	{ "prodos_400",  800 },
	{ "prodos_800", 1600 },
	{ "prodos",      280 },
	{ NULL,            0 }
};

int PRODOSFS_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"PRODOSFS_libIsValidDiskFile");

	if(imgfile)
	{
		if( imgfile->is_dir && hxc_checkfileext(imgfile->path,"prodosfs",SYS_PATH_TYPE) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"PRODOSFS_libIsValidDiskFile : ProDOS FS folder !");
			return HXCFE_VALIDFILE;
		}

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"PRODOSFS_libIsValidDiskFile : non ProDOS FS folder !");
		return HXCFE_BADFILE;
	}

	return HXCFE_BADPARAMETER;
}

static const prodosfs_format_t * get_format(void * parameters)
{
	int i;

	if(parameters)
	{
		i = 0;
		while( prodosfs_formats[i].name )
		{
			if( !strcmp(prodosfs_formats[i].name, (char*)parameters) )
				return &prodosfs_formats[i];

			i++;
		}
	}

	return &prodosfs_formats[0];
}

static int is_hex(char c)
{
	return ( c >= '0' && c <= '9' ) || ( c >= 'a' && c <= 'f' ) || ( c >= 'A' && c <= 'F' );
}

// Host name -> ProDOS name (+ "#TTAAAA" suffix kept). Returns 0 if no valid name.
static int make_prodos_name(const char * hostname, char * name, int keep_suffix)
{
	const char * hash;
	int i,j,len;
	char c;

	len = (int)strlen(hostname);

	hash = strrchr(hostname, '#');
	if( hash && strlen(hash) == 7 && is_hex(hash[1]) && is_hex(hash[2]) && is_hex(hash[3]) &&
		is_hex(hash[4]) && is_hex(hash[5]) && is_hex(hash[6]) )
	{
		len = (int)( hash - hostname );
	}
	else
	{
		hash = NULL;
	}

	j = 0;
	for(i=0;i<len && j<15;i++)
	{
		c = hostname[i];

		if( c >= 'a' && c <= 'z' )
			c = c - 'a' + 'A';

		if( !( ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || c == '.' ) )
			c = '.';

		if( !j && !( c >= 'A' && c <= 'Z' ) )
		{
			if( c == '.' )
				continue;

			name[j++] = 'X';
			if( j >= 15 )
				break;
		}

		name[j++] = c;
	}

	name[j] = 0;

	if( !j )
		return 0;

	if( hash && keep_suffix )
		strcat(name, hash);

	return 1;
}

// Copy one host file into the disk.
// Returns 0 if done or skipped, -1 if the disk is full / on access error.
static int add_file(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * hostpath, char * hostname, char * prefix)
{
	FILE * f;
	int32_t size,wsize,filehandle;
	unsigned char * buffer;
	char name[32];
	char path[1024];
	char basepath[1024];

	if( hostname[0] == '.' )
	{
		hxcfe->hxc_printf(MSG_DEBUG,"PRODOSFS : Hidden file %s skipped",hostpath);
		return 0;
	}

	if( !make_prodos_name(hostname, name, 1) )
	{
		hxcfe->hxc_printf(MSG_WARNING,"PRODOSFS : %s skipped (invalid name)",hostpath);
		return 0;
	}

	snprintf(path,sizeof(path),"%s/%s",prefix,name);

	// Name without the type suffix
	make_prodos_name(hostname, name, 0);
	snprintf(basepath,sizeof(basepath),"%s/%s",prefix,name);

	// Two host files may end up with the same ProDOS name.
	filehandle = hxcfe_openFile(fsmng, basepath);
	if( filehandle > 0 )
	{
		hxcfe_closeFile(fsmng, filehandle);
		hxcfe->hxc_printf(MSG_WARNING,"PRODOSFS : %s skipped (same name already present on the disk : %s)",hostpath,basepath);
		return 0;
	}

	f = hxc_fopen(hostpath,"rb");
	if(!f)
	{
		hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : Can't open %s !",hostpath);
		return -1;
	}

	size = hxc_fgetsize(f);
	if( size < 0 || size > PRODOSFS_MAX_FILE_SIZE )
	{
		hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : %s is too big (%d bytes) !",hostpath,size);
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
			hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : %s read error !",hostpath);
			free(buffer);
			hxc_fclose(f);
			return -1;
		}
	}

	hxc_fclose(f);

	filehandle = hxcfe_createFile(fsmng, path);
	if( filehandle <= 0 )
	{
		hxcfe->hxc_printf(MSG_WARNING,"PRODOSFS : %s skipped (invalid ProDOS file name)",hostpath);
		free(buffer);
		return 0;
	}

	wsize = 0;
	if(size)
		wsize = hxcfe_writeFile(fsmng, filehandle, buffer, size);

	free(buffer);

	if( hxcfe_closeFile(fsmng, filehandle) != HXCFE_NOERROR || wsize != size )
	{
		hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : Can't add %s (%d bytes) : No more space on the disk / directory full !",hostpath,size);
		hxcfe_deleteFile(fsmng, basepath);
		return -1;
	}

	hxcfe->hxc_printf(MSG_INFO_1,"PRODOSFS : %s added (%d bytes)",basepath,size);

	return 0;
}

// Add the files and sub folders of a host folder.
static int add_folder(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * folder, char * prefix, int depth)
{
	void * ffhandle;
	filefoundinfo ffi;
	char * fullpath;
	char name[32];
	char subprefix[1024];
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
			{
				if( ffi.filename[0] == '.' || depth >= PRODOSFS_MAX_DEPTH || !make_prodos_name(ffi.filename, name, 0) )
				{
					hxcfe->hxc_printf(MSG_WARNING,"PRODOSFS : Folder %s skipped",fullpath);
				}
				else
				{
					snprintf(subprefix,sizeof(subprefix),"%s/%s",prefix,name);

					if( hxcfe_createDir(fsmng, subprefix) != HXCFE_NOERROR )
					{
						hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : Can't create the directory %s (disk / directory full) !",subprefix);
						ret = -1;
					}
					else
					{
						hxcfe->hxc_printf(MSG_INFO_1,"PRODOSFS : Directory %s created",subprefix);
						ret = add_folder(hxcfe, fsmng, fullpath, subprefix, depth + 1);
					}
				}
			}
			else
			{
				ret = add_file(hxcfe, fsmng, fullpath, ffi.filename, prefix);
			}

			free(fullpath);

			if(ret < 0)
				break;
		}

		found = hxc_find_next_file(ffhandle, folder, "*.*", &ffi);
	}while(found);

	hxc_find_close(ffhandle);

	return ret;
}

int PRODOSFS_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	HXCFE * hxcfe;
	HXCFE_FSMNG * fsmng;
	fs_plugins_ptr * fsfuncs;
	const prodosfs_format_t * format;
	uint8_t * image;
	char volname[32];
	char * base;
	struct stat staterep;
	int ret;

	hxcfe = imgldr_ctx->hxcfe;

	hxcfe->hxc_printf(MSG_DEBUG,"PRODOSFS_libLoad_DiskFile %s",imgfile);

	format = get_format(parameters);

	// Volume name from the host folder name
	strcpy(volname, "BLANK");
	if( imgfile && strlen(imgfile) )
	{
		base = hxc_getfilenamebase(imgfile, NULL, SYS_PATH_TYPE);
		if( base )
		{
			char tmp[256];
			int i;

			strncpy(tmp, base, sizeof(tmp) - 1);
			tmp[sizeof(tmp) - 1] = 0;

			// Remove the folder extension (".prodosfs")
			for(i=(int)strlen(tmp)-1;i>0;i--)
			{
				if( tmp[i] == '.' )
				{
					tmp[i] = 0;
					break;
				}
			}

			if( !make_prodos_name(tmp, volname, 0) )
				strcpy(volname, "BLANK");
		}
	}

	hxcfe->hxc_printf(MSG_INFO_1,"PRODOSFS : Creating a ProDOS disk : %d blocks, volume /%s",format->blocks,volname);

	image = calloc(format->blocks, PRODOS_BLOCK_SIZE);
	if(!image)
		return HXCFE_INTERNALERROR;

	if( !prodosfs_format(image, format->blocks, volname) )
	{
		free(image);
		return HXCFE_INTERNALERROR;
	}

	ret = apple2_build_floppy(imgldr_ctx, floppydisk, image, format->blocks * PRODOS_BLOCK_SIZE, 1);

	free(image);

	if(ret != HXCFE_NOERROR)
		return ret;

	if( !imgfile || !strlen(imgfile) )
	{
		// No source path : blank disk.
		return HXCFE_NOERROR;
	}

	// Mount the new disk with the ProDOS file system manager and add the files.
	fsmng = hxcfe_initFsManager(hxcfe);
	if(!fsmng)
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return HXCFE_INTERNALERROR;
	}

	ret = HXCFE_INTERNALERROR;

	if( hxcfe_selectFS(fsmng, FS_APPLE_PRODOS) == HXCFE_NOERROR )
	{
		fsfuncs = (fs_plugins_ptr *)fsmng->fn;

		if( fsfuncs->fsmng_mountImage(fsmng, floppydisk) == HXCFE_NOERROR )
		{
			memset(&staterep,0,sizeof(struct stat));
			hxc_stat(imgfile,&staterep);

			if( staterep.st_mode & S_IFDIR )
				ret = add_folder(hxcfe, fsmng, imgfile, "", 0);
			else
				ret = add_file(hxcfe, fsmng, imgfile, hxc_getfilenamebase(imgfile,NULL,SYS_PATH_TYPE), "");

			ret = ( ret < 0 ) ? HXCFE_BADFILE : HXCFE_NOERROR;

			hxcfe->hxc_printf(MSG_INFO_1,"PRODOSFS : %d bytes free on the disk",hxcfe_getFreeFsSpace(fsmng));

			hxcfe_umountImage(fsmng);
		}
		else
		{
			hxcfe->hxc_printf(MSG_ERROR,"PRODOSFS : Can't mount the new ProDOS disk !");
		}
	}

	hxcfe_deinitFsManager(fsmng);

	if(ret != HXCFE_NOERROR)
		hxcfe_freeFloppy(hxcfe, floppydisk);

	return ret;
}

int PRODOSFS_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]=PLUGIN_APPLE2_PRODOS_FS;
	static const char plug_desc[]="Apple II ProDOS FS Loader";
	static const char plug_ext[]="prodosfs";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   PRODOSFS_libIsValidDiskFile,
		(LOADDISKFILE)      PRODOSFS_libLoad_DiskFile,
		(WRITEDISKFILE)     0,
		(GETPLUGININFOS)    PRODOSFS_libGetPluginInfo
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
