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
// File : dos33fs_loader.c
// Contains: Apple II DOS 3.3 file system disk generator
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// This loader creates an Apple II DOS 3.3 virtual disk from a host folder
// (*.dos33fs) or from hxcfe_generateFloppy() (empty path : blank disk) :
//
//  - The disk is formatted by the fs_manager fs_apple_dos module
//    (dos33fs_format() : VTOC, catalog, DOS tracks 0-2 reserved, non bootable),
//    the tracks are built by the Apple II DO/PO loader (apple2_build_floppy()).
//  - The host folder files are then copied to the disk through the file system
//    manager (fs_apple_dos). DOS 3.3 has no directory : the sub folders are
//    skipped.
//  - Host names are converted to DOS 3.3 names (upper case, ',' and control
//    characters replaced, 30 characters max). A "#TTAAAA" suffix (CiderPress
//    convention) gives the file type (ProDOS type equivalent) and the binary
//    files load address.
//
// Disk formats :
//
//  "dos33_140" : 5"1/4 140KB (35 tracks, 16 sectors, volume 254)
//
// *.dos33fs folders : "dos33_140" format.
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

#include "fs_manager/fs_apple_dos/fs_apple_dos.h"
#include "loaders/apple2_do_loader/apple2_do_loader.h"

#include "plugins_id.h"

#include "dos33fs_loader.h"

#define DOS33FS_MAX_FILE_SIZE ( 140 * 1024 )

typedef struct dos33fs_format_
{
	const char * name;
	int32_t tracks;
}dos33fs_format_t;

static const dos33fs_format_t dos33fs_formats[]=
{
	{ "dos33_140", 35 },   // Default format
	{ "dos33",     35 },
	{ NULL,         0 }
};

int DOS33FS_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"DOS33FS_libIsValidDiskFile");

	if(imgfile)
	{
		if( imgfile->is_dir && hxc_checkfileext(imgfile->path,"dos33fs",SYS_PATH_TYPE) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"DOS33FS_libIsValidDiskFile : DOS 3.3 FS folder !");
			return HXCFE_VALIDFILE;
		}

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"DOS33FS_libIsValidDiskFile : non DOS 3.3 FS folder !");
		return HXCFE_BADFILE;
	}

	return HXCFE_BADPARAMETER;
}

static const dos33fs_format_t * get_format(void * parameters)
{
	int i;

	if(parameters)
	{
		i = 0;
		while( dos33fs_formats[i].name )
		{
			if( !strcmp(dos33fs_formats[i].name, (char*)parameters) )
				return &dos33fs_formats[i];

			i++;
		}
	}

	return &dos33fs_formats[0];
}

static int is_hex(char c)
{
	return ( c >= '0' && c <= '9' ) || ( c >= 'a' && c <= 'f' ) || ( c >= 'A' && c <= 'F' );
}

// Host name -> DOS 3.3 name (+ "#TTAAAA" suffix kept). Returns 0 if no valid name.
static int make_dos33_name(const char * hostname, char * name, int keep_suffix)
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
	for(i=0;i<len && j<30;i++)
	{
		c = hostname[i];

		if( c >= 'a' && c <= 'z' )
			c = c - 'a' + 'A';

		if( (unsigned char)c < 0x20 || (unsigned char)c > 0x7E || c == ',' )
			c = '.';

		if( !j && !( c >= 'A' && c <= 'Z' ) )
		{
			if( c == '.' || c == ' ' )
				continue;

			name[j++] = 'X';
			if( j >= 30 )
				break;
		}

		name[j++] = c;
	}

	// No trailing spaces
	while( j && name[j-1] == ' ' )
		j--;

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
	char name[48];
	char path[1024];
	char basepath[1024];

	if( hostname[0] == '.' )
	{
		hxcfe->hxc_printf(MSG_DEBUG,"DOS33FS : Hidden file %s skipped",hostpath);
		return 0;
	}

	if( !make_dos33_name(hostname, name, 1) )
	{
		hxcfe->hxc_printf(MSG_WARNING,"DOS33FS : %s skipped (invalid name)",hostpath);
		return 0;
	}

	snprintf(path,sizeof(path),"%s/%s",prefix,name);

	// Name without the type suffix
	make_dos33_name(hostname, name, 0);
	snprintf(basepath,sizeof(basepath),"%s/%s",prefix,name);

	// Two host files may end up with the same DOS 3.3 name.
	filehandle = hxcfe_openFile(fsmng, basepath);
	if( filehandle > 0 )
	{
		hxcfe_closeFile(fsmng, filehandle);
		hxcfe->hxc_printf(MSG_WARNING,"DOS33FS : %s skipped (same name already present on the disk : %s)",hostpath,basepath);
		return 0;
	}

	f = hxc_fopen(hostpath,"rb");
	if(!f)
	{
		hxcfe->hxc_printf(MSG_ERROR,"DOS33FS : Can't open %s !",hostpath);
		return -1;
	}

	size = hxc_fgetsize(f);
	if( size < 0 || size > DOS33FS_MAX_FILE_SIZE )
	{
		hxcfe->hxc_printf(MSG_ERROR,"DOS33FS : %s is too big (%d bytes) !",hostpath,size);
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
			hxcfe->hxc_printf(MSG_ERROR,"DOS33FS : %s read error !",hostpath);
			free(buffer);
			hxc_fclose(f);
			return -1;
		}
	}

	hxc_fclose(f);

	filehandle = hxcfe_createFile(fsmng, path);
	if( filehandle <= 0 )
	{
		hxcfe->hxc_printf(MSG_WARNING,"DOS33FS : %s skipped (invalid DOS 3.3 file name)",hostpath);
		free(buffer);
		return 0;
	}

	wsize = 0;
	if(size)
		wsize = hxcfe_writeFile(fsmng, filehandle, buffer, size);

	free(buffer);

	if( hxcfe_closeFile(fsmng, filehandle) != HXCFE_NOERROR || wsize != size )
	{
		hxcfe->hxc_printf(MSG_ERROR,"DOS33FS : Can't add %s (%d bytes) : No more space on the disk / catalog full !",hostpath,size);
		hxcfe_deleteFile(fsmng, basepath);
		return -1;
	}

	hxcfe->hxc_printf(MSG_INFO_1,"DOS33FS : %s added (%d bytes)",basepath,size);

	return 0;
}

// Add the files of a host folder (DOS 3.3 : no sub directory).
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
				hxcfe->hxc_printf(MSG_WARNING,"DOS33FS : Folder %s skipped (DOS 3.3 has no directory)",fullpath);
			else
				ret = add_file(hxcfe, fsmng, fullpath, ffi.filename, "");

			free(fullpath);

			if(ret < 0)
				break;
		}

		found = hxc_find_next_file(ffhandle, folder, "*.*", &ffi);
	}while(found);

	hxc_find_close(ffhandle);

	return ret;
}

int DOS33FS_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	HXCFE * hxcfe;
	HXCFE_FSMNG * fsmng;
	fs_plugins_ptr * fsfuncs;
	const dos33fs_format_t * format;
	uint8_t * image;
	int32_t size;
	struct stat staterep;
	int ret;

	hxcfe = imgldr_ctx->hxcfe;

	hxcfe->hxc_printf(MSG_DEBUG,"DOS33FS_libLoad_DiskFile %s",imgfile);

	format = get_format(parameters);

	hxcfe->hxc_printf(MSG_INFO_1,"DOS33FS : Creating a DOS 3.3 disk : %d tracks, volume 254",format->tracks);

	size = format->tracks * 16 * DOS33_SECTOR_SIZE;

	image = calloc(1, size);
	if(!image)
		return HXCFE_INTERNALERROR;

	if( !dos33fs_format(image, format->tracks, 254) )
	{
		free(image);
		return HXCFE_INTERNALERROR;
	}

	ret = apple2_build_floppy(imgldr_ctx, floppydisk, image, size, 0);

	free(image);

	if(ret != HXCFE_NOERROR)
		return ret;

	if( !imgfile || !strlen(imgfile) )
	{
		// No source path : blank disk.
		return HXCFE_NOERROR;
	}

	// Mount the new disk with the DOS 3.3 file system manager and add the files.
	fsmng = hxcfe_initFsManager(hxcfe);
	if(!fsmng)
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return HXCFE_INTERNALERROR;
	}

	ret = HXCFE_INTERNALERROR;

	if( hxcfe_selectFS(fsmng, FS_APPLE_DOS33) == HXCFE_NOERROR )
	{
		fsfuncs = (fs_plugins_ptr *)fsmng->fn;

		if( fsfuncs->fsmng_mountImage(fsmng, floppydisk) == HXCFE_NOERROR )
		{
			memset(&staterep,0,sizeof(struct stat));
			hxc_stat(imgfile,&staterep);

			if( staterep.st_mode & S_IFDIR )
				ret = add_folder(hxcfe, fsmng, imgfile);
			else
				ret = add_file(hxcfe, fsmng, imgfile, hxc_getfilenamebase(imgfile,NULL,SYS_PATH_TYPE), "");

			ret = ( ret < 0 ) ? HXCFE_BADFILE : HXCFE_NOERROR;

			hxcfe->hxc_printf(MSG_INFO_1,"DOS33FS : %d bytes free on the disk",hxcfe_getFreeFsSpace(fsmng));

			hxcfe_umountImage(fsmng);
		}
		else
		{
			hxcfe->hxc_printf(MSG_ERROR,"DOS33FS : Can't mount the new DOS 3.3 disk !");
		}
	}

	hxcfe_deinitFsManager(fsmng);

	if(ret != HXCFE_NOERROR)
		hxcfe_freeFloppy(hxcfe, floppydisk);

	return ret;
}

int DOS33FS_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]=PLUGIN_APPLE2_DOS33_FS;
	static const char plug_desc[]="Apple II DOS 3.3 FS Loader";
	static const char plug_ext[]="dos33fs";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   DOS33FS_libIsValidDiskFile,
		(LOADDISKFILE)      DOS33FS_libLoad_DiskFile,
		(WRITEDISKFILE)     0,
		(GETPLUGININFOS)    DOS33FS_libGetPluginInfo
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
