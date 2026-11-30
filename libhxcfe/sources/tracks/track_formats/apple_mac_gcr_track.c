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
//-----------H----H--X----X-----CCCCC-----22222----0000-----0000-----11----------//
//----------H----H----X-X-----C--------------2---0----0---0----0---1-1-----------//
//---------HHHHHH-----X------C----------22222---0----0---0----0-----1------------//
//--------H----H----X--X----C----------2-------0----0---0----0-----1-------------//
//-------H----H---X-----X---CCCCC-----22222----0000-----0000----11111------------//
//-------------------------------------------------------------------------------//
//----------------------------------------------------- http://hxc2001.free.fr --//
///////////////////////////////////////////////////////////////////////////////////
// File : apple_mac_gcr_track.c
// Contains: Apple Macintosh track support.
//
// Written by: Jean-François DEL NERO
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "sector_search.h"
#include "fdc_ctrl.h"

#include "libhxcfe.h"

#include "tracks/sector_extractor.h"
#include "tracks/crc.h"

#include "apple2_gcr_track.h"

#include "tracks/trackutils.h"
#include "tracks/encoding/fm_encoding.h"

#include "tracks/luts.h"

#include "sector_sm.h"

/////////////////////////////////////////////////////////
// Apple II Translation tables
/////////////////////////////////////////////////////////
static unsigned char byte_translation_SixAndTwo[] = {
	0x96, 0x97, 0x9a, 0x9b, 0x9d, 0x9e, 0x9f, 0xa6,
	0xa7, 0xab, 0xac, 0xad, 0xae, 0xaf, 0xb2, 0xb3,
	0xb4, 0xb5, 0xb6, 0xb7, 0xb9, 0xba, 0xbb, 0xbc,
	0xbd, 0xbe, 0xbf, 0xcb, 0xcd, 0xce, 0xcf, 0xd3,
	0xd6, 0xd7, 0xd9, 0xda, 0xdb, 0xdc, 0xdd, 0xde,
	0xdf, 0xe5, 0xe6, 0xe7, 0xe9, 0xea, 0xeb, 0xec,
	0xed, 0xee, 0xef, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6,
	0xf7, 0xf9, 0xfa, 0xfb, 0xfc, 0xfd, 0xfe, 0xff
};

static const unsigned char SixAndTwo_to_byte_translation[] = {
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,   /* 0x00 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,   /* 0x10 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,   /* 0x20 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,   /* 0x30 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,   /* 0x40 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,   /* 0x50 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,   /* 0x60 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,   /* 0x70 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,   /* 0x80 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x01,   /* 0x90 */
	0xff, 0xff, 0x02, 0x03, 0xff, 0x04, 0x05, 0x06,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x07, 0x08,   /* 0xA0 */
	0xff, 0xff, 0xff, 0x09, 0x0A, 0x0B, 0x0C, 0x0D,
	0xff, 0xff, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13,   /* 0xB0 */
	0xff, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,   /* 0xC0 */
	0xff, 0xff, 0xff, 0x1B, 0xff, 0x1C, 0x1D, 0x1E,
	0xff, 0xff, 0xff, 0x1F, 0xff, 0xff, 0x20, 0x21,   /* 0xD0 */
	0xff, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28,
	0xff, 0xff, 0xff, 0xff, 0xff, 0x29, 0x2A, 0x2B,   /* 0xE0 */
	0xff, 0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32,
	0xff, 0xff, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38,   /* 0xF0 */
	0xff, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F
};

/////////////////////////////////////////////////////////

#if 0
static void NybbleSector6and2( unsigned char * dataIn, unsigned char * nybbleOut)
{
	unsigned short buff1_offset;
	unsigned char byte,i,j;

	buff1_offset = 2;

	for(i=0;i<3;i++)
	{
		for(j=0;j<86;j++)
		{
			buff1_offset = (buff1_offset + 0xFF) & 0xFF;
			byte = dataIn[buff1_offset];
			nybbleOut[buff1_offset] = byte >> 2;
			nybbleOut[j+256] = ( (nybbleOut[j+256]<<2) + ((byte&2)>>1) + ((byte&1)<<1) ) & 0x3F;
		}
	}
}
#endif

int cellstobin(unsigned char * input_data,int input_data_size,unsigned char * decod_data,int decod_data_size,int bit_offset,int lastbit)
{
	int i;
	int bitshift;
	unsigned char binbyte;

	i = 0;
	bitshift = 0;
	binbyte = 0;
	do
	{
		//0C0D0C0D

		binbyte = (unsigned char)( binbyte | (getbit(input_data,(bit_offset+1)%input_data_size)<<3) | getbit(input_data,(bit_offset+3)%input_data_size)<<2) | (getbit(input_data,(bit_offset+5)%input_data_size)<<1) | (getbit(input_data,(bit_offset+7)%input_data_size)<<0);

		bitshift += 4;

		if(bitshift == 8)
		{
			decod_data[i] = binbyte;
			bitshift = 0;
			binbyte = 0;
			i++;
		}
		else
		{
			binbyte = (unsigned char)( binbyte << 4 );
		}

		bit_offset = (bit_offset+8)%input_data_size;

	}while(i<decod_data_size);

	return bit_offset;
}

// Function written by Nathan Woods and R. Belmont
// MESS (sony_denibblize35 / ap_dsk35.cpp)

static void DeNybbleSector6and2(uint8_t *out, const uint8_t *nib_ptr, uint8_t *checksum)
{
	int i, j;
	uint32_t c1,c2,c3,c4;
	uint8_t val;
	uint8_t w1,w2,w3=0,w4;
	uint8_t b1[175],b2[175],b3[175];

	j = 0;
	for (i=0; i<=174; i++)
	{
		w4 = nib_ptr[j++];
		w1 = nib_ptr[j++];
		w2 = nib_ptr[j++];

		if (i != 174) w3 = nib_ptr[j++];

		b1[i] = (w1 & 0x3F) | ((w4 << 2) & 0xC0);
		b2[i] = (w2 & 0x3F) | ((w4 << 4) & 0xC0);
		b3[i] = (w3 & 0x3F) | ((w4 << 6) & 0xC0);
	}

	/* Copy from the user's buffer to our buffer, while computing
	 * the three-byte data checksum
	 */

	i = 0;
	j = 0;
	c1 = 0;
	c2 = 0;
	c3 = 0;
	while (1)
	{
		c1 = (c1 & 0xFF) << 1;
		if (c1 & 0x0100)
			c1++;

		val = (b1[j] ^ c1) & 0xFF;
		c3 += val;
		if (c1 & 0x0100)
		{
			c3++;
			c1 &= 0xFF;
		}
		out[i++] = val;

		val = (b2[j] ^ c3) & 0xFF;
		c2 += val;
		if (c3 > 0xFF)
		{
			c2++;
			c3 &= 0xFF;
		}
		out[i++] = val;

		if (i == 524) break;

		val = (b3[j] ^ c2) & 0xFF;
		c1 += val;
		if (c2 > 0xFF)
		{
			c1++;
			c2 &= 0xFF;
		}
		out[i++] = val;
		j++;
	}
	c4 =  ((c1 & 0xC0) >> 6) | ((c2 & 0xC0) >> 4) | ((c3 & 0xC0) >> 2);
	b3[174] = 0;

	checksum[0] = c1 & 0x3F;
	checksum[1] = c2 & 0x3F;
	checksum[2] = c3 & 0x3F;
	checksum[3] = c4 & 0x3F;
}

// 6 and 2 GCR encoding
int get_next_AppleMacGCR_sector(HXCFE* floppycontext,HXCFE_SIDE * track,HXCFE_SECTCFG * sector,int track_offset)
{
	int bit_offset,old_bit_offset,last_start_offset;
	int sector_size;
	unsigned char fm_buffer[32];
	unsigned char tmp_buffer[32];
	unsigned char CRC16_Low,datachksumerr;
	int sector_extractor_sm;
	int i;
	unsigned char nibble_sector_data[1 + 699 + 3 + 3 ];
	uint8_t checksum[4];

	bit_offset=track_offset;
	memset(sector,0,sizeof(HXCFE_SECTCFG));

	sector_extractor_sm=LOOKFOR_GAP1;

	do
	{
		switch(sector_extractor_sm)
		{
			case LOOKFOR_GAP1:
				// 0xD5 0xAA 0x96
				//    D        5        A        A        9        6
				// 1101     0101     1010     1010     1001     0110
				// 01010001 00010001 01000100 01000100 01000001 00010100
				//     0x51     0x11     0x44     0x44     0x41     0x14

				fm_buffer[0]=0x51;
				fm_buffer[1]=0x11;
				fm_buffer[2]=0x44;
				fm_buffer[3]=0x44;
				fm_buffer[4]=0x41;
				fm_buffer[5]=0x14;

				bit_offset = searchBitStream(track->databuffer,track->tracklen,-1,fm_buffer,8*6,bit_offset);
				if(bit_offset!=-1)
				{
					last_start_offset = bit_offset;
					sector_extractor_sm=LOOKFOR_ADDM;
				}
				else
				{
					sector_extractor_sm=ENDOFTRACK;
				}
			break;

			case LOOKFOR_ADDM:

				memset(tmp_buffer,0,sizeof(tmp_buffer));

				bit_offset = chgbitptr( track->tracklen, bit_offset, ( 6 * 8 ));

				sector->endsectorindex = cellstobin(track->databuffer,track->tracklen,tmp_buffer,7,bit_offset,0);

				for(i=0;i<5;i++)
				{
					tmp_buffer[i] = SixAndTwo_to_byte_translation[tmp_buffer[i]];
				}

				CRC16_Low = 0x00;
				for(i=0;i<4;i++)
				{
					CRC16_Low = tmp_buffer[i] ^ CRC16_Low;
				}

				sector->cylinder = ((tmp_buffer[2]&3)<<6) | (tmp_buffer[0]&0x3F);
				sector->head = (tmp_buffer[2]>> 5) & 1;
				sector->sector = tmp_buffer[1];

				sector->startsectorindex = last_start_offset; // Prolog (D5 AA 96) position : used by the sector search cache.
				sector->startdataindex = sector->endsectorindex;

				sector->use_alternate_addressmark = 0x00;
				sector->alternate_addressmark = 0x00;

				sector->use_alternate_datamark = 0x00;
				sector->alternate_datamark = 0x00;

				if(track->timingbuffer)
					sector->bitrate = track->timingbuffer[bit_offset/8];
				else
					sector->bitrate = track->bitrate;

				sector->use_alternate_header_crc = 0x00;

				sector->header_crc = tmp_buffer[4] ;

				if( (CRC16_Low&0x3F) == (tmp_buffer[4]) )
				{ // crc ok !!!

					sector->use_alternate_header_crc = 0x00;
					floppycontext->hxc_printf(MSG_DEBUG,"Valid Apple Macintosh sector header found - Sect:%d",tmp_buffer[1]);
					old_bit_offset=bit_offset;

					// 0xD5 0xAA 0xAD
					//    D        5        A        A        A        D
					// 1101     0101     1010     1010     1010     1101
					// 01010001 00010001 01000100 01000100 01000100 01010001
					//     0x51      0x11    0x44     0x44     0x44     0x51

					fm_buffer[0]=0x51;
					fm_buffer[1]=0x11;
					fm_buffer[2]=0x44;
					fm_buffer[3]=0x44;
					fm_buffer[4]=0x44;
					fm_buffer[5]=0x51;

					bit_offset = chgbitptr( track->tracklen, bit_offset, ( 4 * 8 ));

					bit_offset = searchBitStream(track->databuffer,track->tracklen,64*8,fm_buffer,8*6,bit_offset);
					if( bit_offset!=-1)
					{
						sector_size = 512;
						sector->sectorsize = sector_size;
						sector->trackencoding = APPLEMAC_GCR6A2;

						sector->use_alternate_datamark = 0x00;
						sector->alternate_datamark = 0x00;

						sector->startdataindex=bit_offset;

						sector->input_data =(unsigned char*)malloc(sector_size+12+2);
						if(sector->input_data)
						{
							memset(sector->input_data,0,sector_size+12+2);

							bit_offset = chgbitptr( track->tracklen, bit_offset, ( 6 * 8 ));

							sector->endsectorindex = cellstobin(track->databuffer,track->tracklen,nibble_sector_data,sizeof(nibble_sector_data),bit_offset,0);

							for(i=0;i<sizeof(nibble_sector_data);i++)
							{
								nibble_sector_data[i] = SixAndTwo_to_byte_translation[nibble_sector_data[i]];
							}

							DeNybbleSector6and2(sector->input_data, (uint8_t*)&nibble_sector_data[1], (uint8_t*)&checksum);

							for(i=0;i<512;i++)
							{
								sector->input_data[i] = sector->input_data[i + 12];
							}

							if(
								(checksum[3] == nibble_sector_data[700]) &&
								(checksum[2] == nibble_sector_data[701]) &&
								(checksum[1] == nibble_sector_data[702]) &&
								(checksum[0] == nibble_sector_data[703])
							)
							{
								datachksumerr = 0;
							}
							else
							{
								datachksumerr = 1;
							}

							sector->data_crc = (nibble_sector_data[700] << 24 ) | \
											   (nibble_sector_data[701] << 16 ) | \
											   (nibble_sector_data[702] << 8 ) | \
											   (nibble_sector_data[703] << 0 );

							if(!datachksumerr)
							{ // crc ok !!!
								floppycontext->hxc_printf(MSG_DEBUG,"crc data ok.");
								sector->use_alternate_data_crc = 0x00;
							}
							else
							{
								floppycontext->hxc_printf(MSG_DEBUG,"crc data error!");
								sector->use_alternate_data_crc = 0xFF;
							}

							// "Empty" sector detection
							checkEmptySector(sector);
						}

						bit_offset = chgbitptr( track->tracklen, bit_offset, (sector_size*4));

						sector_extractor_sm=ENDOFSECTOR;

					}
					else
					{
						bit_offset = chgbitptr( track->tracklen, old_bit_offset, 1);
						floppycontext->hxc_printf(MSG_DEBUG,"No data!");
						sector_extractor_sm = ENDOFSECTOR;
					}
				}
				else
				{
					bit_offset = chgbitptr( track->tracklen, bit_offset, 1);
					if( bit_offset < last_start_offset )
					{   // track position roll-over ? -> End
						sector_extractor_sm = ENDOFTRACK;
						bit_offset = -1;
					}
					else
					{
						sector_extractor_sm = LOOKFOR_GAP1;
					}
				}
			break;

			case ENDOFTRACK:

			break;

			default:
				sector_extractor_sm=ENDOFTRACK;
			break;

		}
	}while( (sector_extractor_sm!=ENDOFTRACK) && (sector_extractor_sm!=ENDOFSECTOR));

	return bit_offset;
}

// Macintosh / Apple IIgs 3"1/2 GCR 6&2 data field nibblization :
// 524 bytes (12 tag bytes + 512 data bytes) -> 699 nibbles + 3 bytes checksum.
// Inverse of DeNybbleSector6and2() (MESS/MAME sony_nibblize35).

static void NybbleSector6and2_35(const uint8_t *in, uint8_t *nib_ptr, uint8_t *checksum)
{
	int i, j;
	uint32_t c1,c2,c3,c4;
	uint8_t val;
	uint8_t b1[175],b2[175],b3[175];

	i = 0;
	j = 0;
	c1 = 0;
	c2 = 0;
	c3 = 0;
	while (1)
	{
		c1 = (c1 & 0xFF) << 1;
		if (c1 & 0x0100)
			c1++;

		val = in[i++];
		c3 += val;
		if (c1 & 0x0100)
		{
			c3++;
			c1 &= 0xFF;
		}
		b1[j] = (val ^ c1) & 0xFF;

		val = in[i++];
		c2 += val;
		if (c3 > 0xFF)
		{
			c2++;
			c3 &= 0xFF;
		}
		b2[j] = (val ^ c3) & 0xFF;

		if (i == 524) break;

		val = in[i++];
		c1 += val;
		if (c2 > 0xFF)
		{
			c1++;
			c2 &= 0xFF;
		}
		b3[j] = (val ^ c2) & 0xFF;
		j++;
	}
	c4 =  ((c1 & 0xC0) >> 6) | ((c2 & 0xC0) >> 4) | ((c3 & 0xC0) >> 2);
	b3[174] = 0;

	j = 0;
	for (i = 0; i <= 174; i++)
	{
		nib_ptr[j++] = ((b1[i] & 0xC0) >> 2) | ((b2[i] & 0xC0) >> 4) | ((b3[i] & 0xC0) >> 6);
		nib_ptr[j++] = b1[i] & 0x3F;
		nib_ptr[j++] = b2[i] & 0x3F;

		if (i != 174)
			nib_ptr[j++] = b3[i] & 0x3F;
	}

	checksum[0] = c1 & 0x3F;
	checksum[1] = c2 & 0x3F;
	checksum[2] = c3 & 0x3F;
	checksum[3] = c4 & 0x3F;
}

static void pushMacSyncGroups(track_generator *tg,HXCFE_SIDE * currentside,int count)
{
	int i;

	// 10 bits self-sync groups : 0xFF + 2 zero bits
	for (i = 0; i < count; i++)
	{
		pushTrackCode(tg,0xFF,0xFF,currentside,DIRECT_ENCODING);
		tg->last_bit_offset += (2*2);
	}
}

// Macintosh / Apple IIgs 3"1/2 GCR sector :
// - sectorconfig->gap3 : number of self-sync groups before the address field.
// - sectorconfig->alternate_sector_size_id : format byte if use_alternate_sector_size_id is set
//   (default : 0x22 -> double sided, 2:1 interleave).
// - sectorconfig->input_data : 512 bytes sector data (the 12 tag bytes are set to 0).
void tg_addAppleMacSectorToTrack(track_generator *tg,HXCFE_SECTCFG * sectorconfig,HXCFE_SIDE * currentside)
{
	int32_t   trackenc;
	uint8_t   sector_buffer[524];
	uint8_t   nibbles[699];
	uint8_t   data_checksum[4];
	int32_t   startindex,j,i;
	uint8_t   hdr_track,hdr_sector,hdr_side,hdr_format,checksum;

	startindex = tg->last_bit_offset/8;

	sectorconfig->startsectorindex = tg->last_bit_offset/8;

	// Self-sync gap
	if(sectorconfig->gap3 > 0 && sectorconfig->gap3 != 255)
		pushMacSyncGroups(tg,currentside,sectorconfig->gap3);
	else
		pushMacSyncGroups(tg,currentside,8);

	hdr_track  = (uint8_t)(sectorconfig->cylinder & 0x3F);
	hdr_sector = (uint8_t)(sectorconfig->sector & 0x3F);
	hdr_side   = (uint8_t)( ((sectorconfig->head & 1) << 5) | ((sectorconfig->cylinder >> 6) & 0x1F) );
	if(sectorconfig->use_alternate_sector_size_id)
		hdr_format = (uint8_t)(sectorconfig->alternate_sector_size_id & 0x3F);
	else
		hdr_format = 0x22;

	checksum = (uint8_t)((hdr_track ^ hdr_sector ^ hdr_side ^ hdr_format) & 0x3F);

	// Address field
	pushTrackCode(tg,0xD5,0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,0xAA,0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,0x96,0xFF,currentside,DIRECT_ENCODING);

	pushTrackCode(tg,byte_translation_SixAndTwo[hdr_track],0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,byte_translation_SixAndTwo[hdr_sector],0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,byte_translation_SixAndTwo[hdr_side],0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,byte_translation_SixAndTwo[hdr_format],0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,byte_translation_SixAndTwo[checksum],0xFF,currentside,DIRECT_ENCODING);

	pushTrackCode(tg,0xDE,0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,0xAA,0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,0xFF,0xFF,currentside,DIRECT_ENCODING);

	// Header to data gap
	pushMacSyncGroups(tg,currentside,5);

	// Data field
	pushTrackCode(tg,0xD5,0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,0xAA,0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,0xAD,0xFF,currentside,DIRECT_ENCODING);

	sectorconfig->startdataindex = tg->last_bit_offset/8;

	pushTrackCode(tg,byte_translation_SixAndTwo[hdr_sector],0xFF,currentside,DIRECT_ENCODING);

	memset(sector_buffer,0x00,sizeof(sector_buffer));

	if(sectorconfig->input_data)
	{
		j = sectorconfig->sectorsize;
		if(j > 512 || j < 0)
			j = 512;

		memcpy(&sector_buffer[12],sectorconfig->input_data,j);
	}
	else
	{
		memset(&sector_buffer[12],sectorconfig->fill_byte,512);
	}

	NybbleSector6and2_35(sector_buffer, nibbles, data_checksum);

	for (i = 0; i < 699; i++)
	{
		pushTrackCode(tg,byte_translation_SixAndTwo[nibbles[i]],0xFF,currentside,DIRECT_ENCODING);
	}

	pushTrackCode(tg,byte_translation_SixAndTwo[data_checksum[3]],0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,byte_translation_SixAndTwo[data_checksum[2]],0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,byte_translation_SixAndTwo[data_checksum[1]],0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,byte_translation_SixAndTwo[data_checksum[0]],0xFF,currentside,DIRECT_ENCODING);

	// Data field end
	pushTrackCode(tg,0xDE,0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,0xAA,0xFF,currentside,DIRECT_ENCODING);
	pushTrackCode(tg,0xFF,0xFF,currentside,DIRECT_ENCODING);

	// fill timing & encoding buffer
	if(currentside->timingbuffer)
	{
		for(j=startindex;j<(tg->last_bit_offset/8);j++)
		{
			currentside->timingbuffer[j]=sectorconfig->bitrate;
		}
	}

	trackenc = APPLEMAC_GCR_ENCODING;

	if(currentside->track_encoding_buffer)
	{
		for(j=startindex;j<(tg->last_bit_offset/8);j++)
		{
			currentside->track_encoding_buffer[j]=trackenc;
		}
	}

	currentside->number_of_sector++;
}

static int put_mac_gcr_nibble(HXCFE_SIDE * track,int cell_offset,unsigned char nibble)
{
	int i;

	for(i=0;i<8;i++)
	{
		setbit(track->databuffer,(cell_offset + (i*2)) % track->tracklen,0);
		setbit(track->databuffer,(cell_offset + (i*2) + 1) % track->tracklen,(nibble >> (7-i)) & 1);
	}

	return (cell_offset + 16) % track->tracklen;
}

// Update the data field of an existing Macintosh / Apple IIgs 3"1/2 sector (512 bytes, tag bytes set to 0).
// sector->startdataindex : position of the data field prolog (D5 AA AD).
int write_AppleMacGCR_sectordata(HXCFE* floppycontext,HXCFE_SIDE * track,HXCFE_SECTCFG * sector,unsigned char * buffer,int buffersize)
{
	uint8_t sector_buffer[524];
	uint8_t nibbles[699];
	uint8_t data_checksum[4];
	int i,cell_offset;

	if( !track || !sector || !buffer || buffersize < 512 || !track->tracklen )
		return -1;

	memset(sector_buffer,0,sizeof(sector_buffer));
	memcpy(&sector_buffer[12],buffer,512);

	NybbleSector6and2_35(sector_buffer, nibbles, data_checksum);

	// Prolog (3 nibbles) + sector number nibble
	cell_offset = (sector->startdataindex + (4*16)) % track->tracklen;

	for (i = 0; i < 699; i++)
		cell_offset = put_mac_gcr_nibble(track,cell_offset,byte_translation_SixAndTwo[nibbles[i]]);

	cell_offset = put_mac_gcr_nibble(track,cell_offset,byte_translation_SixAndTwo[data_checksum[3]]);
	cell_offset = put_mac_gcr_nibble(track,cell_offset,byte_translation_SixAndTwo[data_checksum[2]]);
	cell_offset = put_mac_gcr_nibble(track,cell_offset,byte_translation_SixAndTwo[data_checksum[1]]);
	put_mac_gcr_nibble(track,cell_offset,byte_translation_SixAndTwo[data_checksum[0]]);

	return 0;
}

