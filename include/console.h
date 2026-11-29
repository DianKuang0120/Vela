#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
struct vela_console_resource { uintptr_t base; size_t size; bool geni; };
int vela_console_probe(const void *fdt, struct vela_console_resource *resource);
size_t vela_console_size(void);
int vela_console_quiesce(void);

/* Select the console from the boot FDT before the first printf. */
int vela_console_init(const void *fdt);
void vela_console_write(const char *buffer, uint32_t length);
int vela_console_try_read(char *character);
uint64_t vela_console_base(void);
