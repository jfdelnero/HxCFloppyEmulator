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
// File : dfi_writer.c
// Contains: DiscFerret DFI (DFE2) flux stream image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// "DFE2" (new style) DiscFerret images : one block per track side (cylinder 0
// head 0, cylinder 0 head 1, cylinder 1 head 0...), the order expected by the
// DFI loader.
//
// Block data : flux transitions time deltas, in sample ticks.
//   0x7F (or 0xFF)    : +127 ticks carry.
//   0x80 | n          : index pulse, n ticks after the previous event.
//   n (< 0x7F)        : flux transition, n ticks + carry after the previous one.
//
// Sample frequency : DFILOADER_SAMPLE_FREQUENCY_MHZ (100MHz by default, as the loader).
// Number of revolutions : DFIEXPORT_NUMBER_OF_REVOLUTIONS (3 if not set).
// The stream starts at the index, and an index mark ends each revolution.
// Only complete revolutions are written.
//
///////////////////////////////////////////////////////////////////////////////////

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "libhxcfe.h"

#include "stream_analyzer/fluxStreamAnalyzer.h"

#include "dfi_loader.h"
#include "dfi_writer.h"
#include "dfi_format.h"

#include "libhxcadaptor.h"

#define DFI_DEFAULT_NB_REVOLUTIONS 3
#define DFI_MAX_NB_REVOLUTIONS     32

typedef struct dfi_wbuf_
{
	uint8_t * buf;
	uint32_t  size;
	uint32_t  max;
	int       error;
}dfi_wbuf;

static void dfi_put(dfi_wbuf * b, uint8_t c)
{
	uint8_t * tmp;

	if( b->error )
		return;

	if( b->size >= b->max )
	{
		tmp = realloc( b->buf, b->max + (64*1024) );
		if( !tmp )
		{
			b->error = 1;
			return;
		}
		b->buf = tmp;
		b->max += (64*1024);
	}

	b->buf[b->size++] = c;
}

// "flag" : 0x00 -> flux transition, 0x80 -> index pulse.
static void dfi_put_event(dfi_wbuf * b, uint32_t ticks, uint8_t flag)
{
	while( ticks >= 127 )
	{
		dfi_put( b, 0x7F );
		ticks -= 127;
	}

	dfi_put( b, (uint8_t)( flag | ticks ) );
}

static int dfi_write_track(HXCFE_IMGLDR* imgldr_ctx,FILE * f,HXCFE_SIDE * side,int cylinder,int head,float tick_period_ps,int nb_revs)
{
	streamconv * strconv;
	dfi_wbuf b;
	uint32_t pulse,last_index_size;
	int rev,nb_pulses,last_index_pulses;
	uint8_t blockhdr[10];

	memset(&b,0,sizeof(b));

	nb_pulses = 0;
	last_index_size = 0;
	last_index_pulses = 0;

	if( side && side->databuffer && side->tracklen > 0 && side->indexbuffer )
	{
		strconv = initStreamConvert(imgldr_ctx->hxcfe,side,tick_period_ps,(tick_period_ps/1000)*65536,-1,-1,nb_revs+1,5000000);
		if( strconv )
		{
			// Start at the first index.
			while( !strconv->index_event && !strconv->stream_end_event )
			{
				StreamConvert_getNextPulse(strconv);
			}

			// No index found ...
			if( !strconv->index_event && strconv->stream_end_event )
			{
				strconv->stream_end_event = 0;
				StreamConvert_getNextPulse(strconv);
			}

			rev = 0;
			while( !strconv->stream_end_event && rev < nb_revs && !b.error )
			{
				pulse = StreamConvert_getNextPulse(strconv);

				dfi_put_event( &b, pulse, 0x00 );
				nb_pulses++;

				if( strconv->index_event )
				{
					// Index mark : at the position of this pulse.
					dfi_put_event( &b, 0, 0x80 );
					rev++;

					last_index_size = b.size;
					last_index_pulses = nb_pulses;
				}
			}

			// Only complete revolutions (the source stream may end before the
			// last requested revolution) : drop the data after the last index.
			if( rev )
			{
				b.size = last_index_size;
				nb_pulses = last_index_pulses;
			}

			deinitStreamConvert(strconv);
		}
	}

	if( b.error )
	{
		free( b.buf );
		return HXCFE_INTERNALERROR;
	}

	// Block header (big endian) : cylinder, head, sector (0 : soft sectored), data length.
	blockhdr[0] = (uint8_t)(cylinder >> 8);
	blockhdr[1] = (uint8_t)(cylinder & 0xFF);
	blockhdr[2] = (uint8_t)(head >> 8);
	blockhdr[3] = (uint8_t)(head & 0xFF);
	blockhdr[4] = 0x00;
	blockhdr[5] = 0x00;
	blockhdr[6] = (uint8_t)(b.size >> 24);
	blockhdr[7] = (uint8_t)(b.size >> 16);
	blockhdr[8] = (uint8_t)(b.size >> 8);
	blockhdr[9] = (uint8_t)(b.size & 0xFF);

	if( fwrite(blockhdr,sizeof(blockhdr),1,f) != 1 )
	{
		free( b.buf );
		return HXCFE_ACCESSERROR;
	}

	if( b.size )
	{
		if( fwrite(b.buf,b.size,1,f) != 1 )
		{
			free( b.buf );
			return HXCFE_ACCESSERROR;
		}
	}

	free( b.buf );

	imgldr_ctx->hxcfe->hxc_printf(MSG_DEBUG,"DFI : Track %d head %d : %d pulses, %d bytes",cylinder,head,nb_pulses,b.size);

	return HXCFE_NOERROR;
}

int DFI_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	FILE * dfifile;
	int i,j,ret,nb_revs,freq;
	float tick_period_ps;
	HXCFE_SIDE * side;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write DiscFerret DFI file %s...",filename);

	if( !floppy || !floppy->tracks || floppy->floppyNumberOfTrack <= 0 || floppy->floppyNumberOfSide <= 0 )
		return HXCFE_BADPARAMETER;

	nb_revs = hxcfe_getEnvVarValue( imgldr_ctx->hxcfe, "DFIEXPORT_NUMBER_OF_REVOLUTIONS" );
	if( nb_revs <= 0 )
		nb_revs = DFI_DEFAULT_NB_REVOLUTIONS;
	if( nb_revs > DFI_MAX_NB_REVOLUTIONS )
		nb_revs = DFI_MAX_NB_REVOLUTIONS;

	// Same sample frequency setting as the loader.
	freq = hxcfe_getEnvVarValue( imgldr_ctx->hxcfe, "DFILOADER_SAMPLE_FREQUENCY_MHZ" );
	if( freq <= 0 || freq > 1000 )
		freq = 100;

	tick_period_ps = (float)1E6 / (float)freq;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"DFI : %d tracks, %d side(s), %d revolutions, %d MHz sample frequency",floppy->floppyNumberOfTrack,floppy->floppyNumberOfSide,nb_revs,freq);

	dfifile = hxc_fopen(filename,"wb");
	if( !dfifile )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot create %s !",filename);
		return HXCFE_ACCESSERROR;
	}

	ret = HXCFE_NOERROR;

	if( fwrite("DFE2",4,1,dfifile) != 1 )
		ret = HXCFE_ACCESSERROR;

	for(j=0;j<floppy->floppyNumberOfTrack && ret == HXCFE_NOERROR;j++)
	{
		for(i=0;i<floppy->floppyNumberOfSide && ret == HXCFE_NOERROR;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j*floppy->floppyNumberOfSide) + i,floppy->floppyNumberOfTrack*floppy->floppyNumberOfSide);

			side = NULL;
			if( floppy->tracks[j] && floppy->tracks[j]->sides && i < floppy->tracks[j]->number_of_side )
				side = floppy->tracks[j]->sides[i];

			ret = dfi_write_track(imgldr_ctx,dfifile,side,j,i,tick_period_ps,nb_revs);
		}
	}

	hxc_fclose(dfifile);

	if( ret != HXCFE_NOERROR )
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"DFI : Write error !");

	return ret;
}
