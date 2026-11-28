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
// File : flexdsk_writer.c
// Contains: FLEX (6800/6809) raw disk image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// The geometry (tracks, sectors per track) is taken from the FLEX System
// Information Record. Each logical FLEX sector (track, sector) is searched on
// side 0 then side 1 (MFM and FM), and on side 1 with a numbering restarting
// at 1. Missing sectors are written as zeros (reported as errors).
//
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

#include "flexdsk_loader.h"

#include "libhxcadaptor.h"

static int read_phys(HXCFE_FDCCTRL * fdc, int32_t track, int32_t side, int32_t id, uint8_t * buffer)
{
	int32_t fdcstatus;
	int fm;

	if( track > 255 || side > 1 || id < 0 || id > 255 )
		return 0;

	for(fm=0;fm<2;fm++)
	{
		fdcstatus = FDC_ACCESS_ERROR;
		if( hxcfe_readSectorFDC(fdc,(uint8_t)track,(uint8_t)side,(uint8_t)id,FLEXDSK_SECTOR_SIZE,fm?ISOIBM_FM_ENCODING:ISOIBM_MFM_ENCODING,1,buffer,FLEXDSK_SECTOR_SIZE,&fdcstatus) == 1 && fdcstatus == FDC_NOERROR )
			return 1;
	}

	return 0;
}

static int read_logical(HXCFE_FDCCTRL * fdc, HXCFE_FLOPPY * floppy, int32_t track, int32_t sector, uint8_t * buffer)
{
	int32_t n;

	if( read_phys(fdc, track, 0, sector, buffer) )
		return 1;

	if( floppy->floppyNumberOfSide > 1 )
	{
		if( read_phys(fdc, track, 1, sector, buffer) )
			return 1;

		// Side 1 sectors numbered from 1 ? (only if the side 1 has a sector 1)
		if( read_phys(fdc, track, 1, 1, buffer) )
		{
			n = 0;
			while( n < 255 && read_phys(fdc, track, 0, n + 1, buffer) )
				n++;

			if( n && sector > n && read_phys(fdc, track, 1, sector - n, buffer) )
				return 1;
		}
	}

	return 0;
}

int FLEXDSK_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename,void * parameters)
{
	HXCFE_FDCCTRL * fdc;
	FILE * outfile;
	uint8_t sir[FLEXDSK_SECTOR_SIZE];
	uint8_t buffer[FLEXDSK_SECTOR_SIZE];
	int32_t last_track,last_sector,track,sector,missing;
	int ret;

	if( !imgldr_ctx || !floppy || !filename )
		return HXCFE_BADPARAMETER;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write FLEX raw disk image %s...",filename);

	fdc = hxcfe_initFDC(imgldr_ctx->hxcfe);
	if( !fdc )
		return HXCFE_INTERNALERROR;

	ret = HXCFE_BADFILE;

	if( hxcfe_insertDiskFDC(fdc, floppy) != HXCFE_NOERROR )
		goto done;

	// FLEX sectors are numbered from 1 : a sector 0 means another disk format.
	if( read_phys(fdc, 0, 0, 0, buffer) )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"FLEX writer : Sector 0 found on track 0 : not a FLEX disk !");
		goto done;
	}

	if( !read_phys(fdc, 0, 0, 3, sir) || !flexdsk_check_sir(sir, NULL, -1) )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"FLEX writer : No valid FLEX System Information Record found !");
		goto done;
	}

	last_track = sir[FLEXDSK_SIR_LAST_TRACK];
	last_sector = sir[FLEXDSK_SIR_LAST_SECTOR];
	outfile = hxc_fopen(filename,"wb");
	if( !outfile )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot create %s !",filename);
		ret = HXCFE_ACCESSERROR;
		goto done;
	}

	missing = 0;
	ret = HXCFE_NOERROR;

	for(track=0;track<=last_track;track++)
	{
		hxcfe_imgCallProgressCallback(imgldr_ctx,track,last_track + 1);

		for(sector=1;sector<=last_sector;sector++)
		{
			if( !read_logical(fdc, floppy, track, sector, buffer) )
			{
				// Track 0 can have less sectors than the other tracks.
				if( track )
					missing++;

				memset(buffer, 0, FLEXDSK_SECTOR_SIZE);
			}

			if( fwrite(buffer, FLEXDSK_SECTOR_SIZE, 1, outfile) != 1 )
			{
				ret = HXCFE_ACCESSERROR;
				break;
			}
		}

		if( ret != HXCFE_NOERROR )
			break;
	}

	hxc_fclose(outfile);

	if( missing )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"FLEX writer : %d missing / bad sector(s) written as zeros !",missing);

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"FLEX writer : %d tracks, %d sectors per track written",last_track + 1,last_sector);

done:
	hxcfe_deinitFDC(fdc);

	return ret;
}
