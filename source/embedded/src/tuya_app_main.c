#include "board_com_api.h"
#include "cJSON.h"
#include "pocket_tank.h"
#include "pocket_tank_cloud.h"
#include "tal_api.h"
#include "tkl_output.h"

static THREAD_HANDLE app_thread;

static void app_main(void *arg)
{
    (void)arg;
    cJSON_InitHooks(&(cJSON_Hooks){ .malloc_fn = tal_malloc, .free_fn = tal_free });
    tal_time_service_init();
    tal_log_init(TAL_LOG_LEVEL_NOTICE, 2048, (TAL_LOG_OUTPUT_CB)tkl_log_output);
    PR_NOTICE("Pocket Tank fw=%s (core 0.4.4) / %s", PROJECT_VERSION, PLATFORM_BOARD);
    OPERATE_RET result = board_register_hardware();
    if (result == OPRT_OK) {
        pocket_tank_cloud_init();
        pocket_tank_run();
    } else {
        PR_ERR("Board registration failed: %d", result);
    }
    tal_thread_delete(app_thread);
}

void tuya_app_main(void)
{
    THREAD_CFG_T config = {
        .stackDepth = 20 * 1024,
        .priority = THREAD_PRIO_1,
        .thrdname = "pocket_tank",
    };
    tal_thread_create_and_start(&app_thread, NULL, NULL, app_main, NULL, &config);
}
