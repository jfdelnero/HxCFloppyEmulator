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
// File : apple2_2mg_writer.c
// Contains: 86F floppy image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "libhxcfe.h"

#include "apple2_2mg_loader.h"
#include "apple2_2mg_format.h"
#include "loaders/apple2_do_loader/apple2_do_loader.h"

#include "libhxcadaptor.h"

static void set_le16(unsigned char * buf,uint16_t val)
{
	buf[0] = (unsigned char)(val & 0xFF);
	buf[1] = (unsigned char)((val >> 8) & 0xFF);
}

static void set_le32(unsigned char * buf,uint32_t val)
{
	buf[0] = (unsigned char)(val & 0xFF);
	buf[1] = (unsigned char)((val >> 8) & 0xFF);
	buf[2] = (unsigned char)((val >> 16) & 0xFF);
	buf[3] = (unsigned char)((val >> 24) & 0xFF);
}

// 2MG image writer : 64 bytes header + disk data in the ProDOS order.
// 5"1/4 disks : 16 x 256 bytes sectors per track, ProDOS logical sector order.
// 3"1/2 disks : 400KB / 800KB, 512 bytes blocks in the track / side / sector order.
int Apple2_2mg_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	int ret;
	FILE * outfile;
	long data_end;
	uint32_t data_size;
	A2_2MG_header header;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write 2MG file %s...",filename);

	outfile = hxc_fopen(filename,"wb");
	if( !outfile )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot create %s !",filename);
		return HXCFE_ACCESSERROR;
	}

	// Header placeholder, updated once the data size is known.
	memset((char*)&header,0,sizeof(header));
	fwrite(&header,sizeof(header),1,outfile);

	ret = Apple2_WriteSectorsData(imgldr_ctx,floppy,outfile,1);
	if( ret != HXCFE_NOERROR )
	{
		hxc_fclose(outfile);
		return ret;
	}

	data_end = ftell(outfile);
	if( data_end < (long)sizeof(header) )
	{
		hxc_fclose(outfile);
		return HXCFE_ACCESSERROR;
	}

	data_size = (uint32_t)(data_end - sizeof(header));
	
	memcpy(&header.sign,"2IMG",4);                                        // Signature
	memcpy(&header.creator,"HxCF",4);                                     // Creator
	set_le16((unsigned char *)&header.header_size,sizeof(header));        // Header size
	set_le16((unsigned char *)&header.version,1);                         // Version
	set_le32((unsigned char *)&header.format,1);                          // Image format : ProDOS sector order
	set_le32((unsigned char *)&header.flags,0);                           // Flags
	set_le32((unsigned char *)&header.prodos_blocks,data_size / 512);     // ProDOS blocks
	set_le32((unsigned char *)&header.data_offset,sizeof(header));        // Data offset
	set_le32((unsigned char *)&header.data_size,data_size);               // Data size
	// No comment / creator data.

	fseek(outfile,0,SEEK_SET);
	fwrite(&header,sizeof(header),1,outfile);

	hxc_fclose(outfile);

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"2MG file : %d bytes of disk data (%d ProDOS blocks)",data_size,data_size / 512);

	return HXCFE_NOERROR;
}
