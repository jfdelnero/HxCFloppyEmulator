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
// File : liffs_loader.c
// Contains: HP LIF file system loader
//
// Written by: Jean-François DEL NERO
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// This loader creates a HP LIF virtual disk from a host folder (*.liffs) or
// from hxcfe_generateFloppy() (empty path : blank disk) :
//
//  - The blank formatted disk is generated from the LIF XML disk layouts
//    (volume header + empty directory).
//  - The host folder files are then copied to the disk through the file system
//    manager (fs_lif). A "NAME.TTTT" host file (TTTT : 4 hexadecimal digits)
//    gets the LIF file type 0xTTTT, the other files get the type 0x0001
//    (LIF ASCII). LIF has no folder : sub folders are skipped.
//
// Disk formats :
//
//  "lif525_264" : LIF_5_25_264KB XML layout (5"25, 35 cylinders, 2 sides)
//  "lif35_264"  : LIF_3_50_264KB XML layout (3"5, 66 cylinders, 1 side)
//  "lif35_616"  : LIF_3_50_616KB XML layout (3"5, 80 cylinders, 2 sides)
//  "lif35_1232" : LIF_3_5O_1232KB XML layout (3"5 HD, 80 cylinders, 2 sides)
//  "lif35_770"  : LIF_3_50_770KB XML layout (3"5 HP 16500, 80 cylinders, 2 sides,
//                 5 x 1024 bytes sectors)
//
// *.liffs folders : "lif35_616" format.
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

#include "loaders/hplif_loader/hplif_loader.h"

#include "plugins_id.h"

#include "liffs_loader.h"

#define LIFFS_MAX_FILE_SIZE     ( 16 * 1024 * 1024 )

int LIFFS_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"LIFFS_libIsValidDiskFile");

	if(imgfile)
	{
		if( imgfile->is_dir && hxc_checkfileext(imgfile->path,"liffs",SYS_PATH_TYPE) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"LIFFS_libIsValidDiskFile : LIF FS folder !");
			return HXCFE_VALIDFILE;
		}

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"LIFFS_libIsValidDiskFile : non LIF FS folder !");
		return HXCFE_BADFILE;
	}

	return HXCFE_BADPARAMETER;
}

// Copy one host file into the LIF disk.
// Returns 0 if done or skipped, -1 if the disk is full / on access error.
static int add_file(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * hostpath, char * name)
{
	FILE * f;
	int32_t size,wsize,filehandle;
	unsigned char * buffer;
	char lifpath[80];

	if( name[0] == '.' )
	{
		hxcfe->hxc_printf(MSG_DEBUG,"LIFFS : Hidden file %s skipped",hostpath);
		return 0;
	}

	if( strlen(name) > 64 )
	{
		hxcfe->hxc_printf(MSG_WARNING,"LIFFS : %s skipped (invalid LIF file name)",hostpath);
		return 0;
	}

	snprintf(lifpath,sizeof(lifpath),"/%s",name);

	// LIF names are upper case and the extension may be dropped : two host files
	// may end up with the same name.
	filehandle = hxcfe_openFile(fsmng, lifpath);
	if( filehandle > 0 )
	{
		hxcfe_closeFile(fsmng, filehandle);
		hxcfe->hxc_printf(MSG_WARNING,"LIFFS : %s skipped (same LIF name already present on the disk)",hostpath);
		return 0;
	}

	f = hxc_fopen(hostpath,"rb");
	if(!f)
	{
		hxcfe->hxc_printf(MSG_ERROR,"LIFFS : Can't open %s !",hostpath);
		return -1;
	}

	size = hxc_fgetsize(f);
	if( size < 0 || size > LIFFS_MAX_FILE_SIZE )
	{
		hxcfe->hxc_printf(MSG_ERROR,"LIFFS : %s is too big (%d bytes) !",hostpath,size);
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
			hxcfe->hxc_printf(MSG_ERROR,"LIFFS : %s read error !",hostpath);
			free(buffer);
			hxc_fclose(f);
			return -1;
		}
	}

	hxc_fclose(f);

	filehandle = hxcfe_createFile(fsmng, lifpath);
	if( filehandle <= 0 )
	{
		hxcfe->hxc_printf(MSG_WARNING,"LIFFS : %s skipped (invalid LIF file name or directory full)",hostpath);
		free(buffer);
		return 0;
	}

	wsize = 0;
	if(size)
		wsize = hxcfe_writeFile(fsmng, filehandle, buffer, size);

	free(buffer);

	if( hxcfe_closeFile(fsmng, filehandle) != HXCFE_NOERROR || wsize != size )
	{
		hxcfe->hxc_printf(MSG_ERROR,"LIFFS : Can't add %s (%d bytes) : No more space on the disk !",hostpath,size);
		hxcfe_deleteFile(fsmng, lifpath);
		return -1;
	}

	hxcfe->hxc_printf(MSG_INFO_1,"LIFFS : %s added (%d bytes)",lifpath,size);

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
				hxcfe->hxc_printf(MSG_WARNING,"LIFFS : Folder %s skipped (no folder on LIF disks)",fullpath);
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

int LIFFS_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	HXCFE * hxcfe;
	HXCFE_FSMNG * fsmng;
	fs_plugins_ptr * fsfuncs;
	const hplif_layout * layout;
	struct stat staterep;
	int ret;

	hxcfe = imgldr_ctx->hxcfe;

	hxcfe->hxc_printf(MSG_DEBUG,"LIFFS_libLoad_DiskFile %s",imgfile);

	layout = hplif_get_layout_by_fsname( (char*)parameters );

	hxcfe->hxc_printf(MSG_INFO_1,"LIFFS : Creating a HP LIF disk (%s layout)",layout->xml_layout);

	// Blank formatted LIF disk
	ret = hplif_build_floppy( imgldr_ctx, floppydisk, layout, NULL, 0 );
	if(ret != HXCFE_NOERROR)
		return ret;

	if( !imgfile || !strlen(imgfile) )
	{
		// No source path : blank disk.
		return HXCFE_NOERROR;
	}

	// Mount the new disk with the LIF file system manager and add the files.
	fsmng = hxcfe_initFsManager(hxcfe);
	if(!fsmng)
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return HXCFE_INTERNALERROR;
	}

	ret = HXCFE_INTERNALERROR;

	if( hxcfe_selectFS(fsmng, FS_LIF) == HXCFE_NOERROR )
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

			hxcfe->hxc_printf(MSG_INFO_1,"LIFFS : %d bytes free on the disk",hxcfe_getFreeFsSpace(fsmng));

			hxcfe_umountImage(fsmng);
		}
		else
		{
			hxcfe->hxc_printf(MSG_ERROR,"LIFFS : Can't mount the new LIF disk !");
		}
	}

	hxcfe_deinitFsManager(fsmng);

	if(ret != HXCFE_NOERROR)
		hxcfe_freeFloppy(hxcfe, floppydisk);

	return ret;
}

int LIFFS_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]=PLUGIN_LIF_FS;
	static const char plug_desc[]="HP LIF FS Loader";
	static const char plug_ext[]="liffs";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   LIFFS_libIsValidDiskFile,
		(LOADDISKFILE)      LIFFS_libLoad_DiskFile,
		(WRITEDISKFILE)     0,
		(GETPLUGININFOS)    LIFFS_libGetPluginInfo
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
