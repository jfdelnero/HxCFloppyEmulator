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
// File : korgdss1fs_loader.c
// Contains: Korg DSS-1 file system disk generator
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// This loader creates a Korg DSS-1 virtual disk from a host folder
// (*.korgdss1fs) or from hxcfe_generateFloppy() (empty path : blank disk) :
//
//  - The disk is formatted by the fs_manager fs_korgdss1 module, the files of
//    the host folder are then copied to the disk through the file system
//    manager (flat file system : the sub folders are skipped).
//  - Host file names : "NAME.TYP" -> 8 characters name, 3 characters type.
//
// Disk format : 3"1/2 DSDD 80 tracks, 2 sides, 5 x 1024 bytes MFM sectors
// (IDs 1 to 5), 300 RPM, 250 kbit/s.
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

#include "fs_manager/fs_korgdss1/fs_korgdss1.h"

#include "plugins_id.h"

#include "korgdss1fs_loader.h"

#define DSSFS_RPM       300
#define DSSFS_BITRATE   250000
#define DSSFS_GAP3      116

int KORGDSS1FS_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"KORGDSS1FS_libIsValidDiskFile");

	if(imgfile)
	{
		if( imgfile->is_dir && hxc_checkfileext(imgfile->path,"korgdss1fs",SYS_PATH_TYPE) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"KORGDSS1FS_libIsValidDiskFile : Korg DSS-1 FS folder !");
			return HXCFE_VALIDFILE;
		}

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"KORGDSS1FS_libIsValidDiskFile : non Korg DSS-1 FS folder !");
		return HXCFE_BADFILE;
	}

	return HXCFE_BADPARAMETER;
}

// Copy one host file to the disk.
// Returns 0 if done or skipped, -1 if the disk is full / on access error.
static int add_file(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * hostpath, char * hostname)
{
	FILE * f;
	int32_t size,wsize,filehandle;
	unsigned char * buffer;
	char * path;
	char * dot;

	if( hostname[0] == '.' )
	{
		hxcfe->hxc_printf(MSG_DEBUG,"KORGDSS1FS : Hidden file %s skipped",hostpath);
		return 0;
	}

	f = hxc_fopen(hostpath,"rb");
	if(!f)
	{
		hxcfe->hxc_printf(MSG_ERROR,"KORGDSS1FS : Can't open %s !",hostpath);
		return -1;
	}

	size = hxc_fgetsize(f);
	if( size < 0 || size > DSS_DATA_SECTORS * DSS_SECTOR_SIZE )
	{
		hxcfe->hxc_printf(MSG_ERROR,"KORGDSS1FS : %s is too big (%d bytes) !",hostpath,size);
		hxc_fclose(f);
		return -1;
	}

	buffer = malloc(size + 1);
	if(!buffer)
	{
		hxc_fclose(f);
		return -1;
	}

	if( size && fread(buffer,size,1,f) != 1 )
	{
		hxcfe->hxc_printf(MSG_ERROR,"KORGDSS1FS : %s read error !",hostpath);
		free(buffer);
		hxc_fclose(f);
		return -1;
	}

	hxc_fclose(f);

	dot = strrchr(hostname,'.');
	if( ( dot && ( dot - hostname > 8 || strlen(dot + 1) > 3 ) ) || ( !dot && strlen(hostname) > 8 ) )
		hxcfe->hxc_printf(MSG_WARNING,"KORGDSS1FS : %s : name truncated (8 characters name, 3 characters type)",hostpath);

	if( size % DSS_SECTOR_SIZE )
		hxcfe->hxc_printf(MSG_WARNING,"KORGDSS1FS : %s : size (%d bytes) not a multiple of 1024 bytes, padded with 0x00",hostpath,size);

	path = malloc(strlen(hostname) + 2);
	if(!path)
	{
		free(buffer);
		return -1;
	}

	sprintf(path,"/%s",hostname);

	filehandle = hxcfe_createFile(fsmng, path);
	if( filehandle <= 0 )
	{
		hxcfe->hxc_printf(MSG_ERROR,"KORGDSS1FS : Can't create %s !",path);
		free(path);
		free(buffer);
		return -1;
	}

	wsize = hxcfe_writeFile(fsmng, filehandle, buffer, size);

	free(buffer);

	if( hxcfe_closeFile(fsmng, filehandle) != HXCFE_NOERROR || wsize != size )
	{
		hxcfe->hxc_printf(MSG_ERROR,"KORGDSS1FS : Can't add %s (%d bytes) : No more space or directory entry on the disk !",hostpath,size);
		free(path);
		return -1;
	}

	hxcfe->hxc_printf(MSG_INFO_1,"KORGDSS1FS : %s added (%d bytes)",path,size);

	free(path);

	return 0;
}

// Add the files of a host folder to the disk.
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
			{
				hxcfe->hxc_printf(MSG_WARNING,"KORGDSS1FS : Folder %s skipped (no sub directory on the Korg DSS-1 disks)",fullpath);
			}
			else
			{
				ret = add_file(hxcfe, fsmng, fullpath, ffi.filename);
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

// Build the tracks from the disk image (cylinder / head / sector order).
static int build_floppy( HXCFE_IMGLDR * imgldr_ctx, HXCFE_FLOPPY * floppydisk, uint8_t * image )
{
	HXCFE_SECTCFG sectorconfig[DSS_SECTORS];
	HXCFE_CYLINDER * currentcylinder;
	int32_t offset;
	int i,j,k;

	floppydisk->floppyNumberOfTrack = DSS_CYLINDERS;
	floppydisk->floppyNumberOfSide = DSS_HEADS;
	floppydisk->floppySectorPerTrack = DSS_SECTORS;
	floppydisk->floppyBitRate = DSSFS_BITRATE;
	floppydisk->floppyiftype = GENERIC_SHUGART_DD_FLOPPYMODE;

	floppydisk->tracks = (HXCFE_CYLINDER**)calloc( 1, sizeof(HXCFE_CYLINDER*) * floppydisk->floppyNumberOfTrack );
	if( !floppydisk->tracks )
		return HXCFE_INTERNALERROR;

	offset = 0;

	for(j=0;j<floppydisk->floppyNumberOfTrack;j++)
	{
		floppydisk->tracks[j] = allocCylinderEntry(DSSFS_RPM,floppydisk->floppyNumberOfSide);
		currentcylinder = floppydisk->tracks[j];
		if( !currentcylinder )
			return HXCFE_INTERNALERROR;

		for(i=0;i<floppydisk->floppyNumberOfSide;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j<<1) + (i&1),floppydisk->floppyNumberOfTrack*2 );

			memset(sectorconfig,0,sizeof(sectorconfig));

			for(k=0;k<DSS_SECTORS;k++)
			{
				sectorconfig[k].cylinder = j;
				sectorconfig[k].head = i;
				sectorconfig[k].sector = k + 1;
				sectorconfig[k].bitrate = DSSFS_BITRATE;
				sectorconfig[k].gap3 = DSSFS_GAP3;
				sectorconfig[k].sectorsize = DSS_SECTOR_SIZE;
				sectorconfig[k].input_data = &image[offset];
				sectorconfig[k].trackencoding = IBMFORMAT_DD;

				offset += DSS_SECTOR_SIZE;
			}

			currentcylinder->sides[i] = tg_generateTrackEx(DSS_SECTORS,sectorconfig,1,0,DSSFS_BITRATE,DSSFS_RPM,IBMFORMAT_DD,0,2500,-2500);
		}
	}

	hxcfe_imgCallProgressCallback(imgldr_ctx,floppydisk->floppyNumberOfTrack*2,floppydisk->floppyNumberOfTrack*2 );

	return HXCFE_NOERROR;
}

int KORGDSS1FS_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	HXCFE * hxcfe;
	HXCFE_FSMNG * fsmng;
	fs_plugins_ptr * fsfuncs;
	uint8_t * image;
	struct stat staterep;
	int ret;

	hxcfe = imgldr_ctx->hxcfe;

	hxcfe->hxc_printf(MSG_DEBUG,"KORGDSS1FS_libLoad_DiskFile %s",imgfile);

	image = malloc(DSS_NB_SECTORS * DSS_SECTOR_SIZE);
	if(!image)
		return HXCFE_INTERNALERROR;

	korgdss1fs_format(image);

	ret = build_floppy(imgldr_ctx, floppydisk, image);

	free(image);

	if( ret != HXCFE_NOERROR )
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return ret;
	}

	if( !imgfile || !strlen(imgfile) )
	{
		// No source path : blank disk.
		return HXCFE_NOERROR;
	}

	// Mount the new disk with the Korg DSS-1 file system manager and add the files.
	fsmng = hxcfe_initFsManager(hxcfe);
	if(!fsmng)
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return HXCFE_INTERNALERROR;
	}

	ret = HXCFE_INTERNALERROR;

	if( hxcfe_selectFS(fsmng, FS_KORGDSS1) == HXCFE_NOERROR )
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

			hxcfe->hxc_printf(MSG_INFO_1,"KORGDSS1FS : %d bytes free on the disk",hxcfe_getFreeFsSpace(fsmng));

			hxcfe_umountImage(fsmng);
		}
		else
		{
			hxcfe->hxc_printf(MSG_ERROR,"KORGDSS1FS : Can't mount the new Korg DSS-1 disk !");
		}
	}

	hxcfe_deinitFsManager(fsmng);

	if(ret != HXCFE_NOERROR)
		hxcfe_freeFloppy(hxcfe, floppydisk);

	return ret;
}

int KORGDSS1FS_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]=PLUGIN_KORGDSS1_FS;
	static const char plug_desc[]="Korg DSS-1 FS Loader";
	static const char plug_ext[]="korgdss1fs";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   KORGDSS1FS_libIsValidDiskFile,
		(LOADDISKFILE)      KORGDSS1FS_libLoad_DiskFile,
		(WRITEDISKFILE)     0,
		(GETPLUGININFOS)    KORGDSS1FS_libGetPluginInfo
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
