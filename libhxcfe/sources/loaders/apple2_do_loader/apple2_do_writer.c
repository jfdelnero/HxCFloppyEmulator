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
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "libhxcfe.h"

#include "apple2_do_loader.h"

#include "tracks/sector_extractor.h"

#include "libhxcadaptor.h"

// Count the Macintosh / Apple IIgs 3"1/2 GCR sectors on a track.
static int count_mac_sectors(HXCFE_SECTORACCESS* ss,HXCFE_FLOPPY * floppy,int track,int side)
{
	int nbsector,k;
	HXCFE_SECTCFG** sca;

	if( track >= floppy->floppyNumberOfTrack || side >= floppy->floppyNumberOfSide )
		return 0;

	nbsector = 0;
	sca = hxcfe_getAllTrackSectors(ss,track,side,APPLEMAC_GCR_ENCODING,&nbsector);
	if(sca)
	{
		for(k=0;k<nbsector;k++)
			hxcfe_freeSectorConfig( ss, sca[k] );

		free(sca);
	}

	return nbsector;
}

// 3"1/2 400KB / 800KB image : 512 bytes blocks in the track / side / sector order.
static int Apple2_35_WriteDiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_SECTORACCESS* ss,HXCFE_FLOPPY * floppy,FILE * outfile,int nbsides)
{
	int i,j,k,nbsect,nbsector,missing,badcrc;
	unsigned char track_buffer[12*512];
	unsigned char found[12];
	char * log_str;
	HXCFE_SECTCFG** sca;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Apple 3\"1/2 GCR disk : %d side(s), %dKB image",nbsides,nbsides*400);

	missing = 0;
	badcrc = 0;

	for(j=0;j<APPLE2_35_TRACKS;j++)
	{
		nbsect = apple2_35_sectors_per_track(j);

		for(i=0;i<nbsides;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j<<1) + (i&1),(2*APPLE2_35_TRACKS) );

			memset(track_buffer,0,sizeof(track_buffer));
			memset(found,0,sizeof(found));

			log_str = hxc_dyn_sprintfcat(NULL,"track:%.2d:%d file offset:0x%.6x, sectors: ",j,i,(unsigned int)ftell(outfile));

			nbsector = 0;
			sca = NULL;
			if( j < floppy->floppyNumberOfTrack && i < floppy->floppyNumberOfSide )
				sca = hxcfe_getAllTrackSectors(ss,j,i,APPLEMAC_GCR_ENCODING,&nbsector);

			if(sca)
			{
				for(k=0;k<nbsector;k++)
				{
					if( sca[k]->sector >= 0 && sca[k]->sector < nbsect && sca[k]->sectorsize == 512 && sca[k]->input_data )
					{
						// Keep the first good copy of each sector.
						if( !found[sca[k]->sector] || ( found[sca[k]->sector] == 2 && !sca[k]->use_alternate_data_crc ) )
						{
							memcpy(&track_buffer[sca[k]->sector*512],sca[k]->input_data,512);
							found[sca[k]->sector] = sca[k]->use_alternate_data_crc ? 2 : 1;
						}

						log_str = hxc_dyn_sprintfcat(log_str,"%d ",sca[k]->sector);
					}

					hxcfe_freeSectorConfig( ss, sca[k] );
				}

				free(sca);
			}

			for(k=0;k<nbsect;k++)
			{
				if(!found[k])
					missing++;
				if(found[k] == 2)
					badcrc++;
			}

			fwrite(track_buffer,nbsect*512,1,outfile);

			if(log_str)
				imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,log_str);

			free(log_str);
		}
	}

	if(missing || badcrc)
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"Apple 3\"1/2 image : %d missing sector(s), %d bad checksum sector(s) !",missing,badcrc);

	return HXCFE_NOERROR;
}

// Write the disk sectors data to an opened file (also used by the 2MG writer).
// 5"1/4 disks : prodos_order selects the ProDOS or DOS 3.3 logical sector order.
// 3"1/2 disks : 512 bytes blocks in the track / side / sector order.
int Apple2_WriteSectorsData(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,FILE * outfile,int prodos_order)
{
	int32_t i,j,k,l,nbsector,sector;
	char * log_str;
	int32_t sectorsize,track_type_id;
	unsigned char * sector_mapping;

	HXCFE_SECTORACCESS* ss;
	HXCFE_SECTCFG** sca;

	if( prodos_order )
		sector_mapping = (unsigned char *)&PhysicalToLogicalSectorMap_ProDos;
	else
		sector_mapping = (unsigned char *)&PhysicalToLogicalSectorMap_Dos33;

	track_type_id = 0;
	sectorsize = -1;

	ss = hxcfe_initSectorAccess(imgldr_ctx->hxcfe,floppy);
	if( !ss )
		return HXCFE_INTERNALERROR;

	// 3"1/2 400KB / 800KB GCR disk ?
	if( count_mac_sectors(ss,floppy,0,0) )
	{
		i = Apple2_35_WriteDiskFile(imgldr_ctx,ss,floppy,outfile,count_mac_sectors(ss,floppy,0,1) ? 2 : 1);

		hxcfe_deinitSectorAccess(ss);

		return i;
	}

	for(j=0;j<(int)floppy->floppyNumberOfTrack;j++)
	{
		for(i=0;i<(int)floppy->floppyNumberOfSide;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j<<1) + (i&1),(2*floppy->floppyNumberOfTrack) );

			log_str = hxc_dyn_sprintfcat(NULL,"track:%.2d:%d file offset:0x%.6x, sectors: ",j,i,(unsigned int)ftell(outfile));

			sca = NULL;

			k=0;
			do
			{
				nbsector = 0;
				switch(track_type_id)
				{
					case 0:
						sca = hxcfe_getAllTrackSectors(ss,j,i,APPLEII_GCR1_ENCODING,&nbsector);
					break;
					case 1:
						sca = hxcfe_getAllTrackSectors(ss,j,i,APPLEII_GCR2_ENCODING,&nbsector);
					break;
					case 2:
						sca = hxcfe_getAllTrackSectors(ss,j,i,APPLEII_HDDD_A2_GCR1_ENCODING,&nbsector);
					break;
					case 3:
						sca = hxcfe_getAllTrackSectors(ss,j,i,APPLEII_HDDD_A2_GCR2_ENCODING,&nbsector);
					break;
				}

				if(!nbsector)
					track_type_id=(track_type_id+1)%4;

				k++;

			}while(!nbsector && k<7);

			if(sca && nbsector)
			{
				int total_track_size;

				total_track_size = 0;
				for(l=0;l<nbsector;l++)
				{
					if(sca[l]->sectorsize > 0)
						total_track_size += sca[l]->sectorsize;
				}

				if(total_track_size)
				{
					unsigned char *track_buffer = malloc(total_track_size);
					if(track_buffer)
					{
						memset(track_buffer,0,total_track_size);
						sectorsize = sca[0]->sectorsize;
						for(l=0;l<256;l++)
						{

							k=0;
							do
							{
								if(sca[k]->sector==l)
								{
									if(sca[k]->sectorsize!=sectorsize)
									{
										sectorsize=-1;
									}

									sector = sector_mapping[(sca[k]->sector)];

									if(sectorsize > 0 && sca[k]->input_data && ((sector * sectorsize) < total_track_size) && sector < 16)
										memcpy(&track_buffer[sector*sectorsize],sca[k]->input_data,sectorsize);

									log_str = hxc_dyn_sprintfcat(log_str,"%d ",sca[k]->sector);

									break;
								}

								k++;
							}while(k<nbsector);
						}

						fwrite(track_buffer,total_track_size,1,outfile);

						free(track_buffer);
					}
				}

				k=0;
				do
				{
					hxcfe_freeSectorConfig( ss, sca[k] );
					k++;
				}while(k<nbsector);

				free(sca);

				if(sectorsize!=-1)
				{
					log_str = hxc_dyn_sprintfcat(log_str,",%dB/s",sectorsize);
				}
			}

			if(log_str)
				imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,log_str);

			free(log_str);
		}
	}

	hxcfe_deinitSectorAccess(ss);

	return HXCFE_NOERROR;
}

int Apple2_do_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	int ret,prodos_order;
	FILE * outfile;

	prodos_order = 0;
	if( hxc_checkfileext(filename,"po",SYS_PATH_TYPE) )
	{
		prodos_order = 1;
		imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write PO file %s...",filename);
	}
	else
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write DO file %s...",filename);
	}

	outfile = hxc_fopen(filename,"wb");
	if( !outfile )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot create %s !",filename);
		return HXCFE_ACCESSERROR;
	}

	ret = Apple2_WriteSectorsData(imgldr_ctx,floppy,outfile,prodos_order);

	hxc_fclose(outfile);

	return ret;
}
