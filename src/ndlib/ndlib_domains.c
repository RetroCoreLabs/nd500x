/* The loaded-domain table: see ndlib_domains.h. Moved from debugger/commands.c on 2026-12-01. */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "ndlib_domains.h"

/* Every uint8_t domain number has an entry, so no number is out of range. */
_Static_assert(MAX_DOMAINS > UINT8_MAX, "one entry per domain number");

/* Global domain tracking array */
LoadedDomainInfo ndlib_loaded_domains[MAX_DOMAINS];

/* Two programs on machines of their own may be placed at the same moment. */
static bool s_register_busy;

/* Register a loaded domain (called from ndlib_dom_loader.c when a :DOM is placed) */
void ndlib_register_domain(uint8_t domain_num, const char* name,
                           const char* filepath, uint32_t entry,
                           uint32_t tha, int seg_count) {
    LoadedDomainInfo* info = &ndlib_loaded_domains[domain_num];
    while (__atomic_test_and_set(&s_register_busy, __ATOMIC_ACQUIRE)) { }
    info->is_loaded = 1;
    info->domain_number = domain_num;
    if (name) {
        strncpy(info->domain_name, name, MAX_DOMAIN_NAME - 1);
        info->domain_name[MAX_DOMAIN_NAME - 1] = '\0';
    } else {
        info->domain_name[0] = '\0';
    }
    if (filepath) {
        strncpy(info->filepath, filepath, sizeof(info->filepath) - 1);
        info->filepath[sizeof(info->filepath) - 1] = '\0';
    } else {
        info->filepath[0] = '\0';
    }
    info->entry_point = entry;
    info->trap_handler = tha;
    info->segment_count = seg_count;
    __atomic_clear(&s_register_busy, __ATOMIC_RELEASE);
}
