/* SPDX-License-Identifier: MIT */

#include "wdt.h"
#include "adt.h"
#include "types.h"
#include "utils.h"

#define WDT_COUNT 0x10
#define WDT_ALARM 0x14
#define WDT_CTL   0x1c

static u64 wdt_base = 0;

void wdt_disable(void)
{
    int path[8];
    int node = adt_path_offset_trace(adt, "/arm-io/wdt", path);

    if (node < 0) {
        printf("WDT node not found!\n");
        return;
    }

    if (adt_get_reg(adt, path, "reg", 0, &wdt_base, NULL)) {
        printf("Failed to get WDT reg property!\n");
        return;
    }

    printf("Primary WDT register @ 0x%lx\n", wdt_base);
    write32(wdt_base + WDT_CTL, 0);
    printf("Primary WDT disabled\n");

    // disable secondary watchdog if wdt-version is 2 or 3
    u32 wdt_version;
    if (ADT_GETPROP(adt, node, "wdt-version", &wdt_version) < 0)
        return;

    if (wdt_version == 2 || wdt_version == 3) {
        u64 wdt_2nd = 0;
        if (adt_get_reg(adt, path, "reg", 2, &wdt_2nd, NULL)) {
            printf("Failed to get WDT reg[2] property!\n");
            return;
        }

        printf("Secondary WDT register @ 0x%lx\n", wdt_2nd);
        write32(wdt_2nd, 0);
        printf("Secondary WDT disabled\n");
    }
}

void wdt_reboot(void)
{
    if (!wdt_base)
        return;

    write32(wdt_base + WDT_ALARM, 0x100000);
    write32(wdt_base + WDT_COUNT, 0);
    write32(wdt_base + WDT_CTL, 4);
}

/*
 * A12Z bring-up (only built with A12Z_WDT_FALLBACK_S): arm the primary
 * watchdog as a self-recovery fallback, so the SoC resets <seconds> after
 * this unless something stops or pets it. Note that the J417 kernel DT does
 * have a watchdog node: Linux's apple_wdt sees the running watchdog and
 * keeps it alive, which defeats this fallback once the kernel is up.
 * 24 MHz, so at most ~178 s fit in the 32-bit alarm. If the count is high,
 * the alarm is clamped to 0xffffffff and fires earlier than requested.
 */
void wdt_arm(u32 seconds)
{
    if (!wdt_base)
        return;

    /*
     * To be verified on T8027: in early bring-up an absolute alarm fired at
     * once, which was read as "writing COUNT=0 does not take effect" (the
     * Linux apple_wdt driver assumes the opposite). Until that is settled
     * the alarm is set relative to the count as read back, which is correct
     * either way.
     */
    write32(wdt_base + WDT_CTL, 0);
    write32(wdt_base + WDT_COUNT, 0);
    u32 now = read32(wdt_base + WDT_COUNT);
    u64 alarm = (u64)now + (u64)seconds * 24000000ULL;
    if (alarm > 0xffffffffULL)
        alarm = 0xffffffffULL;
    write32(wdt_base + WDT_ALARM, (u32)alarm);
    write32(wdt_base + WDT_CTL, 4);
    printf("Primary WDT armed: count 0x%x, alarm 0x%x (%u s)\n", now, (u32)alarm, seconds);
}
