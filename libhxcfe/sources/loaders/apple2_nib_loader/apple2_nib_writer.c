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
// File : apple2_nib_writer.c
// Contains: Apple II NIB floppy image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// NIB : 35 tracks of 6656 raw "nibbles" (Disk II data register bytes), side 0.
//
// The track bit cells are converted to a 4us Apple II bit stream (pulses timings
// quantized, as the Disk II does), then the nibbles are extracted with the Disk II
// shift register logic over one synchronized revolution, starting at the index.
//
// Track length : a track with exactly 6656 nibbles is written as is (NIB -> NIB is
// lossless). Otherwise the track is rotated to begin just after its longest sync
// gap and this gap is extended (0xFF sync nibbles) or reduced to fit the 6656
// bytes : the loop point of the NIB track then falls in a sync gap and no sector
// is broken at the end of the buffer.
//
///////////////////////////////////////////////////////////////////////////////////

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#include "types.h"

#include "internal_libhxcfe.h"
#include "tracks/track_generator.h"
#include "libhxcfe.h"

#include "apple2_nib_loader.h"
#include "apple2_nib_writer.h"

#include "libhxcadaptor.h"

#define NIB_TRACK_SIZE    6656
#define NIB_TRACKS        35
#define A2_BITCELL_PS     4000000.0  // Apple II 5"1/4 bit cell : 4us

// Apple II bit stream (4us cells) of a track side, starting at the track start (index).
// Returns the number of bits (0 if the track is empty), *bits_out : one byte per bit.
static int32_t nib_get_a2_bits(HXCFE_SIDE * side, unsigned char ** bits_out)
{
	int32_t i,n,m,bitrate,q,nbbits;
	int32_t * pos;
	double t,d,p0,prev,period;
	unsigned char * bits;

	*bits_out = NULL;

	if( !side || !side->databuffer || side->tracklen <= 0 )
		return 0;

	n = side->tracklen;

	m = 0;
	for(i=0;i<n;i++)
	{
		if( side->databuffer[i>>3] & (0x80>>(i&7)) )
			m++;
	}

	if( !m )
		return 0;

	pos = malloc( m * sizeof(int32_t) );
	if( !pos )
		return 0;

	// Pulses positions : quantized intervals between the pulses.
	t = 0;
	m = 0;
	p0 = 0;
	prev = 0;
	for(i=0;i<n;i++)
	{
		if( side->bitrate == VARIABLEBITRATE && side->timingbuffer )
			bitrate = side->timingbuffer[i>>3];
		else
			bitrate = side->bitrate;

		if( bitrate <= 0 )
			bitrate = 250000;

		d = 1E12 / ( 2.0 * (double)bitrate );

		if( side->databuffer[i>>3] & (0x80>>(i&7)) )
		{
			if( !m )
			{
				p0 = t + d/2;
				pos[m] = (int32_t)floor( p0 / A2_BITCELL_PS );
			}
			else
			{
				q = (int32_t)floor( ( ( t + d/2 ) - prev ) / A2_BITCELL_PS + 0.5 );
				if( q < 1 )
					q = 1;
				pos[m] = pos[m-1] + q;
			}

			prev = t + d/2;
			m++;
		}

		t += d;
	}

	period = t;

	// Wrap : last pulse -> first pulse of the next revolution.
	q = (int32_t)floor( ( ( period - prev ) + p0 ) / A2_BITCELL_PS + 0.5 );
	if( q < 1 )
		q = 1;

	nbbits = ( pos[m-1] - pos[0] ) + q;

	bits = calloc( 1, nbbits );
	if( !bits )
	{
		free( pos );
		return 0;
	}

	for(i=0;i<m;i++)
	{
		bits[ pos[i] % nbbits ] = 1;
	}

	free( pos );

	*bits_out = bits;

	return nbbits;
}

// Disk II nibbles of one revolution. Returns the number of nibbles (<= max).
static int32_t nib_get_nibbles(unsigned char * bits, int32_t nbbits, unsigned char * nibbles, int32_t max)
{
	int32_t k,cnt;
	unsigned char shift_reg;

	// First revolution : synchronization.
	shift_reg = 0;
	for(k=0;k<nbbits;k++)
	{
		shift_reg = (shift_reg << 1) | bits[k];
		if( shift_reg & 0x80 )
			shift_reg = 0;
	}

	// Second revolution : nibbles.
	cnt = 0;
	for(k=0;k<nbbits;k++)
	{
		shift_reg = (shift_reg << 1) | bits[k];
		if( shift_reg & 0x80 )
		{
			if( cnt < max )
				nibbles[cnt] = shift_reg;
			cnt++;
			shift_reg = 0;
		}
	}

	return cnt;
}

// Fit the revolution in the NIB track buffer, the loop point in the longest sync gap.
// Returns the number of data (non sync) nibbles dropped.
static int32_t nib_fit_track(unsigned char * rev, int32_t cnt, unsigned char * trackbuf)
{
	int32_t i,run,best_run,best_end,start,dropped;

	if( cnt == NIB_TRACK_SIZE )
	{
		memcpy( trackbuf, rev, NIB_TRACK_SIZE );
		return 0;
	}

	memset( trackbuf, 0xFF, NIB_TRACK_SIZE );

	if( cnt <= 0 )
		return 0;

	// Longest sync run (circular).
	best_run = 0;
	best_end = 0;
	run = 0;
	for(i=0;i<cnt*2;i++)
	{
		if( rev[i % cnt] == 0xFF )
		{
			run++;
			if( run > best_run && run <= cnt )
			{
				best_run = run;
				best_end = i % cnt;
			}
		}
		else
		{
			run = 0;
		}
	}

	// Start just after the gap : the gap is at the end of the buffer.
	if( best_run )
		start = ( best_end + 1 ) % cnt;
	else
		start = 0;

	dropped = 0;
	for(i=0;i<cnt;i++)
	{
		if( i < NIB_TRACK_SIZE )
			trackbuf[i] = rev[(start + i) % cnt];
		else
		{
			if( rev[(start + i) % cnt] != 0xFF )
				dropped++;
		}
	}

	return dropped;
}

// Track (side 0) -> NIB track buffer. Returns the number of address field prologues found.
// *dropped : number of data nibbles which didn't fit in the NIB track.
static int32_t nib_build_track(HXCFE_FLOPPY * floppy,int32_t track,unsigned char * trackbuf,int32_t * dropped)
{
	int32_t i,nbbits,cnt,nbprologue;
	unsigned char * bits;
	unsigned char * rev;
	HXCFE_SIDE * side;

	memset( trackbuf, 0xFF, NIB_TRACK_SIZE );

	*dropped = 0;

	side = NULL;
	if( track < floppy->floppyNumberOfTrack && floppy->tracks[track] && floppy->tracks[track]->number_of_side > 0 && floppy->tracks[track]->sides )
		side = floppy->tracks[track]->sides[0];

	bits = NULL;
	nbbits = nib_get_a2_bits( side, &bits );
	if( nbbits > 0 )
	{
		// A revolution can't have more nibbles than nbbits / 8.
		rev = malloc( ( nbbits / 8 ) + 1 );
		if( rev )
		{
			cnt = nib_get_nibbles( bits, nbbits, rev, ( nbbits / 8 ) + 1 );

			*dropped = nib_fit_track( rev, cnt, trackbuf );

			free( rev );
		}
		free( bits );
	}

	nbprologue = 0;
	for(i=0;i<NIB_TRACK_SIZE-2;i++)
	{
		if( trackbuf[i] == 0xD5 && trackbuf[i+1] == 0xAA && ( trackbuf[i+2] == 0x96 || trackbuf[i+2] == 0xB5 ) )
			nbprologue++;
	}

	return nbprologue;
}

int Apple2_nib_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	FILE * nibfile;
	int32_t j,nbprologue,dropped,nb_long_tracks,first_long_track;
	unsigned char trackbuf[NIB_TRACK_SIZE];

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write Apple II NIB file %s...",filename);

	if( !floppy || !floppy->tracks || floppy->floppyNumberOfTrack <= 0 )
		return HXCFE_BADPARAMETER;

	nibfile = hxc_fopen(filename,"wb");
	if( !nibfile )
	{
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Cannot create %s !",filename);
		return HXCFE_ACCESSERROR;
	}

	nbprologue = 0;
	nb_long_tracks = 0;
	first_long_track = -1;

	for(j=0;j<NIB_TRACKS;j++)
	{
		hxcfe_imgCallProgressCallback(imgldr_ctx,j,NIB_TRACKS);

		nbprologue += nib_build_track( floppy, j, trackbuf, &dropped );
		if( dropped )
		{
			if( first_long_track < 0 )
				first_long_track = j;
			nb_long_tracks++;
		}

		if( fwrite( trackbuf, NIB_TRACK_SIZE, 1, nibfile ) != 1 )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"Apple II NIB : Write error !");
			hxc_fclose( nibfile );
			return HXCFE_ACCESSERROR;
		}
	}

	hxc_fclose( nibfile );

	// Tracks after the track 34 can't be written : warn if they contain Apple II sectors.
	for(j=NIB_TRACKS;j<floppy->floppyNumberOfTrack;j++)
	{
		if( nib_build_track( floppy, j, trackbuf, &dropped ) )
		{
			imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"Apple II NIB : Track %d contains Apple II sectors and is not written (NIB : %d tracks max) !",j,NIB_TRACKS);
		}
	}

	if( nb_long_tracks )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"Apple II NIB : %d track(s) longer than %d nibbles truncated (first one : track %d) !",nb_long_tracks,NIB_TRACK_SIZE,first_long_track);

	if( !nbprologue )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"Apple II NIB : No Apple II address field found. Not an Apple II disk ?");

	return HXCFE_NOERROR;
}
