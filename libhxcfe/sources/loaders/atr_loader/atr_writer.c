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
// File : atr_writer.c
// Contains: Atari 8-bit ATR floppy image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// Layouts written (the ones handled by the ATR loader) :
//
//  - Single density   : 40 tracks, 18 x 128 bytes FM sectors            ( 92176 bytes)
//  - Enhanced density : 40 tracks, 26 x 128 bytes MFM (or FM) sectors   (133136 bytes)
//  - Double density   : 40 tracks, 18 x 256 bytes MFM sectors           (183952 bytes)
//  - Double sided DD  : 40 tracks, 2 sides, 18 x 256 bytes MFM sectors  (368272 bytes)
//
// Sector IDs 1 to n. The Atari drives store the data inverted.
// Double density : the first 3 sectors (boot) are stored as 128 bytes sectors in the
// image (first half of the 256 bytes physical sectors).
//
///////////////////////////////////////////////////////////////////////////////////

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "libhxcfe.h"

#include "tracks/sector_extractor.h"

#include "atr_loader.h"
#include "atr_writer.h"
#include "atr_format.h"

#include "libhxcadaptor.h"

#define ATR_TRACKS 40

int ATR_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	FILE * atrfile;
	HXCFE_SECTORACCESS* ss;
	HXCFE_SECTCFG* sc;
	int32_t encoding,sectorsize,nbsector,nbside;
	int32_t i,j,k,l,size,stored_size,nb_missing,nb_badcrc,error;
	uint32_t imagesize;
	unsigned char sector_buf[256];
	unsigned char header[16];

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write Atari ATR file %s...",filename);

	// Format detection (track 0, side 0) :
	encoding = ISOIBM_MFM_ENCODING;
	sectorsize = 256;
	nbsector = count_sector(imgldr_ctx->hxcfe,floppy,1,0,0,256,ISOIBM_MFM_ENCODING,0x0000);
	if( nbsector < 18 )
	{
		// The 3 first double density sectors : only 128 bytes used, but 256 bytes physical sectors.
		// Look at the sectors 4 to 18 of the track 1.
		if( count_sector(imgldr_ctx->hxcfe,floppy,1,1,0,256,ISOIBM_MFM_ENCODING,0x0000) >= 18 )
			nbsector = 18;
	}

	if( nbsector >= 18 )
	{
		nbsector = 18;
	}
	else
	{
		sectorsize = 128;
		nbsector = count_sector(imgldr_ctx->hxcfe,floppy,1,1,0,128,ISOIBM_MFM_ENCODING,0x0000);
		if( nbsector < 26 )
		{
			encoding = ISOIBM_FM_ENCODING;
			nbsector = count_sector(imgldr_ctx->hxcfe,floppy,1,1,0,128,ISOIBM_FM_ENCODING,0x0000);
		}

		if( nbsector >= 26 )
			nbsector = 26;  // Enhanced density (MFM or FM).
		else
		{
			if( nbsector >= 18 && encoding == ISOIBM_FM_ENCODING )
				nbsector = 18; // Single density.
			else
				nbsector = 0;
		}
	}

	if( !nbsector )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Atari ATR : Disk format doesn't match (SD : 18 x 128 bytes FM, ED : 26 x 128 bytes, DD : 18 x 256 bytes MFM) !");
		return HXCFE_FILECORRUPTED;
	}

	nbside = 1;
	if( sectorsize == 256 && floppy->floppyNumberOfSide >= 2 )
	{
		if( count_sector(imgldr_ctx->hxcfe,floppy,1,1,1,256,ISOIBM_MFM_ENCODING,0x0000) >= 18 )
			nbside = 2;
	}

	imagesize = ATR_TRACKS * nbside * nbsector * sectorsize;
	if( sectorsize == 256 )
		imagesize -= 3 * 128;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Atari ATR : %d tracks, %d side(s), %d x %d bytes %s sectors, %d bytes image",
					ATR_TRACKS,nbside,nbsector,sectorsize,(encoding==ISOIBM_FM_ENCODING)?"FM":"MFM",imagesize + 16);

	ss = hxcfe_initSectorAccess(imgldr_ctx->hxcfe,floppy);
	if( !ss )
		return HXCFE_INTERNALERROR;

	atrfile = hxc_fopen(filename,"wb");
	if( !atrfile )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot create %s !",filename);
		hxcfe_deinitSectorAccess(ss);
		return HXCFE_ACCESSERROR;
	}

	// 16 bytes header (little endian).
	memset(header,0,sizeof(header));
	header[0] = 0x96;                              // "NICKATARI" sum : 0x0296
	header[1] = 0x02;
	header[2] = (unsigned char)( (imagesize / 16) & 0xFF );     // Size in paragraphs, low word
	header[3] = (unsigned char)( ((imagesize / 16) >> 8) & 0xFF );
	header[4] = (unsigned char)( sectorsize & 0xFF );          // Sector size
	header[5] = (unsigned char)( (sectorsize >> 8) & 0xFF );
	header[6] = (unsigned char)( ((imagesize / 16) >> 16) & 0xFF ); // Size in paragraphs, high word
	header[7] = (unsigned char)( ((imagesize / 16) >> 24) & 0xFF );

	error = 0;
	if( fwrite(header,sizeof(header),1,atrfile) != 1 )
		error = 1;

	nb_missing = 0;
	nb_badcrc = 0;

	for(j=0;j<ATR_TRACKS && !error;j++)
	{
		for(i=0;i<nbside && !error;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j*nbside) + i,ATR_TRACKS*nbside);

			for(k=0;k<nbsector && !error;k++)
			{
				stored_size = sectorsize;
				if( sectorsize == 256 && !j && !i && k < 3 )
					stored_size = 128;

				memset(sector_buf,0x00,sizeof(sector_buf));

				sc = hxcfe_searchSector(ss,j,i,k + 1,encoding);
				if( sc )
				{
					size = hxcfe_getSectorConfigSectorSize(imgldr_ctx->hxcfe,sc);
					if( size > sectorsize )
						size = sectorsize;

					if( hxcfe_getSectorConfigInputData(imgldr_ctx->hxcfe,sc) && size > 0 )
					{
						memcpy(sector_buf,hxcfe_getSectorConfigInputData(imgldr_ctx->hxcfe,sc),size);
						// Atari drives : inverted data.
						for(l=0;l<size;l++)
							sector_buf[l] = ~sector_buf[l];
					}

					if( hxcfe_getSectorConfigDCRCStatus(imgldr_ctx->hxcfe,sc) )
						nb_badcrc++;

					hxcfe_freeSectorConfig(ss,sc);
				}
				else
				{
					nb_missing++;
				}

				if( fwrite(sector_buf,stored_size,1,atrfile) != 1 )
					error = 1;
			}
		}
	}

	hxc_fclose(atrfile);

	hxcfe_deinitSectorAccess(ss);

	if( error )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Atari ATR : Write error !");
		return HXCFE_ACCESSERROR;
	}

	if( nb_missing )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"Atari ATR : %d missing sector(s) (zero filled) !",nb_missing);

	if( nb_badcrc )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"Atari ATR : %d sector(s) with a bad data CRC !",nb_badcrc);

	return HXCFE_NOERROR;
}
