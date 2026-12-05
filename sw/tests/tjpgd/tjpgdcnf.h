/*----------------------------------------------*/
/* TJpgDec System Configurations R0.03          */
/* Settings for PULP Cheshire (CVA6)            */
/* Each value can be set before including tjpgd */
/*----------------------------------------------*/
#ifndef JD_SZBUF
#define JD_SZBUF      512   /* Stream input buffer size */
#endif
#ifndef JD_FORMAT
#define JD_FORMAT     1     /* Output pixel format: 1 = RGB565, 2 = grayscale (1 byte/pixel) */
#endif
#ifndef JD_USE_SCALE
#define JD_USE_SCALE  1     /* Enable 1/2, 1/4, 1/8 output scaling */
#endif
#ifndef JD_TBLCLIP
#define JD_TBLCLIP    1     /* Table-based saturation (faster, +1 KB) */
#endif
#ifndef JD_FASTDECODE
#define JD_FASTDECODE 2     /* 32-bit barrel shifter + Huffman tables */
#endif
#ifndef TJPGD_WORKSPACE_SIZE
#define TJPGD_WORKSPACE_SIZE (3500 + 6144)
#endif
