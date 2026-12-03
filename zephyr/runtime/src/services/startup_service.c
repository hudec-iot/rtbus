/*
 * SPDX-License-Identifier: MPL-2.0
 */

#include <errno.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#if defined(CONFIG_USB_DEVICE_STACK_NEXT) && \
    !defined(CONFIG_CDC_ACM_SERIAL_INITIALIZE_AT_BOOT)
#include <zephyr/usb/usbd.h>
#endif

#if defined(CONFIG_RTBUS_STM32WBA_ROM_BOOT)
#include <cmsis_core.h>
#include <stm32wbaxx_hal.h>
#include <string.h>
#include <zephyr/irq.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/reboot.h>
#include <rtbus/cli.h>
#include <rtbus/runtime_serial.h>
#include "runtime_abi.h"
#endif

LOG_MODULE_REGISTER(startup_service, LOG_LEVEL_INF);

#define STARTUP_COMPONENT_NOR_FLASH_NODE DT_NODELABEL(component_nor_flash)
#define STARTUP_USB_VID 0x2FE3
#define STARTUP_USB_PID 0x0001
#define STARTUP_USB_DTR_POLL_INTERVAL_MS 100

#if DT_HAS_CHOSEN(rtbus_application_serial)
#define STARTUP_APPLICATION_SERIAL_NODE DT_CHOSEN(rtbus_application_serial)
#elif DT_HAS_CHOSEN(zephyr_console)
#define STARTUP_APPLICATION_SERIAL_NODE DT_CHOSEN(zephyr_console)
#endif

#if defined(CONFIG_USB_DEVICE_STACK_NEXT) && \
    !defined(CONFIG_CDC_ACM_SERIAL_INITIALIZE_AT_BOOT)
#define STARTUP_USB_HAS_CDC_CONSOLE \
    (DT_HAS_CHOSEN(zephyr_console) && \
     DT_NODE_HAS_COMPAT(DT_CHOSEN(zephyr_console), zephyr_cdc_acm_uart) && \
     !DT_SAME_NODE(DT_CHOSEN(zephyr_console), STARTUP_APPLICATION_SERIAL_NODE))

/* Keep the application as USB interface 0 regardless of devicetree instance order. */
#if STARTUP_USB_HAS_CDC_CONSOLE && \
    DT_SAME_NODE(STARTUP_APPLICATION_SERIAL_NODE, DT_INST(1, zephyr_cdc_acm_uart))
#define STARTUP_USB_APP_CLASS "cdc_acm_1"
#define STARTUP_USB_LOG_CLASS "cdc_acm_0"
#else
#define STARTUP_USB_APP_CLASS "cdc_acm_0"
#define STARTUP_USB_LOG_CLASS "cdc_acm_1"
#endif

USBD_DEVICE_DEFINE(startup_usb_cdc_acm,
           DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)),
           STARTUP_USB_VID, STARTUP_USB_PID);

USBD_DESC_LANG_DEFINE(startup_usb_lang);
USBD_DESC_MANUFACTURER_DEFINE(startup_usb_mfr, "RAK");
USBD_DESC_PRODUCT_DEFINE(startup_usb_product, "RAK");
IF_ENABLED(CONFIG_HWINFO, (USBD_DESC_SERIAL_NUMBER_DEFINE(startup_usb_sn)));

USBD_DESC_CONFIG_DEFINE(startup_usb_fs_desc, "FS Configuration");
USBD_CONFIGURATION_DEFINE(startup_usb_fs_config, 0, 125,
              &startup_usb_fs_desc);

USBD_DESC_CONFIG_DEFINE(startup_usb_hs_desc, "HS Configuration");
USBD_CONFIGURATION_DEFINE(startup_usb_hs_config, 0, 125,
              &startup_usb_hs_desc);

static bool startup_usb_ready;
static bool startup_usb_dtr_ready;
static struct k_work_delayable startup_usb_dtr_work;

static int startup_usb_register_cdc_acm(struct usbd_context *const uds_ctx,
                       enum usbd_speed speed,
                       struct usbd_config_node *config)
{
    int ret;

    ret = usbd_add_configuration(uds_ctx, speed, config);
    if (ret != 0) {
        LOG_ERR("USB add configuration failed: %d", ret);
        return ret;
    }

    ret = usbd_register_class(uds_ctx, STARTUP_USB_APP_CLASS, speed, 1);
    if (ret != 0) {
        LOG_ERR("USB register application CDC ACM failed: %d", ret);
        return ret;
    }

#if STARTUP_USB_HAS_CDC_CONSOLE
    ret = usbd_register_class(uds_ctx, STARTUP_USB_LOG_CLASS, speed, 1);
    if (ret != 0) {
        LOG_ERR("USB register runtime log CDC ACM failed: %d", ret);
        return ret;
    }
#elif DT_HAS_CHOSEN(zephyr_uart_mcumgr) && \
    DT_NODE_HAS_COMPAT(DT_CHOSEN(zephyr_uart_mcumgr), zephyr_cdc_acm_uart)
    ret = usbd_register_class(uds_ctx, "cdc_acm_1", speed, 1);
    if (ret != 0) {
        LOG_ERR("USB register mcumgr CDC ACM failed: %d", ret);
        return ret;
    }
#endif

    return usbd_device_set_code_triple(uds_ctx, speed,
                       USB_BCC_MISCELLANEOUS, 0x02, 0x01);
}

static void startup_usb_dtr_work_handler(struct k_work *work)
{
    const struct device *uart_dev = DEVICE_DT_GET(STARTUP_APPLICATION_SERIAL_NODE);
    uint32_t dtr = 0;

    ARG_UNUSED(work);

    if (!device_is_ready(uart_dev)) {
        k_work_reschedule(&startup_usb_dtr_work,
                  K_MSEC(STARTUP_USB_DTR_POLL_INTERVAL_MS));
        return;
    }

    if (uart_line_ctrl_get(uart_dev, UART_LINE_CTRL_DTR, &dtr) != 0 ||
        dtr == 0U) {
        if (startup_usb_ready) {
            k_work_reschedule(&startup_usb_dtr_work,
                      K_MSEC(STARTUP_USB_DTR_POLL_INTERVAL_MS));
        }
        return;
    }

    if (!startup_usb_dtr_ready) {
        (void)uart_line_ctrl_set(uart_dev, UART_LINE_CTRL_DCD, 1);
        (void)uart_line_ctrl_set(uart_dev, UART_LINE_CTRL_DSR, 1);
        startup_usb_dtr_ready = true;
        LOG_INF("Application USB serial DTR ready");
    }
}

static int startup_usb_init(void)
{
    const struct device *uart_dev = DEVICE_DT_GET(STARTUP_APPLICATION_SERIAL_NODE);
    int ret;

    if (startup_usb_ready) {
        return 0;
    }

    ret = usbd_add_descriptor(&startup_usb_cdc_acm, &startup_usb_lang);
    if (ret != 0) {
        LOG_ERR("USB language descriptor failed: %d", ret);
        return ret;
    }

    ret = usbd_add_descriptor(&startup_usb_cdc_acm, &startup_usb_mfr);
    if (ret != 0) {
        LOG_ERR("USB manufacturer descriptor failed: %d", ret);
        return ret;
    }

    ret = usbd_add_descriptor(&startup_usb_cdc_acm, &startup_usb_product);
    if (ret != 0) {
        LOG_ERR("USB product descriptor failed: %d", ret);
        return ret;
    }

    IF_ENABLED(CONFIG_HWINFO, (
        ret = usbd_add_descriptor(&startup_usb_cdc_acm, &startup_usb_sn);
    ))
    if (ret != 0) {
        LOG_ERR("USB serial descriptor failed: %d", ret);
        return ret;
    }

    if (USBD_SUPPORTS_HIGH_SPEED &&
        usbd_caps_speed(&startup_usb_cdc_acm) == USBD_SPEED_HS) {
        ret = startup_usb_register_cdc_acm(&startup_usb_cdc_acm, USBD_SPEED_HS,
                           &startup_usb_hs_config);
        if (ret != 0) {
            return ret;
        }
    }

    ret = startup_usb_register_cdc_acm(&startup_usb_cdc_acm, USBD_SPEED_FS,
                       &startup_usb_fs_config);
    if (ret != 0) {
        return ret;
    }

    ret = usbd_init(&startup_usb_cdc_acm);
    if (ret != 0) {
        LOG_ERR("USB device init failed: %d", ret);
        return ret;
    }

    ret = usbd_enable(&startup_usb_cdc_acm);
    if (ret != 0) {
        LOG_ERR("USB device enable failed: %d", ret);
        return ret;
    }

    if (!device_is_ready(uart_dev)) {
        LOG_ERR("Application USB serial not ready");
        return -ENODEV;
    }

    startup_usb_ready = true;
    k_work_init_delayable(&startup_usb_dtr_work,
                  startup_usb_dtr_work_handler);
    k_work_schedule(&startup_usb_dtr_work, K_NO_WAIT);

    LOG_INF("USB init done");

    return 0;
}

#if defined(CONFIG_RTBUS_STM32WBA_ROM_BOOT)
/* STM32WBA65 System Memory and RAM ranges from ST AN2606. */
#define STM32_ROM_BASE 0x0BF90000U
#define STM32_ROM_END 0x0BFA0000U
/* AN2606 assigns the first 12 KiB of SRAM to the ROM firmware. */
#define STM32_ROM_RAM_START 0x20000000U
#define STM32_ROM_RAM_END 0x20003000U
#define STM32_ROM_BOOT_REQUEST 0x5254424FU
#define STM32_ROM_BOOT_CHECK_ENTRY 0x52544245U
#define STM32_ROM_BOOT_JUMP_ATTEMPTED 0x5254424AU
#define STM32_ROM_BOOT_RESET_CANCELLED 0x52544258U
#define STM32_ROM_BOOT_ADDRESS_MASK 0xFFFFFF80U
#define STM32_ROM_BOOT_SOURCE_MASK (FLASH_OPTR_nSWBOOT0 | FLASH_OPTR_nBOOT0)
#define STM32_ROM_OTHER_RESET_FLAGS (RCC_CSR_BORRSTF | RCC_CSR_IWDGRSTF | \
                                     RCC_CSR_WWDGRSTF | RCC_CSR_OBLRSTF | \
                                     RCC_CSR_LPWRRSTF)

static bool rom_boot_consume_failed;
static bool rom_boot_vectors_read;
static uint32_t rom_boot_stack;
static uint32_t rom_boot_entry;
static uint32_t rom_boot_reset_csr;

static int startup_rom_boot_capture_reset(void)
{
    rom_boot_reset_csr = RCC->CSR;
    return 0;
}

SYS_INIT(startup_rom_boot_capture_reset, EARLY, 0);

/* Reserve TAMP BKP31R for the one-shot request and its last handoff stage. */
static bool startup_rom_backup_clock_enable(void)
{
    const bool enabled = (RCC->APB7ENR & RCC_APB7ENR_RTCAPBEN) != 0U;

    RCC->APB7ENR |= RCC_APB7ENR_RTCAPBEN;
    (void)RCC->APB7ENR;
    return enabled;
}

static uint32_t startup_rom_backup_read(void)
{
    unsigned int key = irq_lock();
    const bool clock_enabled = startup_rom_backup_clock_enable();
    const uint32_t value = TAMP->BKP31R;

    if (!clock_enabled) {
        RCC->APB7ENR &= ~RCC_APB7ENR_RTCAPBEN;
    }
    irq_unlock(key);
    return value;
}

static int startup_rom_backup_write(uint32_t value)
{
    unsigned int key = irq_lock();
    const bool clock_enabled = startup_rom_backup_clock_enable();
    const bool writable = (PWR->DBPR & PWR_DBPR_DBP) != 0U;
    int ret = -EIO;

    PWR->DBPR |= PWR_DBPR_DBP;
    for (unsigned int i = 0; i < 1024U; i++) {
        if ((PWR->DBPR & PWR_DBPR_DBP) != 0U) {
            TAMP->BKP31R = value;
            if (TAMP->BKP31R == value) {
                ret = 0;
                break;
            }
        }
    }
    if (!writable) {
        PWR->DBPR &= ~PWR_DBPR_DBP;
    }
    if (!clock_enabled) {
        RCC->APB7ENR &= ~RCC_APB7ENR_RTCAPBEN;
    }
    irq_unlock(key);
    return ret;
}

static int startup_rom_boot_on_reset(void)
{
    const bool requested_reset = (rom_boot_reset_csr & RCC_CSR_SFTRSTF) != 0U &&
                                 (rom_boot_reset_csr & STM32_ROM_OTHER_RESET_FLAGS) == 0U;

    if (startup_rom_backup_read() != STM32_ROM_BOOT_REQUEST) {
        return 0;
    }

    /* Consume the request before touching ROM. Only the request can trigger a jump. */
    if (startup_rom_backup_write(requested_reset ? STM32_ROM_BOOT_CHECK_ENTRY :
                                 STM32_ROM_BOOT_RESET_CANCELLED) != 0) {
        rom_boot_consume_failed = true;
        return -EIO;
    }

    if (!requested_reset) {
        return 0;
    }

    const volatile uint32_t *vectors = (const volatile uint32_t *)STM32_ROM_BASE;
    const uint32_t stack = vectors[0];
    const uint32_t entry = vectors[1];

    rom_boot_stack = stack;
    rom_boot_entry = entry;
    rom_boot_vectors_read = true;

    if (stack <= STM32_ROM_RAM_START || stack > STM32_ROM_RAM_END ||
        (stack & 7U) != 0U || entry < STM32_ROM_BASE ||
        entry >= STM32_ROM_END || (entry & 1U) == 0U) {
        return 0;
    }

    if (startup_rom_backup_write(STM32_ROM_BOOT_JUMP_ATTEMPTED) != 0) {
        return -EIO;
    }

    __disable_irq();
    SysTick->CTRL = 0U;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk;
    for (uint32_t bank = 0; bank <= (SCnSCB->ICTR & 0xFU); bank++) {
        NVIC->ICER[bank] = UINT32_MAX;
        NVIC->ICPR[bank] = UINT32_MAX;
    }
    SCB->VTOR = STM32_ROM_BASE;
    __DSB();
    __ISB();

    /* Switch stacks and branch without a compiler-generated stack access. */
    __asm__ volatile (
        "movs r2, #0\n\t"
        "msr msplim, r2\n\t"
        "msr basepri, r2\n\t"
        "msr control, r2\n\t"
        "isb\n\t"
        "msr msp, %0\n\t"
        "cpsie i\n\t"
        "bx %1\n\t"
        : : "r" (stack), "r" (entry) : "r2", "cc", "memory");
    CODE_UNREACHABLE;
}

/* Run after STM32 SoC and clock setup, before USB and the runtime start. */
SYS_INIT(startup_rom_boot_on_reset, PRE_KERNEL_1, 2);

static int startup_rom_boot_select_upgrade(void)
{
    const uint32_t options = FLASH->OPTR;
    FLASH_OBProgramInitTypeDef boot_options = {
        .OptionType = OPTIONBYTE_USER,
        .USERType = OB_USER_nSWBOOT0 | OB_USER_nBOOT0,
        .USERConfig = 0U,
    };

    if ((options & FLASH_OPTR_TZEN) != 0U ||
        (FLASH->NSBOOTADD0R & STM32_ROM_BOOT_ADDRESS_MASK) != 0x08000000U ||
        (FLASH->NSBOOTADD1R & STM32_ROM_BOOT_ADDRESS_MASK) != STM32_ROM_BASE) {
        LOG_ERR("ROM upgrade requires TrustZone off and the default Flash and ROM boot addresses");
        return -ENOTSUP;
    }

    if ((options & STM32_ROM_BOOT_SOURCE_MASK) == 0U) {
        return 0;
    }

    if (HAL_FLASH_Unlock() != HAL_OK) {
        return -EIO;
    }

    if (HAL_FLASH_OB_Unlock() == HAL_OK) {
        if (HAL_FLASHEx_OBProgram(&boot_options) == HAL_OK &&
            (FLASH->OPTR & STM32_ROM_BOOT_SOURCE_MASK) == 0U) {
            /* Reload the boot options and let hardware start System Memory. */
            (void)HAL_FLASH_OB_Launch();
            k_msleep(100);
        }
        (void)HAL_FLASH_OB_Lock();
    }
    (void)HAL_FLASH_Lock();
    return -EIO;
}

static int startup_rom_boot_status(void)
{
    char entry_status[sizeof("BOOT=CHECK_ENTRY SP=0xFFFFFFFF PC=0xFFFFFFFF\r\n")];
    const char *response;

    switch (startup_rom_backup_read()) {
    case STM32_ROM_BOOT_REQUEST:
        response = rom_boot_consume_failed ? "BOOT=CONSUME_FAILED\r\n" : "BOOT=PENDING\r\n";
        break;
    case STM32_ROM_BOOT_CHECK_ENTRY:
        response = "BOOT=CHECK_ENTRY\r\n";
        if (rom_boot_vectors_read) {
            snprintk(entry_status, sizeof(entry_status),
                     "BOOT=CHECK_ENTRY SP=0x%08x PC=0x%08x\r\n",
                     (unsigned int)rom_boot_stack, (unsigned int)rom_boot_entry);
            response = entry_status;
        }
        break;
    case STM32_ROM_BOOT_JUMP_ATTEMPTED:
        response = "BOOT=JUMP_ATTEMPTED\r\n";
        break;
    case STM32_ROM_BOOT_RESET_CANCELLED:
        response = "BOOT=RESET_CANCELLED\r\n";
        break;
    default:
        response = "BOOT=NONE\r\n";
        break;
    }

    const size_t length = strlen(response);

    return rtbus_runtime_serial_write(RTBUS_SERIAL_PORT_0, (const uint8_t *)response,
                                      length) == length ? 0 : -EIO;
}

int rtbus_cli_wba_rom_boot(const char *args)
{
    const bool upgrade = strcmp(args, "UPGRADE") == 0;
    int ret;

    if (strcmp(args, "STATUS") == 0) {
        return startup_rom_boot_status();
    }

    if (args[0] != '\0' && !upgrade) {
        return -EINVAL;
    }

    ret = usbd_disable(&startup_usb_cdc_acm);
    if (ret != 0) {
        LOG_ERR("Cannot detach USB for ROM boot: %d", ret);
        return ret;
    }

    /* Give the host time to detect CDC removal before ROM attaches. */
    k_msleep(100);
    if (upgrade) {
        ret = startup_rom_boot_select_upgrade();
    } else {
        /* Only a new software reset may use this request. PINRSTF can accompany it. */
        RCC->CSR |= RCC_CSR_RMVF;
        __DSB();
        ret = startup_rom_backup_write(STM32_ROM_BOOT_REQUEST);
    }
    if (ret != 0) {
        LOG_ERR("Cannot prepare ROM boot request: %d", ret);
        int usb_ret = usbd_enable(&startup_usb_cdc_acm);

        if (usb_ret != 0) {
            LOG_ERR("Cannot restore USB after ROM boot request failed: %d", usb_ret);
        }
        return ret;
    }

    __DSB();
    sys_reboot(SYS_REBOOT_COLD);
    CODE_UNREACHABLE;
}

#endif
#endif

static int startup_service_init(void)
{
    int ret = 0;

#if defined(CONFIG_USB_DEVICE_STACK_NEXT) && \
    !defined(CONFIG_CDC_ACM_SERIAL_INITIALIZE_AT_BOOT)
    ret = startup_usb_init();
    if (ret < 0) {
        LOG_ERR("USB initialization failed: %d", ret);
        return ret;
    }
#endif

#if DT_NODE_HAS_STATUS(STARTUP_COMPONENT_NOR_FLASH_NODE, okay)
    const struct device *flash_dev = DEVICE_DT_GET(STARTUP_COMPONENT_NOR_FLASH_NODE);

    if (!device_is_ready(flash_dev)) {
        LOG_ERR("component NOR flash is not ready");
        return -ENODEV;
    }

    LOG_INF("component NOR flash detected");
#endif

    return ret;
}

SYS_INIT(startup_service_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
