#include <stdlib.h>
#include <string.h>

#include "pocket_tank.h"
#include "pocket_tank_cli.h"
#include "pocket_tank_cloud.h"
#include "pocket_tank_link.h"
#include "pocket_tank_ui.h"
#include "tal_api.h"
#include "tal_cli.h"
#include "tkl_memory.h"

extern void tal_kv_cmd(int argc, char *argv[]);
extern void netmgr_cmd(int argc, char *argv[]);
extern void pocket_tank_link_cli_exec(int argc, char *argv[]);

static void cmd_mem(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    PR_NOTICE("SRAM free=%d bytes, PSRAM free=%d bytes",
              tal_system_get_free_heap_size(),
              tal_psram_get_free_heap_size());
}

static void cmd_reset(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    pocket_tank_cloud_reset();
}

static void cmd_start(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    pocket_tank_cloud_start();
}

static void cmd_stop(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    pocket_tank_cloud_stop();
}

static void cmd_cloud(int argc, char *argv[])
{
    if (argc >= 2 && strcmp(argv[1], "save") == 0) {
        pocket_tank_cloud_request_save();
        PR_NOTICE("Cloud CLI: queued tank save");
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "pair") == 0) {
        pocket_tank_link_stop();
        const bool ok = pocket_tank_cloud_begin_pairing();
        PR_NOTICE("Cloud CLI: pair -> %s", ok ? "started" : "ignored/failed");
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "stop") == 0) {
        pocket_tank_cloud_stop_pairing();
        return;
    }
    pocket_tank_cloud_print_status();
}

static void cmd_tank(int argc, char *argv[])
{
    if (argc < 2 || strcmp(argv[1], "info") == 0) {
        PR_NOTICE("Board=%s PID=%s ver=%s SRAM=%d PSRAM=%d",
                  PLATFORM_BOARD,
                  TUYA_PRODUCT_ID[0] ? TUYA_PRODUCT_ID : "(none)",
                  PROJECT_VERSION,
                  tal_system_get_free_heap_size(),
                  tal_psram_get_free_heap_size());
        return;
    }
    if (strcmp(argv[1], "save") == 0) {
        pocket_tank_cloud_request_save();
        PR_NOTICE("Tank CLI: queued save");
        return;
    }
    if (strcmp(argv[1], "sleep") == 0) {
        pocket_tank_request_sleep_toggle();
        PR_NOTICE("Tank CLI: toggled sleep");
        return;
    }
    if (strcmp(argv[1], "bright") == 0 && argc >= 3) {
        int level = atoi(argv[2]);
        if (level < 5) level = 5;
        if (level > 100) level = 100;
        pocket_tank_ui_set_brightness((uint8_t)level, true);
        PR_NOTICE("Tank CLI: brightness=%d", level);
        return;
    }
    PR_NOTICE("Usage: tank <info|save|sleep|bright <5-100>>");
}

static void cmd_tanklink(int argc, char *argv[])
{
    pocket_tank_link_cli_exec(argc, argv);
}

static const cli_cmd_t s_app_cli_cmds[] = {
    { .name = "kv",       .help = "kv store commands",                         .func = tal_kv_cmd },
    { .name = "netmgr",   .help = "network manager commands",                  .func = netmgr_cmd },
    { .name = "mem",      .help = "show free SRAM and PSRAM",                  .func = cmd_mem },
    { .name = "reset",    .help = "reset tuya cloud pairing",                  .func = cmd_reset },
    { .name = "start",    .help = "start tuya cloud client",                   .func = cmd_start },
    { .name = "stop",     .help = "stop tuya cloud client",                    .func = cmd_stop },
    { .name = "cloud",    .help = "cloud [status|pair|stop|save]",             .func = cmd_cloud },
    { .name = "tank",     .help = "tank <info|save|sleep|bright <5-100>>",     .func = cmd_tank },
    { .name = "tanklink", .help = "tanklink [start|stop|status]",              .func = cmd_tanklink },
};

void pocket_tank_cli_init(void)
{
    static bool registered;
    if (registered) return;
    tal_cli_cmd_register(s_app_cli_cmds, (uint8_t)(sizeof(s_app_cli_cmds) / sizeof(s_app_cli_cmds[0])));
    registered = true;
}
