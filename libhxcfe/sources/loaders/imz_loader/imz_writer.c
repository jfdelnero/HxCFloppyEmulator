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
// File : imz_writer.c
// Contains: IMZ (zipped PC floppy image) writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// IMZ (WinImage) : zip archive containing one raw PC floppy image (".ima" file).
//
// The image : 512 bytes MFM sectors, IDs 1 to n, track 0 side 0, track 0 side 1, ...
// (the layout expected by the IMZ / IMG loaders).
//
///////////////////////////////////////////////////////////////////////////////////

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "libhxcfe.h"

#include "tracks/sector_extractor.h"

#include "imz_loader.h"
#include "imz_writer.h"

#include "thirdpartylibs/zlib/zlib.h"
#include "thirdpartylibs/zlib/contrib/minizip/zip.h"

#include "libhxcadaptor.h"

#define IMZ_SECTOR_SIZE 512

int IMZ_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	HXCFE_SECTORACCESS* ss;
	HXCFE_SECTCFG* sc;
	int32_t i,j,k,size,nbsector,nbside,nbtrack,nb_missing,nb_badcrc,ret;
	uint32_t imgsize,offset;
	unsigned char * img;
	char inzip_name[256];
	char * ptr;
	zipFile zf;
	zip_fileinfo zi;
	time_t t;
	struct tm * lt;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write IMZ file %s...",filename);

	// Geometry : 512 bytes MFM sectors from ID 1.
	nbsector = count_sector(imgldr_ctx->hxcfe,floppy,1,0,0,IMZ_SECTOR_SIZE,ISOIBM_MFM_ENCODING,0x0000);
	if( nbsector < 8 )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"IMZ : Disk format doesn't match (PC 512 bytes MFM sectors expected) !");
		return HXCFE_FILECORRUPTED;
	}

	nbside = 1;
	if( floppy->floppyNumberOfSide >= 2 )
	{
		if( count_sector(imgldr_ctx->hxcfe,floppy,1,0,1,IMZ_SECTOR_SIZE,ISOIBM_MFM_ENCODING,0x0000) )
			nbside = 2;
	}

	nbtrack = floppy->floppyNumberOfTrack;
	while( nbtrack > 1 && !count_sector(imgldr_ctx->hxcfe,floppy,1,nbtrack - 1,0,IMZ_SECTOR_SIZE,ISOIBM_MFM_ENCODING,0x0000) )
	{
		nbtrack--;
	}

	imgsize = nbtrack * nbside * nbsector * IMZ_SECTOR_SIZE;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"IMZ : %d tracks, %d side(s), %d sectors per track, %d bytes image",nbtrack,nbside,nbsector,imgsize);

	img = calloc( 1, imgsize );
	if( !img )
		return HXCFE_INTERNALERROR;

	ss = hxcfe_initSectorAccess(imgldr_ctx->hxcfe,floppy);
	if( !ss )
	{
		free( img );
		return HXCFE_INTERNALERROR;
	}

	nb_missing = 0;
	nb_badcrc = 0;
	offset = 0;
	for(j=0;j<nbtrack;j++)
	{
		for(i=0;i<nbside;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j*nbside) + i,nbtrack*nbside);

			for(k=0;k<nbsector;k++)
			{
				sc = hxcfe_searchSector(ss,j,i,k + 1,ISOIBM_MFM_ENCODING);
				if( sc )
				{
					size = hxcfe_getSectorConfigSectorSize(imgldr_ctx->hxcfe,sc);
					if( size > IMZ_SECTOR_SIZE )
						size = IMZ_SECTOR_SIZE;

					if( hxcfe_getSectorConfigInputData(imgldr_ctx->hxcfe,sc) && size > 0 )
						memcpy(&img[offset],hxcfe_getSectorConfigInputData(imgldr_ctx->hxcfe,sc),size);

					if( hxcfe_getSectorConfigDCRCStatus(imgldr_ctx->hxcfe,sc) )
						nb_badcrc++;

					hxcfe_freeSectorConfig(ss,sc);
				}
				else
				{
					nb_missing++;
				}

				offset += IMZ_SECTOR_SIZE;
			}
		}
	}

	hxcfe_deinitSectorAccess(ss);

	if( nb_missing )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"IMZ : %d missing sector(s) (zero filled) !",nb_missing);

	if( nb_badcrc )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"IMZ : %d sector(s) with a bad data CRC !",nb_badcrc);

	// Name of the image in the archive : <imz file name>.ima
	ptr = filename;
	for(i=0;filename[i];i++)
	{
		if( filename[i] == '/' || filename[i] == '\\' || filename[i] == ':' )
			ptr = &filename[i+1];
	}

	memset(inzip_name,0,sizeof(inzip_name));
	strncpy(inzip_name,ptr,sizeof(inzip_name) - 8);
	ptr = strrchr(inzip_name,'.');
	if( ptr )
		*ptr = 0;
	if( !strlen(inzip_name) )
		strcpy(inzip_name,"disk");
	strcat(inzip_name,".ima");

	memset(&zi,0,sizeof(zi));
	t = time(NULL);
	lt = localtime(&t);
	if( lt )
	{
		zi.tmz_date.tm_sec  = lt->tm_sec;
		zi.tmz_date.tm_min  = lt->tm_min;
		zi.tmz_date.tm_hour = lt->tm_hour;
		zi.tmz_date.tm_mday = lt->tm_mday;
		zi.tmz_date.tm_mon  = lt->tm_mon;
		zi.tmz_date.tm_year = lt->tm_year + 1900;
	}

	ret = HXCFE_ACCESSERROR;

	zf = zipOpen(filename,APPEND_STATUS_CREATE);
	if( zf )
	{
		if( zipOpenNewFileInZip(zf,inzip_name,&zi,NULL,0,NULL,0,NULL,Z_DEFLATED,Z_BEST_COMPRESSION) == ZIP_OK )
		{
			if( zipWriteInFileInZip(zf,img,imgsize) == ZIP_OK )
				ret = HXCFE_NOERROR;

			if( zipCloseFileInZip(zf) != ZIP_OK )
				ret = HXCFE_ACCESSERROR;
		}

		if( zipClose(zf,NULL) != ZIP_OK )
			ret = HXCFE_ACCESSERROR;
	}

	if( ret != HXCFE_NOERROR )
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"IMZ : Cannot create %s !",filename);

	free( img );

	return ret;
}
