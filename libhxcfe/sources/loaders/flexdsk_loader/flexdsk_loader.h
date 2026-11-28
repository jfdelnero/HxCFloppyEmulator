#define FLEXDSK_SECTOR_SIZE              256

// System Information Record (track 0, sector 3) fields
#define FLEXDSK_SIR_LABEL                0x10
#define FLEXDSK_SIR_FIRST_FREE_TRACK     0x1D
#define FLEXDSK_SIR_FIRST_FREE_SECTOR    0x1E
#define FLEXDSK_SIR_LAST_FREE_TRACK      0x1F
#define FLEXDSK_SIR_LAST_FREE_SECTOR     0x20
#define FLEXDSK_SIR_FREE_COUNT           0x21
#define FLEXDSK_SIR_LAST_TRACK           0x26
#define FLEXDSK_SIR_LAST_SECTOR          0x27

typedef struct flexdsk_geo_
{
	int32_t sides;
	int32_t sectors_per_side;
	int32_t fm;
	int32_t bitrate;
	int32_t gap3;

	int32_t t0_sectors_per_side;     // Single density track 0 (double density disks)
}flexdsk_geo;

int flexdsk_geometry( int32_t sectors_per_track, flexdsk_geo * geo );
int flexdsk_check_sir( uint8_t * sir, uint8_t * dir, int32_t file_size );
int flexdsk_build_floppy( HXCFE_IMGLDR * imgldr_ctx, HXCFE_FLOPPY * floppydisk, uint8_t * image, int32_t size );

int FLEXDSK_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue);
int FLEXDSK_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename,void * parameters);
