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
// File : irmx86fs_loader.c
// Contains: Intel iRMX 86 file system disk generator
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// This loader creates an iRMX 86 named volume virtual disk from a host folder
// (*.irmx86fs) or from hxcfe_generateFloppy() (empty path : blank disk) :
//
//  - The volume is formatted by the fs_manager fs_irmx86 module
//    (irmx86fs_format() : iRMX 86 R6.0 style volume), the files and the sub
//    folders of the host folder are then copied to the disk through the file
//    system manager.
//  - The volume name is the host folder name (10 characters).
//
// Disk formats :
//
//  "irmx86_5dsdd" : 5"1/4 DSDD 40 tracks, 320KB (track 0 side 0 : 16 x 128
//                   bytes FM sectors, other tracks : 8 x 512 bytes MFM
//                   sectors, 300 RPM, 250 kbit/s)
//  "irmx86_8ssdd" : 8" SSDD 77 tracks, 500KB (track 0 : 26 x 128 bytes FM
//                   sectors, other tracks : 26 x 256 bytes MFM sectors,
//                   360 RPM, 500 kbit/s)
//  "irmx86_3dshd" : 3"1/2 DSHD 80 tracks, 1.44MB (18 x 512 bytes MFM
//                   sectors, 300 RPM, 500 kbit/s)
//
// *.irmx86fs folders : "irmx86_5dsdd" format.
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

#include "fs_manager/fs_irmx86/fs_irmx86.h"

#include "plugins_id.h"

#include "irmx86fs_loader.h"

#define IRMXFS_MAX_FILE_SIZE ( 4 * 1024 * 1024 )
#define IRMXFS_MAX_DEPTH     8

typedef struct irmxfs_format_
{
	const char * name;
	irmx86_geometry geo;
	int32_t rpm;
	int32_t bitrate;
	int32_t interface_mode;
	int32_t t0_gap3;
	int32_t gap3;
}irmxfs_format_t;

static const irmxfs_format_t irmxfs_formats[]=
{
	// Default format
	{ "irmx86_5dsdd",
		{ 40, 2, 16, 128, 1,  8, 512, 0, 5, 512, 200, 0x0F, "iRMX 86F03  ",  { 0x28, 0x00, 0x00, 0x02, 0x10, 0x80, 0x00, 0x00 } },
		300, 250000, GENERIC_SHUGART_DD_FLOPPYMODE, 16, 84 },

	{ "irmx86_8ssdd",
		{ 77, 1, 26, 128, 1, 26, 256, 0, 5, 256, 207, 0x03, "iRMX 86F03  ",  { 0x4D, 0x00, 0x00, 0x01, 0x1A, 0x80, 0x00, 0x00 } },
		360, 500000, GENERIC_SHUGART_DD_FLOPPYMODE, 27, 54 },

	{ "irmx86_3dshd",
		{ 80, 2, 18, 512, 0, 18, 512, 0, 1, 512, 256, 0x1F, "iRMX 286F02 ",  { 0x50, 0x00, 0x02, 0x02, 0x12, 0x00, 0x02, 0x00 } },
		300, 500000, IBMPC_HD_FLOPPYMODE, 84, 84 },

	{ "irmx86",
		{ 40, 2, 16, 128, 1,  8, 512, 0, 5, 512, 200, 0x0F, "iRMX 86F03  ",  { 0x28, 0x00, 0x00, 0x02, 0x10, 0x80, 0x00, 0x00 } },
		300, 250000, GENERIC_SHUGART_DD_FLOPPYMODE, 16, 84 },

	{ NULL, { 0 }, 0, 0, 0, 0, 0 }
};

int IRMX86FS_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"IRMX86FS_libIsValidDiskFile");

	if(imgfile)
	{
		if( imgfile->is_dir && hxc_checkfileext(imgfile->path,"irmx86fs",SYS_PATH_TYPE) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"IRMX86FS_libIsValidDiskFile : iRMX 86 FS folder !");
			return HXCFE_VALIDFILE;
		}

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"IRMX86FS_libIsValidDiskFile : non iRMX 86 FS folder !");
		return HXCFE_BADFILE;
	}

	return HXCFE_BADPARAMETER;
}

static const irmxfs_format_t * get_format(void * parameters)
{
	int i;

	if(parameters)
	{
		i = 0;
		while( irmxfs_formats[i].name )
		{
			if( !strcmp(irmxfs_formats[i].name, (char*)parameters) )
				return &irmxfs_formats[i];

			i++;
		}
	}

	return &irmxfs_formats[0];
}

// Copy one host file into the disk directory "dirpath".
// Returns 0 if done or skipped, -1 if the disk is full / on access error.
static int add_file(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * hostpath, char * hostname, char * dirpath)
{
	FILE * f;
	int32_t size,wsize,filehandle;
	unsigned char * buffer;
	char * path;

	if( hostname[0] == '.' )
	{
		hxcfe->hxc_printf(MSG_DEBUG,"IRMX86FS : Hidden file %s skipped",hostpath);
		return 0;
	}

	f = hxc_fopen(hostpath,"rb");
	if(!f)
	{
		hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : Can't open %s !",hostpath);
		return -1;
	}

	size = hxc_fgetsize(f);
	if( size < 0 || size > IRMXFS_MAX_FILE_SIZE )
	{
		hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : %s is too big (%d bytes) !",hostpath,size);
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
		hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : %s read error !",hostpath);
		free(buffer);
		hxc_fclose(f);
		return -1;
	}

	hxc_fclose(f);

	if( strlen(hostname) > 14 )
		hxcfe->hxc_printf(MSG_WARNING,"IRMX86FS : %s : name truncated to 14 characters",hostpath);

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
		hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : Can't create %s !",path);
		free(path);
		free(buffer);
		return -1;
	}

	wsize = hxcfe_writeFile(fsmng, filehandle, buffer, size);

	free(buffer);

	if( hxcfe_closeFile(fsmng, filehandle) != HXCFE_NOERROR || wsize != size )
	{
		hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : Can't add %s (%d bytes) : No more space or fnode on the disk !",hostpath,size);
		free(path);
		return -1;
	}

	hxcfe->hxc_printf(MSG_INFO_1,"IRMX86FS : %s added (%d bytes)",path,size);

	free(path);

	return 0;
}

// Add the files and sub folders of a host folder to the disk directory "dirpath".
static int add_folder(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * folder, char * dirpath, int depth)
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
				subpath = malloc( strlen(dirpath) + strlen(ffi.filename) + 2 );
				if(!subpath)
				{
					free(fullpath);
					ret = -1;
					break;
				}

				sprintf(subpath,"%s/%s",dirpath,ffi.filename);

				if( depth >= IRMXFS_MAX_DEPTH || ffi.filename[0] == '.' )
				{
					hxcfe->hxc_printf(MSG_WARNING,"IRMX86FS : Folder %s skipped",fullpath);
				}
				else if( hxcfe_createDir(fsmng, subpath) != HXCFE_NOERROR )
				{
					hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : Can't create the directory %s !",subpath);
					ret = -1;
				}
				else
				{
					ret = add_folder(hxcfe, fsmng, fullpath, subpath, depth + 1);
				}

				free(subpath);
			}
			else
			{
				ret = add_file(hxcfe, fsmng, fullpath, ffi.filename, dirpath);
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

// Build the tracks from the volume image (cylinder / head / sector order).
static int build_floppy( HXCFE_IMGLDR * imgldr_ctx, HXCFE_FLOPPY * floppydisk, const irmxfs_format_t * format, uint8_t * image )
{
	const irmx86_geometry * geo;
	HXCFE_SECTCFG * sectorconfig;
	HXCFE_CYLINDER * currentcylinder;
	int32_t offset,nb_sectors,sector_size,fm,gap3;
	int i,j,k;

	geo = &format->geo;

	floppydisk->floppyNumberOfTrack = geo->cylinders;
	floppydisk->floppyNumberOfSide = geo->sides;
	floppydisk->floppySectorPerTrack = geo->sectors;
	floppydisk->floppyBitRate = format->bitrate;
	floppydisk->floppyiftype = format->interface_mode;

	floppydisk->tracks = (HXCFE_CYLINDER**)calloc( 1, sizeof(HXCFE_CYLINDER*) * floppydisk->floppyNumberOfTrack );
	sectorconfig = (HXCFE_SECTCFG*)calloc( 1, sizeof(HXCFE_SECTCFG) * ( geo->sectors > geo->t0_sectors ? geo->sectors : geo->t0_sectors ) );
	if( !floppydisk->tracks || !sectorconfig )
	{
		free(floppydisk->tracks);
		floppydisk->tracks = NULL;
		free(sectorconfig);
		return HXCFE_INTERNALERROR;
	}

	offset = 0;

	for(j=0;j<floppydisk->floppyNumberOfTrack;j++)
	{
		floppydisk->tracks[j] = allocCylinderEntry(format->rpm,floppydisk->floppyNumberOfSide);
		currentcylinder = floppydisk->tracks[j];

		for(i=0;i<floppydisk->floppyNumberOfSide;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j<<1) + (i&1),floppydisk->floppyNumberOfTrack*2 );

			if( !j && !i )
			{
				nb_sectors = geo->t0_sectors;
				sector_size = geo->t0_sector_size;
				fm = geo->t0_fm;
				gap3 = format->t0_gap3;
			}
			else
			{
				nb_sectors = geo->sectors;
				sector_size = geo->sector_size;
				fm = geo->fm;
				gap3 = format->gap3;
			}

			memset(sectorconfig,0,sizeof(HXCFE_SECTCFG) * nb_sectors);

			for(k=0;k<nb_sectors;k++)
			{
				sectorconfig[k].cylinder = j;
				sectorconfig[k].head = i;
				sectorconfig[k].sector = k + 1;
				sectorconfig[k].bitrate = format->bitrate;
				sectorconfig[k].gap3 = gap3;
				sectorconfig[k].sectorsize = sector_size;
				sectorconfig[k].input_data = &image[offset];
				sectorconfig[k].trackencoding = fm ? IBMFORMAT_SD : IBMFORMAT_DD;

				offset += sector_size;
			}

			if(currentcylinder)
			{
				currentcylinder->sides[i] = tg_generateTrackEx(nb_sectors,sectorconfig,( !j && !i ) ? 1 : geo->interleave,0,format->bitrate,format->rpm,fm ? IBMFORMAT_SD : IBMFORMAT_DD,0,2500,-2500);
			}
		}
	}

	free(sectorconfig);

	hxcfe_imgCallProgressCallback(imgldr_ctx,floppydisk->floppyNumberOfTrack*2,floppydisk->floppyNumberOfTrack*2 );

	return HXCFE_NOERROR;
}

int IRMX86FS_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	HXCFE * hxcfe;
	HXCFE_FSMNG * fsmng;
	fs_plugins_ptr * fsfuncs;
	const irmxfs_format_t * format;
	uint8_t * image;
	char label[11];
	char * base;
	struct stat staterep;
	int i,ret;
	int32_t vsize;

	hxcfe = imgldr_ctx->hxcfe;

	hxcfe->hxc_printf(MSG_DEBUG,"IRMX86FS_libLoad_DiskFile %s",imgfile);

	format = get_format(parameters);

	// Volume name from the host folder name (10 characters)
	memset(label, 0, sizeof(label));
	if( imgfile && strlen(imgfile) )
	{
		base = hxc_getfilenamebase(imgfile, NULL, SYS_PATH_TYPE);
		if( base )
		{
			for(i=0;i<10 && base[i] && base[i] != '.';i++)
			{
				label[i] = base[i];

				if( (unsigned char)label[i] < 0x21 || (unsigned char)label[i] > 0x7E )
					label[i] = '_';
			}
		}
	}

	vsize = irmx86fs_volume_size(&format->geo);

	hxcfe->hxc_printf(MSG_INFO_1,"IRMX86FS : Creating an iRMX 86 %s disk (%d bytes)",format->name,vsize);

	image = calloc(1, vsize);
	if(!image)
		return HXCFE_INTERNALERROR;

	if( !irmx86fs_format(image, &format->geo, label) )
	{
		free(image);
		return HXCFE_INTERNALERROR;
	}

	ret = build_floppy(imgldr_ctx, floppydisk, format, image);

	free(image);

	if(ret != HXCFE_NOERROR)
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return ret;
	}

	if( !imgfile || !strlen(imgfile) )
	{
		// No source path : blank disk.
		return HXCFE_NOERROR;
	}

	// Mount the new disk with the iRMX 86 file system manager and add the files.
	fsmng = hxcfe_initFsManager(hxcfe);
	if(!fsmng)
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return HXCFE_INTERNALERROR;
	}

	ret = HXCFE_INTERNALERROR;

	if( hxcfe_selectFS(fsmng, FS_IRMX86) == HXCFE_NOERROR )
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

			hxcfe->hxc_printf(MSG_INFO_1,"IRMX86FS : %d bytes free on the disk",hxcfe_getFreeFsSpace(fsmng));

			hxcfe_umountImage(fsmng);
		}
		else
		{
			hxcfe->hxc_printf(MSG_ERROR,"IRMX86FS : Can't mount the new iRMX 86 disk !");
		}
	}

	hxcfe_deinitFsManager(fsmng);

	if(ret != HXCFE_NOERROR)
		hxcfe_freeFloppy(hxcfe, floppydisk);

	return ret;
}

int IRMX86FS_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]=PLUGIN_IRMX86_FS;
	static const char plug_desc[]="Intel iRMX 86 FS Loader";
	static const char plug_ext[]="irmx86fs";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   IRMX86FS_libIsValidDiskFile,
		(LOADDISKFILE)      IRMX86FS_libLoad_DiskFile,
		(WRITEDISKFILE)     0,
		(GETPLUGININFOS)    IRMX86FS_libGetPluginInfo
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
