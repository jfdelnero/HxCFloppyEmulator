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
// File : apple2_do_loader.c
// Contains: DO/PO Apple II floppy image loader (5"1/4 140KB, 3"1/2 400KB & 800KB)
//
// Written by: Jean-François DEL NERO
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

#include "apple2_do_loader.h"

#include "libhxcadaptor.h"

int Apple2_do_libIsValidDiskFile( HXCFE_IMGLDR * imgldr_ctx, HXCFE_IMGLDR_FILEINFOS * imgfile )
{
	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_do_libIsValidDiskFile");

	if( hxc_checkfileext(imgfile->path,"do",SYS_PATH_TYPE) || hxc_checkfileext(imgfile->path,"po",SYS_PATH_TYPE))
	{
		if( imgfile->file_size == APPLE2_35_400K_SIZE || imgfile->file_size == APPLE2_35_800K_SIZE )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_do_libIsValidDiskFile : 3\"1/2 %dKB ProDOS image !",imgfile->file_size/1024);
			return HXCFE_VALIDFILE;
		}

		if( imgfile->file_size % (16*1*256) || ( (imgfile->file_size/(16*1*256)) > 50 ) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_do_libIsValidDiskFile : non DO file !");
			return HXCFE_BADFILE;
		}

		imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_do_libIsValidDiskFile : DO file !");
		return HXCFE_VALIDFILE;
	}

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_do_libIsValidDiskFile : non DO file !");
	return HXCFE_BADFILE;
}

const unsigned char LogicalToPhysicalSectorMap_Dos33[16] =
{
	0x00, 0x0D, 0x0B, 0x09, 0x07, 0x05, 0x03, 0x01,
	0x0E, 0x0C, 0x0A, 0x08, 0x06, 0x04, 0x02, 0x0F
};

const unsigned char PhysicalToLogicalSectorMap_Dos33[16] =
{
	0x00, 0x07, 0x0E, 0x06, 0x0D, 0x05, 0x0C, 0x04,
	0x0B, 0x03, 0x0A, 0x02, 0x09, 0x01, 0x08, 0x0F,
};

const unsigned char LogicalToPhysicalSectorMap_ProDos[16] =
{
	0x00, 0x02, 0x04, 0x06, 0x08, 0x0A, 0x0C, 0x0E,
	0x01, 0x03, 0x05, 0x07, 0x09, 0x0B, 0x0D, 0x0F,
};

const unsigned char PhysicalToLogicalSectorMap_ProDos[16] =
{
	0x00, 0x08, 0x01, 0x09, 0x02, 0x0A, 0x03, 0x0B,
	0x04, 0x0C, 0x05, 0x0D, 0x06, 0x0E, 0x07, 0x0F
};

// Apple 3"1/2 400KB / 800KB (Macintosh / Apple IIgs / Apple IIc+ ProDOS) disks :
// 80 tracks, 1 or 2 sides, 512 bytes sectors, GCR 6&2, 5 speed zones of 16 tracks.
// Zone 0 (tracks 0-15) : 12 sectors, 394 rpm ... Zone 4 (tracks 64-79) : 8 sectors, 590 rpm.
// The image contains the 512 bytes blocks in the track / side / sector order.

static const int apple2_35_zone_rpm[5] = { 394, 429, 472, 525, 590 };

int apple2_35_sectors_per_track(int track)
{
	if( track < 0 || track >= APPLE2_35_TRACKS )
		return 0;

	return 12 - (track / 16);
}

int apple2_35_track_rpm(int track)
{
	if( track < 0 )
		track = 0;

	if( track >= APPLE2_35_TRACKS )
		track = APPLE2_35_TRACKS - 1;

	return apple2_35_zone_rpm[track / 16];
}

// 3"1/2 disk tracks generation. image : 512 bytes blocks in the track / side / sector order.
static int apple2_35_build_floppy(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,const uint8_t * image,uint32_t size)
{
	int i,j,k;
	int nbsect,rpm,syncgroups,trackbits;
	uint32_t offset;
	HXCFE_SECTCFG * sectorconfig;
	HXCFE_CYLINDER * currentcylinder;

	floppydisk->floppyNumberOfSide = (size == APPLE2_35_800K_SIZE) ? 2 : 1;
	floppydisk->floppyNumberOfTrack = APPLE2_35_TRACKS;
	floppydisk->floppySectorPerTrack = 12;
	floppydisk->floppyBitRate = APPLE2_35_BITRATE;
	floppydisk->floppyiftype = GENERIC_SHUGART_DD_FLOPPYMODE;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Apple 3\"1/2 %dKB disk : %d track(s), %d side(s), 8-12 sectors of 512 bytes",size/1024,floppydisk->floppyNumberOfTrack,floppydisk->floppyNumberOfSide);

	floppydisk->tracks = (HXCFE_CYLINDER**)calloc( 1, sizeof(HXCFE_CYLINDER*)*floppydisk->floppyNumberOfTrack );
	sectorconfig = (HXCFE_SECTCFG*)calloc( 1, sizeof(HXCFE_SECTCFG)*12 );

	if( !floppydisk->tracks || !sectorconfig )
		goto alloc_error;

	offset = 0;

	for(j=0;j<floppydisk->floppyNumberOfTrack;j++)
	{
		nbsect = apple2_35_sectors_per_track(j);
		rpm = apple2_35_track_rpm(j);

		// Self-sync groups (10 bits) between the sectors to fill the track :
		// address field (11 bytes) + 5 sync groups + data field (710 bytes) = 5818 bits per sector,
		// 1000 bits kept for the pre-gap / track end.
		trackbits = (int)(((int64_t)APPLE2_35_BITRATE * 60) / rpm);
		syncgroups = ((((trackbits - 1000) / nbsect) - 5818) / 10);
		if( syncgroups < 5 )
			syncgroups = 5;
		if( syncgroups > 200 )
			syncgroups = 200;

		floppydisk->tracks[j] = allocCylinderEntry(rpm,floppydisk->floppyNumberOfSide);
		if( !floppydisk->tracks[j] )
			goto alloc_error;

		currentcylinder = floppydisk->tracks[j];

		for(i=0;i<floppydisk->floppyNumberOfSide;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx, (j<<1) + (i&1),floppydisk->floppyNumberOfTrack*2);

			memset(sectorconfig,0,sizeof(HXCFE_SECTCFG)*12);
			for(k=0;k<nbsect;k++)
			{
				sectorconfig[k].cylinder = j;
				sectorconfig[k].head = i;
				sectorconfig[k].sector = k;
				sectorconfig[k].bitrate = floppydisk->floppyBitRate;
				sectorconfig[k].gap3 = syncgroups;
				sectorconfig[k].sectorsize = 512;
				sectorconfig[k].input_data = (uint8_t*)&image[offset + (k*512)];
				sectorconfig[k].trackencoding = APPLEMAC_GCR6A2;
				// Format byte : 0x22 double sided / 0x02 single sided, 2:1 interleave
				sectorconfig[k].use_alternate_sector_size_id = 1;
				sectorconfig[k].alternate_sector_size_id = (floppydisk->floppyNumberOfSide == 2) ? 0x22 : 0x02;
			}

			offset += 512*nbsect;

			currentcylinder->sides[i] = tg_generateTrackEx(nbsect,sectorconfig,2,0,floppydisk->floppyBitRate,rpm,APPLEMAC_GCR6A2,20,2500,-2500);
			if( !currentcylinder->sides[i] )
				goto alloc_error;
		}
	}

	free(sectorconfig);

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"track file successfully loaded and encoded!");

	return HXCFE_NOERROR;

alloc_error:
	imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Alloc / Internal error !");

	free(sectorconfig);

	hxcfe_freeFloppy(imgldr_ctx->hxcfe, floppydisk );

	return HXCFE_INTERNALERROR;
}

// 5"1/4 16 sectors disk tracks generation. image : 16 x 256 bytes logical sectors per track,
// in the ProDOS (prodos_order != 0) or DOS 3.3 logical sector order.
static int apple2_525_build_floppy(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,const uint8_t * image,uint32_t size,int prodos_order)
{
	int i,j,k;
	const unsigned char * sector_order;
	HXCFE_SECTCFG * sectorconfig;
	HXCFE_CYLINDER * currentcylinder;

	if(prodos_order)
		sector_order = PhysicalToLogicalSectorMap_ProDos;
	else
		sector_order = PhysicalToLogicalSectorMap_Dos33;

	floppydisk->floppyNumberOfSide = 1;
	floppydisk->floppySectorPerTrack = 16;
	floppydisk->floppyNumberOfTrack = size / ( 16 * 256 );
	floppydisk->floppyBitRate = 250000;
	floppydisk->floppyiftype = GENERIC_SHUGART_DD_FLOPPYMODE;

	if( floppydisk->floppyNumberOfTrack <= 0 )
		return HXCFE_BADFILE;

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"rpm %d bitrate:%d track:%d side:%d sector:%d",283,floppydisk->floppyBitRate,floppydisk->floppyNumberOfTrack,floppydisk->floppyNumberOfSide,floppydisk->floppySectorPerTrack);

	floppydisk->tracks = (HXCFE_CYLINDER**)calloc( 1, sizeof(HXCFE_CYLINDER*)*floppydisk->floppyNumberOfTrack );
	sectorconfig = (HXCFE_SECTCFG*)calloc( 1, sizeof(HXCFE_SECTCFG)*16 );

	if( !floppydisk->tracks || !sectorconfig )
		goto alloc_error;

	for(j=0;j<floppydisk->floppyNumberOfTrack;j++)
	{
		floppydisk->tracks[j] = allocCylinderEntry(283,floppydisk->floppyNumberOfSide);
		if( !floppydisk->tracks[j] )
			goto alloc_error;

		currentcylinder = floppydisk->tracks[j];

		for(i=0;i<floppydisk->floppyNumberOfSide;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx, (j<<1) + (i&1),floppydisk->floppyNumberOfTrack*2);

			memset(sectorconfig,0,sizeof(HXCFE_SECTCFG)*16);
			for(k=0;k<16;k++)
			{
				sectorconfig[k].cylinder = j;
				sectorconfig[k].head = i;
				sectorconfig[k].sector = k;
				sectorconfig[k].bitrate = floppydisk->floppyBitRate;
				sectorconfig[k].gap3 = 0;
				sectorconfig[k].sectorsize = 256;
				sectorconfig[k].input_data = (uint8_t*)&image[(j*16*256) + (sector_order[k]*256)];
				sectorconfig[k].trackencoding = APPLE2_GCR6A2;
			}

			currentcylinder->sides[i] = tg_generateTrackEx(16,sectorconfig,1,0,floppydisk->floppyBitRate,283,APPLE2_GCR6A2,20,2500,-2500);
			if( !currentcylinder->sides[i] )
				goto alloc_error;
		}
	}

	free(sectorconfig);

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"track file successfully loaded and encoded!");

	return HXCFE_NOERROR;

alloc_error:
	imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Alloc / Internal error !");

	free(sectorconfig);

	hxcfe_freeFloppy(imgldr_ctx->hxcfe, floppydisk );

	return HXCFE_INTERNALERROR;
}

// Build an Apple II disk from a memory image (also used by the 2MG loader and the
// ProDOS / DOS 3.3 file system loaders) :
// 400KB / 800KB : 3"1/2 disk, else 5"1/4 16 sectors disk (size / 4096 tracks).
int apple2_build_floppy(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,const uint8_t * image,uint32_t size,int prodos_order)
{
	if( !image || !size )
		return HXCFE_BADPARAMETER;

	if( size == APPLE2_35_400K_SIZE || size == APPLE2_35_800K_SIZE )
		return apple2_35_build_floppy(imgldr_ctx,floppydisk,image,size);

	return apple2_525_build_floppy(imgldr_ctx,floppydisk,image,size,prodos_order);
}

// 5"1/4 images sector order check : many "*.po" / "*.do" images use the other
// sector order. The order is checked with the ProDOS volume directory and the
// DOS 3.3 catalog / T/S lists.

// Physical sector p of the track t, from an image in the given order.
static const uint8_t * order_sector(const uint8_t * image,int prodos_order,int t,int p)
{
	int l;

	if(prodos_order)
		l = PhysicalToLogicalSectorMap_ProDos[p & 0xF];
	else
		l = PhysicalToLogicalSectorMap_Dos33[p & 0xF];

	return &image[(t*16*256) + (l*256)];
}

static int order_prodos_ok(const uint8_t * image,uint32_t size,int prodos_order)
{
	const uint8_t * s;
	int total;

	// ProDOS block 2 first half : logical ProDOS sector 4 of the track 0
	s = order_sector(image,prodos_order,0,LogicalToPhysicalSectorMap_ProDos[4]);

	if( s[0] || s[1] || ( s[2] != 0 && s[2] != 3 ) || s[3] )
		return 0;

	if( (s[4] >> 4) != 0xF || !(s[4] & 0xF) || s[4 + 0x1F] != 0x27 || s[4 + 0x20] != 0x0D )
		return 0;

	total = s[4 + 0x25] | (s[4 + 0x26] << 8);
	if( total < 6 || total > (int)(size / 512) )
		return 0;

	return 1;
}

// DOS 3.3 score : catalog sectors in the chain + valid T/S lists of the
// catalog entries (-1 : no VTOC). The catalog sectors are all on the same track :
// the T/S lists are needed to find the right order.
static int order_dos33_score(const uint8_t * image,uint32_t size,int prodos_order)
{
	const uint8_t * vtoc;
	const uint8_t * cat;
	const uint8_t * ts;
	const uint8_t * e;
	int t,s,n,i,tracks,score;

	tracks = size / (16*256);

	vtoc = order_sector(image,prodos_order,17,LogicalToPhysicalSectorMap_Dos33[0]);
	if( vtoc[0x27] != 122 || vtoc[0x35] != 16 || ( vtoc[0x34] != 35 && vtoc[0x34] != 40 ) )
		return -1;

	score = 0;
	t = vtoc[1];
	s = vtoc[2];
	n = 0;
	while( t && n < 32 )
	{
		if( t >= tracks || s >= 16 )
			break;

		cat = order_sector(image,prodos_order,t,LogicalToPhysicalSectorMap_Dos33[s]);

		if( cat[0] || ( cat[1] && ( cat[1] >= tracks || cat[2] >= 16 ) ) )
			break;

		score++;

		for(i=0;i<7;i++)
		{
			e = &cat[0x0B + (i*35)];

			if( e[0] == 0x00 || e[0] == 0xFF || e[0] >= tracks || e[1] >= 16 )
				continue;

			ts = order_sector(image,prodos_order,e[0],LogicalToPhysicalSectorMap_Dos33[e[1]]);

			// First T/S list : no sector offset, valid first data sector.
			if( !ts[0] && !ts[5] && !ts[6] && ts[0x0C] && ts[0x0C] < tracks && ts[0x0D] < 16 && ( !ts[1] || ( ts[1] < tracks && ts[2] < 16 ) ) )
				score++;
		}

		t = cat[1];
		s = cat[2];
		n++;
	}

	return score;
}

// Returns the image sector order (1 : ProDOS, 0 : DOS 3.3).
int apple2_check_sector_order(HXCFE_IMGLDR * imgldr_ctx,const uint8_t * image,uint32_t size,int prodos_order)
{
	if( !image || size % (16*256) || size < 18*16*256 || size > 50*16*256 )
		return prodos_order;

	// ProDOS volume directory in the file extension order : keep it.
	if( order_prodos_ok(image,size,prodos_order) )
		return prodos_order;

	// No ProDOS volume in the other order and no better DOS 3.3 catalog : keep it.
	if( !order_prodos_ok(image,size,!prodos_order) &&
		order_dos33_score(image,size,!prodos_order) <= order_dos33_score(image,size,prodos_order) )
		return prodos_order;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_0,"Apple II image : %s sector order detected (file extension : %s order) !",
		prodos_order ? "DOS 3.3" : "ProDOS", prodos_order ? "ProDOS" : "DOS 3.3");

	return !prodos_order;
}

int Apple2_do_libLoad_DiskFile(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,char * imgfile,void * parameters)
{
	FILE * f;
	unsigned int filesize;
	uint8_t * image;
	int ret,prodos_order;

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"Apple2_do_libLoad_DiskFile %s",imgfile);

	prodos_order = 0;
	if(hxc_checkfileext(imgfile,"po",SYS_PATH_TYPE))
		prodos_order = 1;

	f = hxc_fopen(imgfile,"rb");
	if( f == NULL )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot open %s !",imgfile);
		return HXCFE_ACCESSERROR;
	}

	filesize = hxc_fgetsize(f);

	if( !filesize || ( filesize != APPLE2_35_400K_SIZE && filesize != APPLE2_35_800K_SIZE && filesize < 16*256 ) )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"file size=%d !?",filesize);
		hxc_fclose(f);
		return HXCFE_BADFILE;
	}

	image = calloc( 1, filesize );
	if( !image )
	{
		hxc_fclose(f);
		return HXCFE_INTERNALERROR;
	}

	if( hxc_fread(image,filesize,f) != 1 )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Read error !");
		free(image);
		hxc_fclose(f);
		return HXCFE_ACCESSERROR;
	}

	hxc_fclose(f);

	prodos_order = apple2_check_sector_order(imgldr_ctx,image,filesize,prodos_order);

	ret = apple2_build_floppy(imgldr_ctx,floppydisk,image,filesize,prodos_order);

	free(image);

	return ret;
}

int Apple2_do_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename);

int Apple2_do_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[] = "APPLE2_DO";
	static const char plug_desc[] = "Apple II DO Loader";
	static const char plug_ext[] = "do";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   Apple2_do_libIsValidDiskFile,
		(LOADDISKFILE)      Apple2_do_libLoad_DiskFile,
		(WRITEDISKFILE)     Apple2_do_libWrite_DiskFile,
		(GETPLUGININFOS)    Apple2_do_libGetPluginInfo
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

int Apple2_po_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue)
{
	static const char plug_id[] = "APPLE2_PO";
	static const char plug_desc[] = "Apple II PO Loader";
	static const char plug_ext[] = "po";

	plugins_ptr plug_funcs=
	{
		(ISVALIDDISKFILE)   Apple2_do_libIsValidDiskFile,
		(LOADDISKFILE)      Apple2_do_libLoad_DiskFile,
		(WRITEDISKFILE)     Apple2_do_libWrite_DiskFile,
		(GETPLUGININFOS)    Apple2_do_libGetPluginInfo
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
