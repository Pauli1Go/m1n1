/* SPDX-License-Identifier: MIT */

#include "../build/build_cfg.h"

#include "chainload.h"
#include "adt.h"
#include "malloc.h"
#include "memory.h"
#include "fb.h"
#include "nvme.h"
#include "smc.h"
#include "soc.h"
#include "string.h"
#include "types.h"
#include "utils.h"
#include "xnuboot.h"

#ifdef CHAINLOADING
int rust_load_image(const char *spec, bool menu, void **image, size_t *size);

static smc_dev_t *chainload_smc;

// For the boot menu: bit 0 volume up, bit 1 volume down, bit 2 side button
u32 chainload_buttons(void)
{
    static const u32 keys[] = {0x62565550, 0x6256444e, 0x62484c44}; // bVUP bVDN bHLD
    u32 ret = 0;

    for (int i = 0; chainload_smc && i < 3; i++) {
        u8 v = 0;
        if (!smc_read(chainload_smc, keys[i], &v, 1) && v)
            ret |= BIT(i);
    }
    return ret;
}

// Boot menu rows, 96 pixels each, drawn over a cleared screen
#define MENU_SCALE 3
#define MENU_ROW   (32 * MENU_SCALE)

void chainload_menu_clear(void)
{
    fb_clear((rgb_t){0});
    fb_text(MENU_ROW / 2, MENU_ROW, "germin8", 7, MENU_SCALE, false);
    fb_text(MENU_ROW / 2, MENU_ROW * 2 + MENU_ROW / 2, "Volume moves, side boots", 24, 2, false);
}

void chainload_menu_line(u32 row, const char *text, size_t len, bool selected)
{
    fb_text(MENU_ROW / 2, MENU_ROW * (4 + row), text, len, MENU_SCALE, selected);
}
#endif

extern u8 _chainload_stub_start[];
extern u8 _chainload_stub_end[];

int chainload_image(void *image, size_t size, char **vars, size_t var_cnt)
{
    u64 new_base = (u64)_base;
    size_t image_size = size;

    printf("chainload: Preparing image...\n");

    // m1n1 variables
    for (size_t i = 0; i < var_cnt; i++)
        image_size += strlen(vars[i]) + 1;

    // pad to end payload
    image_size += 4;
    image_size = ALIGN_UP(image_size, SZ_16K);

    // SEPFW
    size_t sepfw_off = image_size;

    int anode = adt_path_offset(adt, "/chosen/memory-map");
    if (anode < 0) {
        printf("chainload: /chosen/memory-map not found\n");
        return -1;
    }
    u64 sepfw[2];
    if (ADT_GETPROP_ARRAY(adt, anode, "SEPFW", sepfw) < 0) {
        printf("chainload: Failed to find SEPFW\n");
        return -1;
    }
    // A12 restore boots reserve 149MB here, more than the heap, and Linux
    // does not use the SEP
    if (chip_id == T8020 || chip_id == T8027)
        sepfw[1] = 0;

    image_size += sepfw[1];
    image_size = ALIGN_UP(image_size, SZ_16K);

    // Bootargs
    size_t bootargs_off = image_size;
    const size_t bootargs_size = SZ_16K;
    image_size += bootargs_size;

    printf("chainload: Total image size: 0x%lx\n", image_size);

    size_t stub_size = _chainload_stub_end - _chainload_stub_start;

    void *new_image = malloc(image_size + stub_size);

    // Copy m1n1
    memcpy(new_image, image, size);

    // Add vars
    u8 *p = new_image + size;
    for (size_t i = 0; i < var_cnt; i++) {
        size_t len = strlen(vars[i]);

        memcpy(p, vars[i], len);
        p[len] = '\n';
        p += len + 1;
    }

    // Add end padding
    memset(p, 0, 4);

    // Copy SEPFW
    memcpy(new_image + sepfw_off, (void *)sepfw[0], sepfw[1]);

    // Adjust ADT SEPFW address
    sepfw[0] = new_base + sepfw_off;
    if (adt_setprop(adt, anode, "SEPFW", &sepfw, sizeof(sepfw)) < 0) {
        printf("chainload: Failed to set SEPFW prop\n");
        free(new_image);
        return -1;
    }

    // Copy bootargs
    struct boot_args *new_boot_args = new_image + bootargs_off;
    *new_boot_args = cur_boot_args;
    new_boot_args->top_of_kernel_data = new_base + image_size;

    // Copy chainload stub
    void *stub = new_image + image_size;
    memcpy(stub, _chainload_stub_start, stub_size);
    dc_cvau_range(stub, stub_size);
    ic_ivau_range(stub, stub_size);

    // Set up next stage
    next_stage.entry = stub;
    next_stage.args[0] = new_base + bootargs_off;
    next_stage.args[1] = (u64)new_image;
    next_stage.args[2] = new_base;
    next_stage.args[3] = image_size;
    next_stage.args[4] = new_base + 0x800; // m1n1 entrypoint
    next_stage.restore_logo = false;

    return 0;
}

#ifdef CHAINLOADING

int chainload_load(const char *spec, char **vars, size_t var_cnt)
{
    void *image;
    size_t size;
    int ret;

    // main_storage_read() only works after main_storage_init()
    if (!main_storage_init()) {
        printf("chainload: storage init failed\n");
        return -1;
    }

    // Holding volume down at boot opens the menu
    chainload_smc = smc_init();
    bool menu = chainload_buttons() & BIT(1);

    ret = rust_load_image(spec, menu, &image, &size);
    if (chainload_smc)
        smc_shutdown(chainload_smc);
    chainload_smc = NULL;
    main_storage_shutdown();
    if (ret < 0)
        return ret;

    return chainload_image(image, size, vars, var_cnt);
}

#else

int chainload_load(const char *spec, char **vars, size_t var_cnt)
{
    UNUSED(spec);
    UNUSED(vars);
    UNUSED(var_cnt);

    printf("Chainloading files not supported in this build!\n");
    return -1;
}

#endif
