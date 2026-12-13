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
// File : dim_x68k_writer.c
// Contains: X68000 DIM floppy image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// 256 bytes header (media byte, 160 track present flags, "DIFC HEADER  ")
// followed by the tracks data in C/H/S order, sector IDs from 1, MFM :
//
//  Media byte 0 : 2HD  8 x 1024 bytes sectors (1232KB, 77 tracks, 360 RPM)
//  Media byte 1 : 2HS  9 x 1024 bytes sectors
//  Media byte 2 : 2HC 15 x  512 bytes sectors (1200KB)
//  Media byte 3 : 2HQ 18 x  512 bytes sectors (1440KB)
//
// All the tracks up to the last formatted one are written and flagged as present.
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

#include "dim_x68k_loader.h"
#include "dim_x68k_writer.h"
#include "dim_x68k_format.h"

#include "libhxcadaptor.h"

typedef struct dim_x68k_geometry_
{
	uint8_t media_byte;
	int32_t sector_size;
	int32_t nb_sectors;
}dim_x68k_geometry;

static const dim_x68k_geometry dim_geometries[]=
{
	{ 0, 1024,  8 },
	{ 1, 1024,  9 },
	{ 2,  512, 15 },
	{ 3,  512, 18 },
	{ 0xFF, 0,  0 }
};

int DIM_x68k_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	FILE * dimfile;
	dim_x68k_header header;
	int32_t i,nbsector,nbtrack,geo,ret;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write X68000 DIM file %s...",filename);

	// Geometry : the one with the most sectors found on the track 0 side 0.
	geo = -1;
	i = 0;
	while( dim_geometries[i].nb_sectors )
	{
		nbsector = count_sector(imgldr_ctx->hxcfe,floppy,1,0,0,dim_geometries[i].sector_size,ISOIBM_MFM_ENCODING,0x0000);
		if( nbsector == dim_geometries[i].nb_sectors )
			geo = i;
		i++;
	}

	if( geo < 0 )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"X68000 DIM : Disk format doesn't match (8 or 9 x 1024 bytes, 15 or 18 x 512 bytes MFM sectors expected) !");
		return HXCFE_FILECORRUPTED;
	}

	if( floppy->floppyNumberOfSide < 2 )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"X68000 DIM : Double sided disk expected !");
		return HXCFE_FILECORRUPTED;
	}

	// Last formatted track (77 to 80 tracks).
	nbtrack = floppy->floppyNumberOfTrack;
	if( nbtrack > 80 )
		nbtrack = 80;

	while( nbtrack > 77 &&
		   !count_sector(imgldr_ctx->hxcfe,floppy,1,nbtrack - 1,0,dim_geometries[geo].sector_size,ISOIBM_MFM_ENCODING,0x0000) &&
		   !count_sector(imgldr_ctx->hxcfe,floppy,1,nbtrack - 1,1,dim_geometries[geo].sector_size,ISOIBM_MFM_ENCODING,0x0000) )
	{
		nbtrack--;
	}

	if( nbtrack < 77 )
		nbtrack = 77;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"X68000 DIM : media byte %d, %d tracks, 2 sides, %d x %d bytes sectors",
					dim_geometries[geo].media_byte,nbtrack,dim_geometries[geo].nb_sectors,dim_geometries[geo].sector_size);

	memset(&header,0,sizeof(header));
	header.media_byte = dim_geometries[geo].media_byte;
	for(i=0;i<nbtrack*2;i++)
	{
		header.sectors_present[i] = 0x01;
	}
	memcpy(header.difc_sign,"DIFC HEADER  ",13);
	// Word at 0xFE : 0x0016 (little endian) in the existing images.
	header.word = 0;
	((uint8_t*)&header.word)[0] = 0x16;

	dimfile = hxc_fopen(filename,"wb");
	if( !dimfile )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot create %s !",filename);
		return HXCFE_ACCESSERROR;
	}

	ret = HXCFE_ACCESSERROR;

	if( fwrite(&header,sizeof(header),1,dimfile) == 1 )
	{
		ret = write_raw_file(imgldr_ctx,dimfile,floppy,1,dim_geometries[geo].nb_sectors,nbtrack,2,dim_geometries[geo].sector_size,ISOIBM_MFM_ENCODING,0);
	}
	else
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"X68000 DIM : Write error !");
	}

	hxc_fclose(dimfile);

	return ret;
}
