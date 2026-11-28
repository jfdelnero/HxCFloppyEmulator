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
// File : hplif_writer.c
// Contains: HP LIF raw disk image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// The whole disk is written (LIF volume, spare and maintenance cylinders) :
// track after track (cylinder, side), the sectors of each track in the sector
// ID order (as the LIF XML disk layouts images and the HP LIF raw loader).
//
///////////////////////////////////////////////////////////////////////////////////

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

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

#include "fs_manager/fs_lif/fs_lif.h"

#include "hplif_loader.h"

int HPLIF_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename,void * parameters)
{
	FILE * outfile;
	uint8_t * image;
	int32_t size;
	int ret;

	if( !imgldr_ctx || !floppy || !filename )
		return HXCFE_BADPARAMETER;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write HP LIF raw disk image %s...",filename);

	size = hplif_image_transfer( imgldr_ctx->hxcfe, floppy, NULL, 0, 0 );
	if( size < LIF_SECTOR_SIZE )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"HP LIF writer : No 256 bytes sector found !");
		return HXCFE_BADFILE;
	}

	image = calloc( 1, size );
	if( !image )
		return HXCFE_INTERNALERROR;

	hplif_image_transfer( imgldr_ctx->hxcfe, floppy, image, size, 0 );

	if( !liffs_check_header( image, size / LIF_SECTOR_SIZE ) )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"HP LIF writer : No LIF volume header found !");
		free(image);
		return HXCFE_BADFILE;
	}

	ret = HXCFE_NOERROR;

	outfile = hxc_fopen(filename,"wb");
	if( !outfile )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot create %s !",filename);
		free(image);
		return HXCFE_ACCESSERROR;
	}

	if( fwrite(image, size, 1, outfile) != 1 )
		ret = HXCFE_ACCESSERROR;

	hxc_fclose(outfile);
	free(image);

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"HP LIF writer : %d bytes written",size);

	return ret;
}
