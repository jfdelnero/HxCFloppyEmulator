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

extern const unsigned char LogicalToPhysicalSectorMap_Dos33[16];
extern const unsigned char PhysicalToLogicalSectorMap_Dos33[16];
extern const unsigned char LogicalToPhysicalSectorMap_ProDos[16];
extern const unsigned char PhysicalToLogicalSectorMap_ProDos[16];

int Apple2_do_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue);
int Apple2_po_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue);

#define APPLE2_35_TRACKS       80
#define APPLE2_35_BITRATE      500000
#define APPLE2_35_400K_SIZE    (800*512)
#define APPLE2_35_800K_SIZE    (1600*512)

int apple2_35_sectors_per_track(int track);
int apple2_35_track_rpm(int track);

int Apple2_WriteSectorsData(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,FILE * outfile,int prodos_order);
int apple2_check_sector_order(HXCFE_IMGLDR * imgldr_ctx,const uint8_t * image,uint32_t size,int prodos_order);
int apple2_build_floppy(HXCFE_IMGLDR * imgldr_ctx,HXCFE_FLOPPY * floppydisk,const uint8_t * image,uint32_t size,int prodos_order);
