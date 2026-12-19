/* SharedArrayBuffer ref-counted allocator shared between script.c and wamr_bridge.c */
#ifndef SOIE_SCRIPT_SAB_H
#define SOIE_SCRIPT_SAB_H

#include <stddef.h>
#include <stdint.h>

#define SOIE_SAB_WASM_MAGIC 0x53414257u /* "SABW" */

typedef void (*soie_sab_wamr_dtor_t)(void *wamr_mem);

void *soie_sab_alloc_wasm(size_t init_bytes, size_t max_bytes,
	void *wamr_mem, soie_sab_wamr_dtor_t dtor);
void soie_sab_dup(void *ptr);
void soie_sab_free(void *ptr);
void *soie_sab_get_wamr_mem(void *ptr);
void soie_sab_set_wamr_mem(void *ptr, void *wamr_mem, soie_sab_wamr_dtor_t dtor);

#endif
