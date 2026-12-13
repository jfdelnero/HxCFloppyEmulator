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
// File : acornadf_writer.c
// Contains: Acorn ADF (ADFS D/E/F) floppy image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// Acorn ADFS D/E (800KB : 80 tracks, 2 sides, 5 x 1024 bytes MFM sectors) and
// ADFS F (1.6MB : 80 tracks, 2 sides, 10 x 1024 bytes MFM sectors) raw images.
// Sector IDs 0 to n-1, track 0 side 0, track 0 side 1, track 1 side 0...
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

#include "acornadf_loader.h"
#include "acornadf_writer.h"

#include "libhxcadaptor.h"

#define ACORNADF_SECTOR_SIZE  1024
#define ACORNADF_TRACKS       80
#define ACORNADF_SIDES        2

int ACORNADF_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	int nbsector,writeret;
	FILE * adffile;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write Acorn ADF file %s...",filename);

	// 5 (D/E format) or 10 (F format) x 1024 bytes sectors, IDs from 0.
	nbsector = count_sector(imgldr_ctx->hxcfe,floppy,0,0,0,ACORNADF_SECTOR_SIZE,ISOIBM_MFM_ENCODING,0x0000);

	if( nbsector != 5 && nbsector != 10 )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Acorn ADF : Disk format doesn't match (%d x 1024 bytes sectors found, 5 or 10 expected) !",nbsector);
		return HXCFE_FILECORRUPTED;
	}

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Acorn ADF : %d sectors (%d bytes), %d tracks, %d sides...",nbsector,ACORNADF_SECTOR_SIZE,ACORNADF_TRACKS,ACORNADF_SIDES);

	writeret = HXCFE_ACCESSERROR;

	adffile = hxc_fopen(filename,"wb");
	if(adffile)
	{
		writeret = write_raw_file(imgldr_ctx,adffile,floppy,0,nbsector,ACORNADF_TRACKS,ACORNADF_SIDES,ACORNADF_SECTOR_SIZE,ISOIBM_MFM_ENCODING,0);

		hxc_fclose(adffile);
	}
	else
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot create %s !",filename);
	}

	return writeret;
}
