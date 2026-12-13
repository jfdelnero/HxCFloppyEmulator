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

#define DSS_CYLINDERS           80
#define DSS_HEADS               2
#define DSS_SECTORS             5
#define DSS_SECTOR_SIZE         1024
#define DSS_NB_SECTORS          ( DSS_CYLINDERS * DSS_HEADS * DSS_SECTORS )
#define DSS_SYSTEM_SECTORS      9      // Allocation map, directory and reserved sectors (C0 H0 S1 - C0 H1 S4)
#define DSS_DATA_SECTORS        ( DSS_NB_SECTORS - DSS_SYSTEM_SECTORS )

int korgdss1fs_format(uint8_t * image);

int korgdss1_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue);
