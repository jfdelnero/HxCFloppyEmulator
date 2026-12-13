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
// File : woz_writer.c
// Contains: Apple II WOZ (v2) floppy image writer
//
// Written by: Jean-François DEL NERO
// Assisted-by: Claude Opus 5.5
//
// Change History (most recent first):
///////////////////////////////////////////////////////////////////////////////////
//
// WOZ 2 file : header ("WOZ2", CRC32), INFO, TMAP and TRKS chunks.
//
// The tracks bit cells are converted to Apple II bit streams : the pulses timings
// are quantized to the Apple bit cell (4us for the 5"1/4 disks, 2us for the 3"1/2
// disks). A track loaded from a WOZ file is written back bit for bit.
//
// 5"1/4 disks (up to 40 tracks, single sided) : the track T is mapped to the
// quarter tracks 4T-1, 4T and 4T+1 (as the Applesauce does).
// 5"1/4 disks loaded with the WOZ loader quarter tracks mode (WOZLOADER_INTERTRACKSLOADING,
// single sided, 140 to 160 tracks) : one track per quarter track, identical consecutive
// quarter tracks share the same track data.
// 3"1/2 disks (more than 42 tracks) : TMAP index = track * 2 + side.
// Tracks without flux transitions or made of weak bits (unmapped WOZ tracks) are
// not written (0xFF in the TMAP).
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

#include "woz_loader.h"
#include "woz_writer.h"
#include "woz_format.h"

#include "tracks/std_crc32.h"

#include "libhxcadaptor.h"

#define WOZ_TMAP_SIZE       160
#define WOZ_INFO_SIZE       60
#define WOZ_DATA_START_BLK  3     // 12 (header) + 68 (INFO) + 168 (TMAP) + 8 + 1280 (TRKS) = 1536 bytes

typedef struct woz_wbuf_
{
	uint8_t * buf;
	uint32_t  size;
	uint32_t  max;
	int       error;
}woz_wbuf;

static void woz_reserve(woz_wbuf * b, uint32_t size)
{
	uint8_t * tmp;
	uint32_t newmax;

	if( b->error || b->size + size <= b->max )
		return;

	newmax = b->max + size + (256*1024);
	tmp = realloc( b->buf, newmax );
	if( !tmp )
	{
		b->error = 1;
		return;
	}

	memset( &tmp[b->max], 0, newmax - b->max );
	b->buf = tmp;
	b->max = newmax;
}

static void woz_put_u8(woz_wbuf * b, uint8_t v)
{
	woz_reserve( b, 1 );
	if( b->error )
		return;
	b->buf[b->size++] = v;
}

static void woz_put_u16(woz_wbuf * b, uint16_t v)
{
	woz_put_u8( b, (uint8_t)(v & 0xFF) );
	woz_put_u8( b, (uint8_t)(v >> 8) );
}

static void woz_put_u32(woz_wbuf * b, uint32_t v)
{
	woz_put_u16( b, (uint16_t)(v & 0xFFFF) );
	woz_put_u16( b, (uint16_t)(v >> 16) );
}

static void woz_set_u16(woz_wbuf * b, uint32_t offset, uint16_t v)
{
	if( b->error )
		return;
	b->buf[offset + 0] = (uint8_t)(v & 0xFF);
	b->buf[offset + 1] = (uint8_t)(v >> 8);
}

static void woz_set_u32(woz_wbuf * b, uint32_t offset, uint32_t v)
{
	woz_set_u16( b, offset, (uint16_t)(v & 0xFFFF) );
	woz_set_u16( b, offset + 2, (uint16_t)(v >> 16) );
}

// Track without flux, or unmapped WOZ track (weak bits) ?
static int woz_is_empty_track(HXCFE_SIDE * side)
{
	int32_t i,nb_pulses,nb_flaky;

	if( !side || !side->databuffer || side->tracklen <= 0 )
		return 1;

	nb_pulses = 0;
	nb_flaky = 0;
	for(i=0;i<side->tracklen;i++)
	{
		if( side->databuffer[i>>3] & (0x80>>(i&7)) )
			nb_pulses++;

		if( side->flakybitsbuffer && ( side->flakybitsbuffer[i>>3] & (0x80>>(i&7)) ) )
			nb_flaky++;
	}

	if( !nb_pulses )
		return 1;

	if( nb_flaky > side->tracklen / 2 )
		return 1;

	return 0;
}

// Apple II bit stream (bitcell_ps cells) of a track side, starting at the track start (index).
// Returns the number of bits (0 if the track is empty), *bits_out : one byte per bit.
static int32_t woz_get_bits(HXCFE_SIDE * side, double bitcell_ps, unsigned char ** bits_out)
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
				pos[m] = (int32_t)floor( p0 / bitcell_ps );
			}
			else
			{
				q = (int32_t)floor( ( ( t + d/2 ) - prev ) / bitcell_ps + 0.5 );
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
	q = (int32_t)floor( ( ( period - prev ) + p0 ) / bitcell_ps + 0.5 );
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

int WOZ_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename)
{
	FILE * wozfile;
	woz_wbuf b;
	int32_t i,j,k,nbtrack,nbside,disk_type,nb_trk,quarter_tracks;
	int32_t nbbits,nbblocks,largest_track,ret,prev_nbbits,prev_tmap;
	uint32_t info_off,tmap_off,trks_off,data_blk,crc;
	unsigned char * bits;
	unsigned char * prev_bits;
	unsigned char tmap[WOZ_TMAP_SIZE];
	char creator[32];
	double bitcell_ps;
	HXCFE_SIDE * side;

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"Write WOZ file %s...",filename);

	if( !floppy || !floppy->tracks || floppy->floppyNumberOfTrack <= 0 )
		return HXCFE_BADPARAMETER;

	// Disk type
	quarter_tracks = 0;
	if( floppy->floppyNumberOfSide == 1 && floppy->floppyNumberOfTrack >= 140 && floppy->floppyNumberOfTrack <= WOZ_TMAP_SIZE )
	{
		disk_type = 1;   // 5"1/4 : quarter tracks.
		quarter_tracks = 1;
		nbtrack = floppy->floppyNumberOfTrack;
		nbside = 1;
		bitcell_ps = 4000000.0;
	}
	else if( floppy->floppyNumberOfTrack > 42 )
	{
		disk_type = 2;   // 3"1/2
		nbtrack = floppy->floppyNumberOfTrack;
		if( nbtrack > 80 )
			nbtrack = 80;
		nbside = floppy->floppyNumberOfSide;
		if( nbside > 2 )
			nbside = 2;
		bitcell_ps = 2000000.0;
	}
	else
	{
		disk_type = 1;   // 5"1/4 : single sided.
		nbtrack = floppy->floppyNumberOfTrack;
		if( nbtrack > 40 )
			nbtrack = 40;
		nbside = 1;
		bitcell_ps = 4000000.0;
	}

	imgldr_ctx->hxcfe->hxc_printf(MSG_INFO_1,"WOZ : %s disk, %d %stracks, %d side(s)",(disk_type==1)?"5\"1/4":"3\"1/2",nbtrack,quarter_tracks?"quarter ":"",nbside);

	memset(&b,0,sizeof(b));
	memset(tmap,0xFF,sizeof(tmap));

	// Header
	woz_put_u8(&b,'W'); woz_put_u8(&b,'O'); woz_put_u8(&b,'Z'); woz_put_u8(&b,'2');
	woz_put_u8(&b,0xFF);
	woz_put_u8(&b,0x0A); woz_put_u8(&b,0x0D); woz_put_u8(&b,0x0A);
	woz_put_u32(&b,0);   // CRC32, set at the end.

	// INFO chunk
	woz_put_u32(&b,CHUNK_INFO);
	woz_put_u32(&b,WOZ_INFO_SIZE);
	info_off = b.size;
	woz_reserve(&b,WOZ_INFO_SIZE);
	if( !b.error )
		b.size += WOZ_INFO_SIZE;

	// TMAP chunk
	woz_put_u32(&b,CHUNK_TMAP);
	woz_put_u32(&b,WOZ_TMAP_SIZE);
	tmap_off = b.size;
	woz_reserve(&b,WOZ_TMAP_SIZE);
	if( !b.error )
		b.size += WOZ_TMAP_SIZE;

	// TRKS chunk : 160 TRK entries, then the tracks data (from the block 3).
	woz_put_u32(&b,CHUNK_TRKS);
	woz_put_u32(&b,0);   // size, set at the end.
	trks_off = b.size;
	woz_reserve(&b,160*8);
	if( !b.error )
		b.size += 160*8;

	data_blk = WOZ_DATA_START_BLK;
	nb_trk = 0;
	largest_track = 0;
	prev_bits = NULL;
	prev_nbbits = 0;
	prev_tmap = -1;

	for(j=0;j<nbtrack && !b.error;j++)
	{
		for(i=0;i<nbside && !b.error;i++)
		{
			hxcfe_imgCallProgressCallback(imgldr_ctx,(j*nbside) + i,nbtrack*nbside);

			side = NULL;
			if( floppy->tracks[j] && floppy->tracks[j]->sides && i < floppy->tracks[j]->number_of_side )
				side = floppy->tracks[j]->sides[i];

			if( woz_is_empty_track( side ) )
			{
				free( prev_bits );
				prev_bits = NULL;
				continue;
			}

			bits = NULL;
			nbbits = woz_get_bits( side, bitcell_ps, &bits );
			if( nbbits <= 0 )
			{
				free( prev_bits );
				prev_bits = NULL;
				continue;
			}

			// Quarter tracks : same data as the previous quarter track -> same TRK.
			if( quarter_tracks && prev_bits && prev_nbbits == nbbits && !memcmp( prev_bits, bits, nbbits ) )
			{
				tmap[j] = (uint8_t)prev_tmap;
				free( bits );
				continue;
			}

			if( nb_trk >= 160 )
			{
				free( bits );
				break;
			}

			nbblocks = ( ( ( nbbits + 7 ) / 8 ) + 511 ) / 512;

			woz_reserve( &b, nbblocks * 512 );
			if( !b.error )
			{
				for(k=0;k<nbbits;k++)
				{
					if( bits[k] )
						b.buf[ b.size + (k>>3) ] |= (0x80 >> (k&7));
				}

				b.size += nbblocks * 512;

				// TRK entry
				woz_set_u16( &b, trks_off + (nb_trk*8) + 0, (uint16_t)data_blk );
				woz_set_u16( &b, trks_off + (nb_trk*8) + 2, (uint16_t)nbblocks );
				woz_set_u32( &b, trks_off + (nb_trk*8) + 4, (uint32_t)nbbits );

				if( quarter_tracks )
				{
					tmap[ j ] = (uint8_t)nb_trk;
				}
				else if( disk_type == 1 )
				{
					tmap[ j*4 ] = (uint8_t)nb_trk;
					if( j )
						tmap[ (j*4) - 1 ] = (uint8_t)nb_trk;
					if( (j*4) + 1 < WOZ_TMAP_SIZE )
						tmap[ (j*4) + 1 ] = (uint8_t)nb_trk;
				}
				else
				{
					tmap[ (j*2) + i ] = (uint8_t)nb_trk;
				}

				if( nbblocks > largest_track )
					largest_track = nbblocks;

				data_blk += nbblocks;
				prev_tmap = nb_trk;
				nb_trk++;
			}

			free( prev_bits );
			prev_bits = bits;
			prev_nbbits = nbbits;
		}
	}

	free( prev_bits );

	if( b.error )
	{
		free( b.buf );
		return HXCFE_INTERNALERROR;
	}

	if( !nb_trk )
		imgldr_ctx->hxcfe->hxc_printf(MSG_WARNING,"WOZ : No track with data !");

	// TRKS chunk size
	woz_set_u32( &b, trks_off - 4, b.size - trks_off );

	// TMAP
	memcpy( &b.buf[tmap_off], tmap, WOZ_TMAP_SIZE );

	// INFO (version 2)
	b.buf[info_off + 0] = 2;                              // INFO version
	b.buf[info_off + 1] = (uint8_t)disk_type;             // 1 = 5.25, 2 = 3.5
	b.buf[info_off + 2] = (floppy->flags & 1) ? 1 : 0;    // Write protected
	b.buf[info_off + 3] = 0;                              // Synchronized : unknown
	b.buf[info_off + 4] = 0;                              // Cleaned : unknown
	memset( creator, ' ', sizeof(creator) );
	memcpy( creator, "HxC Floppy Emulator", 19 );
	memcpy( &b.buf[info_off + 5], creator, sizeof(creator) );
	b.buf[info_off + 37] = (uint8_t)nbside;               // Disk sides
	b.buf[info_off + 38] = 0;                             // Boot sector format : unknown
	b.buf[info_off + 39] = (disk_type == 1) ? 32 : 16;    // Optimal bit timing (125ns units)
	woz_set_u16( &b, info_off + 40, 0 );                  // Compatible hardware : unknown
	woz_set_u16( &b, info_off + 42, 0 );                  // Required RAM : unknown
	woz_set_u16( &b, info_off + 44, (uint16_t)largest_track );

	// CRC32 of the data following the header.
	crc = std_crc32( 0x00000000, &b.buf[12], b.size - 12 );
	woz_set_u32( &b, 8, crc );

	ret = HXCFE_ACCESSERROR;

	wozfile = hxc_fopen(filename,"wb");
	if( wozfile )
	{
		if( fwrite( b.buf, b.size, 1, wozfile ) == 1 )
			ret = HXCFE_NOERROR;

		hxc_fclose(wozfile);
	}

	if( ret != HXCFE_NOERROR )
		imgldr_ctx->hxcfe->hxc_printf(MSG_ERROR,"WOZ : Cannot write %s !",filename);

	free( b.buf );

	return ret;
}
