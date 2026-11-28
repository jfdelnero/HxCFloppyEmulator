typedef struct hplif_layout_
{
	const char * fs_name;       // File system name (fs_manager)
	const char * xml_layout;    // XML disk layout name
	int32_t image_size;         // Raw image size
}hplif_layout;

const hplif_layout * hplif_get_layout_by_size( int32_t size );
const hplif_layout * hplif_get_layout_by_fsname( char * fs_name );
int32_t hplif_image_transfer( HXCFE * hxcfe, HXCFE_FLOPPY * floppy, uint8_t * image, int32_t size, int to_floppy );
int hplif_build_floppy( HXCFE_IMGLDR * imgldr_ctx, HXCFE_FLOPPY * floppydisk, const hplif_layout * layout, uint8_t * image, int32_t size );

int HPLIF_libGetPluginInfo(HXCFE_IMGLDR * imgldr_ctx,uint32_t infotype,void * returnvalue);
int HPLIF_libWrite_DiskFile(HXCFE_IMGLDR* imgldr_ctx,HXCFE_FLOPPY * floppy,char * filename,void * parameters);
