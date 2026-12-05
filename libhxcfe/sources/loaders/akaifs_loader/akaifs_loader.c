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
// File : akaifs_loader.c
// Contains: Akai S900 / S950 / S1000 samplers floppy disk generator
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// This loader creates an Akai sampler virtual disk from a host folder
// (*.akaifs) or from hxcfe_generateFloppy() (empty path : blank disk) :
//
//  - The disk is formatted by the fs_manager fs_akai module (akaifs_format()),
//    the tracks are built from the Akai XML disk layouts.
//  - The host folder files are then copied to the disk through the file system
//    manager (fs_akai). The sub folders are skipped. A host file "NAME.T" gets
//    the type T (S : sample, P : program...), files without extension are
//    samples. The names are converted to the Akai names (upper case, 10
//    characters for the S900/S950, 12 characters and Akai character set for
//    the S1000).
//  - S1000 disks : the volume label is the host folder name.
//
// Disk formats :
//
//  "akai_s900"  : S900/S950 3"5 DD 800KB  (AKAIS950_DD_800KB layout)
//  "akai_s950"  : S950 3"5 HD 1.6MB       (AKAIS950_HD_1600KB layout)
//  "akai_s1000" : S1000 3"5 HD 1.6MB      (AKAIS950_HD_1600KB layout)
//
// *.akaifs folders : "akai_s1000" format.
//
///////////////////////////////////////////////////////////////////////////////////

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/stat.h>
#include <ctype.h>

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

#include "fs_manager/fs_akai/fs_akai.h"

#include "plugins_id.h"

#include "akaifs_loader.h"

#define AKAIFS_MAX_FILE_SIZE ( 2 * 1024 * 1024 )

typedef struct akaifs_format_
{
	const char * name;
	int32_t blocks;
	int32_t s1000;
	const char * xml_layout;
}akaifs_format_t;

static const akaifs_format_t akaifs_formats[]=
{
	{ "akai_s1000", 1600, 1, "AKAIS950_HD_1600KB" },   // Default format
	{ "akai_s900",   800, 0, "AKAIS950_DD_800KB"  },
	{ "akai_s950",  1600, 0, "AKAIS950_HD_1600KB" },
	{ "akai",       1600, 1, "AKAIS950_HD_1600KB" },
	{ NULL,            0, 0, NULL }
};

int AKAIFS_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"AKAIFS_libIsValidDiskFile");

	if(imgfile)
	{
		if( imgfile->is_dir && hxc_checkfileext(imgfile->path,"akaifs",SYS_PATH_TYPE) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"AKAIFS_libIsValidDiskFile : Akai FS folder !");
			return HXCFE_VALIDFILE;
		}

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"AKAIFS_libIsValidDiskFile : non Akai FS folder !");
		return HXCFE_BADFILE;
	}

	return HXCFE_BADPARAMETER;
}

static const akaifs_format_t * get_format(void * parameters)
{
	int i;

	if(parameters)
	{
		i = 0;
		while( akaifs_formats[i].name )
		{
			if( !strcmp(akaifs_formats[i].name, (char*)parameters) )
				return &akaifs_formats[i];

			i++;
		}
	}

	return &akaifs_formats[0];
}

// Host name -> Akai name "NAME.T" (type extension kept). Returns 0 if no valid name.
static int make_akai_name(const char * hostname, char * name, int s1000)
{
	const char * dot;
	char ext[4];
	int i,j,len,maxlen;
	char c;

	len = (int)strlen(hostname);
	ext[0] = 0;

	dot = strrchr(hostname, '.');
	if( dot && dot != hostname )
	{
		if( strlen(dot + 1) == 1 && ( ( dot[1] >= 'A' && dot[1] <= 'Z' ) || ( dot[1] >= 'a' && dot[1] <= 'z' ) ) )
		{
			snprintf(ext, sizeof(ext), ".%c", dot[1]);
			len = (int)( dot - hostname );
		}
		else if( strlen(dot + 1) == 2 && isxdigit((unsigned char)dot[1]) && isxdigit((unsigned char)dot[2]) )
		{
			snprintf(ext, sizeof(ext), ".%c%c", dot[1], dot[2]);
			len = (int)( dot - hostname );
		}
	}

	maxlen = s1000 ? 12 : 10;

	j = 0;
	for(i=0;i<len && j<maxlen;i++)
	{
		c = hostname[i];

		if( c >= 'a' && c <= 'z' )
			c = c - 'a' + 'A';

		if( s1000 )
		{
			if( c == '_' )
				c = ' ';

			if( akaifs_to_akai_char(c) < 0 )
				c = '-';
		}
		else
		{
			if( (unsigned char)c < 0x20 || (unsigned char)c > 0x7E || c == '/' || c == '\\' )
				c = '-';
		}

		name[j++] = c;
	}

	while( j && name[j-1] == ' ' )
		j--;

	name[j] = 0;

	if( !j )
		return 0;

	strcat(name, ext);

	return 1;
}

// Copy one host file into the disk.
// Returns 0 if done or skipped, -1 if the disk is full / on access error.
static int add_file(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * hostpath, char * hostname, int s1000)
{
	FILE * f;
	int32_t size,wsize,filehandle;
	unsigned char * buffer;
	char name[32];
	char path[64];

	if( hostname[0] == '.' )
	{
		hxcfe->hxc_printf(MSG_DEBUG,"AKAIFS : Hidden file %s skipped",hostpath);
		return 0;
	}

	if( !make_akai_name(hostname, name, s1000) )
	{
		hxcfe->hxc_printf(MSG_WARNING,"AKAIFS : %s skipped (invalid name)",hostpath);
		return 0;
	}

	snprintf(path,sizeof(path),"/%s",name);

	// Two host files may end up with the same Akai name.
	filehandle = hxcfe_openFile(fsmng, path);
	if( filehandle > 0 )
	{
		hxcfe_closeFile(fsmng, filehandle);
		hxcfe->hxc_printf(MSG_WARNING,"AKAIFS : %s skipped (same name already present on the disk : %s)",hostpath,path);
		return 0;
	}

	f = hxc_fopen(hostpath,"rb");
	if(!f)
	{
		hxcfe->hxc_printf(MSG_ERROR,"AKAIFS : Can't open %s !",hostpath);
		return -1;
	}

	size = hxc_fgetsize(f);
	if( size < 0 || size > AKAIFS_MAX_FILE_SIZE )
	{
		hxcfe->hxc_printf(MSG_ERROR,"AKAIFS : %s is too big (%d bytes) !",hostpath,size);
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
			hxcfe->hxc_printf(MSG_ERROR,"AKAIFS : %s read error !",hostpath);
			free(buffer);
			hxc_fclose(f);
			return -1;
		}
	}

	hxc_fclose(f);

	filehandle = hxcfe_createFile(fsmng, path);
	if( filehandle <= 0 )
	{
		hxcfe->hxc_printf(MSG_WARNING,"AKAIFS : %s skipped (invalid Akai file name or directory full)",hostpath);
		free(buffer);
		return 0;
	}

	wsize = 0;
	if(size)
		wsize = hxcfe_writeFile(fsmng, filehandle, buffer, size);

	free(buffer);

	if( hxcfe_closeFile(fsmng, filehandle) != HXCFE_NOERROR || wsize != size )
	{
		hxcfe->hxc_printf(MSG_ERROR,"AKAIFS : Can't add %s (%d bytes) : No more space on the disk !",hostpath,size);
		hxcfe_deleteFile(fsmng, path);
		return -1;
	}

	hxcfe->hxc_printf(MSG_INFO_1,"AKAIFS : %s added (%d bytes)",path,size);

	return 0;
}

// Add the files of a host folder (no sub directory).
static int add_folder(HXCFE * hxcfe, HXCFE_FSMNG * fsmng, char * folder, int s1000)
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
				hxcfe->hxc_printf(MSG_WARNING,"AKAIFS : Folder %s skipped (no directory on the Akai disks)",fullpath);
			else
				ret = add_file(hxcfe, fsmng, fullpath, ffi.filename, s1000);

			free(fullpath);

			if(ret < 0)
				break;
		}

		found = hxc_find_next_file(ffhandle, folder, "*.*", &ffi);
	}while(found);

	hxc_find_close(ffhandle);

	return ret;
}

// Build the floppy from an Akai XML disk layout and an image.
static int build_floppy( HXCFE_IMGLDR * imgldr_ctx, HXCFE_FLOPPY * floppydisk, const akaifs_format_t * format, uint8_t * image, int32_t size )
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
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"AKAIFS : XML disk layout %s not found !",format->xml_layout);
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

int AKAIFS_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	HXCFE * hxcfe;
	HXCFE_FSMNG * fsmng;
	fs_plugins_ptr * fsfuncs;
	const akaifs_format_t * format;
	uint8_t * image;
	char label[256];
	char * base;
	struct stat staterep;
	int i,ret;

	hxcfe = imgldr_ctx->hxcfe;

	hxcfe->hxc_printf(MSG_DEBUG,"AKAIFS_libLoad_DiskFile %s",imgfile);

	format = get_format(parameters);

	// S1000 volume label from the host folder name
	label[0] = 0;
	if( imgfile && strlen(imgfile) )
	{
		base = hxc_getfilenamebase(imgfile, NULL, SYS_PATH_TYPE);
		if( base )
		{
			strncpy(label, base, sizeof(label) - 1);
			label[sizeof(label) - 1] = 0;

			// Remove the folder extension (".akaifs")
			for(i=(int)strlen(label)-1;i>0;i--)
			{
				if( label[i] == '.' )
				{
					label[i] = 0;
					break;
				}
			}
		}
	}

	hxcfe->hxc_printf(MSG_INFO_1,"AKAIFS : Creating an Akai %s disk (%d blocks, %s layout)",format->s1000 ? "S1000" : "S900/S950",format->blocks,format->xml_layout);

	image = calloc(format->blocks, AKAI_BLOCK_SIZE);
	if(!image)
		return HXCFE_INTERNALERROR;

	if( !akaifs_format(image, format->blocks, format->s1000, label) )
	{
		free(image);
		return HXCFE_INTERNALERROR;
	}

	ret = build_floppy(imgldr_ctx, floppydisk, format, image, format->blocks * AKAI_BLOCK_SIZE);

	free(image);

	if(ret != HXCFE_NOERROR)
		return ret;

	if( !imgfile || !strlen(imgfile) )
	{
		// No source path : blank disk.
		return HXCFE_NOERROR;
	}

	// Mount the new disk with the Akai file system manager and add the files.
	fsmng = hxcfe_initFsManager(hxcfe);
	if(!fsmng)
	{
		hxcfe_freeFloppy(hxcfe, floppydisk);
		return HXCFE_INTERNALERROR;
	}

	ret = HXCFE_INTERNALERROR;

	if( hxcfe_selectFS(fsmng, FS_AKAI) == HXCFE_NOERROR )
	{
		fsfuncs = (fs_plugins_ptr *)fsmng->fn;

		if( fsfuncs->fsmng_mountImage(fsmng, floppydisk) == HXCFE_NOERROR )
		{
			memset(&staterep,0,sizeof(struct stat));
			hxc_stat(imgfile,&staterep);

			if( staterep.st_mode & S_IFDIR )
				ret = add_folder(hxcfe, fsmng, imgfile, format->s1000);
			else
				ret = add_file(hxcfe, fsmng, imgfile, hxc_getfilenamebase(imgfile,NULL,SYS_PATH_TYPE), format->s1000);

			ret = ( ret < 0 ) ? HXCFE_BADFILE : HXCFE_NOERROR;

			hxcfe->hxc_printf(MSG_INFO_1,"AKAIFS : %d bytes free on the disk",hxcfe_getFreeFsSpace(fsmng));

			hxcfe_umountImage(fsmng);
		}
		else
		{
			hxcfe->hxc_printf(MSG_ERROR,"AKAIFS : Can't mount the new Akai disk !");
		}
	}

	hxcfe_deinitFsManager(fsmng);

	if(ret != HXCFE_NOERROR)
		hxcfe_freeFloppy(hxcfe, floppydisk);

	return ret;
}

int AKAIFS_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]=PLUGIN_AKAI_FS;
	static const char plug_desc[]="Akai S900/S950/S1000 FS Loader";
	static const char plug_ext[]="akaifs";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   AKAIFS_libIsValidDiskFile,
		(LOADDISKFILE)      AKAIFS_libLoad_DiskFile,
		(WRITEDISKFILE)     0,
		(GETPLUGININFOS)    AKAIFS_libGetPluginInfo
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
