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
// File : thomsonfs_loader.c
// Contains: Thomson MO5/TO7/TO8 (BASIC DOS) file system loader
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// This loader creates a Thomson DOS virtual disk from a host folder
// (*.thomsonfs) or from hxcfe_generateFloppy() (empty path : blank disk) :
//
//  - The faces are formatted by the fs_manager fs_thomson module
//    (thomsonfs_format()), the tracks are built by the Thomson FD loader.
//  - The host folder files are then copied to the disk through the file system
//    manager (fs_thomson) : the files of the folder go to the face 0. With the
//    double sided format, the "FACE0" and "FACE1" sub folders files go to the
//    face 0 and 1. The other sub folders are skipped.
//
// Disk formats :
//
//  "thomson_dd80"   : 80 tracks, 1 face,  16 x 256 bytes sectors (320KB)
//  "thomson_dd80ds" : 80 tracks, 2 faces, 16 x 256 bytes sectors (640KB)
//  "thomson_sd40"   : 40 tracks, 1 face,  16 x 128 bytes sectors (80KB, TO7
//                     5"25 single density)
//
// *.thomsonfs folders : "thomson_dd80" format.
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

#include "fs_manager/fs_thomson/fs_thomson.h"
#include "loaders/fd_loader/fd_loader.h"

#include "plugins_id.h"

#include "thomsonfs_loader.h"

#define THOMSONFS_MAX_FILE_SIZE ( 1024 * 1024 )

typedef struct thomsonfs_format_
{
	const char * name;
	int32_t tracks;
	int32_t faces;
	int32_t sector_size;
}thomsonfs_format_t;

static const thomsonfs_format_t thomsonfs_formats[]=
{
	{ "thomson_dd80",   80, 1, 256 },   // Default format
	{ "thomson_dd80ds", 80, 2, 256 },
	{ "thomson_sd40",   40, 1, 128 },
	{ "thomson",        80, 1, 256 },
	{ NULL,              0, 0,   0 }
};

int THOMSONFS_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"THOMSONFS_libIsValidDiskFile");

	if(imgfile)
	{
		if( imgfile->is_dir && hxc_checkfileext(imgfile->path,"thomsonfs",SYS_PATH_TYPE) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"THOMSONFS_libIsValidDiskFile : Thomson FS folder !");
			return HXCFE_VALIDFILE;
		}

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"THOMSONFS_libIsValidDiskFile : non Thomson FS folder !");
		return HXCFE_BADFILE;
	}

	return HXCFE_BADPARAMETER;
}

static const thomsonfs_format_t * get_format(void * parameters)
{
	int i;

	if(parameters)
	{
		i = 0;
		while( thomsonfs_formats[i].name )
		{
			if( !strcmp(thomsonfs_formats[i].name, (char*)parameters) )
				return &thomsonfs_formats[i];

			i++;
		}
	}

	return &thomsonfs_formats[0];
}

// Disk name from the host folder name (letters, digits, '-', '_', upper case).
static void make_name(char * imgfile, char * name)
{
	char * base;
	int i,j;
	char c;

	memset(name, 0, 9);

	if( !imgfile || !strlen(imgfile) )
		return;

	base = hxc_getfilenamebase(imgfile, NULL, SYS_PATH_TYPE);

	j = 0;
	for(i=0; base && base[i] && base[i] != '.' && j < 8; i++)
	{
		c = base[i];

		if( c >= 'a' && c <= 'z' )
			c = c - 'a' + 'A';

		if( ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || c == '-' || c == '_' )
			name[j++] = c;
	}
}

// Copy one host file into the disk face.
// Returns 0 if done or skipped, -1 if the face is full / on access error.
static int add_file(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * hostpath, char * name, char * prefix)
{
	FILE * f;
	int32_t size,wsize,filehandle;
	unsigned char * buffer;
	char path[64];

	if( name[0] == '.' )
	{
		hxcfe->hxc_printf(MSG_DEBUG,"THOMSONFS : Hidden file %s skipped",hostpath);
		return 0;
	}

	if( strlen(name) > 12 )
	{
		hxcfe->hxc_printf(MSG_WARNING,"THOMSONFS : %s skipped (the name doesn't fit the 8.3 Thomson format)",hostpath);
		return 0;
	}

	snprintf(path,sizeof(path),"%s/%s",prefix,name);

	// Thomson names are upper case : two host files may end up with the same name.
	filehandle = hxcfe_openFile(fsmng, path);
	if( filehandle > 0 )
	{
		hxcfe_closeFile(fsmng, filehandle);
		hxcfe->hxc_printf(MSG_WARNING,"THOMSONFS : %s skipped (same name already present on the disk)",hostpath);
		return 0;
	}

	f = hxc_fopen(hostpath,"rb");
	if(!f)
	{
		hxcfe->hxc_printf(MSG_ERROR,"THOMSONFS : Can't open %s !",hostpath);
		return -1;
	}

	size = hxc_fgetsize(f);
	if( size < 0 || size > THOMSONFS_MAX_FILE_SIZE )
	{
		hxcfe->hxc_printf(MSG_ERROR,"THOMSONFS : %s is too big (%d bytes) !",hostpath,size);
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
			hxcfe->hxc_printf(MSG_ERROR,"THOMSONFS : %s read error !",hostpath);
			free(buffer);
			hxc_fclose(f);
			return -1;
		}
	}

	hxc_fclose(f);

	filehandle = hxcfe_createFile(fsmng, path);
	if( filehandle <= 0 )
	{
		hxcfe->hxc_printf(MSG_WARNING,"THOMSONFS : %s skipped (invalid Thomson file name or directory full)",hostpath);
		free(buffer);
		return 0;
	}

	wsize = 0;
	if(size)
		wsize = hxcfe_writeFile(fsmng, filehandle, buffer, size);

	free(buffer);

	if( hxcfe_closeFile(fsmng, filehandle) != HXCFE_NOERROR || wsize != size )
	{
		hxcfe->hxc_printf(MSG_ERROR,"THOMSONFS : Can't add %s (%d bytes) : No more space on the disk !",hostpath,size);
		hxcfe_deleteFile(fsmng, path);
		return -1;
	}

	hxcfe->hxc_printf(MSG_INFO_1,"THOMSONFS : %s added (%d bytes)",path,size);

	return 0;
}

static int is_face_folder(const char * name, int * face)
{
	if( strlen(name) == 5 && ( name[0] == 'F' || name[0] == 'f' ) && ( name[1] == 'A' || name[1] == 'a' ) &&
		( name[2] == 'C' || name[2] == 'c' ) && ( name[3] == 'E' || name[3] == 'e' ) && ( name[4] == '0' || name[4] == '1' ) )
	{
		*face = name[4] - '0';
		return 1;
	}

	return 0;
}

// Add the files of a host folder. prefix : "" (single face) or "/FACEx".
static int add_folder(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * folder, char * prefix, int faces, int root)
{
	void * ffhandle;
	filefoundinfo ffi;
	char * fullpath;
	char subprefix[16];
	int ret,found,face;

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
				if( root && faces > 1 && is_face_folder(ffi.filename, &face) )
				{
					sprintf(subprefix,"/FACE%d",face);
					ret = add_folder(hxcfe, fsmng, fullpath, subprefix, faces, 0);
				}
				else
				{
					hxcfe->hxc_printf(MSG_WARNING,"THOMSONFS : Folder %s skipped",fullpath);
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

int THOMSONFS_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	HXCFE * hxcfe;
	HXCFE_FSMNG * fsmng;
	fs_plugins_ptr * fsfuncs;
	const thomsonfs_format_t * format;
	uint8_t * image;
	int32_t face_size,size,i;
	char name[9];
	char * prefix;
	struct stat staterep;
	int ret;

	hxcfe = imgldr_ctx->hxcfe;

	hxcfe->hxc_printf(MSG_DEBUG,"THOMSONFS_libLoad_DiskFile %s",imgfile);

	format = get_format(parameters);
	make_name(imgfile, name);

	hxcfe->hxc_printf(MSG_INFO_1,"THOMSONFS : Creating a Thomson DOS disk : %d tracks, %d face(s), %d bytes sectors, name \"%s\"",format->tracks,format->faces,format->sector_size,name);

	// Blank formatted faces (FD image layout : face after face).
	face_size = format->tracks * 16 * format->sector_size;
	size = face_size * format->faces;

	image = malloc(size);
	if(!image)
		return HXCFE_INTERNALERROR;

	for(i=0;i<format->faces;i++)
	{
		if( !thomsonfs_format(&image[i * face_size], format->tracks, format->sector_size, name) )
		{
			free(image);
			return HXCFE_INTERNALERROR;
		}
	}

	ret = fd_build_floppy(imgldr_ctx, floppydisk, NULL, image, size);

	free(image);

	if(ret != HXCFE_NOERROR)
		return ret;

	if( !imgfile || !strlen(imgfile) )
	{
		// No source path : blank disk.
		return HXCFE_NOERROR;
	}

	// Mount the new disk with the Thomson file system manager and add the files.
	fsmng = hxcfe_initFsManager(hxcfe);
	if(!fsmng)
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return HXCFE_INTERNALERROR;
	}

	ret = HXCFE_INTERNALERROR;

	if( hxcfe_selectFS(fsmng, FS_THOMSON) == HXCFE_NOERROR )
	{
		fsfuncs = (fs_plugins_ptr *)fsmng->fn;

		if( fsfuncs->fsmng_mountImage(fsmng, floppydisk) == HXCFE_NOERROR )
		{
			prefix = ( format->faces > 1 ) ? "/FACE0" : "";

			memset(&staterep,0,sizeof(struct stat));
			hxc_stat(imgfile,&staterep);

			if( staterep.st_mode & S_IFDIR )
				ret = add_folder(hxcfe, fsmng, imgfile, prefix, format->faces, 1);
			else
				ret = add_file(hxcfe, fsmng, imgfile, hxc_getfilenamebase(imgfile,NULL,SYS_PATH_TYPE), prefix);

			ret = ( ret < 0 ) ? HXCFE_BADFILE : HXCFE_NOERROR;

			hxcfe->hxc_printf(MSG_INFO_1,"THOMSONFS : %d bytes free on the disk",hxcfe_getFreeFsSpace(fsmng));

			hxcfe_umountImage(fsmng);
		}
		else
		{
			hxcfe->hxc_printf(MSG_ERROR,"THOMSONFS : Can't mount the new Thomson disk !");
		}
	}

	hxcfe_deinitFsManager(fsmng);

	if(ret != HXCFE_NOERROR)
		hxcfe_freeFloppy(hxcfe, floppydisk);

	return ret;
}

int THOMSONFS_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]=PLUGIN_THOMSON_FS;
	static const char plug_desc[]="Thomson MO5/TO7/TO8 DOS FS Loader";
	static const char plug_ext[]="thomsonfs";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   THOMSONFS_libIsValidDiskFile,
		(LOADDISKFILE)      THOMSONFS_libLoad_DiskFile,
		(WRITEDISKFILE)     0,
		(GETPLUGININFOS)    THOMSONFS_libGetPluginInfo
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
