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
// File : copyqm_writer.c
// Contains: CopyQM floppy image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// CopyQM "blind" image : 133 bytes header + comment + RLE compressed data.
//
// Header (little endian) :
// 0x00 'C' 'Q' 0x14, 0x03 sector size, 0x0B total sectors, 0x10 sectors per
// track, 0x12 heads, 0x1C description, 0x58 blind (1), 0x59 density (0:DD, 1:HD,
// 2:ED), 0x5A used tracks, 0x5B total tracks, 0x5C CRC32 of the uncompressed data,
// 0x60 volume label, 0x6B DOS time, 0x6D DOS date, 0x6F comment length,
// 0x71 first sector ID - 1, 0x74 interleave, 0x75 skew, 0x84 header checksum
// (header bytes sum = 0).
//
// Data : blocks of a signed 16 bits length : > 0 : n data bytes follow,
// < 0 : the next byte is repeated -n times. Each track starts a new block.
//
///////////////////////////////////////////////////////////////////////////////////

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "libhxcfe.h"

#include "tracks/sector_extractor.h"

#include "copyqm_loader.h"
#include "copyqm_writer.h"
#include "crctable.h"

#include "libhxcadaptor.h"

#define QM_MIN_RUN 6  // Shorter runs are stored as data bytes.

static const char qm_comment[] = "Image file created by HxC Floppy Emulator";

static void qm_put16(unsigned char * buf,uint16_t v)
{
	buf[0] = (unsigned char)(v & 0xFF);
	buf[1] = (unsigned char)(v >> 8);
}

// Track RLE compression. Returns the compressed size.
static int qm_compress_track(unsigned char * in,int size,unsigned char * out)
{
	int i,run,lit_start,o;

	o = 0;
	i = 0;
	lit_start = 0;

	while( i < size )
	{
		run = 1;
		while( i + run < size && in[i + run] == in[i] && run < 32767 )
			run++;

		if( run >= QM_MIN_RUN )
		{
			if( i > lit_start )
			{
				qm_put16(&out[o],(uint16_t)(i - lit_start));
				o += 2;
				memcpy(&out[o],&in[lit_start],i - lit_start);
				o += i - lit_start;
			}

			qm_put16(&out[o],(uint16_t)(-run));
			o += 2;
			out[o++] = in[i];

			i += run;
			lit_start = i;
		}
		else
		{
			i += run;

			if( i - lit_start >= 32767 - QM_MIN_RUN )
			{
				qm_put16(&out[o],(uint16_t)(i - lit_start));
				o += 2;
				memcpy(&out[o],&in[lit_start],i - lit_start);
				o += i - lit_start;
				lit_start = i;
			}
		}
	}

	if( size > lit_start )
	{
		qm_put16(&out[o],(uint16_t)(size - lit_start));
		o += 2;
		memcpy(&out[o],&in[lit_start],size - lit_start);
		o += size - lit_start;
	}

	return o;
}

int CopyQm_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	FILE * qmfile;
	int i,j,k,n,s;
	int sectorsize,nbsectors,nbsides,nbtrack,startid,density,missing,badcrc;
	int tracksize,complen;
	uint32_t crc;
	unsigned char header[QM_HEADER_SIZE];
	unsigned char * trackbuf;
	unsigned char * compbuf;
	unsigned char * data;
	unsigned char checksum;
	time_t curtimecnt;
	struct tm * curtime;
	char tmp_str[64];
	HXCFE_SECTORACCESS* ss;
	HXCFE_SECTCFG** sca;
	HXCFE_SECTCFG* sc;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write CopyQM file %s...",filename);

	if( !floppy || floppy->floppyNumberOfTrack <= 0 )
		return HXCFE_BADPARAMETER;

	ss = hxcfe_initSectorAccess(imgldr_ctx->hxcfe,floppy);
	if( !ss )
		return HXCFE_INTERNALERROR;

	// Geometry from the track 0 side 0 : first sector ID, sector size.
	sectorsize = 0;
	startid = 256;
	n = 0;
	sca = hxcfe_getAllTrackSectors(ss,0,0,ISOIBM_MFM_ENCODING,&n);
	if( sca )
	{
		for(k=0;k<n;k++)
		{
			s = hxcfe_getSectorConfigSectorID(imgldr_ctx->hxcfe,sca[k]);
			if( s < startid )
			{
				startid = s;
				sectorsize = hxcfe_getSectorConfigSectorSize(imgldr_ctx->hxcfe,sca[k]);
			}
			hxcfe_freeSectorConfig(ss,sca[k]);
		}
		free(sca);
	}

	if( !n || sectorsize < 128 || sectorsize > 8192 || startid > 128 )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"CopyQM : No MFM sector found on the track 0 !");
		hxcfe_deinitSectorAccess(ss);
		return HXCFE_FILECORRUPTED;
	}

	// Number of consecutive sectors from the first ID.
	nbsectors = count_sector(imgldr_ctx->hxcfe,floppy,startid,0,0,sectorsize,ISOIBM_MFM_ENCODING,0x0000);

	nbsides = 1;
	if( floppy->floppyNumberOfSide > 1 && count_sector(imgldr_ctx->hxcfe,floppy,startid,0,1,sectorsize,ISOIBM_MFM_ENCODING,0x0000) )
		nbsides = 2;

	// Last formatted track.
	nbtrack = 0;
	for(j=0;j<floppy->floppyNumberOfTrack && j<255;j++)
	{
		for(i=0;i<nbsides;i++)
		{
			if( count_sector(imgldr_ctx->hxcfe,floppy,startid,j,i,sectorsize,ISOIBM_MFM_ENCODING,0x0000) )
				nbtrack = j + 1;
		}
	}

	if( nbsectors <= 0 || nbtrack <= 0 )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"CopyQM : Unsupported disk layout !");
		hxcfe_deinitSectorAccess(ss);
		return HXCFE_FILECORRUPTED;
	}

	density = 0;
	if( floppy->floppyBitRate > 400000 && floppy->floppyBitRate < 900000 )
		density = 1;

	if( floppy->floppyBitRate >= 900000 )
		density = 2;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"CopyQM : %d tracks, %d side(s), %d sectors/track, %d bytes/sector, first sector ID %d, density %d",nbtrack,nbsides,nbsectors,sectorsize,startid,density);

	tracksize = nbsectors * sectorsize;

	trackbuf = malloc(tracksize);
	// Worst case : 2 bytes length per 32767 - QM_MIN_RUN bytes + runs headers.
	compbuf = malloc( (tracksize * 2) + 16 );
	if( !trackbuf || !compbuf )
	{
		free(trackbuf);
		free(compbuf);
		hxcfe_deinitSectorAccess(ss);
		return HXCFE_INTERNALERROR;
	}

	qmfile = hxc_fopen(filename,"wb");
	if( !qmfile )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"CopyQM : Cannot create %s !",filename);
		free(trackbuf);
		free(compbuf);
		hxcfe_deinitSectorAccess(ss);
		return HXCFE_ACCESSERROR;
	}

	// Header and comment (the header is written again at the end with the CRC).
	memset(header,0,sizeof(header));
	if( fwrite(header,sizeof(header),1,qmfile) != 1 || fwrite(qm_comment,strlen(qm_comment),1,qmfile) != 1 )
		goto write_error;

	crc = 0;
	missing = 0;
	badcrc = 0;

	for(j=0;j<nbtrack;j++)
	{
		for(i=0;i<nbsides;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j*nbsides) + i,nbtrack*nbsides);

			for(k=0;k<nbsectors;k++)
			{
				memset(&trackbuf[k*sectorsize],0xF6,sectorsize);

				sc = hxcfe_searchSector(ss,j,i,startid + k,ISOIBM_MFM_ENCODING);
				if( sc )
				{
					data = hxcfe_getSectorConfigInputData(imgldr_ctx->hxcfe,sc);
					s = hxcfe_getSectorConfigSectorSize(imgldr_ctx->hxcfe,sc);
					if( s > sectorsize )
						s = sectorsize;

					if( data && s > 0 )
						memcpy(&trackbuf[k*sectorsize],data,s);

					if( hxcfe_getSectorConfigDCRCStatus(imgldr_ctx->hxcfe,sc) )
						badcrc++;

					hxcfe_freeSectorConfig(ss,sc);
				}
				else
				{
					missing++;
				}
			}

			for(k=0;k<tracksize;k++)
				drv_qm_update_crc( &crc, trackbuf[k] );

			complen = qm_compress_track(trackbuf,tracksize,compbuf);

			if( fwrite(compbuf,complen,1,qmfile) != 1 )
				goto write_error;
		}
	}

	if( missing )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"CopyQM : %d missing sector(s) (filled with 0xF6) !",missing);

	if( badcrc )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"CopyQM : %d sector(s) with a bad data CRC !",badcrc);

	// Header
	header[0x00] = 'C';
	header[0x01] = 'Q';
	header[0x02] = 0x14;
	qm_put16(&header[0x03],(uint16_t)sectorsize);
	if( nbtrack * nbsides * nbsectors < 0x10000 )
		qm_put16(&header[0x0B],(uint16_t)(nbtrack * nbsides * nbsectors));
	qm_put16(&header[0x10],(uint16_t)nbsectors);
	qm_put16(&header[0x12],(uint16_t)nbsides);

	snprintf(tmp_str,sizeof(tmp_str),"%dK %s-Sided",(nbtrack * nbsides * tracksize) / 1024,(nbsides == 2)?"Double":"Single");
	memcpy(&header[0x1C],tmp_str,strlen(tmp_str));

	header[0x58] = 1;                      // Blind
	header[0x59] = (unsigned char)density;
	header[0x5A] = (unsigned char)nbtrack; // Used tracks
	header[0x5B] = (unsigned char)nbtrack; // Total tracks
	header[0x5C] = (unsigned char)(crc & 0xFF);
	header[0x5D] = (unsigned char)((crc >> 8) & 0xFF);
	header[0x5E] = (unsigned char)((crc >> 16) & 0xFF);
	header[0x5F] = (unsigned char)((crc >> 24) & 0xFF);
	memcpy(&header[0x60],"** NONE **",10);

	curtimecnt = time(NULL);
	curtime = localtime(&curtimecnt);
	if( curtime )
	{
		qm_put16(&header[0x6B],(uint16_t)((curtime->tm_hour << 11) | (curtime->tm_min << 5) | (curtime->tm_sec / 2)));
		if( curtime->tm_year >= 80 )
			qm_put16(&header[0x6D],(uint16_t)(((curtime->tm_year - 80) << 9) | ((curtime->tm_mon + 1) << 5) | curtime->tm_mday));
	}

	qm_put16(&header[0x6F],(uint16_t)strlen(qm_comment));
	header[0x71] = (unsigned char)(startid - 1);  // First sector ID - 1
	header[0x74] = 1;                             // Interleave

	checksum = 0;
	for(k=0;k<QM_HEADER_SIZE-1;k++)
		checksum = (unsigned char)(checksum + header[k]);
	header[QM_HEADER_SIZE-1] = (unsigned char)(0x100 - checksum);

	if( fseek(qmfile,0,SEEK_SET) || fwrite(header,sizeof(header),1,qmfile) != 1 )
		goto write_error;

	hxc_fclose(qmfile);

	free(trackbuf);
	free(compbuf);
	hxcfe_deinitSectorAccess(ss);

	return HXCFE_NOERROR;

write_error:
	imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"CopyQM : Write error !");
	hxc_fclose(qmfile);
	free(trackbuf);
	free(compbuf);
	hxcfe_deinitSectorAccess(ss);

	return HXCFE_ACCESSERROR;
}
