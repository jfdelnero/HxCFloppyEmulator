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
// File : ede_writer.c
// Contains: Ensoniq EDE/EDA/EDS (Giebler) floppy image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// EDE file : 512 bytes header + the stored blocks.
//
// Header : 0x0D 0x0A, disk name, 0x0D 0x0A, ..., 0x0D 0x0A 0x1A, blocks
// bitmap (0xA0 : DD disks, 0x60 : HD disks), disk type at 0x1FF.
// A bit set in the bitmap (MSB first) : block not stored (filled with the
// 0x6D 0xB6 pattern by the Ensoniq format). The blocks are stored in the
// tracks/sides/sectors order of the loader. Mirage / SQ-80 : 1024 bytes blocks
// (the 512 bytes sector is padded with 0x6D 0xB6).
//
// Disk type : detected from the geometry (sectors size, sides), the sectors skew
// and the GAP3, or forced with the EDEEXPORT_DISK_TYPE variable (0x00, 0x01, 0x02,
// 0x03, 0x04, 0x07, 0xCB or 0xCC).
//
///////////////////////////////////////////////////////////////////////////////////

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "libhxcfe.h"

#include "ede_loader.h"
#include "ede_writer.h"

#include "libhxcadaptor.h"

typedef struct ede_type_
{
	int type;
	const char * name;
	int nbsides;
	int nbsectors;
	int blocksize;
	int bitmap_offset;
	int hd;
}ede_type;

static const ede_type ede_types[]=
{
	{ 0x00, "Ensoniq Disk", 2, 10,  512, 0xA0, 0 },
	{ 0x01, "Mirage Disk",  1,  6, 1024, 0xA0, 0 },
	{ 0x02, "SQ-80 Disk",   2,  6, 1024, 0xA0, 0 },
	{ 0x03, "EPS-16 Disk",  2, 10,  512, 0xA0, 0 },
	{ 0x04, "VFX-SD Disk",  2, 10,  512, 0xA0, 0 },
	{ 0x07, "TS-10 Disk",   2, 10,  512, 0xA0, 0 },
	{ 0xCB, "ASR-10 Disk",  2, 20,  512, 0x60, 1 },
	{ 0xCC, "TS-10 Disk",   2, 20,  512, 0x60, 1 },
	{ -1,   NULL,           0,  0,    0,    0, 0 }
};

#define EDE_NB_TRACKS 80

// Mirage / SQ-80 sectors order in a track : ID 5 (512 bytes) then ID 0 to 4 (1024 bytes).
static int ede_sector_id(const ede_type * t,int k)
{
	if( t->blocksize == 1024 )
	{
		if( !k )
			return 5;
		return k - 1;
	}

	return k;
}

static int ede_sector_size(const ede_type * t,int k)
{
	if( t->blocksize == 1024 && !k )
		return 512;

	return t->blocksize;
}

static const ede_type * ede_get_type(int type)
{
	int i;

	i = 0;
	while( ede_types[i].name )
	{
		if( ede_types[i].type == type )
			return &ede_types[i];
		i++;
	}

	return NULL;
}

static int ede_is_fill_pattern(unsigned char * buf,int size)
{
	int i;

	for(i=0;i<size;i+=2)
	{
		if( buf[i] != 0x6D || buf[i+1] != 0xB6 )
			return 0;
	}

	return 1;
}

// Sectors with the right size found on a track side.
static int ede_count_sectors(HXCFE * hxcfe,HXCFE_SECTORACCESS* ss,int track,int side,int nbsect,int sectsize,int special)
{
	int s,cnt,id,size;
	HXCFE_SECTCFG* sc;

	cnt = 0;
	for(s=0;s<nbsect;s++)
	{
		id = s;
		size = sectsize;
		if( special )
		{
			id = s ? s - 1 : 5;
			size = s ? 1024 : 512;
		}

		sc = hxcfe_searchSector(ss,track,side,id,ISOIBM_MFM_ENCODING);
		if( sc )
		{
			if( hxcfe_getSectorConfigSectorSize(hxcfe,sc) == size )
				cnt++;

			hxcfe_freeSectorConfig(ss,sc);
		}
	}

	return cnt;
}

// First sector ID and median sectors spacing (bytes) of a track side.
static void ede_track_layout(HXCFE * hxcfe,HXCFE_SECTORACCESS* ss,int track,int side,int * first_id,int * spacing)
{
	HXCFE_SECTCFG** sca;
	int32_t n,i,j,tmp;
	int32_t d[64];

	*first_id = -1;
	*spacing = 0;

	n = 0;
	sca = hxcfe_getAllTrackSectors(ss,track,side,ISOIBM_MFM_ENCODING,&n);
	if( !sca )
		return;

	if( n > 0 )
		*first_id = hxcfe_getSectorConfigSectorID(hxcfe,sca[0]);

	if( n > 1 && n <= 64 )
	{
		for(i=1;i<n;i++)
			d[i-1] = ( hxcfe_getSectorConfigStartSectorIndex(hxcfe,sca[i]) - hxcfe_getSectorConfigStartSectorIndex(hxcfe,sca[i-1]) ) / 16;

		for(i=0;i<n-1;i++)
		{
			for(j=i+1;j<n-1;j++)
			{
				if( d[j] < d[i] )
				{
					tmp = d[i]; d[i] = d[j]; d[j] = tmp;
				}
			}
		}

		*spacing = d[(n-1)/2];
	}

	for(i=0;i<n;i++)
		hxcfe_freeSectorConfig(ss,sca[i]);

	free(sca);
}

static const ede_type * ede_detect_type(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,HXCFE_SECTORACCESS* ss)
{
	HXCFE * hxcfe;
	char * var;
	int type,first_id,spacing;
	const ede_type * t;

	hxcfe = imgldr_ctx->hxcfe;

	var = hxcfe_getEnvVar( hxcfe, "EDEEXPORT_DISK_TYPE", NULL );
	if( var && strcmp(var,"AUTO") && strcmp(var,"auto") && strlen(var) )
	{
		type = (int)strtol(var,NULL,0);
		t = ede_get_type(type);
		if( t )
			return t;

		hxcfe->hxc_printf(MSG_WARNING,"EDE : Unknown EDEEXPORT_DISK_TYPE value (%s) ! Auto detection...",var);
	}

	// Mirage / SQ-80 (5 x 1024 + 1 x 512 bytes sectors)
	if( ede_count_sectors(hxcfe,ss,0,0,6,0,1) == 6 )
	{
		if( floppy->floppyNumberOfSide >= 2 && ede_count_sectors(hxcfe,ss,0,1,6,0,1) )
			return ede_get_type(0x02);  // SQ-80

		return ede_get_type(0x01);      // Mirage
	}

	ede_track_layout(hxcfe,ss,0,1,&first_id,&spacing);

	// HD : 20 x 512 bytes sectors
	if( ede_count_sectors(hxcfe,ss,0,0,20,512,0) == 20 )
	{
		if( spacing >= 612 )
			return ede_get_type(0xCC);  // TS-10/12 HD (GAP3 40)

		return ede_get_type(0xCB);      // ASR-10 HD (GAP3 36)
	}

	// DD : 10 x 512 bytes sectors
	if( ede_count_sectors(hxcfe,ss,0,0,10,512,0) == 10 )
	{
		if( !first_id )
			return ede_get_type(0x04);  // VFX-SD (no skew)

		if( spacing >= 612 )
			return ede_get_type(0x07);  // TS-10/12 DD (GAP3 40)

		return ede_get_type(0x03);      // EPS (skew, GAP3 36)
	}

	return NULL;
}

int EDE_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	FILE * edefile;
	int i,j,k,l,size,blocknum,nbblocks,missing,badcrc,stored,ret;
	unsigned char header[512];
	unsigned char * block;
	unsigned char * data;
	const ede_type * t;
	HXCFE_SECTORACCESS* ss;
	HXCFE_SECTCFG* sc;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write EDE file %s...",filename);

	if( !floppy || floppy->floppyNumberOfTrack <= 0 )
		return HXCFE_BADPARAMETER;

	ss = hxcfe_initSectorAccess(imgldr_ctx->hxcfe,floppy);
	if( !ss )
		return HXCFE_INTERNALERROR;

	t = ede_detect_type(imgldr_ctx,floppy,ss);
	if( !t )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"EDE : Not an Ensoniq disk (Mirage, SQ-80, EPS, VFX-SD, ASR-10, TS-10/12 format expected) !");
		hxcfe_deinitSectorAccess(ss);
		return HXCFE_FILECORRUPTED;
	}

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"EDE : disk type 0x%.2X (%s), %d side(s), %d sectors/track",t->type,t->name,t->nbsides,t->nbsectors);

	nbblocks = EDE_NB_TRACKS * t->nbsides * t->nbsectors;

	block = malloc( (size_t)nbblocks * t->blocksize );
	if( !block )
	{
		hxcfe_deinitSectorAccess(ss);
		return HXCFE_INTERNALERROR;
	}

	// Header
	memset(header,0,sizeof(header));
	header[0] = 0x0D;
	header[1] = 0x0A;
	memset(&header[2],' ',0x4E - 2);
	memcpy(&header[2],t->name,strlen(t->name));
	header[0x4E] = 0x0D;
	header[0x4F] = 0x0A;
	memset(&header[0x50],' ',(t->bitmap_offset - 3) - 0x50);
	header[t->bitmap_offset - 3] = 0x0D;
	header[t->bitmap_offset - 2] = 0x0A;
	header[t->bitmap_offset - 1] = 0x1A;
	header[0x1FF] = (unsigned char)t->type;

	missing = 0;
	badcrc = 0;
	stored = 0;
	blocknum = 0;

	for(j=0;j<EDE_NB_TRACKS;j++)
	{
		for(i=0;i<t->nbsides;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j*t->nbsides) + i,EDE_NB_TRACKS*t->nbsides);

			for(k=0;k<t->nbsectors;k++)
			{
				size = ede_sector_size(t,k);

				// Default : fill pattern (not stored block).
				for(l=0;l<t->blocksize;l+=2)
				{
					block[(stored*t->blocksize) + l] = 0x6D;
					block[(stored*t->blocksize) + l + 1] = 0xB6;
				}

				sc = NULL;
				if( j < floppy->floppyNumberOfTrack && i < floppy->floppyNumberOfSide )
					sc = hxcfe_searchSector(ss,j,i,ede_sector_id(t,k),ISOIBM_MFM_ENCODING);

				if( sc )
				{
					data = hxcfe_getSectorConfigInputData(imgldr_ctx->hxcfe,sc);
					l = hxcfe_getSectorConfigSectorSize(imgldr_ctx->hxcfe,sc);
					if( l > size )
						l = size;

					if( data && l > 0 )
						memcpy(&block[stored*t->blocksize],data,l);

					if( hxcfe_getSectorConfigDCRCStatus(imgldr_ctx->hxcfe,sc) )
						badcrc++;

					hxcfe_freeSectorConfig(ss,sc);
				}
				else
				{
					missing++;
				}

				if( ede_is_fill_pattern(&block[stored*t->blocksize],t->blocksize) )
				{
					// Not stored
					header[t->bitmap_offset + (blocknum>>3)] |= (0x80 >> (blocknum&7));
				}
				else
				{
					stored++;
				}

				blocknum++;
			}
		}
	}

	hxcfe_deinitSectorAccess(ss);

	if( missing )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"EDE : %d missing sector(s) (not stored) !",missing);

	if( badcrc )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"EDE : %d sector(s) with a bad data CRC !",badcrc);

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"EDE : %d/%d blocks stored",stored,nbblocks);

	ret = HXCFE_ACCESSERROR;

	edefile = hxc_fopen(filename,"wb");
	if( edefile )
	{
		if( fwrite(header,sizeof(header),1,edefile) == 1 )
		{
			ret = HXCFE_NOERROR;

			if( stored && fwrite(block,(size_t)stored * t->blocksize,1,edefile) != 1 )
				ret = HXCFE_ACCESSERROR;

			// End of file marker (as the Giebler EDE files).
			if( ret == HXCFE_NOERROR && fputc(0x1A,edefile) == EOF )
				ret = HXCFE_ACCESSERROR;
		}

		hxc_fclose(edefile);
	}

	if( ret != HXCFE_NOERROR )
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"EDE : Cannot write %s !",filename);

	free(block);

	return ret;
}
