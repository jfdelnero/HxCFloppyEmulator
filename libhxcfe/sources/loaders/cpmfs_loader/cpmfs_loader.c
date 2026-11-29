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
// File : cpmfs_loader.c
// Contains: CP/M file system loader
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// This loader creates a CP/M virtual disk from a host folder (*.cpmfs) or from
// hxcfe_generateFloppy() (empty path : blank disk), with the CPMFS_* disk
// geometry (init.script) :
//
//  - Blank disk : all the sectors filled with 0xE5 (empty CP/M directory).
//    Sectors IDs 1 to CPMFS_SECTOR_COUNT in the physical order, side ID set,
//    FM if CPMFS_SECTOR_SIZE is 128 bytes, else MFM, 250 or 500 kbit/s
//    (the lowest one able to hold the track).
//  - The host folder files are then copied to the disk through the file system
//    manager (fs_cpm / libcpmfs) : the folder files go to the user 0, the
//    "USERx" (1-15) sub folders files go to the user x.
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

#include "loaders/common/raw_iso.h"

#include "thirdpartylibs/libcpmfs/include/libcpmfs.h"
#include "fs_manager/fs_cpm/fs_cpm.h"

#include "plugins_id.h"

#include "cpmfs_loader.h"

#define CPMFS_MAX_FILE_SIZE ( 8 * 1024 * 1024 )

int CPMFS_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"CPMFS_libIsValidDiskFile");

	if(imgfile)
	{
		if( imgfile->is_dir && hxc_checkfileext(imgfile->path,"cpmfs",SYS_PATH_TYPE) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"CPMFS_libIsValidDiskFile : CP/M FS folder !");
			return HXCFE_VALIDFILE;
		}

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"CPMFS_libIsValidDiskFile : non CP/M FS folder !");
		return HXCFE_BADFILE;
	}

	return HXCFE_BADPARAMETER;
}

static int is_user_folder(const char * name, int * user)
{
	int i,value;

	if( strlen(name) < 5 || strlen(name) > 6 ||
		( name[0] != 'U' && name[0] != 'u' ) || ( name[1] != 'S' && name[1] != 's' ) ||
		( name[2] != 'E' && name[2] != 'e' ) || ( name[3] != 'R' && name[3] != 'r' ) )
		return 0;

	value = 0;
	for(i=4;name[i];i++)
	{
		if( name[i] < '0' || name[i] > '9' )
			return 0;
		value = (value * 10) + (name[i] - '0');
	}

	if( value > 15 )
		return 0;

	*user = value;

	return 1;
}

// Copy one host file into the disk.
// Returns 0 if done or skipped, -1 if the disk is full / on access error.
static int add_file(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * hostpath, char * name, int user)
{
	FILE * f;
	int32_t size,wsize,filehandle;
	unsigned char * buffer;
	char path[64];

	if( name[0] == '.' )
	{
		hxcfe->hxc_printf(MSG_DEBUG,"CPMFS : Hidden file %s skipped",hostpath);
		return 0;
	}

	if( strlen(name) > 12 )
	{
		hxcfe->hxc_printf(MSG_WARNING,"CPMFS : %s skipped (the name doesn't fit the 8.3 CP/M format)",hostpath);
		return 0;
	}

	if( user )
		snprintf(path,sizeof(path),"/USER%d/%s",user,name);
	else
		snprintf(path,sizeof(path),"/%s",name);

	// CP/M names are upper case : two host files may end up with the same name.
	filehandle = hxcfe_openFile(fsmng, path);
	if( filehandle > 0 )
	{
		hxcfe_closeFile(fsmng, filehandle);
		hxcfe->hxc_printf(MSG_WARNING,"CPMFS : %s skipped (same name already present on the disk)",hostpath);
		return 0;
	}

	f = hxc_fopen(hostpath,"rb");
	if(!f)
	{
		hxcfe->hxc_printf(MSG_ERROR,"CPMFS : Can't open %s !",hostpath);
		return -1;
	}

	size = hxc_fgetsize(f);
	if( size < 0 || size > CPMFS_MAX_FILE_SIZE )
	{
		hxcfe->hxc_printf(MSG_ERROR,"CPMFS : %s is too big (%d bytes) !",hostpath,size);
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
			hxcfe->hxc_printf(MSG_ERROR,"CPMFS : %s read error !",hostpath);
			free(buffer);
			hxc_fclose(f);
			return -1;
		}
	}

	hxc_fclose(f);

	filehandle = hxcfe_createFile(fsmng, path);
	if( filehandle <= 0 )
	{
		hxcfe->hxc_printf(MSG_WARNING,"CPMFS : %s skipped (invalid CP/M file name)",hostpath);
		free(buffer);
		return 0;
	}

	wsize = 0;
	if(size)
		wsize = hxcfe_writeFile(fsmng, filehandle, buffer, size);

	free(buffer);

	if( hxcfe_closeFile(fsmng, filehandle) != HXCFE_NOERROR || wsize != size )
	{
		hxcfe->hxc_printf(MSG_ERROR,"CPMFS : Can't add %s (%d bytes) : No more space on the disk / directory full !",hostpath,size);
		hxcfe_deleteFile(fsmng, path);
		return -1;
	}

	hxcfe->hxc_printf(MSG_INFO_1,"CPMFS : %s added (%d bytes)",path,size);

	return 0;
}

static int add_folder(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * folder, int user, int root)
{
	void * ffhandle;
	filefoundinfo ffi;
	char * fullpath;
	int ret,found,subuser;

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
				if( root && is_user_folder(ffi.filename, &subuser) )
					ret = add_folder(hxcfe, fsmng, fullpath, subuser, 0);
				else
					hxcfe->hxc_printf(MSG_WARNING,"CPMFS : Folder %s skipped (only USER0-USER15 folders are supported)",fullpath);
			}
			else
			{
				ret = add_file(hxcfe, fsmng, fullpath, ffi.filename, user);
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

int CPMFS_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	HXCFE * hxcfe;
	HXCFE_FSMNG * fsmng;
	fs_plugins_ptr * fsfuncs;
	struct cpm_fs_attr attr;
	uint32_t skew_table[CPMFS_MAX_SECTORS];
	int32_t skip,cylinders,size,fm,track_bytes;
	raw_iso_cfg rawcfg;
	uint8_t * image;
	struct stat staterep;
	int ret;

	hxcfe = imgldr_ctx->hxcfe;

	hxcfe->hxc_printf(MSG_DEBUG,"CPMFS_libLoad_DiskFile %s",imgfile);

	if( !cpmfs_get_config(hxcfe, &attr, skew_table, &skip) )
	{
		hxcfe->hxc_printf(MSG_ERROR,"CPMFS : Invalid CPMFS_* disk geometry (init.script) !");
		return HXCFE_BADPARAMETER;
	}

	cylinders = attr.cylinders + skip;

	// Physical format
	fm = ( attr.sector_size <= 128 );

	raw_iso_setdefcfg(&rawcfg);

	rawcfg.number_of_tracks = cylinders;
	rawcfg.number_of_sides = attr.heads;
	rawcfg.number_of_sectors_per_track = attr.sector_count;
	rawcfg.sector_size = attr.sector_size;
	rawcfg.start_sector_id = 1;
	rawcfg.interleave = 1;
	rawcfg.rpm = 300;
	rawcfg.track_format = fm ? ISOFORMAT_SD : ISOFORMAT_DD;
	rawcfg.interface_mode = GENERIC_SHUGART_DD_FLOPPYMODE;
	rawcfg.fill_value = 0xE5;

	// Track bytes : sectors with their headers (FM : ~33 bytes, MFM : ~62 bytes)
	// + minimal gaps 3 + index area.
	track_bytes = attr.sector_count * ( attr.sector_size + ( fm ? 33 : 62 ) + ( fm ? 11 : 22 ) ) + ( fm ? 73 : 146 );

	rawcfg.bitrate = 250000;
	if( track_bytes > ( fm ? 3125 : 6250 ) )
		rawcfg.bitrate = 500000;

	if( track_bytes > ( fm ? 6250 : 12500 ) )
	{
		hxcfe->hxc_printf(MSG_ERROR,"CPMFS : The track format doesn't fit a floppy track (%d sectors of %d bytes) !",attr.sector_count,attr.sector_size);
		return HXCFE_BADPARAMETER;
	}

	// Gap 3 : track space left (bounded).
	rawcfg.gap3 = ( ( ( rawcfg.bitrate / ( fm ? 16 : 8 ) / 5 ) - ( fm ? 73 : 146 ) ) / attr.sector_count ) - ( attr.sector_size + ( fm ? 33 : 62 ) );
	if( rawcfg.gap3 > 84 )
		rawcfg.gap3 = 84;
	if( rawcfg.gap3 < ( fm ? 11 : 22 ) )
		rawcfg.gap3 = fm ? 11 : 22;

	hxcfe->hxc_printf(MSG_INFO_1,"CPMFS : Creating a CP/M disk : %d cylinders, %d head(s), %d sectors of %d bytes, %s %d kbit/s",
						cylinders,attr.heads,attr.sector_count,attr.sector_size,fm?"FM":"MFM",rawcfg.bitrate/1000);

	// Blank formatted disk : 0xE5 everywhere (empty CP/M directory)
	size = cylinders * attr.heads * attr.sector_count * attr.sector_size;
	image = malloc(size);
	if(!image)
		return HXCFE_INTERNALERROR;

	memset(image, 0xE5, size);

	ret = raw_iso_loader(imgldr_ctx, floppydisk, 0, image, size, &rawcfg);

	free(image);

	if(ret != HXCFE_NOERROR)
		return ret;

	if( !imgfile || !strlen(imgfile) )
	{
		// No source path : blank disk.
		return HXCFE_NOERROR;
	}

	// Mount the new disk with the CP/M file system manager and add the files.
	fsmng = hxcfe_initFsManager(hxcfe);
	if(!fsmng)
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return HXCFE_INTERNALERROR;
	}

	ret = HXCFE_INTERNALERROR;

	if( hxcfe_selectFS(fsmng, FS_CPM) == HXCFE_NOERROR )
	{
		fsfuncs = (fs_plugins_ptr *)fsmng->fn;

		if( fsfuncs->fsmng_mountImage(fsmng, floppydisk) == HXCFE_NOERROR )
		{
			memset(&staterep,0,sizeof(struct stat));
			hxc_stat(imgfile,&staterep);

			if( staterep.st_mode & S_IFDIR )
				ret = add_folder(hxcfe, fsmng, imgfile, 0, 1);
			else
				ret = add_file(hxcfe, fsmng, imgfile, hxc_getfilenamebase(imgfile,NULL,SYS_PATH_TYPE), 0);

			ret = ( ret < 0 ) ? HXCFE_BADFILE : HXCFE_NOERROR;

			hxcfe->hxc_printf(MSG_INFO_1,"CPMFS : %d bytes free on the disk",hxcfe_getFreeFsSpace(fsmng));

			hxcfe_umountImage(fsmng);
		}
		else
		{
			hxcfe->hxc_printf(MSG_ERROR,"CPMFS : Can't mount the new CP/M disk !");
		}
	}

	hxcfe_deinitFsManager(fsmng);

	if(ret != HXCFE_NOERROR)
		hxcfe_freeFloppy(hxcfe, floppydisk);

	return ret;
}

int CPMFS_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]=PLUGIN_CPM_FS;
	static const char plug_desc[]="CP/M FS Loader";
	static const char plug_ext[]="cpmfs";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   CPMFS_libIsValidDiskFile,
		(LOADDISKFILE)      CPMFS_libLoad_DiskFile,
		(WRITEDISKFILE)     0,
		(GETPLUGININFOS)    CPMFS_libGetPluginInfo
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
