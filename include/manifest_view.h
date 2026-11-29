/*
 * Shared Manifest validation.
 *
 * The packed Manifest is parsed once by the attached shim; the validator
 * is kept separate so the on-disk layout and the menu code stay independent.
 */
#pragma once

#include <manifest.h>

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const MANIFEST *manifest;
    const MANIFEST_ENTRY *entries[MANIFEST_MAX_ENTRIES];
} MANIFEST_VIEW;

/*
 * Validate the Manifest under the ARM64 Image at LinuxBase and collect the
 * entry records.  Returns true only when every entry, the base image and the
 * trailing attached shim satisfy the packed layout.
 */
bool vela_manifest_get(uint64_t linux_base,
                        uint64_t manifest_address,
                        uint64_t manifest_size,
                        MANIFEST_VIEW *view);
