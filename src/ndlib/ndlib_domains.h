#ifndef NDLIB_DOMAINS_H
#define NDLIB_DOMAINS_H

/*
 * The domains the :DOM loader has placed, by domain number: what the debugger shows (its
 * domain, domains, unload and memory-map commands). The loader fills it (ndlib_dom_loader.c),
 * whatever program loads the :DOM: the debugger's loaddom, or nd500_run for the shell.
 *
 * Until 2026-12-01 the table and its register function were in the debugger (commands.c), so
 * the DOM loader in nd500_ndlib called the debugger library and the two libraries needed each
 * other; a program that linked nd500_run without the debugger (sintranx, DEBUGGER_ENABLED=OFF)
 * did not link. The table belongs with the loader that fills it.
 */

#include <stdint.h>

#define MAX_DOMAINS 256
#define MAX_DOMAIN_NAME 64

/* Information about a loaded domain */
typedef struct {
    int is_loaded;
    uint8_t domain_number;
    char domain_name[MAX_DOMAIN_NAME];
    char filepath[256];
    uint32_t entry_point;
    uint32_t trap_handler;
    int segment_count;
} LoadedDomainInfo;

/* The table, MAX_DOMAINS entries; an entry with is_loaded 0 is free. */
extern LoadedDomainInfo ndlib_loaded_domains[MAX_DOMAINS];

/* Note a domain the loader placed. */
void ndlib_register_domain(uint8_t domain_num, const char* name,
                           const char* filepath, uint32_t entry,
                           uint32_t tha, int seg_count);

#endif /* NDLIB_DOMAINS_H */
