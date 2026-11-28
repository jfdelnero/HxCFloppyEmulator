#define FLEX_SECTOR_SIZE 256

typedef struct flex_SIR_
{
	char     volumeLabel[11];
	uint16_t volumeNumber; //(Hi,Lo)
	uint8_t  firstFreeTrack;
	uint8_t  firstFreeSector;
	uint8_t  lastFreeTrack;
	uint8_t  lastFreeSector;
	uint16_t freeSectors; //(Hi,Lo)
	uint8_t  dateMonth;
	uint8_t  dateDay;
	uint8_t  dateYear;
	uint8_t  endTrack;
	uint8_t  endSector;
}flex_SIR;

typedef struct flex_DIR_
{
	char     fileName[8];
	char     fileExtension[3];
	uint16_t notUsed1; //(Hi,Lo)
	uint8_t  startTrack;
	uint8_t  startSector;
	uint8_t  endTrack;
	uint8_t  endSector;
	uint16_t totalNumberOfSectors; //(Hi,Lo)
	uint8_t  randomFileFlag;
	uint8_t  notUsed2;
	uint8_t  dateMonth;
	uint8_t  dateDay;
	uint8_t  dateYear;
}flex_DIR;

typedef struct flex_DATA_
{
	uint8_t  nextTrack;
	uint8_t  nextSector;
	uint16_t sectorSequenceNumber; //(Hi,Lo)
	uint8_t  data[FLEX_SECTOR_SIZE - (1 + 1 + 2)];
}flex_DATA;

// The structures above document the on-disk layout. The 16 bits fields are
// big endian and the structures are not packed : the code uses the byte
// offsets below to access the sectors content.

#define FLEX_DATA_BYTES_PER_SECTOR  (FLEX_SECTOR_SIZE - 4)

// All sectors : link to the next sector of the chain + record number
#define FLEX_LINK_TRACK             0x00
#define FLEX_LINK_SECTOR            0x01
#define FLEX_RECORD_NUMBER          0x02  // (Hi,Lo)
#define FLEX_DATA_OFFSET            0x04

// System Information Record (SIR) : track 0, sector 3
#define FLEX_SIR_TRACK              0
#define FLEX_SIR_SECTOR             3

#define FLEX_SIR_LABEL              0x10  // 11 bytes
#define FLEX_SIR_VOLUME_NUMBER      0x1B  // (Hi,Lo)
#define FLEX_SIR_FIRST_FREE_TRACK   0x1D
#define FLEX_SIR_FIRST_FREE_SECTOR  0x1E
#define FLEX_SIR_LAST_FREE_TRACK    0x1F
#define FLEX_SIR_LAST_FREE_SECTOR   0x20
#define FLEX_SIR_FREE_COUNT         0x21  // (Hi,Lo)
#define FLEX_SIR_MONTH              0x23
#define FLEX_SIR_DAY                0x24
#define FLEX_SIR_YEAR               0x25
#define FLEX_SIR_LAST_TRACK         0x26
#define FLEX_SIR_LAST_SECTOR        0x27

// Directory : track 0, sector 5 (first sector of the directory chain)
#define FLEX_DIR_TRACK              0
#define FLEX_DIR_SECTOR             5

#define FLEX_DIR_FIRST_ENTRY        0x10
#define FLEX_DIR_ENTRY_SIZE         24
#define FLEX_DIR_ENTRIES_PER_SECTOR 10

// Directory entry fields
#define FLEX_DIR_NAME               0     // 8 bytes. 0x00 : never used entry (end of directory), bit 7 set : deleted entry.
#define FLEX_DIR_EXT                8     // 3 bytes
#define FLEX_DIR_ATTRIBUTES         11
#define FLEX_DIR_START_TRACK        13
#define FLEX_DIR_START_SECTOR       14
#define FLEX_DIR_END_TRACK          15
#define FLEX_DIR_END_SECTOR         16
#define FLEX_DIR_TOTAL_SECTORS      17    // (Hi,Lo)
#define FLEX_DIR_RANDOM_FLAG        19
#define FLEX_DIR_MONTH              21
#define FLEX_DIR_DAY                22
#define FLEX_DIR_YEAR               23

// Attributes
#define FLEX_ATTR_WRITE_PROTECT     0x80
#define FLEX_ATTR_DELETE_PROTECT    0x40
#define FLEX_ATTR_READ_PROTECT      0x20
#define FLEX_ATTR_CATALOG_PROTECT   0x10
