#ifndef __ROSIN_UTILS_H
#define __ROSIN_UTILS_H

#define ROSIN_PRINT(format, ...) fprintf(stderr, "%s:%d " format, __func__, __LINE__)
#define ROSIN_PRINTF(format, ...) fprintf(stderr, "%s:%d " format, __func__, __LINE__, __VA_ARGS__)

#endif // __ROSIN_UTILS_H