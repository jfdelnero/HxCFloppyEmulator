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
// File : flexdsk_loader.c
// Contains: FLEX (6800/6809) raw disk image loader
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// Raw FLEX disk images (*.dsk) : 256 bytes sectors, track after track,
// side 0 then side 1 sectors, without any header.
//
// The image geometry is read from the FLEX System Information Record (track 0,
// sector 3 : last track number and sectors per track). The image is accepted
// only if this geometry matches the file size.
//
// Sectors per track (both sides) -> disk layout :
//
//   <= 10       : single sided, single density (FM).
//   11 to 18    : single sided, double density (MFM).
//   > 18 (even) : double sided, (sectors / 2) sectors per side,
//                 FM if <= 10 sectors per side, else MFM.
//
// The sectors are numbered from 1, the side 1 sectors numbering continues the
// side 0 one (e.g. 1-18 : side 0, 19-36 : side 1), as on the FLEX disks.
//
// Double density FLEX disks have a single density track 0 (10 sectors per
// side) : the raw images pad this track to the other tracks size with zeros.
// If the track 0 sectors beyond 10 per side are all zeros, the track 0 is
// generated in single density with 10 sectors per side.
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

int flexdsk_geometry( int32_t sectors_per_track, flexdsk_geo * geo )
{
	memset(geo, 0, sizeof(flexdsk_geo));

	if( sectors_per_track < 5 || sectors_per_track > 255 )
		return 0;

	if( sectors_per_track <= 18 )
	{
		geo->sides = 1;
		geo->sectors_per_side = sectors_per_track;
	}
	else
	{
		if( sectors_per_track & 1 )
			return 0;

		geo->sides = 2;
		geo->sectors_per_side = sectors_per_track / 2;
	}

	geo->t0_sectors_per_side = 10;

	if( geo->sectors_per_side <= 10 )
	{
		geo->t0_sectors_per_side = geo->sectors_per_side;
		geo->fm = 1;
		geo->bitrate = 250000;
		geo->gap3 = 15;
	}
	else
	{
		geo->fm = 0;
		geo->gap3 = 16;

		if( geo->sectors_per_side <= 18 )
			geo->bitrate = 250000;
		else
			geo->bitrate = 500000;
	}

	return 1;
}

// Check the System Information Record / first directory sector of a raw image.
int flexdsk_check_sir( uint8_t * sir, uint8_t * dir, int32_t file_size )
{
	int i;
	int32_t last_track,last_sector,freecnt;
	flexdsk_geo geo;

	last_track = sir[FLEXDSK_SIR_LAST_TRACK];
	last_sector = sir[FLEXDSK_SIR_LAST_SECTOR];
	freecnt = (sir[FLEXDSK_SIR_FREE_COUNT] << 8) | sir[FLEXDSK_SIR_FREE_COUNT + 1];

	if( last_track < 1 || !flexdsk_geometry(last_sector, &geo) )
		return 0;

	if( file_size >= 0 && (last_track + 1) * last_sector * FLEXDSK_SECTOR_SIZE != file_size )
		return 0;

	if( freecnt > (last_track + 1) * last_sector )
		return 0;

	for(i=0;i<11;i++)
	{
		if( sir[FLEXDSK_SIR_LABEL + i] && ( sir[FLEXDSK_SIR_LABEL + i] < 0x20 || sir[FLEXDSK_SIR_LABEL + i] > 0x7E ) )
			return 0;
	}

	if( freecnt )
	{
		if( sir[FLEXDSK_SIR_FIRST_FREE_TRACK] > last_track || !sir[FLEXDSK_SIR_FIRST_FREE_SECTOR] || sir[FLEXDSK_SIR_FIRST_FREE_SECTOR] > last_sector ||
			sir[FLEXDSK_SIR_LAST_FREE_TRACK] > last_track || !sir[FLEXDSK_SIR_LAST_FREE_SECTOR] || sir[FLEXDSK_SIR_LAST_FREE_SECTOR] > last_sector )
			return 0;
	}

	// First directory sector link : end of chain or valid sector.
	if( dir && ( dir[0] || dir[1] ) )
	{
		if( dir[0] > last_track || !dir[1] || dir[1] > last_sector )
			return 0;
	}

	return 1;
}

int FLEXDSK_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	FILE * f;
	uint8_t sectors[3 * FLEXDSK_SECTOR_SIZE];

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"FLEXDSK_libIsValidDiskFile");

	if( !imgfile )
		return HXCFE_BADPARAMETER;

	if( imgfile->is_dir || imgfile->file_size < 6 * FLEXDSK_SECTOR_SIZE || ( imgfile->file_size % FLEXDSK_SECTOR_SIZE ) )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"FLEXDSK_libIsValidDiskFile : non FLEX file !");
		return HXCFE_BADFILE;
	}

	// The SIR (sector 3) is beyond the preloaded file header : read the sectors 3 to 5.
	f = hxc_fopen(imgfile->path,"rb");
	if( !f )
		return HXCFE_ACCESSERROR;

	fseek(f, 2 * FLEXDSK_SECTOR_SIZE, SEEK_SET);
	if( fread(sectors, sizeof(sectors), 1, f) != 1 )
	{
		hxc_fclose(f);
		return HXCFE_BADFILE;
	}

	hxc_fclose(f);

	if( !flexdsk_check_sir(&sectors[0], &sectors[2 * FLEXDSK_SECTOR_SIZE], imgfile->file_size) )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"FLEXDSK_libIsValidDiskFile : non FLEX file !");
		return HXCFE_BADFILE;
	}

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"FLEXDSK_libIsValidDiskFile : FLEX file !");

	return HXCFE_VALIDFILE;
}

// Build the floppy tracks from a raw FLEX image (logical sectors order).
// The image size must match the System Information Record geometry.
int flexdsk_build_floppy(HXCFE_IMGLDR * imgldr_ctx, HXCFE_FLOPPY * floppydisk, uint8_t * image, int32_t size)
{
	int32_t last_track,last_sector,nb_sectors,id;
	int i,j,k,sd_track0,fm;
	flexdsk_geo geo;
	HXCFE_SECTCFG* sectorconfig;
	HXCFE_CYLINDER* currentcylinder;

	if( size < 6 * FLEXDSK_SECTOR_SIZE || !flexdsk_check_sir(&image[2 * FLEXDSK_SECTOR_SIZE], &image[4 * FLEXDSK_SECTOR_SIZE], size) )
		return HXCFE_BADFILE;

	last_track = image[2 * FLEXDSK_SECTOR_SIZE + FLEXDSK_SIR_LAST_TRACK];
	last_sector = image[2 * FLEXDSK_SECTOR_SIZE + FLEXDSK_SIR_LAST_SECTOR];

	flexdsk_geometry(last_sector, &geo);

	floppydisk->floppyNumberOfTrack = last_track + 1;
	floppydisk->floppyNumberOfSide = geo.sides;
	floppydisk->floppySectorPerTrack = geo.sectors_per_side;
	floppydisk->floppyBitRate = geo.bitrate;
	floppydisk->floppyiftype = GENERIC_SHUGART_DD_FLOPPYMODE;

	// Double density disk : single density track 0 if its extra sectors are unused.
	sd_track0 = 0;
	if( !geo.fm )
	{
		sd_track0 = 1;
		for(k=(geo.sides * geo.t0_sectors_per_side) * FLEXDSK_SECTOR_SIZE;k<last_sector * FLEXDSK_SECTOR_SIZE;k++)
		{
			if( image[k] )
			{
				sd_track0 = 0;
				break;
			}
		}
	}

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"FLEX disk : %d tracks, %d side(s), %d sectors per side, %s%s",
									floppydisk->floppyNumberOfTrack,geo.sides,geo.sectors_per_side,geo.fm?"FM (single density)":"MFM (double density)",
									sd_track0?", single density track 0":"");

	floppydisk->tracks = (HXCFE_CYLINDER**)calloc( 1, sizeof(HXCFE_CYLINDER*) * floppydisk->floppyNumberOfTrack );
	sectorconfig = (HXCFE_SECTCFG*)calloc( 1, sizeof(HXCFE_SECTCFG) * geo.sectors_per_side );
	if( !floppydisk->tracks || !sectorconfig )
	{
		free(floppydisk->tracks);
		floppydisk->tracks = NULL;
		free(sectorconfig);
		return HXCFE_INTERNALERROR;
	}

	for(j=0;j<floppydisk->floppyNumberOfTrack;j++)
	{
		floppydisk->tracks[j] = allocCylinderEntry(300,floppydisk->floppyNumberOfSide);
		currentcylinder = floppydisk->tracks[j];

		for(i=0;i<floppydisk->floppyNumberOfSide;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j<<1) + (i&1),floppydisk->floppyNumberOfTrack*2 );

			memset(sectorconfig,0,sizeof(HXCFE_SECTCFG) * geo.sectors_per_side);

			if( !j && sd_track0 )
			{
				nb_sectors = geo.t0_sectors_per_side;
				fm = 1;
			}
			else
			{
				nb_sectors = geo.sectors_per_side;
				fm = geo.fm;
			}

			for(k=0;k<nb_sectors;k++)
			{
				id = (i * nb_sectors) + k + 1;   // Logical FLEX sector number

				sectorconfig[k].cylinder = j;
				sectorconfig[k].head = i;
				sectorconfig[k].sector = id;
				sectorconfig[k].bitrate = fm ? 250000 : floppydisk->floppyBitRate;
				sectorconfig[k].gap3 = fm ? 15 : geo.gap3;
				sectorconfig[k].sectorsize = FLEXDSK_SECTOR_SIZE;
				sectorconfig[k].input_data = &image[ ( (j * last_sector) + id - 1 ) * FLEXDSK_SECTOR_SIZE ];
				sectorconfig[k].trackencoding = fm ? IBMFORMAT_SD : IBMFORMAT_DD;
			}

			if(currentcylinder)
			{
				currentcylinder->sides[i] = tg_generateTrackEx(nb_sectors,sectorconfig,1,0,fm ? 250000 : floppydisk->floppyBitRate,300,fm ? IBMFORMAT_SD : IBMFORMAT_DD,0,2500,-2500);
			}
		}
	}

	free(sectorconfig);

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"track file successfully loaded and encoded!");

	return HXCFE_NOERROR;
}

int FLEXDSK_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	FILE * f;
	int32_t filesize;
	int ret;
	uint8_t * image;

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"FLEXDSK_libLoad_DiskFile %s",imgfile);

	f = hxc_fopen(imgfile,"rb");
	if( f == NULL )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot open %s !",imgfile);
		return HXCFE_ACCESSERROR;
	}

	filesize = hxc_fgetsize(f);

	if( filesize < 6 * FLEXDSK_SECTOR_SIZE || ( filesize % FLEXDSK_SECTOR_SIZE ) )
	{
		hxc_fclose(f);
		return HXCFE_BADFILE;
	}

	image = malloc(filesize);
	if( !image )
	{
		hxc_fclose(f);
		return HXCFE_INTERNALERROR;
	}

	if( hxc_fread(image, filesize, f) != 1 )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"FLEXDSK_libLoad_DiskFile : %s read error !",imgfile);
		free(image);
		hxc_fclose(f);
		return HXCFE_ACCESSERROR;
	}

	hxc_fclose(f);

	if( !flexdsk_check_sir(&image[2 * FLEXDSK_SECTOR_SIZE], &image[4 * FLEXDSK_SECTOR_SIZE], filesize) )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"FLEXDSK_libLoad_DiskFile : %s : Bad FLEX System Information Record !",imgfile);
		free(image);
		return HXCFE_BADFILE;
	}

	ret = flexdsk_build_floppy(imgldr_ctx, floppydisk, image, filesize);

	free(image);

	return ret;
}

int FLEXDSK_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]="FLEX_DSK";
	static const char plug_desc[]="FLEX (6800/6809) raw disk image Loader";
	static const char plug_ext[]="dsk";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   FLEXDSK_libIsValidDiskFile,
		(LOADDISKFILE)      FLEXDSK_libLoad_DiskFile,
		(WRITEDISKFILE)     FLEXDSK_libWrite_DiskFile,
		(GETPLUGININFOS)    FLEXDSK_libGetPluginInfo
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
