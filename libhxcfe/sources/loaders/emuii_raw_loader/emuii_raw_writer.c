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
// File : emuii_raw_writer.c
// Contains: E-mu Emulator I / II / SP1200 raw floppy image writer
//
// Written by: Jean-François DEL NERO
//
// Assisted-by: Claude Opus 5.5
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

#include "emuii_raw_writer.h"

#include "libhxcadaptor.h"

#define EMU_SECTOR_SIZE 0xE00

// Raw E-mu image : one 3584 bytes FM sector per track / side,
// stored in the track / side order (track 0 side 0, track 0 side 1, ...).
int EMU_RAW_WriteDiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename,int nbtrack,int nbside)
{
	int i,j,k,found,missing,badcrc;
	int nbsector;
	FILE * outfile;
	unsigned char sector_data[EMU_SECTOR_SIZE];
	HXCFE_SECTORACCESS* ss;
	HXCFE_SECTCFG** sca;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write E-mu raw file %s (%d tracks, %d side(s))...",filename,nbtrack,nbside);

	ss = hxcfe_initSectorAccess(imgldr_ctx->hxcfe,floppy);
	if( !ss )
		return HXCFE_INTERNALERROR;

	outfile = hxc_fopen(filename,"wb");
	if( !outfile )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot create %s !",filename);
		hxcfe_deinitSectorAccess(ss);
		return HXCFE_ACCESSERROR;
	}

	missing = 0;
	badcrc = 0;

	for(j=0;j<nbtrack;j++)
	{
		for(i=0;i<nbside;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j*nbside) + i,nbtrack*nbside);

			memset(sector_data,0,sizeof(sector_data));
			found = 0;

			nbsector = 0;
			sca = NULL;
			if( j < floppy->floppyNumberOfTrack && i < floppy->floppyNumberOfSide )
				sca = hxcfe_getAllTrackSectors(ss,j,i,EMU_FM_ENCODING,&nbsector);

			if(sca)
			{
				for(k=0;k<nbsector;k++)
				{
					if( sca[k]->sectorsize == EMU_SECTOR_SIZE && sca[k]->input_data )
					{
						// Keep the first good copy of the sector.
						if( !found || ( found == 2 && !sca[k]->use_alternate_data_crc ) )
						{
							memcpy(sector_data,sca[k]->input_data,EMU_SECTOR_SIZE);
							found = sca[k]->use_alternate_data_crc ? 2 : 1;
						}
					}

					hxcfe_freeSectorConfig( ss, sca[k] );
				}

				free(sca);
			}

			if( !found )
			{
				missing++;
				imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"Track %d side %d : sector not found !",j,i);
			}

			if( found == 2 )
			{
				badcrc++;
				imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"Track %d side %d : bad data CRC !",j,i);
			}

			fwrite(sector_data,EMU_SECTOR_SIZE,1,outfile);
		}
	}

	hxc_fclose(outfile);

	hxcfe_deinitSectorAccess(ss);

	if(missing || badcrc)
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"E-mu image : %d missing sector(s), %d bad CRC sector(s) !",missing,badcrc);

	return HXCFE_NOERROR;
}

int EMUII_RAW_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename,void * parameters)
{
	return EMU_RAW_WriteDiskFile(imgldr_ctx,floppy,filename,80,2);
}
