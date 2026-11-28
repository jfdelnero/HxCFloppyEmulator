#define LIF_SECTOR_SIZE 256
#define LIF_MAX_PHYS_SECTOR_SIZE 1024

typedef struct liffs_geo_
{
	int32_t cylinders;
	int32_t sides;
	int32_t sector_size;          // Physical sector size (256, 512 or 1024 bytes)
	int32_t logical_per_sector;   // 256 bytes logical sectors per physical sector
	int32_t sectors_per_track;    // Physical sectors per track
	int32_t first_id;
	int32_t fm;
	int32_t total_sectors;        // Logical sectors
}liffs_geo;

int liffs_probe_geometry(HXCFE_FDCCTRL * fdc, HXCFE_FLOPPY * floppy, liffs_geo * geo);
int liffs_access_sector(HXCFE_FDCCTRL * fdc, liffs_geo * geo, int32_t sector, uint8_t * buffer, int write);
int liffs_check_header(uint8_t * header, int32_t total_sectors);
int32_t liffs_volume_sectors(liffs_geo * geo, uint8_t * header);

int lif_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue);
