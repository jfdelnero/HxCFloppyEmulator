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

// iRMX 86 named volume physical layout and format parameters.
typedef struct irmx86_geometry_
{
	int32_t cylinders;
	int32_t sides;

	int32_t t0_sectors;            // Cylinder 0 side 0
	int32_t t0_sector_size;
	int32_t t0_fm;                 // 1 : FM (single density) track 0

	int32_t sectors;               // Other tracks
	int32_t sector_size;
	int32_t fm;

	int32_t interleave;

	int32_t gran;                  // Volume granularity (block size)
	int32_t nb_fnodes;

	uint8_t label_flags;           // iRMX volume label "fill" byte
	char    version[13];           // iRMX volume label version string
	uint8_t device_info[8];        // iRMX volume label device informations
}irmx86_geometry;

int32_t irmx86fs_volume_size(const irmx86_geometry * geo);
int irmx86fs_format(uint8_t * image, const irmx86_geometry * geo, const char * label);

int irmx86_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue);
