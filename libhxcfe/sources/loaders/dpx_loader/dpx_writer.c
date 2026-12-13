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
// File : dpx_writer.c
// Contains: Oberheim DPX-1 floppy image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// Oberheim DPX-1 raw image : 2 sides, MFM 250kbps, per track and side :
// 5 x 1024 bytes sectors (ID 0 to 4) + 1 x 512 bytes sector (ID 5).
// Tracks order : T0H0, T0H1, T1H0, ...
//
///////////////////////////////////////////////////////////////////////////////////

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "libhxcfe.h"

#include "dpx_loader.h"
#include "dpx_writer.h"

#include "libhxcadaptor.h"

#define DPX_NB_SECTORS  6
#define DPX_NB_SIDES    2
#define DPX_TRACK_SIZE  ( ( 5 * 1024 ) + 512 )

static int dpx_sector_size(int sector)
{
	if( sector == DPX_NB_SECTORS - 1 )
		return 512;

	return 1024;
}

// Number of DPX sectors (right ID and size) found on a track side.
static int dpx_count_sectors(HXCFE * hxcfe,HXCFE_SECTORACCESS* ss,int track,int side)
{
	int s,cnt;
	HXCFE_SECTCFG* sc;

	cnt = 0;
	for(s=0;s<DPX_NB_SECTORS;s++)
	{
		sc = hxcfe_searchSector(ss,track,side,s,ISOIBM_MFM_ENCODING);
		if( sc )
		{
			if( hxcfe_getSectorConfigSectorSize(hxcfe,sc) == dpx_sector_size(s) )
				cnt++;

			hxcfe_freeSectorConfig(ss,sc);
		}
	}

	return cnt;
}

int DPX_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	FILE * dpxfile;
	int i,j,s,k,offset,size,nbtrack;
	int missing,badcrc;
	unsigned char trackbuf[DPX_TRACK_SIZE];
	unsigned char * data;
	HXCFE_SECTORACCESS* ss;
	HXCFE_SECTCFG* sc;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write DPX file %s...",filename);

	if( !floppy || floppy->floppyNumberOfTrack <= 0 )
		return HXCFE_BADPARAMETER;

	ss = hxcfe_initSectorAccess(imgldr_ctx->hxcfe,floppy);
	if( !ss )
		return HXCFE_INTERNALERROR;

	// Is it a DPX disk ? (track 0 side 0 : 6 sectors with the right sizes)
	if( dpx_count_sectors(imgldr_ctx->hxcfe,ss,0,0) != DPX_NB_SECTORS )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"DPX : Not an Oberheim DPX-1 disk (track 0 : 5 x 1024 + 1 x 512 bytes MFM sectors expected) !");
		hxcfe_deinitSectorAccess(ss);
		return HXCFE_FILECORRUPTED;
	}

	// Last track with DPX sectors.
	nbtrack = 0;
	for(j=0;j<floppy->floppyNumberOfTrack;j++)
	{
		for(i=0;i<floppy->floppyNumberOfSide && i<DPX_NB_SIDES;i++)
		{
			if( dpx_count_sectors(imgldr_ctx->hxcfe,ss,j,i) )
				nbtrack = j + 1;
		}
	}

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"DPX : %d tracks, %d sides",nbtrack,DPX_NB_SIDES);

	dpxfile = hxc_fopen(filename,"wb");
	if( !dpxfile )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"DPX : Cannot create %s !",filename);
		hxcfe_deinitSectorAccess(ss);
		return HXCFE_ACCESSERROR;
	}

	missing = 0;
	badcrc = 0;

	for(j=0;j<nbtrack;j++)
	{
		for(i=0;i<DPX_NB_SIDES;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j*DPX_NB_SIDES) + i,nbtrack*DPX_NB_SIDES);

			memset(trackbuf,0,sizeof(trackbuf));

			offset = 0;
			for(s=0;s<DPX_NB_SECTORS;s++)
			{
				size = dpx_sector_size(s);

				sc = NULL;
				if( i < floppy->floppyNumberOfSide )
					sc = hxcfe_searchSector(ss,j,i,s,ISOIBM_MFM_ENCODING);

				if( sc )
				{
					data = hxcfe_getSectorConfigInputData(imgldr_ctx->hxcfe,sc);
					k = hxcfe_getSectorConfigSectorSize(imgldr_ctx->hxcfe,sc);

					if( k != size )
					{
						imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"DPX : Track %d side %d sector %d : bad size (%d bytes) !",j,i,s,k);
						if( k > size )
							k = size;
					}

					if( data && k > 0 )
						memcpy(&trackbuf[offset],data,k);

					if( hxcfe_getSectorConfigDCRCStatus(imgldr_ctx->hxcfe,sc) )
						badcrc++;

					hxcfe_freeSectorConfig(ss,sc);
				}
				else
				{
					missing++;
				}

				offset += size;
			}

			if( fwrite(trackbuf,DPX_TRACK_SIZE,1,dpxfile) != 1 )
			{
				imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"DPX : Write error !");
				hxc_fclose(dpxfile);
				hxcfe_deinitSectorAccess(ss);
				return HXCFE_ACCESSERROR;
			}
		}
	}

	if( missing )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"DPX : %d missing sector(s) (zero filled) !",missing);

	if( badcrc )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"DPX : %d sector(s) with a bad data CRC !",badcrc);

	hxc_fclose(dpxfile);
	hxcfe_deinitSectorAccess(ss);

	return HXCFE_NOERROR;
}
