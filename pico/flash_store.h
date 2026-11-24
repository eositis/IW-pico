#ifndef IW_FLASH_STORE_H
#define IW_FLASH_STORE_H

#include "cfg/cfg.h"

/* Singleton flash port bound to the bootrom flash access routines. */
const iw_flash_if *iw_flash_store(void);

#endif
