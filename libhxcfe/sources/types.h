#include <stdint.h>

#ifndef FALSE
#define FALSE 0x00
#endif

#ifndef TRUE
#define TRUE  0xFF
#endif

/////////////////////////////////////////////////////////////////////////

#ifdef BIGENDIAN_HOST

/////////////////////////////////////////////////////////////////////////
// Big endian access/conversion macros (BIG ENDIAN HOST)
#define BE16(wValue) (wValue)
#define BE32(dwValue) (dwValue)

#define GET_BE16(p) ( ((uint16_t)((const uint8_t *)(p))[0] << 8) | (uint16_t)((const uint8_t *)(p))[1] )
#define GET_BE32(p) ( ((uint32_t)((const uint8_t *)(p))[3] << 24) | ((uint32_t)((const uint8_t *)(p))[2] << 16) | ((uint32_t)((const uint8_t *)(p))[1] << 8) | (uint32_t)((const uint8_t *)(p))[0] )

#define PUT_BE16(p, v) do { \
	((uint8_t *)(p))[0] = (uint8_t)(((v) >> 8) & 0xFF); \
	((uint8_t *)(p))[1] = (uint8_t)((v) & 0xFF); \
} while (0)

#define PUT_BE32(p, v) do { \
	((uint8_t *)(p))[0] = (uint8_t)(((v) >> 24) & 0xFF); \
	((uint8_t *)(p))[1] = (uint8_t)(((v) >> 16) & 0xFF); \
	((uint8_t *)(p))[2] = (uint8_t)(((v) >> 8) & 0xFF); \
	((uint8_t *)(p))[3] = (uint8_t)((v) & 0xFF); \
} while (0)

/////////////////////////////////////////////////////////////////////////
// Little endian access/conversion macros (BIG ENDIAN HOST)
#define LE16(wValue) ( (((wValue)<<8)&0xFF00) | (((wValue)>>8)&0xFF) )
#define LE32(dwValue) ( (((dwValue)<<24)&0xFF000000) | (((dwValue)<<8)&0xFF0000) | (((dwValue)>>8)&0xFF00) | (((dwValue)>>24)&0xFF) )

#define GET_LE16(p) ((uint16_t)((const uint8_t *)(p))[0] | ((uint16_t)((const uint8_t *)(p))[1] << 8))
#define GET_LE32(p) ((uint32_t)((const uint8_t *)(p))[0] | ((uint32_t)((const uint8_t *)(p))[1] << 8) | ((uint32_t)((const uint8_t *)(p))[2] << 16) | ((uint32_t)((const uint8_t *)(p))[3] << 24) )

#define PUT_LE16(p, v) do { \
	((uint8_t *)(p))[0] = (uint8_t)((v) & 0xFF); \
	((uint8_t *)(p))[1] = (uint8_t)(((v) >> 8) & 0xFF); \
} while (0)

#define PUT_LE32(p, v) do { \
	((uint8_t *)(p))[0] = (uint8_t)((v) & 0xFF); \
	((uint8_t *)(p))[1] = (uint8_t)(((v) >> 8) & 0xFF); \
	((uint8_t *)(p))[2] = (uint8_t)(((v) >> 16) & 0xFF); \
	((uint8_t *)(p))[3] = (uint8_t)(((v) >> 24) & 0xFF); \
} while (0)

#else

/////////////////////////////////////////////////////////////////////////
// Big endian access/conversion macros (LITTLE ENDIAN HOST)
#define BE16(wValue) ( (((wValue)<<8)&0xFF00) | (((wValue)>>8)&0xFF) )
#define BE32(dwValue) ( (((dwValue)<<24)&0xFF000000) | (((dwValue)<<8)&0xFF0000) | (((dwValue)>>8)&0xFF00) | (((dwValue)>>24)&0xFF) )

#define GET_BE16(p) ( ((uint16_t)((const uint8_t *)(p))[0] << 8) | (uint16_t)((const uint8_t *)(p))[1] )
#define GET_BE32(p) ( ((uint32_t)((const uint8_t *)(p))[3] << 24) | ((uint32_t)((const uint8_t *)(p))[2] << 16) | ((uint32_t)((const uint8_t *)(p))[1] << 8) | (uint32_t)((const uint8_t *)(p))[0] )

#define PUT_BE16(p, v) do { \
	((uint8_t *)(p))[0] = (uint8_t)(((v) >> 8) & 0xFF); \
	((uint8_t *)(p))[1] = (uint8_t)((v) & 0xFF); \
} while (0)

#define PUT_BE32(p, v) do { \
	((uint8_t *)(p))[0] = (uint8_t)(((v) >> 24) & 0xFF); \
	((uint8_t *)(p))[1] = (uint8_t)(((v) >> 16) & 0xFF); \
	((uint8_t *)(p))[2] = (uint8_t)(((v) >> 8) & 0xFF); \
	((uint8_t *)(p))[3] = (uint8_t)((v) & 0xFF); \
} while (0)

/////////////////////////////////////////////////////////////////////////
// Little endian access/conversion macros (LITTLE ENDIAN HOST)
#define LE16(wValue) (wValue)
#define LE32(dwValue) (dwValue)

#define GET_LE16(p) ((uint16_t)((const uint8_t *)(p))[0] | ((uint16_t)((const uint8_t *)(p))[1] << 8))
#define GET_LE32(p) ((uint32_t)((const uint8_t *)(p))[0] | ((uint32_t)((const uint8_t *)(p))[1] << 8) | ((uint32_t)((const uint8_t *)(p))[2] << 16) | ((uint32_t)((const uint8_t *)(p))[3] << 24) )

#define PUT_LE16(p, v) do { \
	((uint8_t *)(p))[0] = (uint8_t)((v) & 0xFF); \
	((uint8_t *)(p))[1] = (uint8_t)(((v) >> 8) & 0xFF); \
} while (0)

#define PUT_LE32(p, v) do { \
	((uint8_t *)(p))[0] = (uint8_t)((v) & 0xFF); \
	((uint8_t *)(p))[1] = (uint8_t)(((v) >> 8) & 0xFF); \
	((uint8_t *)(p))[2] = (uint8_t)(((v) >> 16) & 0xFF); \
	((uint8_t *)(p))[3] = (uint8_t)(((v) >> 24) & 0xFF); \
} while (0)

#endif

