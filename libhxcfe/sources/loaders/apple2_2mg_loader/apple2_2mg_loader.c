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
// File : Apple2_2mg_loader.c
// Contains: 2MG Apple II floppy image loader
//
// Written by: Jean-François DEL NERO
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "libhxcfe.h"

#include "floppy_loader.h"
#include "floppy_utils.h"

#include "apple2_2mg_loader.h"
#include "apple2_2mg_format.h"
#include "loaders/apple2_do_loader/apple2_do_loader.h"

#include "libhxcadaptor.h"

int Apple2_2mg_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	A2_2MG_header * header;

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_2mg_libIsValidDiskFile");

	if( hxc_checkfileext(imgfile->path,"2mg",SYS_PATH_TYPE) || hxc_checkfileext(imgfile->path,"2img",SYS_PATH_TYPE) )
	{

		header = (A2_2MG_header *)&imgfile->file_header;

		if( !strncmp((char*)header->sign,"2IMG",4))
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_2mg_libIsValidDiskFile : 2MG file !");
			return HXCFE_VALIDFILE;
		}
		else
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_2mg_libIsValidDiskFile : non 2MG file !");
			return HXCFE_BADFILE;
		}

		return HXCFE_BADFILE;
	}

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_2mg_libIsValidDiskFile : non 2MG file !");
	return HXCFE_BADFILE;
}

int Apple2_2mg_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	FILE * f;
	unsigned int filesize;
	int i,ret;
	A2_2MG_header header;
	unsigned int data_offset,data_size;
	uint8_t * image;
	char tmpstr[1024];

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_2mg_libLoad_DiskFile %s",imgfile);

	f = hxc_fopen(imgfile,"rb");
	if( f == NULL )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot open %s !",imgfile);
		return HXCFE_ACCESSERROR;
	}

	filesize = hxc_fgetsize(f);

	memset(&header,0,sizeof(A2_2MG_header));
	if( filesize < sizeof(A2_2MG_header) || hxc_fread(&header,sizeof(A2_2MG_header),f) != 1 || strncmp((char*)&header.sign,"2IMG",4) )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_2mg_libLoad_DiskFile : Bad file !");
		hxc_fclose(f);
		return HXCFE_BADFILE;
	}

	memset(tmpstr,0,sizeof(tmpstr));
	memcpy(tmpstr,&header.creator,4);

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : creator = %s",tmpstr);
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : header_size = %d",header.header_size);
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : version = 0x%.4X",header.version);
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : format = 0x%.8X",header.format);

	switch(header.format)
	{
		case 0:
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"DOS 3.3 sector order");
		break;
		case 1:
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"ProDOS sector order");
		break;
		case 2:
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"NIB data");
		break;
		default:
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Unknown format!");
		break;
	}

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : flags = 0x%.8X",header.flags);
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : prodos_blocks = %d",header.prodos_blocks);
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : data_offset = 0x%.8X",header.data_offset);
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : data_size = 0x%.8X",header.data_size);
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : comment_offset = 0x%.8X",header.comment_offset);
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : comment_size = 0x%.8X",header.comment_size);
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : creatordata_offset = 0x%.8X",header.creatordata_offset);
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : creatordata_size = 0x%.8X",header.creatordata_size);

	if(header.comment_size && header.comment_offset)
	{
		fseek (f , header.comment_offset , SEEK_SET);
		memset(tmpstr,0,sizeof(tmpstr));

		i = header.comment_size;
		if(i>=sizeof(tmpstr) - 1)
			i = sizeof(tmpstr) - 1;

		hxc_fread(tmpstr,i,f);

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"2mg : comment = %s",tmpstr);
	}

	data_offset = header.data_offset;
	if( !data_offset )
		data_offset = sizeof(A2_2MG_header);

	data_size = header.data_size;
	if( !data_size && header.format == 1 )
		data_size = header.prodos_blocks * 512;

	if( !data_size && filesize > data_offset )
		data_size = filesize - data_offset;

	if( data_offset >= filesize )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"2mg : Bad data offset (0x%.8X) !",data_offset);
		hxc_fclose(f);
		return HXCFE_BADFILE;
	}

	if( header.format == 2 )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"2mg : NIB data images not supported !");
		hxc_fclose(f);
		return HXCFE_BADFILE;
	}

	// 3"1/2 400KB / 800KB disk or 5"1/4 16 sectors disk
	if( data_size != APPLE2_35_400K_SIZE && data_size != APPLE2_35_800K_SIZE &&
		( !data_size || (data_size % (16*256)) || ((data_size / (16*256)) > 50) ) )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"2mg : Unsupported disk size (%d bytes) !",data_size);
		hxc_fclose(f);
		return HXCFE_BADFILE;
	}

	image = calloc( 1, data_size );
	if( !image )
	{
		hxc_fclose(f);
		return HXCFE_INTERNALERROR;
	}

	// Missing data at the end of the file : zeros.
	fseek(f, data_offset, SEEK_SET);
	if( data_offset + data_size > filesize )
		hxc_fread(image, filesize - data_offset, f);
	else
		hxc_fread(image, data_size, f);

	hxc_fclose(f);

	ret = apple2_build_floppy(imgldr_ctx, floppydisk, image, data_size, header.format == 1);

	free(image);

	return ret;
}

int Apple2_2mg_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename);

int Apple2_2mg_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[] = "APPLE2_2MG";
	static const char plug_desc[] = "Apple II 2MG Loader";
	static const char plug_ext[] = "2mg";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   Apple2_2mg_libIsValidDiskFile,
		(LOADDISKFILE)      Apple2_2mg_libLoad_DiskFile,
		(WRITEDISKFILE)     Apple2_2mg_libWrite_DiskFile,
		(GETPLUGININFOS)    Apple2_2mg_libGetPluginInfo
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
