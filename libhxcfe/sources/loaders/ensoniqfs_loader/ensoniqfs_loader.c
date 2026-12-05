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
// File : ensoniqfs_loader.c
// Contains: Ensoniq file system disk generator
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// This loader creates an Ensoniq virtual disk from a host folder (*.ensoniqfs)
// or from hxcfe_generateFloppy() (empty path : blank disk) :
//
//  - The disk is formatted by the fs_manager fs_ensoniq module (ensfs_format()),
//    the tracks are built from the Ensoniq XML disk layouts.
//  - The host folder ".efe" files (Giebler EFE files : the Ensoniq name and
//    file type come from the EFE header) are then copied to the disk through
//    the file system manager (fs_ensoniq). The other files are skipped.
//  - EPS disks : the host sub folders become EPS sub directories.
//  - VFX-SD / SD-1 / TS disks : the files are stored in the first fixed sub
//    directory with a free entry. A host sub folder with the name of a fixed
//    sub directory ("sub direct 2"...) is copied to this sub directory.
//  - The disk label is the host folder name (7 characters).
//
// Disk formats :
//
//  "ensoniq_eps"   : EPS / EPS-16+ / ASR 3"5 DD 800KB (ENSONIQ_DD_800KB layout)
//  "ensoniq_vfxsd" : VFX-SD / SD-1 3"5 DD 800KB       (ENSONIQ_DD_800KB layout)
//  "ensoniq_ts_dd" : TS-10 / TS-12 3"5 DD 800KB       (ENSONIQ_DD_800KB layout)
//  "ensoniq_ts_hd" : TS-10 / TS-12 3"5 HD 1.6MB       (ENSONIQ_HD_1600KB layout)
//
// *.ensoniqfs folders : "ensoniq_eps" format.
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

#include "fs_manager/fs_ensoniq/fs_ensoniq.h"

#include "plugins_id.h"

#include "ensoniqfs_loader.h"

#define ENSFS_MAX_FILE_SIZE ( 2 * 1024 * 1024 )
#define ENSFS_MAX_DEPTH     8

typedef struct ensfs_format_
{
	const char * name;
	int32_t blocks;
	int32_t family;
	const char * xml_layout;
}ensfs_format_t;

static const ensfs_format_t ensfs_formats[]=
{
	{ "ensoniq_eps",   1600, ENS_FAMILY_EPS, "ENSONIQ_DD_800KB"  },   // Default format
	{ "ensoniq_vfxsd", 1600, ENS_FAMILY_VFX, "ENSONIQ_DD_800KB"  },
	{ "ensoniq_ts_dd", 1600, ENS_FAMILY_TS,  "ENSONIQ_DD_800KB"  },
	{ "ensoniq_ts_hd", 3200, ENS_FAMILY_TS,  "ENSONIQ_HD_1600KB" },
	{ "ensoniq",       1600, ENS_FAMILY_EPS, "ENSONIQ_DD_800KB"  },
	{ NULL,               0, 0,              NULL }
};

int ENSONIQFS_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"ENSONIQFS_libIsValidDiskFile");

	if(imgfile)
	{
		if( imgfile->is_dir && hxc_checkfileext(imgfile->path,"ensoniqfs",SYS_PATH_TYPE) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"ENSONIQFS_libIsValidDiskFile : Ensoniq FS folder !");
			return HXCFE_VALIDFILE;
		}

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"ENSONIQFS_libIsValidDiskFile : non Ensoniq FS folder !");
		return HXCFE_BADFILE;
	}

	return HXCFE_BADPARAMETER;
}

static const ensfs_format_t * get_format(void * parameters)
{
	int i;

	if(parameters)
	{
		i = 0;
		while( ensfs_formats[i].name )
		{
			if( !strcmp(ensfs_formats[i].name, (char*)parameters) )
				return &ensfs_formats[i];

			i++;
		}
	}

	return &ensfs_formats[0];
}

// Number of free entries of a directory (-1 : error).
static int dir_free_entries(HXCFE_FSMNG * fsmng, char * path)
{
	HXCFE_FSENTRY dirent;
	int32_t handle;
	int used;

	handle = hxcfe_openDir(fsmng, path);
	if( handle <= 0 )
		return -1;

	used = 0;
	while( hxcfe_readDir(fsmng, handle, &dirent) > 0 )
		used++;

	hxcfe_closeDir(fsmng, handle);

	return 39 - used;
}

// VFX-SD / SD-1 / TS : first fixed sub directory with a free entry.
static int find_subdir(HXCFE_FSMNG * fsmng, char * subdir, int size)
{
	HXCFE_FSENTRY dirent;
	int32_t handle;
	char path[520];
	int found;

	found = 0;

	handle = hxcfe_openDir(fsmng, "/");
	if( handle <= 0 )
		return 0;

	while( !found && hxcfe_readDir(fsmng, handle, &dirent) > 0 )
	{
		if( !dirent.isdir )
			continue;

		snprintf(path, sizeof(path), "/%s", dirent.entryname);
		if( dir_free_entries(fsmng, path) > 0 )
		{
			snprintf(subdir, size, "%s", path);
			found = 1;
		}
	}

	hxcfe_closeDir(fsmng, handle);

	return found;
}

// Copy one host EFE file into the disk directory "dirpath" (NULL : automatic
// VFX-SD / SD-1 / TS sub directory).
// Returns 0 if done or skipped, -1 if the disk is full / on access error.
static int add_file(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * hostpath, char * hostname, char * dirpath)
{
	FILE * f;
	int32_t size,wsize,filehandle;
	unsigned char * buffer;
	char subdir[520];
	char * path;

	if( hostname[0] == '.' )
	{
		hxcfe->hxc_printf(MSG_DEBUG,"ENSONIQFS : Hidden file %s skipped",hostpath);
		return 0;
	}

	f = hxc_fopen(hostpath,"rb");
	if(!f)
	{
		hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Can't open %s !",hostpath);
		return -1;
	}

	size = hxc_fgetsize(f);
	if( size < 0 || size > ENSFS_MAX_FILE_SIZE )
	{
		hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : %s is too big (%d bytes) !",hostpath,size);
		hxc_fclose(f);
		return -1;
	}

	buffer = NULL;
	if( size >= 512 )
	{
		buffer = malloc(size);
		if(!buffer)
		{
			hxc_fclose(f);
			return -1;
		}

		if( fread(buffer,size,1,f) != 1 )
		{
			hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : %s read error !",hostpath);
			free(buffer);
			hxc_fclose(f);
			return -1;
		}
	}

	hxc_fclose(f);

	if( !buffer || memcmp(buffer, "\r\nEps File:", 11) || buffer[0x31] != 0x1A )
	{
		hxcfe->hxc_printf(MSG_WARNING,"ENSONIQFS : %s skipped (not an Ensoniq EFE file)",hostpath);
		free(buffer);
		return 0;
	}

	if( !dirpath )
	{
		if( !find_subdir(fsmng, subdir, sizeof(subdir)) )
		{
			hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Can't add %s : the sub directories are full !",hostpath);
			free(buffer);
			return -1;
		}

		dirpath = subdir;
	}

	path = malloc(strlen(dirpath) + strlen(hostname) + 2);
	if(!path)
	{
		free(buffer);
		return -1;
	}

	sprintf(path,"%s/%s",dirpath,hostname);

	filehandle = hxcfe_createFile(fsmng, path);
	if( filehandle <= 0 )
	{
		hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Can't create %s !",path);
		free(path);
		free(buffer);
		return -1;
	}

	wsize = hxcfe_writeFile(fsmng, filehandle, buffer, size);

	free(buffer);

	if( hxcfe_closeFile(fsmng, filehandle) != HXCFE_NOERROR || wsize != size )
	{
		hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Can't add %s (%d bytes) : No more space on the disk or directory full !",hostpath,size);
		free(path);
		return -1;
	}

	hxcfe->hxc_printf(MSG_INFO_1,"ENSONIQFS : %s added (%d bytes)",path,size);

	free(path);

	return 0;
}

// Add the files of a host folder to the disk directory "dirpath" (NULL :
// automatic VFX-SD / SD-1 / TS sub directory).
static int add_folder(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * folder, char * dirpath, int32_t family, int depth)
{
	void * ffhandle;
	filefoundinfo ffi;
	char * fullpath;
	char * subpath;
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
				subpath = malloc( ( dirpath ? strlen(dirpath) : 0 ) + strlen(ffi.filename) + 2 );
				if(!subpath)
				{
					free(fullpath);
					ret = -1;
					break;
				}

				sprintf(subpath,"%s/%s",dirpath ? dirpath : "",ffi.filename);

				if( family == ENS_FAMILY_EPS )
				{
					if( depth >= ENSFS_MAX_DEPTH || ffi.filename[0] == '.' )
					{
						hxcfe->hxc_printf(MSG_WARNING,"ENSONIQFS : Folder %s skipped",fullpath);
					}
					else if( hxcfe_createDir(fsmng, subpath) != HXCFE_NOERROR )
					{
						hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Can't create the directory %s !",subpath);
						ret = -1;
					}
					else
					{
						ret = add_folder(hxcfe, fsmng, fullpath, subpath, family, depth + 1);
					}
				}
				else
				{
					// VFX-SD / SD-1 / TS : fixed sub directories only.
					if( !dirpath && dir_free_entries(fsmng, subpath) >= 0 )
						ret = add_folder(hxcfe, fsmng, fullpath, subpath, family, depth + 1);
					else
						hxcfe->hxc_printf(MSG_WARNING,"ENSONIQFS : Folder %s skipped (fixed sub directories on this disk)",fullpath);
				}

				free(subpath);
			}
			else
			{
				ret = add_file(hxcfe, fsmng, fullpath, ffi.filename, ( family == ENS_FAMILY_EPS && !dirpath ) ? "" : dirpath);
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

// Build the floppy from an Ensoniq XML disk layout and an image.
static int build_floppy( HXCFE_IMGLDR * imgldr_ctx, HXCFE_FLOPPY * floppydisk, const ensfs_format_t * format, uint8_t * image, int32_t size )
{
	HXCFE_XMLLDR * xmlldr;
	HXCFE_FLOPPY * fp;
	int32_t layoutid;

	xmlldr = hxcfe_initXmlFloppy( imgldr_ctx->hxcfe );
	if( !xmlldr )
		return HXCFE_INTERNALERROR;

	layoutid = hxcfe_getXmlLayoutID( xmlldr, (char*)format->xml_layout );
	if( layoutid < 0 || hxcfe_selectXmlFloppyLayout( xmlldr, layoutid ) != HXCFE_NOERROR )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : XML disk layout %s not found !",format->xml_layout);
		hxcfe_deinitXmlFloppy( xmlldr );
		return HXCFE_INTERNALERROR;
	}

	fp = hxcfe_generateXmlFloppy( xmlldr, image, size );

	hxcfe_deinitXmlFloppy( xmlldr );

	if( !fp )
		return HXCFE_INTERNALERROR;

	// Move the generated disk to the loader floppy structure.
	memcpy(floppydisk, fp, sizeof(HXCFE_FLOPPY));
	free(fp);

	return HXCFE_NOERROR;
}

int ENSONIQFS_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	HXCFE * hxcfe;
	HXCFE_FSMNG * fsmng;
	fs_plugins_ptr * fsfuncs;
	const ensfs_format_t * format;
	uint8_t * image;
	char label[8];
	char * base;
	struct stat staterep;
	int i,ret;

	hxcfe = imgldr_ctx->hxcfe;

	hxcfe->hxc_printf(MSG_DEBUG,"ENSONIQFS_libLoad_DiskFile %s",imgfile);

	format = get_format(parameters);

	// Disk label from the host folder name (7 characters, upper case)
	memset(label, 0, sizeof(label));
	if( imgfile && strlen(imgfile) )
	{
		base = hxc_getfilenamebase(imgfile, NULL, SYS_PATH_TYPE);
		if( base )
		{
			for(i=0;i<7 && base[i] && base[i] != '.';i++)
			{
				label[i] = base[i];

				if( label[i] >= 'a' && label[i] <= 'z' )
					label[i] = label[i] - 'a' + 'A';

				if( (unsigned char)label[i] < 0x20 || (unsigned char)label[i] > 0x7E )
					label[i] = '-';
			}
		}
	}

	hxcfe->hxc_printf(MSG_INFO_1,"ENSONIQFS : Creating an Ensoniq %s disk (%d blocks, %s layout)",format->name,format->blocks,format->xml_layout);

	image = calloc(format->blocks, ENS_BLOCK_SIZE);
	if(!image)
		return HXCFE_INTERNALERROR;

	if( !ensfs_format(image, format->blocks, format->family, label) )
	{
		free(image);
		return HXCFE_INTERNALERROR;
	}

	ret = build_floppy(imgldr_ctx, floppydisk, format, image, format->blocks * ENS_BLOCK_SIZE);

	free(image);

	if(ret != HXCFE_NOERROR)
		return ret;

	if( !imgfile || !strlen(imgfile) )
	{
		// No source path : blank disk.
		return HXCFE_NOERROR;
	}

	// Mount the new disk with the Ensoniq file system manager and add the files.
	fsmng = hxcfe_initFsManager(hxcfe);
	if(!fsmng)
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return HXCFE_INTERNALERROR;
	}

	ret = HXCFE_INTERNALERROR;

	if( hxcfe_selectFS(fsmng, FS_ENSONIQ) == HXCFE_NOERROR )
	{
		fsfuncs = (fs_plugins_ptr *)fsmng->fn;

		if( fsfuncs->fsmng_mountImage(fsmng, floppydisk) == HXCFE_NOERROR )
		{
			memset(&staterep,0,sizeof(struct stat));
			hxc_stat(imgfile,&staterep);

			if( staterep.st_mode & S_IFDIR )
				ret = add_folder(hxcfe, fsmng, imgfile, NULL, format->family, 0);
			else
				ret = add_file(hxcfe, fsmng, imgfile, hxc_getfilenamebase(imgfile,NULL,SYS_PATH_TYPE), ( format->family == ENS_FAMILY_EPS ) ? "" : NULL);

			ret = ( ret < 0 ) ? HXCFE_BADFILE : HXCFE_NOERROR;

			hxcfe->hxc_printf(MSG_INFO_1,"ENSONIQFS : %d bytes free on the disk",hxcfe_getFreeFsSpace(fsmng));

			hxcfe_umountImage(fsmng);
		}
		else
		{
			hxcfe->hxc_printf(MSG_ERROR,"ENSONIQFS : Can't mount the new Ensoniq disk !");
		}
	}

	hxcfe_deinitFsManager(fsmng);

	if(ret != HXCFE_NOERROR)
		hxcfe_freeFloppy(hxcfe, floppydisk);

	return ret;
}

int ENSONIQFS_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]=PLUGIN_ENSONIQ_FS;
	static const char plug_desc[]="Ensoniq EPS/VFX-SD/SD-1/TS FS Loader";
	static const char plug_ext[]="ensoniqfs";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   ENSONIQFS_libIsValidDiskFile,
		(LOADDISKFILE)      ENSONIQFS_libLoad_DiskFile,
		(WRITEDISKFILE)     0,
		(GETPLUGININFOS)    ENSONIQFS_libGetPluginInfo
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
