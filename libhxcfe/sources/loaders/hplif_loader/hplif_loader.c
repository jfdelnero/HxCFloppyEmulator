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
// File : hplif_loader.c
// Contains: HP LIF raw disk image loader
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// Raw HP LIF disk images (*.lif) : 256 bytes logical sectors in the LIF
// order (cylinder, side, sector), without any header.
//
// The image is accepted if it starts with a valid LIF volume header and if
// its size matches one of the LIF XML disk layouts. The tracks are built
// from this XML disk layout (geometry, sector numbering, interleave...).
//
// The images contain the whole disk (LIF volume, spare and maintenance
// cylinders) : track after track (cylinder, side), the sectors of each track
// in the sector ID order (as the LIF XML disk layouts images).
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

#include "plugins_id.h"

#include "hplif_loader.h"

static const hplif_layout hplif_layouts[]=
{
	{ "lif35_616",  "LIF_3_50_616KB",   655360  },   // Default format
	{ "lif525_264", "LIF_5_25_264KB",   286720  },
	{ "lif35_264",  "LIF_3_50_264KB",   270336  },
	{ "lif35_1232", "LIF_3_5O_1232KB",  1310720 },
	{ "lif35_770",  "LIF_3_50_770KB",   819200  },   // HP 16500 (5 x 1024 bytes sectors)
	{ NULL,         NULL,               0       }
};

const hplif_layout * hplif_get_layout_by_size( int32_t size )
{
	int i;

	i = 0;
	while( hplif_layouts[i].fs_name )
	{
		if( hplif_layouts[i].image_size == size )
			return &hplif_layouts[i];

		i++;
	}

	return NULL;
}

// fs_name : file system name (hxcfe_generateFloppy) or NULL / unknown : default format.
const hplif_layout * hplif_get_layout_by_fsname( char * fs_name )
{
	int i;

	if( fs_name )
	{
		i = 0;
		while( hplif_layouts[i].fs_name )
		{
			if( !strcmp(hplif_layouts[i].fs_name, fs_name) )
				return &hplif_layouts[i];

			i++;
		}
	}

	return &hplif_layouts[0];
}

// Copy a raw image (track after track, sectors in the ID order, any sector
// size) to the floppy (to_floppy : only the different sectors are written) or
// from the floppy (image can be NULL to get the image size). Returns the image
// size.
int32_t hplif_image_transfer( HXCFE * hxcfe, HXCFE_FLOPPY * floppy, uint8_t * image, int32_t size, int to_floppy )
{
	HXCFE_SECTORACCESS * ss;
	HXCFE_FDCCTRL * fdc;
	HXCFE_SECTCFG ** sca;
	int32_t track,side,id,k,nbsector,offset,encoding,fdcstatus,secsize;

	ss = hxcfe_initSectorAccess(hxcfe, floppy);
	if( !ss )
		return -1;

	fdc = NULL;
	if( to_floppy )
	{
		fdc = hxcfe_initFDC(hxcfe);
		if( !fdc || hxcfe_insertDiskFDC(fdc, floppy) != HXCFE_NOERROR )
		{
			hxcfe_deinitFDC(fdc);
			hxcfe_deinitSectorAccess(ss);
			return -1;
		}
	}

	offset = 0;

	for(track=0;track<floppy->floppyNumberOfTrack;track++)
	{
		for(side=0;side<floppy->floppyNumberOfSide;side++)
		{
			encoding = ISOIBM_MFM_ENCODING;
			nbsector = 0;
			sca = hxcfe_getAllTrackSectors(ss, track, side, encoding, &nbsector);
			if( !sca || !nbsector )
			{
				free(sca);
				encoding = ISOIBM_FM_ENCODING;
				nbsector = 0;
				sca = hxcfe_getAllTrackSectors(ss, track, side, encoding, &nbsector);
			}

			if( !sca || !nbsector )
			{
				free(sca);
				continue;
			}

			for(id=0;id<256;id++)
			{
				for(k=0;k<nbsector;k++)
				{
					if( sca[k]->sector == id && sca[k]->sectorsize > 0 && sca[k]->sectorsize <= LIF_MAX_PHYS_SECTOR_SIZE )
						break;
				}

				if( k == nbsector )
					continue;

				secsize = sca[k]->sectorsize;

				if( image && offset + secsize <= size )
				{
					if( to_floppy )
					{
						if( !sca[k]->input_data || memcmp(sca[k]->input_data, &image[offset], secsize) )
							hxcfe_writeSectorFDC(fdc,(uint8_t)track,(uint8_t)side,(uint8_t)id,secsize,encoding,1,&image[offset],secsize,&fdcstatus);
					}
					else
					{
						if( sca[k]->input_data )
							memcpy(&image[offset], sca[k]->input_data, secsize);
						else
							memset(&image[offset], 0, secsize);
					}
				}

				offset += secsize;
			}

			for(k=0;k<nbsector;k++)
				hxcfe_freeSectorConfig(ss, sca[k]);

			free(sca);
		}
	}

	if( fdc )
		hxcfe_deinitFDC(fdc);

	hxcfe_deinitSectorAccess(ss);

	return offset;
}

// Build the floppy from a LIF XML disk layout. image : raw LIF image (layout
// image size), or NULL for a blank formatted disk.
int hplif_build_floppy( HXCFE_IMGLDR * imgldr_ctx, HXCFE_FLOPPY * floppydisk, const hplif_layout * layout, uint8_t * image, int32_t size )
{
	HXCFE_XMLLDR * xmlldr;
	HXCFE_FLOPPY * fp;
	int32_t layoutid;

	xmlldr = hxcfe_initXmlFloppy( imgldr_ctx->hxcfe );
	if( !xmlldr )
		return HXCFE_INTERNALERROR;

	layoutid = hxcfe_getXmlLayoutID( xmlldr, (char*)layout->xml_layout );
	if( layoutid < 0 || hxcfe_selectXmlFloppyLayout( xmlldr, layoutid ) != HXCFE_NOERROR )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"HP LIF : XML disk layout %s not found !",layout->xml_layout);
		hxcfe_deinitXmlFloppy( xmlldr );
		return HXCFE_INTERNALERROR;
	}

	fp = hxcfe_generateXmlFloppy( xmlldr, image, image ? size : 0 );

	hxcfe_deinitXmlFloppy( xmlldr );

	if( !fp )
		return HXCFE_INTERNALERROR;

	// Move the generated disk to the loader floppy structure.
	memcpy(floppydisk, fp, sizeof(HXCFE_FLOPPY));
	free(fp);

	// The XML layouts force the content of some sectors (volume header,
	// maintenance track) : set the image content.
	if( image && hplif_image_transfer( imgldr_ctx->hxcfe, floppydisk, image, size, 1 ) != size )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"HP LIF : The image size doesn't match the %s layout !",layout->xml_layout);

	return HXCFE_NOERROR;
}

int HPLIF_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	const hplif_layout * layout;

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"HPLIF_libIsValidDiskFile");

	if( !imgfile )
		return HXCFE_BADPARAMETER;

	if( imgfile->is_dir )
		return HXCFE_BADFILE;

	layout = hplif_get_layout_by_size( imgfile->file_size );

	// The volume header is in the preloaded file header (first 512 bytes).
	if( !layout || !liffs_check_header( imgfile->file_header, imgfile->file_size / LIF_SECTOR_SIZE ) )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"HPLIF_libIsValidDiskFile : non HP LIF file !");
		return HXCFE_BADFILE;
	}

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"HPLIF_libIsValidDiskFile : HP LIF file (%s) !",layout->xml_layout);

	return HXCFE_VALIDFILE;
}

int HPLIF_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	FILE * f;
	int32_t filesize;
	uint8_t * image;
	const hplif_layout * layout;
	int ret;

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"HPLIF_libLoad_DiskFile %s",imgfile);

	f = hxc_fopen(imgfile,"rb");
	if( f == NULL )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot open %s !",imgfile);
		return HXCFE_ACCESSERROR;
	}

	filesize = hxc_fgetsize(f);

	layout = hplif_get_layout_by_size( filesize );
	if( !layout )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"HPLIF_libLoad_DiskFile : Unsupported image size (%d bytes) !",filesize);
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
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"HPLIF_libLoad_DiskFile : %s read error !",imgfile);
		free(image);
		hxc_fclose(f);
		return HXCFE_ACCESSERROR;
	}

	hxc_fclose(f);

	if( !liffs_check_header( image, filesize / LIF_SECTOR_SIZE ) )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"HPLIF_libLoad_DiskFile : %s : Bad LIF volume header !",imgfile);
		free(image);
		return HXCFE_BADFILE;
	}

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"HP LIF image : %s layout",layout->xml_layout);

	ret = hplif_build_floppy( imgldr_ctx, floppydisk, layout, image, filesize );

	free(image);

	return ret;
}

int HPLIF_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[]=PLUGIN_HP_LIF;
	static const char plug_desc[]="HP LIF raw disk image Loader";
	static const char plug_ext[]="lif";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   HPLIF_libIsValidDiskFile,
		(LOADDISKFILE)      HPLIF_libLoad_DiskFile,
		(WRITEDISKFILE)     HPLIF_libWrite_DiskFile,
		(GETPLUGININFOS)    HPLIF_libGetPluginInfo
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
